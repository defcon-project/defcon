#!/usr/bin/env python3
# Copyright (c) 2018-2025 The Dash Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Tests around governance on a chain whose block reward has no governance share.

No part of the reward is set aside for superblocks (GetBlockSubsidyHelper in validation.cpp), so the budget of every
superblock is zero (CSuperblock::GetPaymentsLimit). Proposals are still prepared, submitted, relayed and voted on; no
masternode makes a trigger for them (CGovernanceManager::CreateSuperblockCandidate leaves out what the budget cannot
pay), and a superblock pays none of the proposals."""

import time

from test_framework.messages import uint256_to_string
from test_framework.test_framework import DashTestFramework
from test_framework.governance import prepare_object
from test_framework.util import assert_equal, satoshi_round

# -budgetparams=10:10:10: superblocks from height 10 on, every 20 blocks (the first at 20), each with a maturity window
# of 10 blocks before it (chainparams.cpp, governance/classes.cpp)
SB_CYCLE = 20
SB_MATURITY_WINDOW = 10
V20_HEIGHT = 160


class DashGovernanceTest(DashTestFramework):
    def set_test_params(self):
        self.set_dash_test_params(6, 5, [[
            "-budgetparams=10:10:10",
            f"-testactivationheight=v20@{V20_HEIGHT}",
        ]] * 6)

    def mine(self, n):
        # and after each block, no node lists a trigger
        for _ in range(n):
            self.bump_mocktime(1)
            self.generate(self.nodes[0], 1)
            self.no_triggers(0)

    def check_budget(self):
        height = self.nodes[0].getblockcount()
        assert height >= SB_CYCLE
        for node in self.nodes:
            info = node.getgovernanceinfo()
            assert_equal(info["governanceminquorum"], 1)
            assert_equal(info["proposalfee"], 1)
            assert_equal(info["superblockcycle"], SB_CYCLE)
            assert_equal(info["superblockmaturitywindow"], SB_MATURITY_WINDOW)
            assert_equal(info["lastsuperblock"], height - height % SB_CYCLE)
            assert_equal(info["nextsuperblock"], info["lastsuperblock"] + SB_CYCLE)
            assert_equal(info["governancebudget"], 0)
        # every superblock up to well past v20, before and after its activation
        for sb_height in range(SB_CYCLE, V20_HEIGHT + 3 * SB_CYCLE, SB_CYCLE):
            assert_equal(self.nodes[0].getsuperblockbudget(sb_height), 0)

    def no_triggers(self, seconds):
        # A masternode that could pay a proposal makes its trigger as a block of the maturity window arrives and sends it
        # on, and the trigger stays until its superblock has passed; none is to appear here, on any node, for the given
        # time (0: one look). With --timeout-factor=0 the framework lifts its time limits by a factor of 99999; a watch
        # for what is not to happen would then last for days, so it scales by at most 10.
        deadline = time.time() + seconds * min(self.options.timeout_factor, 10)
        while True:
            for node in self.nodes:
                assert_equal(node.gobject("list", "all", "triggers"), {})
            if time.time() > deadline:
                return
            time.sleep(0.5)

    def run_test(self):
        self.nodes[0].sporkupdate("SPORK_2_INSTANTSEND_ENABLED", 4070908800)
        self.nodes[0].sporkupdate("SPORK_9_SUPERBLOCKS_ENABLED", 0)
        self.wait_for_sporks_same()
        self.log.info(f"Governance info at height {self.nodes[0].getblockcount()}: {self.nodes[0].getgovernanceinfo()}")

        self.log.info("Every superblock's budget is zero, before v20 and after it")
        self.check_budget()

        self.log.info("Prepare three proposals and submit them once their collaterals have six confirmations")
        assert_equal(len(self.nodes[0].gobject("list-prepared")), 0)
        proposal_time = self.mocktime
        payouts = [self.nodes[0].getnewaddress() for _ in range(3)]
        amounts = [satoshi_round("1.1"), satoshi_round("3.3"), satoshi_round("5.5")]
        prepared = [prepare_object(self.nodes[0], 1, uint256_to_string(0), proposal_time, 1, f"Proposal_{i}", amounts[i], payouts[i])
                    for i in range(3)]
        self.mine(6)
        assert_equal(len(self.nodes[0].gobject("list-prepared")), 3)
        # A count far above the number of objects returns them all
        for count in [2**32, 2**32 - 1, 2**63 - 1]:
            assert_equal(len(self.nodes[0].gobject("list-prepared", count)), 3)
        hashes = [self.nodes[0].gobject("submit", "0", 1, proposal_time, p["hex"], p["collateralHash"]) for p in prepared]
        for node in self.nodes:
            self.wait_until(lambda: len(node.gobject("list", "valid", "proposals")) == 3)

        self.log.info("One masternode votes no on each, the others yes; every node sees the votes")
        for proposal_hash in hashes:
            self.nodes[0].gobject("vote-alias", proposal_hash, "funding", "no", self.mninfo[0].proTxHash)
            self.nodes[0].gobject("vote-many", proposal_hash, "funding", "yes")
        for node in self.nodes:
            for proposal_hash in hashes:
                self.wait_until(lambda: node.gobject("get", proposal_hash)["FundingResult"]["YesCount"] == self.mn_count - 1)
                assert_equal(node.gobject("get", proposal_hash)["FundingResult"]["NoCount"], 1)

        # The next superblock's maturity window may already be open (then the masternodes look for a trigger at each of
        # its remaining blocks); the one after it the walk sees from its first block on.
        height = self.nodes[0].getblockcount()
        first_sb = height - height % SB_CYCLE + SB_CYCLE
        for sb_height in (first_sb, first_sb + SB_CYCLE):
            window_start = sb_height - SB_MATURITY_WINDOW
            self.log.info(f"No masternode makes a trigger in the maturity window of the superblock at {sb_height}")
            if self.nodes[0].getblockcount() < window_start:
                self.mine(window_start - self.nodes[0].getblockcount())
                self.no_triggers(3)
            self.mine(sb_height - 1 - self.nodes[0].getblockcount())
            self.no_triggers(3)

            self.log.info(f"The superblock at {sb_height} pays none of the proposals")
            self.mine(1)
            assert_equal(self.nodes[0].getblockcount(), sb_height)
            coinbase = self.nodes[0].getblock(self.nodes[0].getbestblockhash(), 2)["tx"][0]
            paid = {txout["scriptPubKey"].get("address") for txout in coinbase["vout"]}
            for payout in payouts:
                assert payout not in paid
            self.no_triggers(1)
        for node in self.nodes:
            assert_equal(len(node.gobject("list", "valid", "proposals")), 3)


if __name__ == '__main__':
    DashGovernanceTest().main()
