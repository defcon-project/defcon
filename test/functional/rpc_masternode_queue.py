#!/usr/bin/env python3
# Copyright (c) 2026 The Defcon Developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""`masternode queue`: the order in which the masternodes are expected to be paid after the tip.

The queue starts after the tip and holds each valid masternode (`protx list valid`) once, with its type, payout
address and last paid height as `protx info` gives them, at the place `masternode winners` projects it to. Its
first masternode is the one the next block pays, as `masternode payments` reports it once the block is mined, and
the queue moves one place a block: the masternode paid goes to its end. A revoked masternode is banned and leaves
the queue; the others keep their order.
"""

from test_framework.test_framework import DashTestFramework
from test_framework.util import assert_equal


class RPCMasternodeQueueTest(DashTestFramework):
    def set_test_params(self):
        self.set_dash_test_params(4, 3)

    def check_queue(self, node):
        """The queue at the tip, held to the tip, to protx list and info and to masternode winners; its proTxHashes."""
        queue = node.masternode("queue")
        tip = node.getblockcount()
        assert_equal(queue["height"], tip)
        assert_equal(queue["blockhash"], node.getbestblockhash())
        assert_equal(sorted(entry["proTxHash"] for entry in queue["queue"]), sorted(node.protx("list", "valid")))
        winners = node.masternode("winners")
        for position, entry in enumerate(queue["queue"], start=1):
            assert_equal(entry["position"], position)
            assert_equal(entry["expectedHeight"], tip + position)
            info = node.protx("info", entry["proTxHash"])
            assert_equal(entry["type"], info["type"])
            assert_equal(entry["payee"], info["state"]["payoutAddress"])
            assert_equal(entry["lastPaidHeight"], info["state"]["lastPaidHeight"])
            # winners projects up to 20 blocks past the tip (here one a masternode), each with the addresses
            # its masternode payment goes to
            assert entry["payee"] in winners[str(tip + position)].split(", ")
        return [entry["proTxHash"] for entry in queue["queue"]]

    def run_test(self):
        node = self.nodes[0]

        self.log.info("The queue holds each valid masternode once, as protx info and masternode winners give it")
        order = self.check_queue(node)
        assert_equal(len(order), 3)
        assert_equal(node.masternode("queue")["queue"][0]["type"], "Regular")

        self.log.info("The next block pays the first, and the queue moves one place a block")
        for _ in range(4):
            self.generate(node, 1, sync_fun=self.no_op)
            assert_equal(node.masternode("payments")[0]["masternodes"][0]["proTxHash"], order[0])
            moved = self.check_queue(node)
            assert_equal(moved, order[1:] + order[:1])
            assert_equal(node.masternode("queue")["queue"][-1]["lastPaidHeight"], node.getblockcount())
            order = moved

        self.log.info("A revoked masternode is banned and leaves the queue; the others keep their order")
        revoked = next(mn for mn in self.mninfo if mn.proTxHash == order[1])
        funds = node.getnewaddress()
        node.sendtoaddress(funds, 1)
        self.bump_mocktime(10 * 60 + 1)  # to make the transaction safe to include in a block
        self.generate(node, 1, sync_fun=self.no_op)
        order = self.check_queue(node)
        revoke = node.protx("revoke", revoked.proTxHash, revoked.keyOperator, 1, funds)
        self.bump_mocktime(10 * 60 + 1)
        tip = self.generate(node, 1, sync_fun=self.no_op)[0]
        assert revoke in node.getblock(tip)["tx"]
        assert node.protx("info", revoked.proTxHash)["state"]["PoSeBanHeight"] != -1
        after = self.check_queue(node)
        assert_equal(len(after), 2)
        assert revoked.proTxHash not in after
        # the block with the revocation pays from the list before it: the first, which goes to the end
        assert_equal(node.masternode("payments")[0]["masternodes"][0]["proTxHash"], order[0])
        assert_equal(after, [mn for mn in order[1:] + order[:1] if mn != revoked.proTxHash])


if __name__ == '__main__':
    RPCMasternodeQueueTest().main()
