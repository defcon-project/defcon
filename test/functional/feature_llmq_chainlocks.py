#!/usr/bin/env python3
# Copyright (c) 2015-2025 The Dash Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

'''
feature_llmq_chainlocks.py

Checks LLMQs based ChainLocks

'''

from io import BytesIO

from test_framework.authproxy import JSONRPCException
from test_framework.messages import CBlock, CCbTx
from test_framework.p2p import P2PInterface
from test_framework.test_framework import DashTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, force_finish_mnsync


WAIT_FOR_ISLOCK_TIMEOUT = 2 * 60  # CChainLocksHandler::WAIT_FOR_ISLOCK_TIMEOUT


class LLMQChainLocksTest(DashTestFramework):
    def set_test_params(self):
        self.set_dash_test_params(5, 4)
        # Beside the one that the test mines, llmq_test_instantsend. The first one signs the ChainLocks.
        self.other_quorum_types = ("llmq_test", "llmq_test_v17", "llmq_test_platform")

    def wait_for_recovered_chainlock(self, block_hash, txids):
        masternodes = self.nodes[1:]
        assert_equal(len(masternodes), 4)
        assert txids
        assert self.mocktime > 0
        started = self.mocktime

        def advance_mocktime():
            # Share one budget across all stages: do not age past the fallback
            # for transactions without IS locks merely to obtain a ChainLock.
            assert self.mocktime - started + 1 < WAIT_FOR_ISLOCK_TIMEOUT, "ChainLock recovery exhausted the IS-lock mocktime window"
            self.bump_mocktime(1)

        self.log.info("Recovery: wait for every masternode to accept node0's tip")
        self.wait_until(lambda: all(node.getbestblockhash() == block_hash for node in self.nodes),
                        timeout=30, sleep=1, wait_proc=advance_mocktime)

        def all_instantlocked():
            try:
                # A node may receive the ChainLock before a recovered IS lock.
                # Accept only real IS locks or the target ChainLock on that node;
                # another node's ChainLock or the derived instantlock flag is insufficient.
                return all(all(node.getrawtransaction(txid, True)["instantlock_internal"]
                               for txid in txids) or node.getblock(block_hash)["chainlock"]
                           for node in masternodes)
            except JSONRPCException as error:
                if error.error["code"] != -5:
                    raise
                return False

        self.log.info("Recovery: wait for all %d IS locks or the target ChainLock on each masternode", len(txids))
        self.wait_until(all_instantlocked, timeout=30, sleep=1, wait_proc=advance_mocktime)
        self.log.info("Recovery: wait for the ChainLock")
        self.wait_for_chainlocked_block(self.nodes[0], block_hash, timeout=30,
                                        wait_proc=advance_mocktime, sleep=1)
        self.log.info("Recovery complete: mocktime advanced %d s", self.mocktime - started)

    def run_test(self):
        # Connect all nodes to node1 so that we always have the whole network connected
        # Otherwise only masternode connections will be established between nodes, which won't propagate TXs/blocks
        # Usually node0 is the one that does this, but in this test we isolate it multiple times
        for i in range(2, len(self.nodes)):
            self.connect_nodes(i, 1)

        self.test_coinbase_best_cl(self.nodes[0], expected_cl_in_cb=False)

        self.activate_mn_rr(expected_activation_height=900)
        self.log.info("Activated MN_RR at height:" + str(self.nodes[0].getblockcount()))

        # v20 is active for the next block, not for the tip
        self.test_coinbase_best_cl(self.nodes[0], expected_cl_in_cb=False)

        # v20 is active, no quorums, no CLs - null CL in CbTx
        nocl_block_hash = self.generate(self.nodes[0], 1, sync_fun=self.no_op)[0]
        self.test_coinbase_best_cl(self.nodes[0], expected_cl_in_cb=True, expected_null_cl=True)
        cbtx = self.nodes[0].getspecialtxes(nocl_block_hash, 5, 1, 0, 2)[0]
        assert_equal(cbtx["instantlock"], False)
        assert_equal(cbtx["instantlock_internal"], False)
        assert_equal(cbtx["chainlock"], False)
        self.log.info("getblockchaininfo: ChainLocks are on, but there is no lock yet")
        assert_equal(self.nodes[0].getblockchaininfo()["chainlock"], {"enabled": True})


        self.nodes[0].sporkupdate("SPORK_17_QUORUM_DKG_ENABLED", 0)
        self.wait_for_sporks_same()

        self.mine_instantsend_quorum()
        # The ChainLocks are signed by the quorum of llmq_test that forms at the same block
        assert_equal(len(self.nodes[0].quorum("list", 1)["llmq_test"]), 1)
        self.wait_for_chainlocked_block_all_nodes(self.nodes[0].getbestblockhash())
        self.log.info("getblockchaininfo: the tip is locked")
        self.check_chainlock_info(self.nodes[0], self.nodes[0].getbestblockhash(), expected_age=0)

        self.log.info("Mine single block, ensure it includes latest chainlock")
        self.generate(self.nodes[0], 1, sync_fun=self.sync_blocks)
        self.test_coinbase_best_cl(self.nodes[0])

        # ChainLock locks all the blocks below it so nocl_block_hash should be locked too
        cbtx = self.nodes[0].getspecialtxes(nocl_block_hash, 5, 1, 0, 2)[0]
        assert_equal(cbtx["instantlock"], True)
        assert_equal(cbtx["instantlock_internal"], False)
        assert_equal(cbtx["chainlock"], True)

        self.log.info("Mine many blocks, wait for chainlock")
        self.generate(self.nodes[0], 20, sync_fun=self.no_op)
        # We need more time here due to 20 blocks being generated at once
        self.wait_for_chainlocked_block_all_nodes(self.nodes[0].getbestblockhash(), timeout=30)
        self.test_coinbase_best_cl(self.nodes[0])

        self.log.info("Assert that all blocks up until the tip are chainlocked")
        for h in range(1, self.nodes[0].getblockcount()):
            block = self.nodes[0].getblock(self.nodes[0].getblockhash(h))
            assert block['chainlock']

        self.log.info(f"Test submitchainlock for too high block")
        assert_raises_rpc_error(-1, f"No quorum found. Current tip height: {self.nodes[1].getblockcount()}", self.nodes[1].submitchainlock, '0000000000000000000000000000000000000000000000000000000000000000', 'a5c69505b5744524c9ed6551d8a57dc520728ea013496f46baa8a73df96bfd3c86e474396d747a4af11aaef10b17dbe80498b6a2fe81938fe917a3fedf651361bfe5367c800d23d3125820e6ee5b42189f0043be94ce27e73ea13620c9ef6064', self.nodes[1].getblockcount() + 300)

        self.log.info("Update spork to SPORK_19_CHAINLOCKS_ENABLED and test its behaviour")
        self.nodes[0].sporkupdate("SPORK_19_CHAINLOCKS_ENABLED", 1)
        self.wait_for_sporks_same()

        self.log.info("Generate new blocks and verify that they are not chainlocked")
        previous_block_hash = self.nodes[0].getbestblockhash()
        for _ in range(2):
            block_hash = self.generate(self.nodes[0], 1, sync_fun=self.no_op)[0]
            self.wait_for_chainlocked_block_all_nodes(block_hash, timeout=5, expected=False)
            assert self.nodes[0].getblock(previous_block_hash)["chainlock"]

        self.nodes[0].sporkupdate("SPORK_19_CHAINLOCKS_ENABLED", 0)
        self.wait_for_sporks_same()

        self.log.info("Isolate node, mine on another, and reconnect")
        self.isolate_node(0)
        node0_mining_addr = self.nodes[0].getnewaddress()
        node0_tip = self.nodes[0].getbestblockhash()
        self.generatetoaddress(self.nodes[1], 5, node0_mining_addr, sync_fun=self.no_op)
        self.wait_for_chainlocked_block(self.nodes[1], self.nodes[1].getbestblockhash())
        self.test_coinbase_best_cl(self.nodes[0])
        assert self.nodes[0].getbestblockhash() == node0_tip
        self.reconnect_isolated_node(0, 1)
        self.generatetoaddress(self.nodes[1], 1, node0_mining_addr, sync_fun=self.no_op)
        self.wait_for_chainlocked_block_all_nodes(self.nodes[1].getbestblockhash())
        self.test_coinbase_best_cl(self.nodes[0])

        self.log.info("Isolate node, mine on another, reconnect and submit CL via RPC")
        # Cache a template, so the refusal below cannot come from CreateNewBlock alone
        self.nodes[0].getblocktemplate()
        self.isolate_node(0)
        self.generate(self.nodes[1], 1, sync_fun=self.no_op)
        self.wait_for_chainlocked_block(self.nodes[1], self.nodes[1].getbestblockhash())
        best_0 = self.nodes[0].getbestchainlock()
        best_1 = self.nodes[1].getbestchainlock()
        assert best_0['blockhash'] != best_1['blockhash']
        assert best_0['height'] != best_1['height']
        assert best_0['signature'] != best_1['signature']
        assert_equal(best_0['known_block'], True)
        node_height = self.nodes[1].submitchainlock(best_0['blockhash'], best_0['signature'], best_0['height'])
        rpc_height = self.nodes[0].submitchainlock(best_1['blockhash'], best_1['signature'], best_1['height'])
        assert_equal(best_1['height'], node_height)
        assert_equal(best_1['height'], rpc_height)
        best_0 = self.nodes[0].getbestchainlock()
        assert_equal(best_0['blockhash'], best_1['blockhash'])
        assert_equal(best_0['height'], best_1['height'])
        assert_equal(best_0['signature'], best_1['signature'])
        assert_equal(best_0['known_block'], False)

        self.log.info("Refuse to build blocks while the best ChainLock is above the tip")
        node = self.nodes[0]
        tip = node.getbestblockhash()
        assert best_0['height'] > node.getblockcount()
        # A peer of its own and no other node: getblocktemplate answers only with a peer
        self.set_mn_threads_active(False)
        node.setnetworkactive(True)
        node.add_p2p_connection(P2PInterface())
        assert_raises_rpc_error(-10, "waiting for the ChainLocked block", node.getblocktemplate)
        assert_raises_rpc_error(-1, "would conflict with", self.generate, node, 1, sync_fun=self.no_op)
        assert_equal(node.getbestblockhash(), tip)
        node.disconnect_p2ps()
        self.reconnect_isolated_node(0, 1)
        self.sync_all()

        self.log.info("Isolate node, mine on both parts of the network, and reconnect")
        locked_tip = self.nodes[0].getbestblockhash()
        self.check_chainlock_info(self.nodes[0], locked_tip, expected_age=0)
        self.isolate_node(0)
        bad_tip = self.generate(self.nodes[0], 5, sync_fun=self.no_op)[-1]
        self.generatetoaddress(self.nodes[1], 1, node0_mining_addr, sync_fun=self.no_op)
        good_tip = self.nodes[1].getbestblockhash()
        self.wait_for_chainlocked_block(self.nodes[1], good_tip)
        assert not self.nodes[0].getblock(self.nodes[0].getbestblockhash())["chainlock"]
        self.log.info("getblockchaininfo: the five blocks mined alone lie above the lock")
        self.check_chainlock_info(self.nodes[0], locked_tip, expected_age=5)
        self.reconnect_isolated_node(0, 1)
        self.generatetoaddress(self.nodes[1], 1, node0_mining_addr, sync_fun=self.no_op)
        self.wait_for_chainlocked_block_all_nodes(self.nodes[1].getbestblockhash())
        self.test_coinbase_best_cl(self.nodes[0])
        assert self.nodes[0].getblock(self.nodes[0].getbestblockhash())["previousblockhash"] == good_tip
        assert self.nodes[1].getblock(self.nodes[1].getbestblockhash())["previousblockhash"] == good_tip

        self.log.info("The tip mined while this node was isolated should be marked conflicting now")
        found = False
        for tip in self.nodes[0].getchaintips(2):
            if tip["hash"] == bad_tip:
                assert tip["status"] == "conflicting"
                found = True
                break
        assert found

        self.log.info("Keep node connected and let it try to reorg the chain")
        good_tip = self.nodes[0].getbestblockhash()
        self.log.info("Restart it so that it forgets all the chainlock messages from the past")
        self.restart_node(0)
        self.connect_nodes(0, 1)
        assert self.nodes[0].getbestblockhash() == good_tip
        self.nodes[0].invalidateblock(good_tip)
        self.log.info("Now try to reorg the chain")
        self.generate(self.nodes[0], 2, sync_fun=self.no_op)
        self.wait_until(lambda: self.nodes[1].getbestblockhash() == good_tip, timeout=6)
        bad_tip = self.generate(self.nodes[0], 2, sync_fun=self.no_op)[-1]
        self.wait_until(lambda: self.nodes[1].getbestblockhash() == good_tip and
                self.nodes[0].getbestblockhash() == bad_tip, timeout=6)

        self.log.info("Now let the node which is on the wrong chain reorg back to the locked chain")
        self.nodes[0].reconsiderblock(good_tip)
        assert self.nodes[0].getbestblockhash() != good_tip
        good_fork = good_tip
        self.log.info(f"node0 has {len(self.nodes[0].getpeerinfo())} peer(s) before it is reconnected to node1")
        # Use a link that is made after the fork exchange, so that the recovery does not depend on the earlier one.
        self.disconnect_nodes(0, 1)
        self.connect_nodes(0, 1)
        good_tip = self.generatetoaddress(self.nodes[1], 1, node0_mining_addr, sync_fun=self.no_op)[-1]  # this should mark bad_tip as conflicting
        self.log.info("Wait for the new ChainLock on node1, then on node0")
        self.wait_for_chainlocked_block(self.nodes[1], good_tip)
        self.wait_for_chainlocked_block(self.nodes[0], good_tip)
        self.wait_for_chainlocked_block_all_nodes(good_tip)
        self.test_coinbase_best_cl(self.nodes[0])
        assert self.nodes[0].getbestblockhash() == good_tip
        found = False
        for tip in self.nodes[0].getchaintips(2):
            if tip["hash"] == bad_tip:
                assert tip["status"] == "conflicting"
                found = True
                break
        assert found

        self.log.info("Should switch to the best non-conflicting tip (not to the most work chain) on restart")
        assert int(self.nodes[0].getblock(bad_tip)["chainwork"], 16) > int(self.nodes[1].getblock(good_tip)["chainwork"], 16)
        self.restart_node(0)
        self.nodes[0].invalidateblock(good_fork)
        self.restart_node(0)
        self.wait_until(lambda: self.nodes[0].getbestblockhash() == good_tip, timeout=5)

        self.log.info("Isolate a node and let it create some transactions which won't get IS locked")
        force_finish_mnsync(self.nodes[0])
        self.isolate_node(0)
        txs = []
        for _ in range(3):
            txs.append(self.nodes[0].sendtoaddress(self.nodes[0].getnewaddress(), 1))
        txs += self.create_chained_txs(self.nodes[0], 1)
        self.log.info("Assert that after block generation these TXs are NOT included (as they are \"unsafe\")")
        node0_tip = self.generate(self.nodes[0], 1, sync_fun=self.no_op)[-1]
        for txid in txs:
            tx = self.nodes[0].getrawtransaction(txid, 1)
            assert "confirmations" not in tx

        def test_cb(self):
            node0_tip_block = self.nodes[0].getblock(node0_tip)
            if node0_tip_block["chainlock"]:
                return False
            return node0_tip_block["previousblockhash"] == good_tip
        self.wait_until(lambda: test_cb(self), timeout=5)


        self.log.info("Disable LLMQ based InstantSend for a very short time (this never gets propagated to other nodes)")
        self.nodes[0].sporkupdate("SPORK_2_INSTANTSEND_ENABLED", 4070908800)
        self.log.info("Now the TXs should be included")
        self.generate(self.nodes[0], 1, sync_fun=self.no_op)
        self.nodes[0].sporkupdate("SPORK_2_INSTANTSEND_ENABLED", 0)
        self.log.info("Assert that TXs got included now")
        for txid in txs:
            tx = self.nodes[0].getrawtransaction(txid, 1)
            assert "confirmations" in tx and tx["confirmations"] > 0
        # Enable network on first node again, which will cause the blocks to propagate and IS locks to happen retroactively
        # for the mined TXs, which will then allow the network to create a CLSIG
        self.log.info("Re-enable network on first node and wait for chainlock")
        recovery_tip = self.nodes[0].getbestblockhash()
        self.reconnect_isolated_node(0, 1)
        self.wait_for_recovered_chainlock(recovery_tip, txs)

        for i in range(2):
            self.log.info(f"{'Disable' if i == 0 else 'Enable'} Chainlock")
            # The second pass turns ChainLocks on without signing (1): a lock signed while the node is added would
            # reach it, and it would no longer be a node without ChainLock info. Signing is turned on after the checks.
            self.nodes[0].sporkupdate("SPORK_19_CHAINLOCKS_ENABLED", 4070908800 if i == 0 else 1)
            self.wait_for_sporks_same()

            self.log.info("Add a new node and let it sync")
            self.dynamically_add_masternode()
            added_idx = len(self.nodes) - 1
            assert_raises_rpc_error(-32603, "Unable to find any ChainLock", self.nodes[added_idx].getbestchainlock)

            self.log.info("Test that new node can mine without Chainlock info")
            tip_0 = self.nodes[0].getblock(self.nodes[0].getbestblockhash(), 2)
            self.generate(self.nodes[added_idx], 1, sync_fun=lambda: self.sync_blocks())
            tip_1 = self.nodes[0].getblock(self.nodes[0].getbestblockhash(), 2)
            assert_equal(tip_1['cbTx']['bestCLSignature'], tip_0['cbTx']['bestCLSignature'])
            assert_equal(tip_1['cbTx']['bestCLHeightDiff'], tip_0['cbTx']['bestCLHeightDiff'] + 1)
            if i == 0:
                self.log.info("getblockchaininfo: ChainLocks are off, so no lock is shown")
                self.wait_until(lambda: self.nodes[0].getblockchaininfo()["chainlock"] == {"enabled": False})
            else:
                self.log.info("Turn ChainLock signing on again")
                self.nodes[0].sporkupdate("SPORK_19_CHAINLOCKS_ENABLED", 0)
                self.wait_for_sporks_same()

        self.log.info("Test bestCLHeightDiff restrictions")
        self.test_bestCLHeightDiff()
        self.test_coinbase_chainlock_reindex()

    def test_coinbase_chainlock_reindex(self):
        """Intact historical v3 ChainLocks survive full replay without peer assistance."""
        self.sync_all()
        node = self.nodes[0]
        tip = node.getbestblockhash()
        height = node.getblockcount()
        serialized_tip = node.getblock(tip, 0)
        cbtx = node.getblock(tip, 2)["cbTx"]
        assert int(cbtx["version"]) >= 3
        assert int(cbtx["bestCLSignature"], 16) != 0

        self.log.info("Reindex intact coinbase ChainLock history with assumevalid disabled")
        # Keep the framework's loopback bind. Stop every peer so the replay is
        # isolated without combining its bind setting with the incompatible listen=0.
        for peer in self.nodes[1:]:
            peer.stop_node()
        self.restart_node(0, extra_args=list(node.extra_args) +
                          ["-reindex", "-assumevalid=0", "-connect=0"])
        self.wait_until(lambda: node.getblockcount() == height and node.getbestblockhash() == tip, timeout=120)
        assert_equal(node.getconnectioncount(), 0)
        assert_equal(node.getblock(tip, 0), serialized_tip)
        assert_equal(node.getblock(tip, 2)["cbTx"], cbtx)
        self.test_coinbase_best_cl(node)
        self.log.info("Coinbase ChainLock reindex preserved height, tip, payload and valid signature")

    def check_chainlock_info(self, node, locked_hash, expected_age):
        block = node.getblock(locked_hash)
        assert_equal(node.getblockchaininfo()["chainlock"], {
            "enabled": True,
            "height": block["height"],
            "blockhash": locked_hash,
            "time": block["time"],
            "age_blocks": expected_age,
        })
        assert_equal(node.getbestchainlock()["blockhash"], locked_hash)

    def create_chained_txs(self, node, amount):
        txid = node.sendtoaddress(node.getnewaddress(), amount)
        tx = node.getrawtransaction(txid, 1)
        inputs = []
        valueIn = 0
        for txout in tx["vout"]:
            inputs.append({"txid": txid, "vout": txout["n"]})
            valueIn += txout["value"]
        outputs = {
            node.getnewaddress(): round(float(valueIn) - 0.0001, 6)
        }

        rawtx = node.createrawtransaction(inputs, outputs)
        rawtx = node.signrawtransactionwithwallet(rawtx)
        rawtxid = node.sendrawtransaction(rawtx["hex"])

        return [txid, rawtxid]

    def test_coinbase_best_cl(self, node, expected_cl_in_cb=True, expected_null_cl=False):
        block_hash = node.getbestblockhash()
        block = node.getblock(block_hash, 2)
        cbtx = block["cbTx"]
        assert_equal(int(cbtx["version"]) > 2, expected_cl_in_cb)
        if expected_cl_in_cb:
            cb_height = int(cbtx["height"])
            best_cl_height_diff = int(cbtx["bestCLHeightDiff"])
            best_cl_signature = cbtx["bestCLSignature"]
            assert_equal(expected_null_cl, int(best_cl_signature, 16) == 0)
            if expected_null_cl:
                # Null bestCLSignature is allowed.
                # bestCLHeightDiff must be 0 if bestCLSignature is null
                assert_equal(best_cl_height_diff, 0)
                # Returning as no more tests can be conducted
                return
            best_cl_height = cb_height - best_cl_height_diff - 1
            target_block_hash = node.getblockhash(best_cl_height)
            # Verify CL signature
            assert node.verifychainlock(target_block_hash, best_cl_signature, best_cl_height)
        else:
            assert "bestCLHeightDiff" not in cbtx and "bestCLSignature" not in cbtx

    def test_bestCLHeightDiff(self):
        # We need 2 blocks we can grab clsigs from
        for _ in range(2):
            self.wait_for_chainlocked_block_all_nodes(self.generate(self.nodes[0], 1, sync_fun=self.no_op)[0])
        tip1_hash = self.nodes[1].getbestblockhash()

        self.isolate_node(1)
        tip0_hash = self.generate(self.nodes[0], 1, sync_fun=self.no_op)[0]
        block_hex = self.nodes[0].getblock(tip0_hash, 0)
        mal_block = CBlock()
        mal_block.deserialize(BytesIO(bytes.fromhex(block_hex)))
        cbtx = CCbTx()
        cbtx.deserialize(BytesIO(mal_block.vtx[0].vExtraPayload))
        assert_equal(cbtx.bestCLHeightDiff, 0)

        cbtx.bestCLHeightDiff = 1
        mal_block.vtx[0].vExtraPayload = cbtx.serialize()
        mal_block.vtx[0].rehash()
        mal_block.hashMerkleRoot = mal_block.calc_merkle_root()
        mal_block.solve()
        result = self.nodes[1].submitblock(mal_block.serialize().hex())
        assert_equal(result, "bad-cbtx-invalid-clsig")
        assert_equal(self.nodes[1].getbestblockhash(), tip1_hash)

        # Update the sig too and it should pass now
        cbtx.bestCLSignature = bytes.fromhex(self.nodes[1].getblock(tip1_hash, 2)["tx"][0]["cbTx"]["bestCLSignature"])
        mal_block.vtx[0].vExtraPayload = cbtx.serialize()
        mal_block.vtx[0].rehash()
        mal_block.hashMerkleRoot = mal_block.calc_merkle_root()
        mal_block.solve()
        result = self.nodes[1].submitblock(mal_block.serialize().hex())
        assert_equal(result, None)
        assert not self.nodes[1].getbestblockhash() == tip1_hash

        # Revert to test another use case
        self.nodes[1].invalidateblock(self.nodes[1].getbestblockhash())
        assert_equal(self.nodes[1].getbestblockhash(), tip1_hash)

        # Now it's too old but fails because of another reason when mn_rr is active
        cbtx.bestCLHeightDiff = 2
        mal_block.vtx[0].vExtraPayload = cbtx.serialize()
        mal_block.vtx[0].rehash()
        mal_block.hashMerkleRoot = mal_block.calc_merkle_root()
        mal_block.solve()
        result = self.nodes[1].submitblock(mal_block.serialize().hex())
        assert_equal(result, "bad-cbtx-older-clsig")
        assert_equal(self.nodes[1].getbestblockhash(), tip1_hash)

        # Update the sig too and it should fail
        old_blockhash = self.nodes[1].getblockhash(self.nodes[1].getblockcount() - 1)
        cbtx.bestCLSignature = bytes.fromhex(self.nodes[1].getblock(old_blockhash, 2)["tx"][0]["cbTx"]["bestCLSignature"])
        mal_block.vtx[0].vExtraPayload = cbtx.serialize()
        mal_block.vtx[0].rehash()
        mal_block.hashMerkleRoot = mal_block.calc_merkle_root()
        mal_block.solve()
        result = self.nodes[1].submitblock(mal_block.serialize().hex())
        assert_equal(result, "bad-cbtx-older-clsig")
        assert_equal(self.nodes[1].getbestblockhash(), tip1_hash)

        self.reconnect_isolated_node(1, 0)
        self.sync_all()


if __name__ == '__main__':
    LLMQChainLocksTest().main()
