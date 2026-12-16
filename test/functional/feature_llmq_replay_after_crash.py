#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A node that stops in the middle of a coins database flush replays the blocks it had not flushed.

The replay runs at startup, before the chain tip is loaded. It used to run with an empty chain, and a
replayed block with a mined (not null) quorum commitment stopped the node at an assertion
(IsMiningPhase), at every start, until a full -reindex. Each replayed block now sees the chain up to
its parent, as it did when it was connected.

1. node0 (not a masternode) is restarted with -dbcrashratio=1 -dbbatchsize=1: its next flush dies
   after the first partial write, so nothing mined from then on is flushed. A quorum is mined.
2. A forced flush (gettxoutsetinfo) crashes node0. Restarted without peers, it rolls the commitment
   block forward, comes back at the same tip with the same UTXO set as node1, and lists the quorum.
3. A normal restart rejoins the network.
"""

import http.client
import subprocess

from test_framework.test_framework import DashTestFramework
from test_framework.util import assert_equal, assert_raises

LLMQ_TEST = 100


class LLMQReplayAfterCrashTest(DashTestFramework):
    def set_test_params(self):
        self.set_dash_test_params(4, 3)

    def reconnect_node0(self):
        for i in range(1, self.num_nodes):
            self.connect_nodes(0, i)

    def run_test(self):
        node = self.nodes[0]
        node.sporkupdate("SPORK_17_QUORUM_DKG_ENABLED", 0)
        self.wait_for_sporks_same()

        self.log.info("1. Every flush of node0 now dies after its first partial write; a quorum is mined")
        self.restart_node(0, self.extra_args[0] + ["-dbcrashratio=1", "-dbbatchsize=1"])
        self.reconnect_node0()
        quorum_hash = self.mine_quorum()
        commitment_block = node.quorum("info", LLMQ_TEST, quorum_hash)["minedBlock"]
        self.generate(node, 2)
        tip = node.getbestblockhash()

        self.log.info("2. A forced flush crashes node0; restarted without peers, it replays the commitment block")
        assert_raises((ConnectionError, http.client.CannotSendRequest, subprocess.CalledProcessError), node.gettxoutsetinfo)
        self.wait_for_node_exit(0, timeout=10)
        with node.assert_debug_log([f"Rolling forward {commitment_block}"]):
            self.start_node(0, extra_args=self.extra_args[0] + ["-connect=0"])
        assert_equal(node.getbestblockhash(), tip)
        assert_equal(node.gettxoutsetinfo()["hash_serialized_2"], self.nodes[1].gettxoutsetinfo()["hash_serialized_2"])
        assert quorum_hash in node.quorum("list")["llmq_test"]

        self.log.info("3. A normal restart rejoins the network")
        self.restart_node(0, self.extra_args[0])
        self.reconnect_node0()
        self.generate(node, 1)
        assert_equal(node.getbestblockhash(), self.nodes[1].getbestblockhash())


if __name__ == '__main__':
    LLMQReplayAfterCrashTest().main()
