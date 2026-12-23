#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A mixing wallet frees its collateral when it cannot reach the masternode it picked.

All three masternodes are down, so whichever one the wallet picks for a new queue is out of reach. The wallet locks its
only collateral for the request, and frees it when the request expires, so that the next attempt starts a queue again.
A lock the user asks for in the meantime, kept in the wallet's file, stays, also after the wallet is loaded again.

A request that waits for its masternode is sent when the masternode is reached, but not when the user has locked the
coin of the collateral by then.
"""

from decimal import Decimal

from test_framework.test_framework import DashTestFramework
from test_framework.util import assert_equal, p2p_port

OLD_DENOM = Decimal("1.00001")
COLLATERAL = Decimal("0.0002")
MASTERNODES = 3
REQUEST_TIMEOUT = 15           # src/coinjoin/client.h: CPendingDsaRequest::TIMEOUT


class P2PCoinJoinCollateralReleaseTest(DashTestFramework):
    def set_test_params(self):
        # node0 the controller, node1 the client, node2-node4 the masternodes.
        self.set_dash_test_params(2 + MASTERNODES, MASTERNODES,
                                  [[], ["-debug=coinjoin", "-coinjoinsessions=1", "-coinjoinamount=10"]] + [[]] * MASTERNODES)

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        self.skip_if_no_sqlite()

    def start_queue(self):
        """One attempt, and no other one until the next call; returns the lock it took."""
        with self.client.assert_debug_log(["StartNewQueue -- pending connection"], timeout=10):
            self.wallet.coinjoin("start")
        self.wallet.coinjoin("stop")
        locks = self.wallet.listlockunspent()
        assert_equal(len(locks), 1)
        return locks

    def expire(self):
        with self.client.assert_debug_log(["failed to connect to"], timeout=30):
            self.bump_mocktime(REQUEST_TIMEOUT + 1, nodes=self.nodes[:2])
        self.wait_until(lambda: not self.wallet.getcoinjoininfo()["sessions"], timeout=30)

    def run_test(self):
        controller = self.nodes[0]
        self.client = self.nodes[1]
        # No quorum signs InstantSend locks here, and the miner would hold an unlocked transaction back: off.
        controller.sporkupdate("SPORK_2_INSTANTSEND_ENABLED", 4070908800)
        self.wait_for_sporks_same()
        self.client.createwallet(wallet_name="mixer", descriptors=True)
        self.wallet = self.client.get_wallet_rpc("mixer")
        controller.sendmany("", {self.wallet.getnewaddress(): amount for amount in (OLD_DENOM, OLD_DENOM, COLLATERAL)})
        self.generate(controller, 2 * MASTERNODES)
        coins = self.wallet.listunspent()
        collateral = [{"txid": u["txid"], "vout": u["vout"]} for u in coins if Decimal(str(u["amount"])) == COLLATERAL]
        assert_equal(len(collateral), 1)
        for mn in self.mninfo:
            self.stop_node(mn.node.index)

        self.log.info("Out of reach: the collateral is locked for the request, and free once that has expired")
        for _ in range(2):
            assert_equal(self.start_queue(), collateral)
            self.expire()
            assert self.wallet.listlockunspent() == [], "the collateral is still locked"

        self.log.info("The masternode comes up in time: the request is sent; not with a coin the user has locked since")
        for user_locks in (False, True):
            assert_equal(self.start_queue(), collateral)
            protx = self.wallet.getcoinjoininfo()["sessions"][0]["protxhash"]
            mn = next(mn for mn in self.mninfo if mn.proTxHash == protx)
            sent, dropped = "-- processing dsa queue for addr=", "the coin of the collateral was taken"
            with self.client.assert_debug_log([dropped if user_locks else sent], [sent if user_locks else dropped], timeout=30):
                if user_locks:
                    assert_equal(self.wallet.lockunspent(False, collateral, True), True)
                self.start_masternode(mn)  # synced as well: before that a masternode takes no connection
                self.connect_nodes(1, mn.node.index)
            if user_locks:
                assert_equal(self.wallet.listlockunspent(), collateral)
                assert_equal(self.wallet.lockunspent(True, collateral), True)
            assert_equal(self.wallet.coinjoin("reset"), "Mixing was reset")
            self.stop_node(mn.node.index)
            self.wait_until(lambda: all(peer["addr"] != "127.0.0.1:%d" % p2p_port(mn.node.index) for peer in self.client.getpeerinfo()))

        self.log.info("The user locks the coin for good while the request is pending: the request ends, and that lock stays")
        assert_equal(self.start_queue(), collateral)
        with self.client.assert_debug_log(["the coin of the collateral was taken"], timeout=30):
            assert_equal(self.wallet.lockunspent(False, collateral, True), True)
        self.wait_until(lambda: not self.wallet.getcoinjoininfo()["sessions"], timeout=30)
        self.bump_mocktime(REQUEST_TIMEOUT + 1, nodes=self.nodes[:2])
        assert_equal(self.wallet.listlockunspent(), collateral)
        self.client.unloadwallet("mixer")
        self.client.loadwallet("mixer")
        assert_equal(self.wallet.listlockunspent(), collateral)


if __name__ == '__main__':
    P2PCoinJoinCollateralReleaseTest().main()
