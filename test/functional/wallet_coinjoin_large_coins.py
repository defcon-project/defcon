#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""The wallet makes coins of 100.001, 1000.01 and 10000.1 for a large CoinJoin goal, by its own attempts.

The client makes these amounts for a goal of 2000 or more, from the height U on: the first attempt that may is the one whose next block
is U. One block earlier, and for a goal of 1000 at any height, a wallet with one coin of 2600 makes small coins only. From U on, with a
goal of 2000, it makes fifteen coins of 100.001 in one transaction and small ones for the other 500 in another. Then it has all that it
needs, and further attempts make nothing. With a goal of 20000 another wallet makes eighteen coins of 1000.01 and fifteen of 100.001, and
none of 10000.1: the round amount of a coin is a tenth of the goal at most.

No masternode is needed for the making of the coins, and on this network mixing is attempted without one. Nothing is mixed here. The
smallest stake is zero on this network, so the coins that the wallets are funded with count as staking money when large ones are planned.
"""

from decimal import Decimal

from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal, assert_greater_than, assert_greater_than_or_equal, force_finish_mnsync

H = 200
U = 210
NEVER = 2**31 - 1
LARGE = [Decimal("100.001"), Decimal("1000.01"), Decimal("10000.1")]
SMALL = [Decimal("10.0001"), Decimal("1.00001"), Decimal("0.100001"), Decimal("0.0100001"), Decimal("0.00100001")]
SMALL_PART = 500  # src/coinjoin/largecoins.cpp: the least that a goal of 2000 or more leaves to the small amounts


class WalletCoinJoinLargeCoinsTest(BitcoinTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 1
        self.extra_args = [["-testactivationheight=superblocksretired@%d" % H, "-testactivationheight=mn_rr@%d" % NEVER,
                            "-testactivationheight=v231@%d" % H, "-testactivationheight=cj4use@%d" % U,
                            "-debug=coinjoin", "-coinjoinsessions=1", "-staking=0"]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        self.skip_if_no_sqlite()

    def coins(self, wallet):
        """How many coins of each large amount the wallet has, and the money in the small and in the large ones, these by their round amounts"""
        amounts = [Decimal(str(u["amount"])) for u in wallet.listunspent(0)]
        large = [amounts.count(amount) for amount in LARGE]
        return large, sum(a for a in amounts if a in SMALL), sum(n * int(a) for n, a in zip(large, LARGE))

    def attempt(self, wallet, goal):
        """One attempt of the client, and a block with what it made: returns the number of transactions that made coins of CoinJoin amounts"""
        wallet.setcoinjoinamount(goal)
        wallet.coinjoin("start")
        wallet.coinjoin("stop")
        made = [self.node.getrawtransaction(txid, True) for txid in self.node.getrawmempool()]
        self.generate(self.node, 1)
        return sum(any(Decimal(str(out["value"])) in LARGE + SMALL for out in tx["vout"]) for tx in made)

    def attempt_small(self, wallet, goal):
        """Attempts until one makes small coins, and the large ones that the wallet has then. While it has large ones to mix, a toss decides
        whether an attempt is for these; without a masternode that kind makes a collateral at most. One transaction makes all the small coins
        that the goal asks for, and goes past it by less than the largest of them."""
        for _ in range(60):
            made = self.attempt(wallet, goal)
            large, small, worth = self.coins(wallet)
            if small > 0:
                assert_equal(made, 1)
                assert_greater_than_or_equal(worth + small, goal)
                assert_greater_than(goal + SMALL[0], worth + small)
                return large
        raise AssertionError(f"no small coins for {goal} after 60 attempts: {large}")

    def new_wallet(self, name, *coins):
        self.node.createwallet(wallet_name=name, descriptors=True)
        wallet = self.node.get_wallet_rpc(name)
        for amount in coins:
            self.funder.sendtoaddress(wallet.getnewaddress(), amount)
        self.generate(self.node, 6)
        return wallet

    def run_test(self):
        self.node = self.nodes[0]
        self.funder = self.node.get_wallet_rpc(self.default_wallet_name)
        self.generate(self.node, U - 30)
        force_finish_mnsync(self.node)
        early = self.new_wallet("early", 2600)
        wallet = self.new_wallet("large", 2600)
        self.generate(self.node, U - 2 - self.node.getblockcount())

        self.log.info("One block before U a goal of 2000 is made of small coins only")
        assert_equal(self.node.getblockcount(), U - 2)
        assert_equal(self.attempt_small(early, 2000), [0, 0, 0])

        self.log.info("At U: fifteen coins of 100.001 in one transaction, then small ones for the rest in another, then nothing more")
        assert_equal(self.node.getblockcount(), U - 1)
        assert_equal(self.attempt(wallet, 2000), 1)
        assert_equal(self.coins(wallet), ([15, 0, 0], 0, 2000 - SMALL_PART))
        assert_equal(self.attempt_small(wallet, 2000), [15, 0, 0])
        done = self.coins(wallet)
        # While the large ones are locked, no attempt is for mixing them: each looks for what the goal still lacks.
        large = [{"txid": u["txid"], "vout": u["vout"]} for u in wallet.listunspent() if Decimal(str(u["amount"])) in LARGE]
        assert_equal(len(large), 15)
        wallet.lockunspent(False, large)
        for _ in range(3):
            assert_equal(self.attempt(wallet, 2000), 0)
        wallet.lockunspent(True, large)
        assert_equal(self.coins(wallet), done)

        self.log.info("From U on, too, a goal of 1000 is made of small coins only")
        modest = self.new_wallet("modest", 2600)
        assert_equal(self.attempt_small(modest, 1000), [0, 0, 0])

        self.log.info("A goal of 20000: coins of 1000.01 and of 100.001, none of 10000.1")
        rich = self.new_wallet("rich", 15000, 10000)
        assert_equal(self.attempt_small(rich, 20000), [15, 18, 0])


if __name__ == '__main__':
    WalletCoinJoinLargeCoinsTest().main()
