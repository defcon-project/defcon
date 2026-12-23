#!/usr/bin/env python3
# Copyright (c) 2026 The Defcon Developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""The masternodes spread the relay of their Sentinel reports over -dslemitspread seconds.

Seven masternodes and a producer on regtest (feature_dsl_service.py), all with a spread of SPREAD_S seconds. A test
connection listens to the producer, which is no masternode and relays each report as it takes it.
1. With no block after the emission block (position 18), the network's 42 reports arrive over the spread, not at once,
   and all of them do.
2. With a quorum formed, the blocks of a later epoch's position 18 to 20 follow each other at once: every report is on
   its way by then, long before the spread ends, every node has the same complete pool before the last signing tick
   (position 23), and the boundary block carries the commitment, with nobody missed or unobserved.
"""

import re
import time

from feature_dsl_service import CUTOFF, EPOCH_INTERVAL, DSLServiceTest
from test_framework.p2p import MESSAGEMAP, P2PInterface, p2p_lock
from test_framework.util import assert_equal, assert_greater_than, force_finish_mnsync

SPREAD_S = 30
FLUSHED_S = 20  # by then the reports are everywhere after blocks in a row; the spread alone would take longer
LAST_WAIT = EPOCH_INTERVAL - EPOCH_INTERVAL // 8 - 1  # the last block before the signing window


class msg_posereport:
    """A Sentinel report on the wire: its epoch and its bytes."""
    __slots__ = ("nEpoch", "raw")
    msgtype = b"posereport"

    def __init__(self):
        self.nEpoch = 0
        self.raw = b""

    def deserialize(self, f):
        self.raw = f.read()
        self.nEpoch = int.from_bytes(self.raw[0:4], "little")

    def __repr__(self):
        return "msg_posereport(nEpoch=%d, %d bytes)" % (self.nEpoch, len(self.raw))


MESSAGEMAP[b"posereport"] = msg_posereport
# The other Sentinel messages a node floods to its peers: this test's connection ignores them.
for _msgtype in (b"poseresp", b"posecommit", b"posechal"):
    MESSAGEMAP.setdefault(_msgtype, None)


class ReportListener(P2PInterface):
    """When each report first came."""
    def __init__(self):
        super().__init__()
        self.arrived = {}

    def on_posereport(self, message):
        self.arrived.setdefault((message.nEpoch, message.raw), time.monotonic())

    def times(self, epoch):
        with p2p_lock:
            return sorted(at for (report_epoch, _), at in self.arrived.items() if report_epoch == epoch)


class DSLReportSpreadTest(DSLServiceTest):
    def set_test_params(self):
        super().set_test_params()
        for args in self.extra_args:
            args.append(f"-dslemitspread={SPREAD_S}")

    def to_the_block_before_the_emission(self, producer):
        self.bump_mocktime(1)
        self.generate(producer, EPOCH_INTERVAL - producer.getblockcount() % EPOCH_INTERVAL)
        epoch = producer.getblockcount() // EPOCH_INTERVAL
        self.wait_until(lambda: all(self.has_responses(n, epoch, len(self.mninfo)) for n in self.nodes), timeout=90)
        self.bump_mocktime(1)
        self.generate(producer, CUTOFF - 1)
        return epoch

    def full_pool(self, epoch, total):
        status = [n.dslstatus() for n in self.nodes]
        return (all(s["epoch"] == epoch and s["epochreports"] == total for s in status)
                and len({s["poolhash"] for s in status}) == 1)

    def run_test(self):
        producer = self.nodes[0]
        self.wait_for_sporks_same()
        for node in self.nodes:
            force_finish_mnsync(node)
        total = len(self.mninfo) * (len(self.mninfo) - 1)
        listener = producer.add_p2p_connection(ReportListener())

        self.log.info("A whole epoch: the reports of the network arrive over the spread")
        epoch = self.to_the_block_before_the_emission(producer)
        self.bump_mocktime(1)
        self.generate(producer, 1)
        self.wait_until(lambda: self.full_pool(epoch, total), timeout=SPREAD_S + 60)
        self.wait_until(lambda: len(listener.times(epoch)) == total, timeout=30)
        times = listener.times(epoch)
        self.log.info("%d reports in %.1f s", total, times[-1] - times[0])
        assert_greater_than(times[-1] - times[0], SPREAD_S / 2)
        # Nor in one lot with a straggler: the middle half of them takes its time too.
        assert_greater_than(times[3 * total // 4] - times[total // 4], SPREAD_S / 8)
        assert_equal(producer.dslstatus()["missedreports"], 0)

        self.log.info("Forming the quorum that signs")
        producer.sporkupdate("SPORK_17_QUORUM_DKG_ENABLED", 0)
        self.wait_for_sporks_same()
        self.mine_quorum()

        self.log.info("Blocks in a row: the last one before the signing sends every report that waits")
        epoch = self.to_the_block_before_the_emission(producer)
        self.bump_mocktime(1)
        start = time.monotonic()
        self.generate(producer, LAST_WAIT - CUTOFF + 1)
        assert_equal(producer.getblockcount() % EPOCH_INTERVAL, LAST_WAIT)
        self.wait_until(lambda: self.full_pool(epoch, total), timeout=60)
        self.wait_until(lambda: len(listener.times(epoch)) == total, timeout=30)
        took = listener.times(epoch)[-1] - start
        self.log.info("%d reports %.1f s after the emission block was mined", total, took)
        assert_greater_than(FLUSHED_S, took)

        self.log.info("The quorum signs, and the boundary block carries the commitment")
        self.bump_mocktime(10)
        self.generate(producer, EPOCH_INTERVAL - 1 - LAST_WAIT)
        signer = self.wait_for_producer(epoch, self.nodes)
        self.generate(signer, 1)
        block = producer.getblock(producer.getbestblockhash(), 2)
        assert_equal(block["height"], (epoch + 1) * EPOCH_INTERVAL)
        commitments = [tx["poseServiceTx"]["commitment"] for tx in block["tx"] if tx.get("type") == 10]
        assert_equal([(c["epoch"], c["missedCount"], c["unobservedIndices"]) for c in commitments], [(epoch, 0, [])])

        for mn in self.mninfo:
            with open(self.nodes[mn.nodeIdx].debug_log_path, encoding="utf-8", errors="replace") as log:
                text = log.read()
            assert f"sentinel reports for epoch {epoch}, spread over {SPREAD_S} s" in text
            # None was dropped. (While the quorum formed, an epoch may have ended before its emission block's tick ran.)
            assert not re.search(rf"DSL -- own report on [0-9a-f]+ for epoch {epoch} not relayed", text)


if __name__ == '__main__':
    DSLReportSpreadTest().main()
