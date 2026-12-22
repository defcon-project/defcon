#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""An InstantSend lock is announced to masternode peers that take recovered signatures too.

A masternode asks the members it relays a quorum's messages with for its
recovered signatures (QSENDRECSIGS). Such a peer used to get no inv for an
InstantSend lock: it was expected to build the lock from the recovered
signature, which it can do only if it started the lock itself (a masternode
that leaves the transaction out does not). Now the lock is announced to it as
to every other peer.

The test finds two masternodes and the one connection between them on which
each one asked the other for recovered signatures, and each one received the
other's request (the old skip took effect once the request was processed), has
a lock made, and checks that the lock's inv goes between them on that
connection. Only one way is certain: the one that has the lock first announces
it, and the other one then knows that its peer has it. If the connection is
dropped before that, the test starts again with another one.
"""

import itertools
import re

from test_framework.messages import hash256
from test_framework.test_framework import DashTestFramework

LLMQ_TYPE_TEST_INSTANTSEND = 104
SENT_RECSIGS = re.compile(r"sending qsendrecsigs \(1 bytes\) peer=(\d+)")
GOT_RECSIGS = re.compile(r"received: qsendrecsigs \(1 bytes\) peer=(\d+)")
ATTEMPTS = 5
NO_INV = "the connection stayed up, and neither end got the lock's inv in time"


class InstantSendMasternodeAnnounceTest(DashTestFramework):
    def set_test_params(self):
        self.set_dash_test_params(5, 4, [["-llmqtestinstantsenddip0024=llmq_test_instantsend"]] * 5)
        self.set_dash_llmq_test_params(4, 3)

    @staticmethod
    def peers_in_log(node, pattern):
        with open(node.debug_log_path, encoding="utf-8", errors="replace") as log:
            return {int(m.group(1)) for m in pattern.finditer(log.read())}

    def mutual_pair(self):
        """Two masternodes and the one connection between them on which each one sent the other QSENDRECSIGS and
        received the other's: ((node, id of the connection there), (the other node, id there)), or None."""
        ends = []
        for info in self.mninfo:
            asked = self.peers_in_log(info.node, SENT_RECSIGS) & self.peers_in_log(info.node, GOT_RECSIGS)
            for peer in info.node.getpeerinfo():
                if peer["id"] in asked and peer.get("verified_proregtx_hash"):
                    ends.append((info, peer))
        for (a, pa), (b, pb) in itertools.combinations(ends, 2):
            # the two ends of one connection: the address of each one is the bind address of the other
            if (pa["verified_proregtx_hash"], pb["verified_proregtx_hash"]) == (b.proTxHash, a.proTxHash) \
                    and (pa["addr"], pb["addr"]) == (pb["addrbind"], pa["addrbind"]):
                return (a.node, pa["id"]), (b.node, pb["id"])
        return None

    def run_test(self):
        node = self.nodes[0]
        node.sporkupdate("SPORK_17_QUORUM_DKG_ENABLED", 0)
        node.sporkupdate("SPORK_2_INSTANTSEND_ENABLED", 0)
        self.wait_for_sporks_same()
        self.mine_quorum(llmq_type_name="llmq_test_instantsend", llmq_type=LLMQ_TYPE_TEST_INSTANTSEND)

        for _ in range(ATTEMPTS):
            if self.lock_is_announced(self.wait_for_mutual_pair()):
                return
            self.log.info("The connection was dropped before the inv was seen; again with another one")
        raise AssertionError("none of the %d connections stayed up until the lock's inv" % ATTEMPTS)

    def wait_for_mutual_pair(self):
        self.log.info("Two masternodes asked each other for recovered signatures on one connection")
        found = []

        def pair_found():
            pair = self.mutual_pair()
            if pair is not None:
                found.append(pair)
            return pair is not None
        self.wait_until(pair_found, timeout=60)
        pair = found[-1]
        for (mn, other_id), (other, _) in (pair, pair[::-1]):
            self.log.info(f"node {mn.index} asked node {other.index} (peer {other_id} there)")
        return pair

    def lock_is_announced(self, pair):
        """Has a lock made, and waits for its inv on the pair's connection. False if the connection is gone first: two
        masternodes that connected to each other at the same time drop one of the two connections."""
        self.log.info("A lock is made; its inv goes between the two")
        node = self.nodes[0]
        offsets = {}
        for mn, _ in pair:
            with open(mn.debug_log_path, "rb") as log:
                offsets[mn.index] = log.seek(0, 2)
        txid = node.sendtoaddress(node.getnewaddress(), 1)
        self.sync_mempools()
        for mn, _ in pair:
            self.wait_for_instantlock(txid, mn)
        # the inv carries the hash of the serialized lock, read from a node that has the lock
        lock_hash = hash256(bytes.fromhex(pair[0][0].getislocks([txid])[0]["hex"]))[::-1].hex()

        def got_inv(mn, other_id):
            inv = "got inv: isdlock %s  " % lock_hash
            with open(mn.debug_log_path, "rb") as log:
                log.seek(offsets[mn.index])
                return any(inv in line and line.rstrip().endswith(" peer=%d" % other_id)
                           for line in log.read().decode("utf-8", errors="replace").splitlines())

        def announced():
            return any(got_inv(mn, other_id) for mn, other_id in pair)

        def connected():
            # a peer id is not used again: the same id on both ends means the connection was up all the time
            return all(any(p["id"] == other_id for p in mn.getpeerinfo()) for mn, other_id in pair)
        try:
            self.wait_until(lambda: announced() or not connected(), timeout=30)
        except AssertionError:
            pass
        # the connection first, then the logs once more: an inv written after the last look still counts
        still_connected = connected()
        if announced():
            return True
        if still_connected:
            raise AssertionError(NO_INV)
        return False


if __name__ == '__main__':
    InstantSendMasternodeAnnounceTest().main()
