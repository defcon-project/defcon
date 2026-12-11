#!/usr/bin/env python3
# Copyright (c) 2018-2024 The Dash Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

from test_framework.authproxy import JSONRPCException
from test_framework.messages import COutPoint, msg_isdlock
from test_framework.p2p import P2PInterface
from test_framework.test_framework import DashTestFramework
from test_framework.util import (
    assert_equal,
    assert_greater_than,
    assert_raises_rpc_error,
    create_lots_of_big_transactions,
    gen_return_txouts,
    satoshi_round,
)

'''
p2p_instantsend.py

Tests InstantSend functionality (prevent doublespend for unconfirmed transactions)
'''

class InstantSendTest(DashTestFramework):
    def set_test_params(self):
        self.set_dash_test_params(8, 4)
        # set sender,  receiver,  isolated nodes
        self.isolated_idx = 1
        self.receiver_idx = 2
        self.sender_idx = 3
        # The isolated node runs the smallest mempool allowed, and takes the large transactions
        # test_full_mempool_keeps_locked_txs fills it with: the other nodes refuse them as non-standard
        self.extra_args[self.isolated_idx] += ["-maxmempool=5", "-acceptnonstdtxn=1"]

    def run_test(self):
        self.nodes[0].sporkupdate("SPORK_17_QUORUM_DKG_ENABLED", 0)
        self.wait_for_sporks_same()
        self.mine_instantsend_quorum()

        self.test_mempool_doublespend()
        self.test_block_doublespend()
        self.test_oversized_lock()
        self.test_full_mempool_keeps_locked_txs()

    def test_full_mempool_keeps_locked_txs(self):
        self.log.info("A full mempool keeps a locked transaction and its lock")
        sender = self.nodes[self.sender_idx]
        receiver = self.nodes[self.receiver_idx]
        small = self.nodes[self.isolated_idx]
        relayfee = small.getnetworkinfo()["relayfee"]

        # Coins of the small node's own wallet, one for each large transaction
        num_big_txs = 80
        fund_id = self.nodes[0].sendmany("", {small.getnewaddress(): 1 for _ in range(num_big_txs + 1)})
        is_id = self.nodes[0].sendtoaddress(sender.getnewaddress(), 1)
        for node in self.nodes:
            self.wait_for_instantlock(fund_id, node)
            self.wait_for_instantlock(is_id, node)
        self.bump_mocktime(1)
        self.generate(self.nodes[0], 2)

        # A double spend of the payment below, kept for later
        dblspnd_tx = self.create_raw_tx(sender, sender, 0.5, 1, 100)
        locked_id = sender.sendtoaddress(receiver.getnewaddress(), 0.9)
        for node in self.nodes:
            self.wait_for_instantlock(locked_id, node)
        locked_entry = small.getmempoolentry(locked_id)
        locked_feerate = locked_entry["fees"]["modified"] * 1000 / locked_entry["vsize"]

        self.log.info("Fill the small mempool with large transactions that pay more than the locked one")
        txouts = gen_return_txouts()
        utxos = [utxo for utxo in small.listunspent() if utxo["txid"] == fund_id]
        assert_equal(len(utxos), num_big_txs + 1)
        # Each is about 67.6 kB. The first has no lock and pays just above the locked one's feerate: the control
        cheap_fee = satoshi_round(max(locked_feerate, relayfee) * 68)
        cheap_id = create_lots_of_big_transactions(small, txouts, utxos, 1, cheap_fee)[0]
        cheap_entry = small.getmempoolentry(cheap_id)
        assert_greater_than(cheap_entry["fees"]["modified"] * 1000 / cheap_entry["vsize"], locked_feerate)
        for i in range(num_big_txs):
            create_lots_of_big_transactions(small, txouts, utxos, 1, (i + 2) * cheap_fee)
        assert_greater_than(small.getmempoolinfo()["mempoolminfee"], relayfee)

        mempool = small.getrawmempool()
        # The control: the flood evicted the unlocked transaction paying as little as the locked one
        assert cheap_id not in mempool
        kept = locked_id in mempool
        try:
            locked = small.getrawtransaction(locked_id, True)["instantlock_internal"]
        except JSONRPCException:
            locked = False
        try:
            small.sendrawtransaction(dblspnd_tx["hex"])
            refused = False
        except JSONRPCException as e:
            refused = e.error["code"] == -26 and "tx-txlock-conflict" in e.error["message"]
        self.log.info(f"The locked transaction after the flood: in the mempool={kept}, lock known={locked}, double spend refused={refused}")
        assert kept
        assert locked
        assert refused

        self.log.info("The small node mines away what only it holds")
        # A transaction without a lock can be mined once it has waited two minutes for one
        self.bump_mocktime(2 * 60 + 1)
        while small.getrawmempool():
            self.generate(small, 1, sync_fun=self.sync_blocks)
        assert_greater_than(self.nodes[0].getrawtransaction(locked_id, True)["confirmations"], 0)

    def test_oversized_lock(self):
        # CInstantSendLock::MAX_INPUTS = MaxBlockSize() / 41. An honest v23.0.0 node relays a lock it cannot read without
        # checking it, so one this large costs its sender nothing: it is dropped, and the connection stays.
        self.log.info("An islock with more inputs than any transaction can have is dropped without a penalty")
        node = self.nodes[0]
        peer = node.add_p2p_connection(P2PInterface())
        peer_id = node.getpeerinfo()[-1]['id']
        max_inputs = 2000000 // 41
        inputs = [COutPoint(i + 1, 0) for i in range(max_inputs + 1)]
        islock = msg_isdlock(1, inputs, 0x1234, int(node.getbestblockhash(), 16))
        with node.assert_debug_log(expected_msgs=[f"{max_inputs + 1} inputs, more than {max_inputs}, dropping islock, peer={peer_id}"],
                                   unexpected_msgs=[f"Misbehaving: peer={peer_id} "]):
            peer.send_message(islock)
            peer.sync_with_ping()
        node.disconnect_p2ps()

    def test_block_doublespend(self):
        sender = self.nodes[self.sender_idx]
        receiver = self.nodes[self.receiver_idx]
        isolated = self.nodes[self.isolated_idx]

        # feed the sender with some balance
        sender_addr = sender.getnewaddress()
        is_id = self.nodes[0].sendtoaddress(sender_addr, 1)
        for node in self.nodes:
            self.wait_for_instantlock(is_id, node)
        self.bump_mocktime(1)
        self.generate(self.nodes[0], 2)

        # create doublespending transaction, but don't relay it
        dblspnd_tx = self.create_raw_tx(sender, isolated, 0.5, 1, 100)
        # isolate one node from network
        self.isolate_node(self.isolated_idx)
        # instantsend to receiver
        receiver_addr = receiver.getnewaddress()
        is_id = sender.sendtoaddress(receiver_addr, 0.9)
        # wait for the transaction to propagate
        connected_nodes = self.nodes.copy()
        del connected_nodes[self.isolated_idx]
        self.sync_mempools(connected_nodes)
        for node in connected_nodes:
            self.wait_for_instantlock(is_id, node)
        # send doublespend transaction to isolated node
        dblspnd_txid = isolated.sendrawtransaction(dblspnd_tx['hex'])
        # generate block on isolated node with doublespend transaction
        self.bump_mocktime(119)
        wrong_early_block = self.generate(isolated, 1, sync_fun=self.no_op)[0]
        assert not "confirmation" in isolated.getrawtransaction(dblspnd_txid, 1)
        isolated.invalidateblock(wrong_early_block)
        self.bump_mocktime(1)
        wrong_block = self.generate(isolated, 1, sync_fun=self.no_op)[0]
        assert_equal(isolated.getrawtransaction(dblspnd_txid, 1)["confirmations"], 1)
        # connect isolated block to network
        self.reconnect_isolated_node(self.isolated_idx, 0)
        # check doublespend block is rejected by other nodes
        timeout = 10
        for idx, node in enumerate(self.nodes):
            if idx == self.isolated_idx:
                continue
            res = node.waitforblock(wrong_block, timeout)
            assert res['hash'] != wrong_block
            # wait for long time only for first node
            timeout = 1
        # send coins back to the controller node without waiting for confirmations
        receiver.sendtoaddress(self.nodes[0].getnewaddress(), 0.9, "", "", True)
        assert_equal(receiver.getwalletinfo()["balance"], 0)
        # mine more blocks
        # TODO: mine these blocks on an isolated node
        self.bump_mocktime(1)
        # make sure the above TX is on node0
        self.sync_mempools([n for n in self.nodes if n is not isolated])
        self.generate(self.nodes[0], 2)

    def test_mempool_doublespend(self):
        sender = self.nodes[self.sender_idx]
        receiver = self.nodes[self.receiver_idx]
        isolated = self.nodes[self.isolated_idx]
        connected_nodes = self.nodes.copy()
        del connected_nodes[self.isolated_idx]

        # feed the sender with some balance
        sender_addr = sender.getnewaddress()
        is_id = self.nodes[0].sendtoaddress(sender_addr, 1)
        for node in self.nodes:
            self.wait_for_instantlock(is_id, node)
        self.bump_mocktime(1)
        self.generate(self.nodes[0], 2)

        # create doublespending transaction, but don't relay it
        dblspnd_tx = self.create_raw_tx(sender, isolated, 0.5, 1, 100)
        # isolate one node from network
        self.isolate_node(self.isolated_idx)
        # send doublespend transaction to isolated node
        dblspnd_txid = isolated.sendrawtransaction(dblspnd_tx['hex'])
        assert dblspnd_txid in set(isolated.getrawmempool())
        # let isolated node rejoin the network
        # The previously isolated node should NOT relay the doublespending TX
        self.reconnect_isolated_node(self.isolated_idx, 0)
        for node in connected_nodes:
            assert_raises_rpc_error(-5, "No such mempool or blockchain transaction", node.getrawtransaction, dblspnd_txid)
        # Instantsend to receiver. The previously isolated node won't accept the tx but it should
        # request the correct TX from other nodes once the corresponding lock is received.
        # And this time the doublespend TX should be pruned once the correct tx is received.
        receiver_addr = receiver.getnewaddress()
        is_id = sender.sendtoaddress(receiver_addr, 0.9)
        # wait for the transaction to propagate
        self.sync_mempools()
        for node in self.nodes:
            self.wait_for_instantlock(is_id, node)
        assert dblspnd_txid not in set(isolated.getrawmempool())
        # send coins back to the controller node without waiting for confirmations
        sentback_id = receiver.sendtoaddress(self.nodes[0].getnewaddress(), 0.9, "", "", True)
        self.sync_mempools()
        for node in self.nodes:
            self.wait_for_instantlock(sentback_id, node)
        assert_equal(receiver.getwalletinfo()["balance"], 0)
        # mine more blocks
        self.bump_mocktime(1)
        self.generate(self.nodes[0], 2)

if __name__ == '__main__':
    InstantSendTest().main()
