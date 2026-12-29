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
and every node keeps running on the same tip. A receiver that complained stored
the encrypted contribution all the same, as before: it answers a request for the
encrypted contributions for another member (QGETDATA). That member, given the
answer, refuses the part the sender spoiled for it without scoring the peer that
passed it on, and a node that is no masternode (it watches quorums) takes no
encrypted contributions and keeps running. A member that lies in its complaint
about the sender does so before it verifies the share, as before: it does not
log the share as wrong and does not store the sender's encrypted contribution
(it stores the sender's verification vector, and later the share the sender
justifies for it). Lacking that one record, it answers the same request that it
does not have the encrypted contributions (ENCRYPTED_CONTRIBUTIONS_MISSING).
"""

from test_framework.messages import msg_qgetdata
from test_framework.p2p import P2PInterface
from test_framework.test_framework import DashTestFramework
from test_framework.util import assert_equal

Q_TYPE = 100  # llmq_test
QDATA_ENCRYPTED_CONTRIBUTIONS = 0x02
QDATA_ENCRYPTED_CONTRIBUTIONS_MISSING = 6
# what a receiver logs for a contribution share that does not match the sender's verification vector
WRONG_SHARE = "invalid contribution from {}. will complain later"
# a proTxHash and operator key to authenticate a test connection as a masternode with (the mnauth RPC, regtest only)
FAKE_MNAUTH = ["cecf37bf0ec05d2d22cb8227f88074bb882b94cd2081ba318a5a444b1b15b9fd",
               "8e7afdb849e5e2a085b035b62e21c0940c753f2d4501325743894c37162f287bccaffbedd60c36581dabbf127a22e43f"]


class LLMQDKGInvalidShareTest(DashTestFramework):
    def set_test_params(self):
        # node 0, no masternode, watches quorums: it can ask for encrypted contributions (quorum getdata)
        self.set_dash_test_params(4, 3, [["-whitelist=127.0.0.1", "-watchquorums"]] + [["-whitelist=127.0.0.1"]] * 3)
        self.set_dash_llmq_test_params(3, 2)
        self.other_quorum_types = ("llmq_test_instantsend", "llmq_test_platform")  # none punishes a masternode for what comes late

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

        self.log.info("A receiver that complained answers a request for the encrypted contributions for the other one")
        complainer, other = self.mninfo[1], self.mninfo[2]
        qdata = self.request(complainer.node, qh, other.proTxHash)
        assert_equal(qdata.error, 0)  # not ENCRYPTED_CONTRIBUTIONS_MISSING
        assert_equal(len(qdata.enc_contributions), 3)

        self.log.info("The other one refuses the part the sender spoiled for it, and does not score the peer that passed it on")
        self.answer_own_request(other.node, qh, other.proTxHash, qdata, "invalid contribution share")

        self.log.info("A node that is no masternode takes no encrypted contributions, and keeps running")
        self.answer_own_request(self.nodes[0], qh, other.proTxHash, qdata,
                                "Encrypted contributions received, but this node is not a masternode")

        self.log.info("Every node is still running and on the same tip")
        tip = self.nodes[0].getbestblockhash()
        for node in self.nodes:
            assert_equal(node.getbestblockhash(), tip)

        self.log.info("A member that lies in its complaint about the sender does so before it verifies the share, as before")
        # The sender spoils its shares again; the liar complains about the two other members, the sender included,
        # without verifying the sender's share; the other receiver finds it wrong. The liar stores neither of their
        # encrypted contributions (it stores its own), so it answers that it does not have them.
        liar = self.mninfo[1]
        sender.node.quorum('dkgsimerror', 'contribution-invalid', '100')
        liar.node.quorum('dkgsimerror', 'complain-lie', '100')
        with liar.node.assert_debug_log([f"lying/complaining for {sender.proTxHash}"],
                                        unexpected_msgs=[WRONG_SHARE.format(sender.proTxHash)], timeout=0), \
             other.node.assert_debug_log([WRONG_SHARE.format(sender.proTxHash)], timeout=0):
            qh = self.mine_quorum(expected_contributions=3, expected_complaints=2, expected_justifications=2)
        liar.node.quorum('dkgsimerror', 'complain-lie', '0')
        sender.node.quorum('dkgsimerror', 'contribution-invalid', '0')
        self.assert_members_valid(qh)
        assert_equal(self.request(liar.node, qh, other.proTxHash).error, QDATA_ENCRYPTED_CONTRIBUTIONS_MISSING)

        self.log.info("The next quorum forms without errors")
        qh = self.mine_quorum()
        self.assert_members_valid(qh)

    def request(self, node, quorum_hash, protx_hash):
        """A test connection, authenticated as a masternode, asks node for the encrypted contributions for protx_hash
        (QGETDATA: the shares encrypted for that member by each valid member of the quorum; node answers
        ENCRYPTED_CONTRIBUTIONS_MISSING if it lacks one of them) and returns its answer."""
        p2p = node.add_p2p_connection(P2PInterface())
        peer_id = max(p["id"] for p in node.getpeerinfo() if p["subver"] == p2p.strSubVer)
        assert node.mnauth(peer_id, FAKE_MNAUTH[0], FAKE_MNAUTH[1])
        p2p.send_message(msg_qgetdata(int(quorum_hash, 16), Q_TYPE, QDATA_ENCRYPTED_CONTRIBUTIONS, int(protx_hash, 16)))
        p2p.wait_until(lambda: "qdata" in p2p.last_message)
        qdata = p2p.last_message["qdata"]
        node.disconnect_p2ps()
        return qdata

    def answer_own_request(self, node, quorum_hash, protx_hash, qdata, expected_msg):
        """node asks a test connection, authenticated as a masternode, for the encrypted contributions for protx_hash
        (quorum getdata), gets qdata back, logs expected_msg, and does not score the connection."""
        p2p = node.add_p2p_connection(P2PInterface())
        peer_id = max(p["id"] for p in node.getpeerinfo() if p["subver"] == p2p.strSubVer)
        assert node.mnauth(peer_id, FAKE_MNAUTH[0], FAKE_MNAUTH[1])
        with node.assert_debug_log([expected_msg], unexpected_msgs=[f"Misbehaving: peer={peer_id} ("]):
            assert node.quorum("getdata", peer_id, Q_TYPE, quorum_hash, QDATA_ENCRYPTED_CONTRIBUTIONS, protx_hash)
            p2p.wait_until(lambda: "qgetdata" in p2p.last_message)
            p2p.send_message(qdata)
            # the node handles the connection's messages in order: once the pong is back, the qdata has been handled
            p2p.sync_with_ping()
        node.disconnect_p2ps()

    def assert_members_valid(self, quorum_hash):
        members = self.nodes[0].quorum('info', Q_TYPE, quorum_hash, True)['members']
        assert_equal(len(members), 3)
        for m in members:
            assert m['valid'], m


if __name__ == '__main__':
    LLMQDKGInvalidShareTest().main()
