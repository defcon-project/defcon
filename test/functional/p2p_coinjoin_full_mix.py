#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""CoinJoin from ordinary money to a payment, with the wallet's own choices: nothing is prepared for it.

Two client wallets get 0.0026 DFCN each and are asked for two rounds. Each splits its money into two coins of 0.00100001 and a
collateral. Then they mix through the masternodes, session after session, until both coins of one wallet are fully mixed (a wallet asks
for up to three more rounds of a coin, by chance); the other one has no partner from then on. Every session takes coins of both wallets
and gives each as many of the same amount back at new addresses, one round further.

Then the wallet gets ordinary money again, and waits for its six confirmations. A payment from the mixed balance spends a fully mixed
coin only and has no change; an ordinary payment would have some. An ordinary payment of just as much as the other mixed coin holds,
which that coin alone would make, takes the ordinary money.
"""

from decimal import Decimal
import re

from test_framework.p2p import P2PInterface
from test_framework.test_framework import DashTestFramework
from test_framework.util import assert_equal, assert_greater_than

MONEY = Decimal("0.0026")
COIN = Decimal("0.00100001")   # the smallest amount that is mixed
COINS = 2                      # of it in each wallet: what the money is enough for, beside the collateral
COLLATERAL_MIN = Decimal("0.0001")  # src/coinjoin/common.h: IsCollateralAmount
COLLATERAL_MAX = Decimal("0.0004")
ROUNDS = 2
SESSIONS = 20                  # more than two coins need for two rounds and up to three more, also if a round is lost now and then
QUEUE_TIMEOUT = 30             # src/coinjoin/coinjoin.h: COINJOIN_QUEUE_TIMEOUT (a client waits 10 s longer)
FAILURES = 6                   # sessions that find no partner: a masternode may drop a request while it is busy
STEPS = 8                      # of the clock at most until nothing waits any more: three with a session of two that did not go on


def outpoint(coin):
    return (coin["txid"], coin["vout"])


def value(entry, name="amount"):
    return Decimal(str(entry[name]))


def is_mix(tx):
    return len(tx["vin"]) == len(tx["vout"]) >= 2 and all(value(out, "value") == COIN for out in tx["vout"])


class P2PCoinJoinFullMixTest(DashTestFramework):
    DESCRIPTORS = True  # the wallets that mix

    def set_test_params(self, rounds=ROUNDS, more=()):
        self.asked_rounds = rounds
        client = ["-debug=coinjoin", "-coinjoinsessions=1", "-coinjoinamount=2", f"-coinjoinrounds={rounds}", *more]
        # node0 the controller, node1 and node2 the clients, node3-node5 the masternodes
        self.set_dash_test_params(6, 3, [[], client, client] + [["-debug=coinjoin"]] * 3)

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        self.skip_if_no_sqlite()

    def happens(self, condition, timeout=15):
        """Whether the condition comes true in time: a step that a busy masternode can prevent is tried again."""
        try:
            self.wait_until(condition, timeout=timeout)
            return True
        except AssertionError:
            return False

    def coins(self, wallet):
        """The wallet's coins to mix, mixed or not"""
        return [u for u in wallet.listunspent(1) if value(u) == COIN]

    def collaterals(self, wallet):
        return [u for u in wallet.listunspent(1) if COLLATERAL_MIN <= value(u) <= COLLATERAL_MAX]

    def logged(self, client, offset, pattern):
        """The match of the pattern in what the client logged after the offset, or None"""
        with open(client.debug_log_path, "rb") as log:
            log.seek(offset)
            return re.search(pattern, log.read())

    def start(self, wallet):
        """Mixing runs, and has made one attempt: its answer tells how that one went, and the next one follows by itself."""
        answer = wallet.coinjoin("start")
        assert wallet.getcoinjoininfo()["running"], answer
        return answer

    def finish_requests(self):
        """Every masternode has handled all that the clients had sent it: a peer answers a ping after what came before that. Twice, as an earlier
        ping can still be on its way: the second answer is to the ping of the first time, or to a later one."""
        for _ in range(2):
            for client in self.clients:
                pongs = {peer["id"]: peer["bytesrecv_per_msg"].get("pong", 0) for peer in client.getpeerinfo()}
                client.ping()
                self.wait_until(lambda: all(peer["bytesrecv_per_msg"].get("pong", 0) > pongs.get(peer["id"], -1)
                                            for peer in client.getpeerinfo() if peer["version"]), timeout=30)

    def at_rest(self):
        """Every masternode idle, and no queue anywhere"""
        masternodes = [mn.node for mn in self.mninfo]
        return all(node.getcoinjoininfo()["state"] == "IDLE" for node in masternodes) and \
            all(node.getcoinjoininfo()["queue_size"] == 0 for node in masternodes + [self.nodes[0]] + self.wallets)

    def stop_all(self):
        """Every client at rest without a session, every masternode idle, no queue anywhere, and the money that moved in a block.
        Returns the mixes of that block. A step of the clock ends all that waits when it comes: a session, or a ready queue. What such an
        end makes in its turn waits for the next one."""
        for wallet in self.wallets:
            if wallet.getcoinjoininfo()["running"]:
                wallet.coinjoin("stop")
            wallet.coinjoin("reset")
        self.finish_requests()  # no session begins or goes on after this
        for _ in range(STEPS):
            self.bump_mocktime(QUEUE_TIMEOUT + 1)
            for peer in self.peers:
                peer.sync_with_ping()  # the message in hand is finished
            if self.happens(self.at_rest, timeout=6):
                break
        else:
            raise AssertionError("a masternode does not come to rest")
        self.sync_mempools()
        block = self.generate(self.nodes[0], 1)[0]
        return [tx for tx in self.nodes[0].getblock(block, 2)["tx"] if is_mix(tx)]

    def meet(self):
        """The first client starts a queue for one of its amounts, the second one joins it, and once the queue's time is over they mix.
        Returns whether they did: a step that does not come in time ends it."""
        first, second = self.wallets
        offsets = [client.debug_log_bytes() for client in self.clients]

        def session(i):
            # the masternode's answer to the client's request
            taken = self.logged(self.clients[i], offsets[i], rb"Set nSessionID to (\d+)\.")
            return taken.group(1) if taken else None

        self.start(first)
        if not self.happens(lambda: session(0) is not None and second.getcoinjoininfo()["queue_size"] > 0):
            return False
        if not second.getcoinjoininfo()["running"]:  # one that runs already finds the queue by itself
            self.start(second)
        if not self.happens(lambda: session(1) is not None) or session(1) != session(0):
            return False
        self.bump_mocktime(QUEUE_TIMEOUT + 1)
        return self.happens(lambda: all(self.logged(client, offset, rb"CompletedTransaction -- success") is not None
                                        for client, offset in zip(self.clients, offsets)), timeout=45)

    def mix_once(self):
        """Returns the mix that the clients made, in a block, or None when they did not meet. One that came too late for meet() is found
        in the block all the same, and gets the same checks."""
        met = self.meet()
        mixes = self.stop_all()
        assert len(mixes) == 1 or not met and not mixes, mixes
        return mixes[0] if mixes else None

    def refill_collaterals(self, least=1):
        """A masternode charges a collateral now and then, after a good mix too: a wallet that has fewer than these gets others."""
        for wallet in self.wallets:
            for _ in range(least - len(self.collaterals(wallet))):
                self.log.info("A wallet gets another collateral")
                self.nodes[0].sendtoaddress(wallet.getnewaddress(), COLLATERAL_MAX)
        if self.nodes[0].getrawmempool():
            self.sync_mempools()
            self.generate(self.nodes[0], 1)

    def rounds(self, wallet):
        return [u["coinjoin_rounds"] for u in self.coins(wallet)]

    def mixed(self, wallet):
        return Decimal(str(wallet.getbalances()["mine"]["coinjoin"]))

    def mix_until_one_is_done(self):
        """Two wallets make coins of ordinary money and mix them. Returns the one whose coins are all fully mixed."""
        controller = self.nodes[0]
        self.clients = [self.nodes[1], self.nodes[2]]
        # No quorum signs InstantSend locks here, and the miner would hold an unlocked transaction back: off.
        controller.sporkupdate("SPORK_2_INSTANTSEND_ENABLED", 4070908800)
        self.wait_for_sporks_same()
        self.peers = [node.add_p2p_connection(P2PInterface()) for node in self.nodes]

        self.log.info("Two wallets with %s DFCN of ordinary money each split it into %d coins to mix", MONEY, COINS)
        self.wallets = []
        for client in self.clients:
            client.createwallet(wallet_name="mixer", descriptors=self.DESCRIPTORS)
            self.wallets.append(client.get_wallet_rpc("mixer"))
        controller.sendmany("", {wallet.getnewaddress(): MONEY for wallet in self.wallets})
        self.generate(controller, 1)
        for wallet in self.wallets:
            self.start(wallet)
            self.wait_until(lambda: len(wallet.listunspent(0)) > 1, timeout=30)
        assert_equal(self.stop_all(), [])
        for wallet in self.wallets:
            assert_equal([u["coinjoin_rounds"] for u in self.coins(wallet)], [0] * COINS)
            assert self.collaterals(wallet), "the wallet made no collateral of its money"

        self.log.info("They mix until one of them is done")
        sessions, failures = 0, 0
        while max(self.mixed(wallet) for wallet in self.wallets) < COINS * COIN:
            self.refill_collaterals()
            before = [{outpoint(u): u for u in self.coins(wallet)} for wallet in self.wallets]
            mix = self.mix_once()
            if mix is None:
                failures += 1
                assert failures <= FAILURES, "the wallets did not meet"
                self.log.info("The wallets did not meet: again from a clean state")
                continue
            sessions += 1
            assert sessions <= SESSIONS, "the mixing does not end"
            spent = {outpoint(vin) for vin in mix["vin"]}
            for wallet, had in zip(self.wallets, before):
                gave = [coin for place, coin in had.items() if place in spent]
                got = [u for u in self.coins(wallet) if u["txid"] == mix["txid"]]
                assert gave
                assert_equal(len(got), len(gave))
                assert_equal({u["coinjoin_rounds"] for u in got}, {min(u["coinjoin_rounds"] for u in gave) + 1})
                assert not {u["address"] for u in got} & {u["address"] for u in had.values()}
                assert_equal(len(self.coins(wallet)), COINS)
        self.log.info("%d sessions; the coins' rounds: %s", sessions, [self.rounds(wallet) for wallet in self.wallets])
        wallet = max(self.wallets, key=self.mixed)
        assert min(self.rounds(wallet)) >= self.asked_rounds
        return wallet

    def run_test(self):
        controller = self.nodes[0]
        wallet = self.mix_until_one_is_done()

        self.log.info("The wallet gets ordinary money, too")
        controller.sendtoaddress(wallet.getnewaddress(), 1)
        self.generate(controller, 6)  # money from others is chosen first from six confirmations on, before that the wallet's own

        self.log.info("A payment from the mixed balance spends a fully mixed coin only, whole and without change")
        coins = {outpoint(u) for u in self.coins(wallet)}
        paid = COIN - Decimal("0.00005")  # what is left is the fee; an ordinary payment, also one of this coin, would get change of it
        tx = wallet.gettransaction(wallet.sendtoaddress(address=controller.getnewaddress(), amount=paid, use_cj=True), True, True)["decoded"]
        assert_equal(len(tx["vin"]), 1)
        assert outpoint(tx["vin"][0]) in coins
        assert_equal([value(out, "value") for out in tx["vout"]], [paid])
        self.sync_mempools()
        self.generate(controller, 1)
        assert_equal(self.mixed(wallet), (COINS - 1) * COIN)
        assert_equal({outpoint(u) for u in self.coins(wallet)}, coins - {outpoint(tx["vin"][0])})

        self.log.info("An ordinary payment of what the other mixed coin holds takes ordinary money")
        coins = {outpoint(u) for u in self.coins(wallet)}
        assert_equal(len(coins), COINS - 1)
        # the recipient pays the fee: the coin would be just what the payment needs
        address = controller.getnewaddress()
        payment = wallet.gettransaction(wallet.sendtoaddress(address=address, amount=COIN, subtractfeefromamount=True), True, True)
        assert not coins & {outpoint(vin) for vin in payment["decoded"]["vin"]}, "the payment spent the mixed coin"
        assert_equal(coins, {outpoint(u) for u in self.coins(wallet)})
        fee = -value(payment, "fee")
        assert_greater_than(fee, 0)
        assert_equal([value(out, "value") for out in payment["decoded"]["vout"] if out["scriptPubKey"].get("address") == address], [COIN - fee])


if __name__ == '__main__':
    P2PCoinJoinFullMixTest().main()
