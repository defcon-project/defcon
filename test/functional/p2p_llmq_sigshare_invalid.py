#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A sig share whose signature does not decode must not take its member's place.

A peer sends a quorum member a sig share for another member with a signature
that is not a valid BLS signature (all zero bytes). The member drops the
peer's shares and disconnects it; the real share of that member, sent later,
still completes the recovered signature together with the share of a third
member. The shares are made with `quorum sign ... submit=false`, so only the
receiving member collects them and only it can recover the signature.
"""

import copy

from test_framework.messages import CSigShare, msg_qsigshare
from test_framework.p2p import P2PInterface
from test_framework.test_framework import DashTestFramework
from test_framework.util import assert_equal

Q_TYPE = 100  # llmq_test


class LLMQSigShareInvalidTest(DashTestFramework):
    def set_test_params(self):
        self.set_dash_test_params(4, 3)
        self.set_dash_llmq_test_params(3, 2)

    def run_test(self):
        self.nodes[0].sporkupdate("SPORK_17_QUORUM_DKG_ENABLED", 0)
        # No shares but those of the test: a ChainLock's can be verified, and counted, in one batch with them.
        self.nodes[0].sporkupdate("SPORK_19_CHAINLOCKS_ENABLED", 4070908800)
        self.nodes[0].sporkupdate("SPORK_21_QUORUM_ALL_CONNECTED", 0)
        self.wait_for_sporks_same()
        self.mine_quorum()

        request_id = "00000000000000000000000000000000000000000000000000000000000000a1"
        msg_hash = "00000000000000000000000000000000000000000000000000000000000000a2"
        quorum_hash = self.nodes[0].quorum("selectquorum", Q_TYPE, request_id)["quorumHash"]
        members = [m["proTxHash"] for m in self.nodes[0].quorum("info", Q_TYPE, quorum_hash)["members"]]
        assert_equal(len(members), 3)
        receiver = self.get_mninfo(members[0]).node

        def share_of(member):
            share_rpc = self.get_mninfo(members[member]).node.quorum("sign", Q_TYPE, request_id, msg_hash, quorum_hash, False)
            share = CSigShare()
            share.llmqType = int(share_rpc["llmqType"])
            share.quorumHash = int(share_rpc["quorumHash"], 16)
            share.quorumMember = int(share_rpc["quorumMember"])
            share.id = int(share_rpc["id"], 16)
            share.msgHash = int(share_rpc["msgHash"], 16)
            share.sigShare = bytes.fromhex(share_rpc["signature"])
            assert_equal(share.quorumMember, member)
            return share

        share_1 = share_of(1)
        share_2 = share_of(2)
        bad_2 = copy.deepcopy(share_2)
        bad_2.sigShare = bytes(len(share_2.sigShare))  # all zero: not a valid BLS signature

        def has_recsig():
            return receiver.quorum("hasrecsig", Q_TYPE, request_id, msg_hash)

        self.log.info("The share of member 1 alone is below the threshold")
        peer = receiver.add_p2p_connection(P2PInterface())
        with receiver.wait_for_debug_log([b"verified sig shares. count=1,"]):
            peer.send_message(msg_qsigshare([share_1]))
        receiver.disconnect_p2ps()
        assert not has_recsig()

        self.log.info("A share for member 2 whose signature does not decode: the peer is dropped")
        peer = receiver.add_p2p_connection(P2PInterface())
        peer.send_message(msg_qsigshare([bad_2]))
        peer.wait_for_disconnect(timeout=10)
        receiver.disconnect_p2ps()
        assert not has_recsig()

        self.log.info("The real share of member 2 completes the recovered signature")
        peer = receiver.add_p2p_connection(P2PInterface())
        peer.send_message(msg_qsigshare([share_2]))
        self.wait_until(has_recsig, timeout=15)
        receiver.disconnect_p2ps()
        recsig = receiver.quorum("getrecsig", Q_TYPE, request_id, msg_hash)
        assert receiver.quorum("verify", Q_TYPE, request_id, msg_hash, recsig["sig"], quorum_hash)


if __name__ == '__main__':
    LLMQSigShareInvalidTest().main()
