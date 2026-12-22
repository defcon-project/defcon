#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Staking while the governance stage of the masternode sync stays open.

The stage has no peer to finish with here, so it does not end by itself.

1. Superblocks are not retired at the next height: the node does not stake, for
   as long as the stage lasts.
2. They are: it does not stake for the first five minutes of the stage, and does
   after that; the sync is still in its governance stage then.
"""

from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import FAST_STAKING_ARG, assert_equal, set_node_times

# chainparams.cpp, CRegTestParams
LAST_POW_BLOCK = 5000
STAKE_MIN_AGE = 10 * 60

CHUNK = 500
# one search window, and the pause of a wallet that found nothing eligible, see feature_pos_staking.py
CLOCK_STEP = 64
WAITING = ["PoSMiner: IsMasternodeSynced"]


class PosStakingGovernanceSyncTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.args = ["-staking=1", FAST_STAKING_ARG, "-debug=pos", "-debug=mnsync"]
        self.extra_args = [self.args + ["-testactivationheight=superblocksretired@%d" % (LAST_POW_BLOCK + 2)]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def set_clock(self, time):
        self.mocktime = time
        set_node_times(self.nodes, time)

    def assert_governance_stage(self):
        status = self.nodes[0].mnsync("status")
        assert_equal(status["AssetName"], "MASTERNODE_SYNC_GOVERNANCE")
        assert_equal(status["IsSynced"], False)

    def begin_governance_stage(self):
        """Switch staking on and start the stage; returns when it began."""
        node = self.nodes[0]
        node.mnsync("reset")
        node.mnsync("next")
        self.assert_governance_stage()
        assert_equal(node.setstaking(int(next(iter(node.liststakingwallets())))), True)
        return self.mocktime

    def assert_waits(self):
        for _ in range(3):
            with self.nodes[0].assert_debug_log(WAITING, timeout=30):
                pass
        assert_equal(self.nodes[0].getblockcount(), LAST_POW_BLOCK)

    def run_test(self):
        node = self.nodes[0]
        if self.mocktime == 0:
            self.set_clock(node.getblockheader(node.getbestblockhash())["time"])
        address = node.getnewaddress()
        self.log.info("Mining to the last proof-of-work block")
        while node.getblockcount() < LAST_POW_BLOCK:
            self.generatetoaddress(node, min(CHUNK, LAST_POW_BLOCK - node.getblockcount()), address, sync_fun=self.no_op)
            self.set_clock(self.mocktime + 100)
        self.set_clock(node.getblockheader(node.getbestblockhash())["time"] + STAKE_MIN_AGE + CLOCK_STEP)

        self.log.info("Superblocks are retired one block later: the node waits for the whole sync")
        begun = self.begin_governance_stage()
        for passed in (0, 301, 1200):
            self.set_clock(begun + passed)
            self.assert_waits()
        self.assert_governance_stage()

        self.log.info("They are retired at the next block: the node waits for five minutes")
        self.restart_node(0, self.args + ["-testactivationheight=superblocksretired@%d" % (LAST_POW_BLOCK + 1),
                                          "-mocktime=%d" % self.mocktime])
        begun = self.begin_governance_stage()
        for passed in (0, 300):
            self.set_clock(begun + passed)
            self.assert_waits()

        self.log.info("After that it stakes, and the stage goes on")
        self.set_clock(begun + 301)

        def staked():
            if node.getblockcount() >= LAST_POW_BLOCK + 2:
                return True
            self.set_clock(self.mocktime + CLOCK_STEP)
            return False
        self.wait_until(staked, timeout=60, sleep=0.5)
        self.assert_governance_stage()


if __name__ == "__main__":
    PosStakingGovernanceSyncTest().main()
