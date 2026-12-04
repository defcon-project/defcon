#!/usr/bin/env python3
# Copyright (c) 2026 The Defcon Developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Copies of a report the node already holds, with a transaction announcement and a NOTFOUND behind them.

Seven masternodes and a producer on regtest (feature_dsl_service.py). The producer is no masternode, so its wave
window opens at the emission block (position 18) and stays open through position 19. A test connection listens to the
producer and keeps the reports it relays: those the producer holds. A second, whitelisted connection sends it at
position 18, in one write, byte-for-byte copies of one held report, then an inventory of a transaction and a NOTFOUND
of one.

How the write splits into the producer's receive queue is up to the network, so the test checks only what holds for
any split: every copy is refused (accepted=0), a NOTFOUND never goes ahead of a copy, and the connection stays. An
inventory that went ahead of a copy is logged with its own sequence number and a watermark, and the watermark is
checked to cover it. Every overtake line, whoever's, is checked against the "received" line right after it: the same
type, from the same peer. The order itself, from a queue the test sets, is checked in src/test/dsl_preverify_tests.cpp
(dsl_held_copy_gate_tests).
"""

import re

from feature_dsl_service import CUTOFF, EPOCH_INTERVAL, DSLServiceTest
from test_framework.messages import CInv, MSG_TX, msg_inv, msg_notfound
from test_framework.p2p import MESSAGEMAP, P2PInterface, p2p_lock
from test_framework.util import assert_equal, force_finish_mnsync

# The copies of the held report in front of the inventory and the NOTFOUND.
COPIES = 1000
BLS_SIG_SIZE = 96
REPORT_SIZE = 4 + 32 + 32 + 1 + BLS_SIG_SIZE  # CPoSeServiceReport::WIRE_SIZE


class msg_posereport:
    """A Sentinel report on the wire, kept and sent as the exact bytes it came as."""
    __slots__ = ("nEpoch", "raw")
    msgtype = b"posereport"

    def __init__(self, raw=b""):
        self.raw = raw
        self.nEpoch = int.from_bytes(raw[0:4], "little") if len(raw) >= 4 else 0

    def deserialize(self, f):
        self.raw = f.read()
        self.nEpoch = int.from_bytes(self.raw[0:4], "little")

    def serialize(self):
        return self.raw

    def __repr__(self):
        return "msg_posereport(nEpoch=%d, %d bytes)" % (self.nEpoch, len(self.raw))


MESSAGEMAP[b"posereport"] = msg_posereport
# The other Sentinel messages a node floods to its peers: this test's connections ignore them.
for _msgtype in (b"poseresp", b"posecommit", b"posechal"):
    MESSAGEMAP.setdefault(_msgtype, None)


class ReportListener(P2PInterface):
    """Keeps the reports the node it is connected to relays."""
    def __init__(self):
        super().__init__()
        self.reports = []

    def on_posereport(self, message):
        self.reports.append(message)

    def of_epoch(self, epoch):
        with p2p_lock:
            return [r.raw for r in self.reports if r.nEpoch == epoch and len(r.raw) == REPORT_SIZE]


class DSLHeldCopyGateTest(DSLServiceTest):
    def set_test_params(self):
        self.extra_args = [["-testactivationheight=dsl@1"] for _ in range(8)]
        # The test connections are whitelisted.
        self.extra_args[0].append("-whitelist=noban@127.0.0.1")
        self.set_dash_test_params(8, 7, extra_args=self.extra_args)

    def log_from(self, node, start):
        with open(node.debug_log_path, "rb") as f:
            f.seek(start)
            return f.read().decode("utf-8", errors="replace").splitlines()

    def next_boundary(self, producer):
        """Mine to the next epoch base and wait until every node took every masternode's announcement."""
        self.bump_mocktime(1)
        self.generate(producer, EPOCH_INTERVAL - producer.getblockcount() % EPOCH_INTERVAL)
        epoch = producer.getblockcount() // EPOCH_INTERVAL

        def everyone_heard():
            status = [n.dslstatus() for n in self.nodes]
            return all(s["epoch"] == epoch and s["respondedcount"] == len(self.mninfo) for s in status)

        self.wait_until(everyone_heard, timeout=90)
        return epoch

    def send_copies(self, producer, sender, sender_id, held):
        """The copies, the inventory and the NOTFOUND behind them in one write; returns the producer's log lines from
        then on, once it has taken everything (a ping, which overtakes nothing, answered after them)."""
        start = producer.debug_log_path.stat().st_size
        payload = (sender.build_message(msg_posereport(held)) * COPIES +
                   sender.build_message(msg_inv([CInv(MSG_TX, 1)])) +
                   sender.build_message(msg_notfound([CInv(MSG_TX, 2)])))
        sender.send_raw_message(payload)
        sender.sync_with_ping(timeout=120)
        lines = self.log_from(producer, start)
        dropped = [line for line in lines
                   if re.search(r"DSL -- posereport epoch=\d+ target=[0-9a-f]+ accepted=0, peer=%d$" % sender_id, line)]
        assert_equal(len(dropped), COPIES)
        return lines

    def run_test(self):
        producer = self.nodes[0]
        self.wait_for_sporks_same()
        for node in self.nodes:
            force_finish_mnsync(node)
        listener = producer.add_p2p_connection(ReportListener())
        # The producer relays reports to this connection as well: it takes them as the listener does (a connection
        # without a handler for a message type would be closed by the test framework).
        # Version 1 transport: the copies are the same bytes on the wire (a version 2 packet depends on its place).
        sender = producer.add_p2p_connection(ReportListener(), supports_v2_p2p=False)
        # The producer's peer whose address is this connection's own end.
        sockname = sender._transport.get_extra_info("socket").getsockname()
        sender_ids = [p["id"] for p in producer.getpeerinfo() if p["addr"] == "%s:%d" % (sockname[0], sockname[1])]
        assert_equal(len(sender_ids), 1)
        sender_id = sender_ids[0]
        # Every overtake line, whoever's and of whatever message (its fields are checked afterwards), and every
        # "received" line. An overtake line is to be followed by the "received" line of the same type and peer.
        overtake_line = re.compile(r"DSL gate -- .*overtook report")
        overtake_fields = re.compile(r"DSL gate -- (\S+) overtook report seq=(\d+) job=(\w+)(?: nonce=[0-9a-f]+)?, "
                                     r"peer=(\d+) msg_seq=(\d+) watermark=(\d+)$")
        received_line = re.compile(r"received: (\S+) \(\d+ bytes\) peer=(\d+)$")
        received_any = re.compile(r"\] received:")  # the log text, after the line's bracketed tags

        self.log.info("Through the warm-up epoch to a whole epoch, then to the emission block (position %d)", CUTOFF)
        self.next_boundary(producer)
        epoch = self.next_boundary(producer)
        self.bump_mocktime(1)
        self.generate(producer, CUTOFF)
        assert_equal(producer.getblockcount() % EPOCH_INTERVAL, CUTOFF)
        self.wait_until(lambda: len(listener.of_epoch(epoch)) > 0, timeout=60)
        held = listener.of_epoch(epoch)[0]

        self.log.info("Position %d, the window open: the copies, the inventory and the NOTFOUND", CUTOFF)
        lines = self.send_copies(producer, sender, sender_id, held)
        # A "received" line is recognised by the start of its log text, before its fields are checked: a malformed one
        # stays in place and fails the pairing instead of letting a later line pair.
        steps = [line for line in lines if overtake_line.search(line) or received_any.search(line)]
        # Up to the sender's ping, which the node took after everything the sender sent before it: every overtake line
        # up to there has its "received" line up to there.
        pings = [i for i, line in enumerate(steps)
                 if re.search(r"received: ping \(\d+ bytes\) peer=%d$" % sender_id, line)]
        assert pings, "the sender's ping was not taken"
        steps = steps[:pings[-1] + 1]
        went_ahead = []
        for i, line in enumerate(steps):
            if not overtake_line.search(line):
                continue
            m = overtake_fields.search(line)
            assert m, "an overtake line without all of its fields: %s" % line
            taken = received_line.search(steps[i + 1]) if i + 1 < len(steps) else None
            assert taken, "an overtake line not followed by the message it let go ahead: %s" % line
            assert (m.group(1), int(m.group(4))) == (taken.group(1), int(taken.group(2))), \
                "an overtake line naming another message or peer than the one taken: %s / %s" % (line, steps[i + 1])
            if int(taken.group(2)) != sender_id:
                continue
            assert m.group(1) == "inv", "a message other than the inventory went ahead of a copy: %s" % line
            assert_equal(m.group(3), "copy")
            assert int(m.group(6)) >= int(m.group(5)), \
                "an inventory queued after its watermark went ahead: %s" % line
            went_ahead.append(m)
        self.log.info("The inventory went ahead of a copy %d time(s) in this run", len(went_ahead))
        assert sender.is_connected


if __name__ == '__main__':
    DSLHeldCopyGateTest().main()
