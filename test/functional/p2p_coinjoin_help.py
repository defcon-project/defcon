#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A wallet that has mixed all that it has helps another one, which has no other partner.

Two wallets mix as in p2p_coinjoin_full_mix.py, until one of them is done. From then on it has nothing left to mix, and while its mixing is on it lends one of its
mixed coins to each mix that the other one starts, until that one is done, too. (As in that test, both are stopped after each mix, and started for the next one.) It
gets a coin of the same amount back each time, one round further, so all of its coins stay fully mixed. With another wallet open in its node it lends none, though it
sees the queue: that wallet may need the queues for its own coins.

They are asked for four rounds first. Then the one that is done is asked for two, as only coins with two rounds more than that are lent, and the other one for more
than any of its coins has.
"""

from test_framework.util import assert_equal

from p2p_coinjoin_full_mix import COIN, COINS, FAILURES, SESSIONS, P2PCoinJoinFullMixTest, outpoint


class P2PCoinJoinHelpTest(P2PCoinJoinFullMixTest):
    DESCRIPTORS = False  # only a wallet of the old kind helps: every new address of it is one that a mix takes

    def set_test_params(self):
        # Wallets of this kind mix with backups only, and the one that helps leaves the keys that its own sessions can need before the next backup.
        super().set_test_params(rounds=4, more=["-createwalletbackups=10", "-keypool=600"])

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        self.skip_if_no_bdb()

    def lend(self):
        """Mixing runs in the wallet that is done, and then the other one starts a queue. Returns the mix that they made, or None."""
        self.refill_collaterals(least=2)  # the one that helps spares its last collateral
        self.start(self.wallets[1])
        return self.mix_once()

    def passes_a_queue(self):
        """The other wallet starts a queue. The one that is done sees it, and looks for work twice after that, but does not join. False if no queue came: a masternode
        may drop a request while it is busy."""
        needy, helper = self.clients
        self.refill_collaterals(least=2)  # it is not for want of one that it does not help
        begin = helper.debug_log_bytes()
        self.start(self.wallets[1])
        offset = needy.debug_log_bytes()
        self.start(self.wallets[0])
        came = self.happens(lambda: self.logged(needy, offset, rb"Set nSessionID to \d+\.") is not None and self.wallets[1].getcoinjoininfo()["queue_size"] > 0)
        if came:
            offset = helper.debug_log_bytes()
            # Each look finds nothing of its own to mix and says so, before it goes on to the queues of others.
            self.wait_until(lambda: self.logged(helper, offset, rb"(?s)(Not enough funds to mix.*){2}") is not None, timeout=60)
            assert self.logged(helper, begin, rb"Set nSessionID to \d+\.") is None
        assert_equal(self.stop_all(), [])
        return came

    def run_test(self):
        helper = self.mix_until_one_is_done()
        if helper == self.wallets[0]:
            self.wallets.reverse()
            self.clients.reverse()
        needy = self.wallets[0]
        # It lends a coin only if this is fully mixed for certain, one round further as well: that takes two rounds more than it asks for.
        helper.setcoinjoinrounds(2)
        # The other one can have been done, too, with some rounds more than it asked for, by chance: it asks for more than any of its coins has.
        needy.setcoinjoinrounds(max(self.rounds(needy)) + 1)
        assert_equal(self.mixed(needy), 0)

        self.log.info("With the node's other wallet open beside it, the wallet that is done sees the queue, and does not help")
        assert any(self.passes_a_queue() for _ in range(FAILURES)), "no queue came"
        self.clients[1].unloadwallet(self.default_wallet_name)

        self.log.info("Alone, it lends a mixed coin to each mix of the other one, until that one is done, too")
        helps, failures = 0, 0
        while self.mixed(needy) < COINS * COIN:
            own, mixed = [{outpoint(u): u for u in self.coins(wallet)} for wallet in self.wallets]
            mix = self.lend()
            if mix is None:
                failures += 1
                assert failures <= FAILURES, "the wallet did not help"
                self.log.info("The wallets did not meet: again from a clean state")
                continue
            helps += 1
            assert helps <= SESSIONS, "the mixing does not end"
            spent = {outpoint(vin) for vin in mix["vin"]}
            lent = [mixed[coin] for coin in spent if coin in mixed]
            assert_equal(len(lent), 1)
            assert_equal([u["coinjoin_rounds"] for u in self.coins(helper) if u["txid"] == mix["txid"]], [lent[0]["coinjoin_rounds"] + 1])
            assert_equal(self.mixed(helper), COINS * COIN)
            gave = [own[coin] for coin in spent if coin in own]
            assert gave
            assert_equal([u["coinjoin_rounds"] for u in self.coins(needy) if u["txid"] == mix["txid"]],
                         [min(u["coinjoin_rounds"] for u in gave) + 1] * len(gave))
        self.log.info("%d helps; the coins' rounds: %s", helps, [self.rounds(wallet) for wallet in self.wallets])


if __name__ == '__main__':
    P2PCoinJoinHelpTest().main()
