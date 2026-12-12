#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A DKG contribution share that decrypts to an invalid secret key must not stop the receivers.

One member sends every other member a contribution share that decrypts to an
all-zero secret key, which is not a valid key. The receivers verify it with the
rest of their batch, find it wrong and complain about it, as about any share
that does not match its verification vector; the sender answers with its real
shares in the justification phase, the quorum forms with every member valid,
and every node keeps running on the same tip. A member that lies in its
complaint about the sender does so before it verifies the share, as before:
it does not log the share as wrong.
"""

from test_framework.test_framework import DashTestFramework
from test_framework.util import assert_equal

Q_TYPE = 100  # llmq_test
# what a receiver logs for a contribution share that does not match the sender's verification vector
WRONG_SHARE = "invalid contribution from {}. will complain later"


class LLMQDKGInvalidShareTest(DashTestFramework):
    def set_test_params(self):
        self.set_dash_test_params(4, 3)
        self.set_dash_llmq_test_params(3, 2)

    def run_test(self):
        self.nodes[0].sporkupdate("SPORK_17_QUORUM_DKG_ENABLED", 0)
        self.wait_for_sporks_same()

        self.log.info("Mine one quorum without simulating any errors")
        qh = self.mine_quorum()
        self.assert_members_valid(qh)

        self.log.info("Send the other members a share that decrypts to an all-zero secret key, then justify with the real shares")
        sender = self.mninfo[0]
        receivers = [mn.node for mn in self.mninfo[1:]]
        sender.node.quorum('dkgsimerror', 'contribution-invalid', '100')
        with receivers[0].assert_debug_log([WRONG_SHARE.format(sender.proTxHash)], timeout=0), \
             receivers[1].assert_debug_log([WRONG_SHARE.format(sender.proTxHash)], timeout=0):
            qh = self.mine_quorum(expected_contributions=3, expected_complaints=2, expected_justifications=1)
        sender.node.quorum('dkgsimerror', 'contribution-invalid', '0')
        self.assert_members_valid(qh)

        self.log.info("Every node is still running and on the same tip")
        tip = self.nodes[0].getbestblockhash()
        for node in self.nodes:
            assert_equal(node.getbestblockhash(), tip)

        self.log.info("A member that lies in its complaint about the sender does so before it verifies the share, as before")
        # The sender spoils its shares again; the liar lies about every member, the sender included, and does not get
        # to verify the sender's share; the other receiver finds it wrong.
        liar, other = self.mninfo[1], self.mninfo[2]
        sender.node.quorum('dkgsimerror', 'contribution-invalid', '100')
        liar.node.quorum('dkgsimerror', 'complain-lie', '100')
        with liar.node.assert_debug_log([f"lying/complaining for {sender.proTxHash}"],
                                        unexpected_msgs=[WRONG_SHARE.format(sender.proTxHash)], timeout=0), \
             other.node.assert_debug_log([WRONG_SHARE.format(sender.proTxHash)], timeout=0):
            qh = self.mine_quorum(expected_contributions=3, expected_complaints=2, expected_justifications=2)
        liar.node.quorum('dkgsimerror', 'complain-lie', '0')
        sender.node.quorum('dkgsimerror', 'contribution-invalid', '0')
        self.assert_members_valid(qh)

        self.log.info("The next quorum forms without errors")
        qh = self.mine_quorum()
        self.assert_members_valid(qh)

    def assert_members_valid(self, quorum_hash):
        members = self.nodes[0].quorum('info', Q_TYPE, quorum_hash, True)['members']
        assert_equal(len(members), 3)
        for m in members:
            assert m['valid'], m


if __name__ == '__main__':
    LLMQDKGInvalidShareTest().main()
