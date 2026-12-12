#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""InstantSend locks and the room the mempool keeps for them.

The mempool does not evict the transactions it pins for locks (instantsendusage: the entries it currently
marks to keep) to make room, so masternodes limit which ordinary transactions in their mempool they sign
locks for:
- the feerate a masternode asks to sign a lock doubles once instantsendusage reaches a set number of bytes
  (here -instantsendfeestart), and falls back when the pinned transactions are mined; the masternodes then
  offer a transaction they left out again, and it is locked before it is mined;
- a fee delta counts towards that feerate;
- a masternode that leaves a transaction out holds back its share of the signing; the lock the quorum signs
  without it reaches it from its peers, which announce locks to masternodes too;
- while instantsendusage is more than half of the mempool, a masternode starts no new signing of a lock for
  an ordinary transaction that is in its mempool when it decides; a special transaction is not left out for
  this, nor a mined one, which is signed as before.
A node whose mempool minimum fee has risen still takes in a transaction that pays less, once a quorum has
committed to it: a lock that waits for it, or a recovered signature that locks one of its inputs to it.
All of this holds from one block below a height on (regtest: from the start); getmempoolinfo says whether it does.
"""

from decimal import Decimal

from test_framework.messages import COIN, CInv, CTxOut, hash256, msg_inv, ser_string, tx_from_hex, uint256_from_str
from test_framework.p2p import P2PInterface
from test_framework.script import CScript, OP_EQUAL, OP_HASH160
from test_framework.test_framework import DashTestFramework
from test_framework.test_node import ErrorMatch
from test_framework.util import (
    assert_equal,
    assert_greater_than,
    assert_raises_rpc_error,
    gen_return_txouts,
    satoshi_round,
)

IS_LLMQ_TYPE = 104  # llmq_test_instantsend
MAX_MEMPOOL_MB = 5  # of the masternodes: the smallest allowed
LOCK_FEE_START = 10000  # their -instantsendfeestart, in bytes
BIG_OUTPUTS = 2600  # of 32 bytes each: about the largest standard transaction
CHAINLOCKS_OFF = 4070908800


class LockP2PConn(P2PInterface):
    def __init__(self):
        super().__init__()
        self.islocks = {}

    def send_isdlock(self, isdlock):
        hash = uint256_from_str(hash256(isdlock.serialize()))
        self.islocks[hash] = isdlock
        self.send_message(msg_inv([CInv(31, hash)]))

    def on_getdata(self, message):
        for inv in message.inv:
            if inv.hash in self.islocks:
                self.send_message(self.islocks[inv.hash])


class InstantSendMempoolTest(DashTestFramework):
    def set_test_params(self):
        # The feerate asked for a lock doubles once, at LOCK_FEE_START
        mn_args = [f"-maxmempool={MAX_MEMPOOL_MB}", f"-instantsendfeestart={LOCK_FEE_START}", "-instantsendfeestep=1000000000"]
        # Node 0 controls and mines, node 1 sends, the rest are masternodes. The last one takes the
        # non-standard transactions that fill its mempool: the other nodes refuse them.
        self.set_dash_test_params(6, 4, extra_args=[[], [], mn_args, mn_args, mn_args, mn_args + ["-acceptnonstdtxn=1"]])

    def run_test(self):
        self.nodes[0].sporkupdate("SPORK_17_QUORUM_DKG_ENABLED", 0)
        self.wait_for_sporks_same()
        self.mine_instantsend_quorum()

        self.sender = self.nodes[1]
        self.mns = [mn.node for mn in self.mninfo]
        self.relayfee = self.nodes[0].getnetworkinfo()["relayfee"]
        self.coins = self.fund(self.sender, 120)

        self.test_lock_fee_steps()
        self.test_fee_delta_counts()
        self.test_lock_signed_without_this_masternode()
        self.test_signing_pause()
        self.test_committed_tx_enters_below_min_fee()
        self.test_keep_height()

    def fund(self, node, count):
        """count confirmed coins of 0.2 in the node's wallet."""
        fund_id = self.nodes[0].sendmany("", {node.getnewaddress(): Decimal("0.2") for _ in range(count)})
        for n in self.nodes:
            self.wait_for_instantlock(fund_id, n)
        self.bump_mocktime(1)
        self.generate(self.nodes[0], 2)
        coins = [utxo for utxo in node.listunspent() if utxo["txid"] == fund_id]
        assert_equal(len(coins), count)
        return coins

    def build_tx(self, coin, fee_multiple, big=False):
        """A signed transaction of the sender's that spends one coin to itself and pays fee_multiple times
        the minimum relay feerate. Returns its hex and its txid."""
        tx = tx_from_hex(self.sender.createrawtransaction([{"txid": coin["txid"], "vout": coin["vout"]}],
                                                          {self.sender.getnewaddress(): coin["amount"]}))
        extra = 0
        if big:
            script = CScript([OP_HASH160, bytes(20), OP_EQUAL])
            tx.vout.extend(CTxOut(1000, script) for _ in range(BIG_OUTPUTS))
            extra = BIG_OUTPUTS * 1000
        size = len(tx.serialize()) + 107  # with the signature script of its one input
        fee = int(int(self.relayfee * COIN) * fee_multiple * size / 1000) + 1
        tx.vout[0].nValue = int(coin["amount"] * COIN) - extra - fee
        signed = self.sender.signrawtransactionwithwallet(tx.serialize().hex())
        assert signed["complete"]
        tx = tx_from_hex(signed["hex"])
        tx.rehash()
        return signed["hex"], tx.hash

    def send(self, coin, fee_multiple, big=False):
        tx_hex, txid = self.build_tx(coin, fee_multiple, big)
        assert_equal(self.sender.sendrawtransaction(tx_hex, 0), txid)
        return txid

    def usage(self, node):
        return node.getmempoolinfo()["instantsendusage"]

    def lock_fee(self, node):
        return node.getmempoolinfo()["instantsendminfee"]

    def has_lock(self, node, txid):
        return node.getrawtransaction(txid, True)["instantlock_internal"]

    def wait_in_mempools(self, txids, nodes):
        # The nodes announce transactions on their mocked clock: it has to move for one to travel
        def check():
            self.bump_mocktime(1)
            return all(txid in node.getrawmempool() for node in nodes for txid in txids)
        self.wait_until(check, sleep=0.5)

    def wait_for_lock_itself(self, txid, node, timeout=60):
        # wait_for_instantlock is content with a ChainLock on the transaction's block
        def check():
            self.bump_mocktime(1)
            return self.has_lock(node, txid)
        self.wait_until(check, timeout=timeout, sleep=1)

    def mine_mempools(self, miner=None):
        """Mine away what the miner's mempool holds. A transaction without a lock is mined once it has
        waited two minutes for one."""
        miner = miner or self.nodes[0]
        self.bump_mocktime(2 * 60 + 1)
        while miner.getrawmempool():
            self.generate(miner, 1, sync_fun=self.sync_blocks)
        for node in self.mns:
            assert_equal(self.usage(node), 0)

    def raise_lock_fee(self):
        """Locked transactions, until every masternode asks twice the minimum relay feerate for a lock; returns them."""
        txids = []
        while any(self.usage(node) < LOCK_FEE_START for node in self.mns):
            for node in self.mns:
                # the two are read apart, and a lock may come in between: the step is only ever passed upwards
                fee, usage = self.lock_fee(node), self.usage(node)
                assert fee == self.relayfee or usage >= LOCK_FEE_START
            txid = self.send(self.coins.pop(), 4)
            for node in self.mns:
                self.wait_for_instantlock(txid, node)
            txids.append(txid)
            assert len(txids) <= 40
        for node in self.mns:
            assert_equal(self.lock_fee(node), 2 * self.relayfee)
        self.log.info(f"{len(txids)} transactions were locked, instantsendusage is {self.usage(self.mns[0])} bytes")
        return txids

    def test_lock_fee_steps(self):
        self.log.info("The feerate asked for a lock doubles once instantsendusage reaches -instantsendfeestart")
        mn = self.mns[0]
        for node in self.mns:
            assert_equal(self.usage(node), 0)
            assert_equal(self.lock_fee(node), self.relayfee)
        fillers = self.raise_lock_fee()
        assert_greater_than(len(fillers), 2)

        self.log.info("A transaction that pays less is relayed, not locked; one that pays the feerate asked is locked")
        cheap = self.send(self.coins.pop(), 1.5)
        self.wait_in_mempools([cheap], self.nodes)
        # The control: sent later, it is locked while the cheaper one is not
        double = self.send(self.coins.pop(), 3)
        for node in self.nodes:
            self.wait_for_instantlock(double, node)
        self.wait_for_instantlock(cheap, mn, expected=False, timeout=3)
        for node in self.nodes:
            assert not self.has_lock(node, cheap)

        self.log.info("The locked transactions are mined: the feerate asked falls, and the masternodes offer the one left out again: it is locked before it is mined")
        # A block of the locked ones alone: the one left out stays unconfirmed
        self.wait_in_mempools(fillers + [double], [self.nodes[0]])
        self.generateblock(self.nodes[0], output=self.nodes[0].getnewaddress(), transactions=fillers + [double])
        # Its own lock, not a ChainLock on a block of it: no block has it, and every mempool still holds it
        for node in self.nodes:
            self.wait_for_lock_itself(cheap, node)
        for node in self.nodes:
            assert cheap in node.getrawmempool()
        # Only its lock is pinned now, far below -instantsendfeestart: the feerate asked is the minimum again
        for node in self.mns:
            assert_greater_than(LOCK_FEE_START, self.usage(node))
            assert_equal(self.lock_fee(node), self.relayfee)
        self.mine_mempools()

    def test_fee_delta_counts(self):
        self.log.info("A fee delta counts towards the feerate asked for a lock")
        mn = self.mns[0]
        self.raise_lock_fee()
        delta_hex, with_delta = self.build_tx(self.coins.pop(), 1.5)
        for node in self.mns:
            node.prioritisetransaction(with_delta, COIN // 10)
        assert_equal(self.sender.sendrawtransaction(delta_hex, 0), with_delta)
        # The control: the same fee without the delta
        without = self.send(self.coins.pop(), 1.5)
        self.wait_in_mempools([with_delta, without], self.nodes)
        for node in self.nodes:
            self.wait_for_instantlock(with_delta, node)
        self.wait_for_instantlock(without, mn, expected=False, timeout=3)
        for node in self.mns:
            assert not self.has_lock(node, without)
            assert without in node.getrawmempool()
        self.mine_mempools()

    def test_lock_signed_without_this_masternode(self):
        self.log.info("A masternode that holds back its share gets the lock the quorum signs without it from its peers")
        # A member of the quorum: it would be creating the lock if it signed
        qhash = self.nodes[0].quorum("list")["llmq_test_instantsend"][0]
        members = {m["proTxHash"] for m in self.nodes[0].quorum("info", IS_LLMQ_TYPE, qhash)["members"]}
        mn = next(info.node for info in self.mninfo if info.proTxHash in members)
        self.raise_lock_fee()
        tx_hex, txid = self.build_tx(self.coins.pop(), 3)
        # This masternode alone sees it pay 1.5 times the minimum relay feerate: enough to take it in, less than the
        # twice it asks for a lock. The others lock it.
        delta = -int(int(self.relayfee * COIN) * 1.5 * len(bytes.fromhex(tx_hex)) / 1000)
        mn.prioritisetransaction(txid, delta)
        # Its peers that are not masternodes go: the lock comes from masternodes only. It holds back its share, so it
        # is not creating the lock and cannot rebuild it from the quorum's signature: its peers have to announce it.
        for peer in mn.getpeerinfo():
            if not peer.get("verified_proregtx_hash"):
                mn.disconnectnode(nodeid=peer["id"])
        self.wait_until(lambda: mn.getpeerinfo() and all(p.get("verified_proregtx_hash") for p in mn.getpeerinfo()))
        # It has the transaction before any other node, so no lock for it can reach it first: a lock that came
        # first would wait for the transaction, whose arrival would then bring that lock instead of the question
        with mn.assert_debug_log([f"LeavesOutForMempool -- txid={txid}: not signing, pays less than"], timeout=60):
            assert_equal(mn.sendrawtransaction(tx_hex, 0), txid)
        assert_equal(self.sender.sendrawtransaction(tx_hex, 0), txid)
        self.wait_in_mempools([txid], self.mns)
        for node in self.mns:
            if node is not mn:
                self.wait_for_lock_itself(txid, node)
        self.wait_for_lock_itself(txid, mn)
        mn.prioritisetransaction(txid, -delta)
        self.connect_nodes(mn.index, 0)
        self.connect_nodes(mn.index, 1)
        self.mine_mempools()

    def test_signing_pause(self):
        self.log.info("The masternodes start no new signing of a lock for an ordinary transaction in their mempools while instantsendusage is more than half of the mempool")
        mn = self.mns[0]
        limit = MAX_MEMPOOL_MB * 1000000 // 2
        locked_count = 0
        while True:
            paused = [self.usage(node) > limit for node in self.mns]
            assert all(paused) or not any(paused)
            txid = self.send(self.coins.pop(), 4, big=True)
            self.wait_in_mempools([txid], self.mns)
            if paused[0]:
                self.wait_for_instantlock(txid, mn, expected=False, timeout=3)
                break
            # The control: while instantsendusage is not above the limit, the same masternodes sign
            for node in self.mns:
                self.wait_for_instantlock(txid, node)
            locked_count += 1
            assert locked_count <= 40
        self.log.info(f"{locked_count} large transactions were locked, instantsendusage is {self.usage(mn)} bytes")
        assert_greater_than(locked_count, 10)
        for node in self.mns:
            assert not self.has_lock(node, txid)

        self.log.info("During the pause a transaction is relayed, and no masternode starts signing a lock for it, whatever it pays")
        parent_hex, parent = self.build_tx(self.coins.pop(), 20)
        assert_equal(self.sender.sendrawtransaction(parent_hex, 0), parent)
        parent_value = Decimal(tx_from_hex(parent_hex).vout[0].nValue) / COIN
        child_hex, child = self.build_tx({"txid": parent, "vout": 0, "amount": parent_value}, 20)
        assert_equal(self.sender.sendrawtransaction(child_hex, 0), child)
        self.wait_in_mempools([parent, child], self.nodes)
        self.wait_for_instantlock(parent, mn, expected=False, timeout=3)
        for node in self.mns:
            assert not self.has_lock(node, parent)
            assert not self.has_lock(node, child)

        self.log.info("Mined, both are locked while the pause lasts: the child after its parent, in the same block")
        # Without ChainLocks: one on their block would stand in for the locks
        self.nodes[0].sporkupdate("SPORK_19_CHAINLOCKS_ENABLED", CHAINLOCKS_OFF)
        self.wait_for_sporks_same()
        self.generateblock(self.nodes[0], output=self.nodes[0].getnewaddress(), transactions=[parent_hex, child_hex], sync_fun=self.sync_blocks)
        for node in self.mns:
            assert_greater_than(self.usage(node), limit)
        for node in [self.nodes[0]] + self.mns:
            self.wait_for_lock_itself(parent, node)
            self.wait_for_lock_itself(child, node)
        for node in self.mns:
            assert_greater_than(self.usage(node), limit)
            assert txid in node.getrawmempool() and not self.has_lock(node, txid)
        self.nodes[0].sporkupdate("SPORK_19_CHAINLOCKS_ENABLED", 0)
        self.wait_for_sporks_same()
        self.mine_mempools()

    def test_committed_tx_enters_below_min_fee(self):
        self.log.info("Raise the mempool minimum fee of one masternode")
        full = self.mns[-1]
        num_big_txs = 80
        # The masternodes have no wallet: the sender signs, and only this node takes the transactions
        utxos = self.fund(self.sender, num_big_txs + 1)
        txouts = gen_return_txouts()
        # Each is about 67.6 kB and pays more than the one before it
        base_fee = satoshi_round(self.relayfee * 68)
        change = self.sender.getnewaddress()
        for i in range(num_big_txs + 1):
            coin = utxos.pop()
            tx = tx_from_hex(self.sender.createrawtransaction([{"txid": coin["txid"], "vout": coin["vout"]}],
                                                              {change: satoshi_round(coin["amount"] - (i + 1) * base_fee)}))
            tx.vout.extend(txouts)
            signed = self.sender.signrawtransactionwithwallet(tx.serialize().hex(), None, "NONE")
            full.sendrawtransaction(signed["hex"], 0)
        # Room for the transactions below, with the minimum fee still raised: the node mines a block
        # of what only it holds
        self.bump_mocktime(2 * 60 + 1)
        self.generate(full, 1, sync_fun=self.sync_blocks)
        info = full.getmempoolinfo()
        assert_greater_than(info["mempoolminfee"], 2 * self.relayfee)
        assert_greater_than(info["maxmempool"] - info["usage"], 1000000)

        self.log.info("The control: a transaction that pays less than the minimum is refused")
        control_hex, control = self.build_tx(self.coins.pop(), 1.5)
        assert_raises_rpc_error(-26, "mempool min fee not met", full.sendrawtransaction, control_hex, 0)

        self.log.info("With a recovered signature that locks its input to it, a transaction paying as little enters")
        signed_hex, signed = self.build_tx(self.coins.pop(), 1.5)
        prevout = tx_from_hex(signed_hex).vin[0].prevout
        request_id = hash256(ser_string(b"inlock") + prevout.serialize())[::-1].hex()
        self.get_recovered_sig(request_id, signed, llmq_type=IS_LLMQ_TYPE)
        assert full.quorum("hasrecsig", IS_LLMQ_TYPE, request_id, signed)
        assert_equal(full.sendrawtransaction(signed_hex, 0), signed)
        assert signed in full.getrawmempool()
        for node in self.nodes:
            self.wait_for_instantlock(signed, node)

        self.log.info("With a lock that waits for it, a transaction paying as little enters and is kept")
        locked_hex, locked = self.build_tx(self.coins.pop(), 1.5)
        isdlock = self.create_isdlock(locked_hex)
        conn = full.add_p2p_connection(LockP2PConn())
        # The node asks for the transaction of a waiting lock the peers that announced it
        conn.send_message(msg_inv([CInv(1, int(locked, 16))]))
        conn.sync_with_ping()
        # The node passes the waiting lock on to node 0, which takes it in before the transaction follows. A node that is
        # asked for a lock at the moment the lock leaves its queue for its transaction does not have it at hand, and does
        # not announce it again to the peer that asked: as it always was, and not what this step looks at.
        with full.assert_debug_log([f"txid={locked}: asking other peer"], timeout=30), \
             self.nodes[0].assert_debug_log([f"ProcessInstantSendLock -- txid={locked}, islock="], timeout=30):
            conn.send_isdlock(isdlock)
        # Still refused without the lock
        assert_raises_rpc_error(-26, "mempool min fee not met", full.sendrawtransaction, control_hex, 0)
        assert_equal(full.sendrawtransaction(locked_hex, 0), locked)
        self.wait_for_lock_itself(locked, full)
        assert locked in full.getrawmempool()
        assert_greater_than(self.usage(full), 0)
        full.disconnect_p2ps()
        for node in self.nodes:
            self.wait_for_instantlock(locked, node)

        self.log.info("The masternode mines away what only it holds")
        self.mine_mempools(full)
        assert_equal(self.nodes[0].getrawmempool(), [])
        assert_raises_rpc_error(-5, "No such mempool or blockchain transaction", self.nodes[0].getrawtransaction, control)

    def test_keep_height(self):
        self.log.info("Locked transactions are kept from one block below a height: a node counts it from every tip, "
                      "a tip it loads at startup among them")
        # Regtest keeps them from the start: all of the above ran with that
        for node in self.nodes:
            assert node.getmempoolinfo()["instantsendkeep"]
        node = self.nodes[0]

        # Locked transactions that stay unconfirmed, more of them than a megabyte holds: the node takes them along
        # through its restarts
        saved = []
        for coin in self.fund(self.sender, 12):
            txid = self.send(coin, 4, big=True)
            for other in self.mns + [node]:
                self.wait_for_instantlock(txid, other)
            saved.append(txid)
        for txid in saved:
            self.wait_for_lock_itself(txid, node)
        assert_greater_than(self.usage(node), 1000000)
        height = node.getblockcount()

        def restart(keep_height, more_args):
            # On its own from here. With -maxtipage=0 any tip older than the clock leaves the node in the initial
            # block download, where it does not pass tips on to most of its parts.
            self.bump_mocktime(10)
            self.restart_node(0, extra_args=node.extra_args + [f"-testactivationheight=islockkeep@{keep_height}", "-maxtipage=0"] + more_args)
            self.wait_until(lambda: node.getmempoolinfo()["loaded"])
            assert node.getblockchaininfo()["initialblockdownload"]

        def keeps():
            return node.getmempoolinfo()["instantsendkeep"]

        self.log.info("The regtest switches of the feerate steps take whole numbers only: a mistyped value stops the node")
        # The control: the masternodes of this test run with both switches set
        self.stop_node(0)
        for bad in ("-instantsendfeestart=1x", "-instantsendfeestart=abc", "-instantsendfeestart=-1", "-instantsendfeestep=0", "-instantsendfeestep=1.5"):
            node.assert_start_raises_init_error(node.extra_args + [bad], "Error: -instantsendfeestart must be a whole number that is not negative and -instantsendfeestep one that is positive")
        # Negated, a switch would read as 0 or 1, and the check of the whole number would not see what followed it:
        # negating them is refused
        for name in ("instantsendfeestart", "instantsendfeestep"):
            node.assert_start_raises_init_error(node.extra_args + [f"-no{name}=abc"], f"Negating of -{name} is meaningless and therefore forbidden", match=ErrorMatch.PARTIAL_REGEX)
        self.start_node(0)

        self.log.info("Restarted at the height with a mempool of one megabyte: the tip is named before the mempool is "
                      "loaded, so every locked transaction is taken back and kept, above the limit")
        # The smallest mempool allowed follows the descendant limit: with 20 kB it is one megabyte
        restart(height + 1, ["-maxmempool=1", "-limitdescendantsize=20"])
        assert keeps()
        taken_back = sorted(node.getrawmempool())
        assert_equal(taken_back, sorted(saved))
        for txid in saved:
            assert self.has_lock(node, txid)
        info = node.getmempoolinfo()
        assert_greater_than(info["instantsendusage"], 1000000)
        assert_greater_than(info["usage"], info["maxmempool"])

        self.log.info("Restarted two blocks below the height: nothing is kept; one block below it, what the mempool "
                      "holds already is")
        restart(height + 3, [])
        assert_equal(node.getblockcount(), height)
        assert not keeps()
        assert_equal(sorted(node.getrawmempool()), sorted(saved))
        assert_equal(self.usage(node), 0)
        # Blocks that leave the mempool as it is
        address = node.get_deterministic_priv_key().address
        self.generateblock(node, output=address, transactions=[], sync_fun=self.no_op)
        assert not keeps()
        assert_equal(self.usage(node), 0)
        self.generateblock(node, output=address, transactions=[], sync_fun=self.no_op)
        assert_equal(node.getblockcount(), height + 2)
        assert keeps()
        assert_equal(sorted(node.getrawmempool()), sorted(saved))
        pinned_at_start = self.usage(node)
        assert_greater_than(pinned_at_start, 1000000)

        self.log.info("While the node runs they stay in force, also when the tip falls back below the height")
        tip = node.getbestblockhash()
        node.invalidateblock(tip)
        assert_equal(node.getblockcount(), height + 1)
        assert keeps()
        assert_greater_than(self.usage(node), 1000000)
        node.reconsiderblock(tip)
        assert_equal(node.getbestblockhash(), tip)


if __name__ == '__main__':
    InstantSendMempoolTest().main()
