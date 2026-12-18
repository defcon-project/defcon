#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A coin kept at its own address to pay a masternode transaction's fee, while the wallet stakes.

With the default -stakecombinescope=key a winning stake combines only the winning key's small outputs: a fee coin at
another address of the wallet stays through several combining wins, and a registration pays from it alone. With
-stakecombinescope=wallet the first combining win of a second wallet takes a fee coin of it, and protx then finds no
funds at that address. The collateral is never touched.

A fee coin can win a kernel itself (its chance is small, not nil). In the first phase such a win is its own key's lone
stake; in the last, a win of a fee coin may combine the wallet's other one. Each staking wallet therefore has two fee
coins. The first wallet's second one is funded late: it is too shallow to stake or to be combined until the registration
is confirmed, and the registration pays from it. A block can still come in after staking is switched off: every
proof-of-stake block before the last phase is checked once more after the restart, when none can. The last phase checks
what holds whichever of its fee coins won."""

import time
from decimal import Decimal

from test_framework.blocktools import COINBASE_MATURITY
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    FAST_STAKING_ARG,
    assert_equal,
    assert_greater_than,
    assert_greater_than_or_equal,
    assert_raises_rpc_error,
    force_finish_mnsync,
    p2p_port,
    set_node_times,
    softfork_active,
)

# chainparams.cpp, CRegTestParams
LAST_POW_BLOCK = 5000
STAKE_MIN_AGE = 10 * 60
COLLATERAL = Decimal("1000")
# the kernel's depth rule, in the wallet's terms (ClassifyForStaking): a combined input needs it too
KERNEL_DEPTH = COINBASE_MATURITY + 2

PIECE = Decimal("20000")          # pos/stake.h MIN_STAKE_TARGET: the pieces stake and combine
# The resting-value budget is 5% of a wallet's staking weight, and every win's output rests until it matures. The first
# wallet's pieces leave room for the two combining wins its phase needs.
PIECES = 160
# The second wallet stakes only in the last phase, with nothing resting yet: its whole budget, 5% of these pieces
# (25000), less the winning piece, leaves 5000 to combine, enough for its fee coins whatever the phases before it did.
SECOND_PIECES = 25
# The fee coins are the smallest outputs, so a combining win reaches them first (PlanCoinstake walks the smallest first).
# Regtest stakes any amount: a coin wins a kernel check with a chance that grows with its value, about 23% for 10 DFCN
# at the first proof-of-stake target, so about 0.23% for this one, and it is only checked before the first piece of
# its wallet in the kernel search's order. Each wallet has two.
FEE_COIN = Decimal("0.1")
# The first wallet's second fee coin is confirmed this many blocks before the first proof-of-stake block. Its first
# phase and the registration stake at most max_blocks each, and a block or two more as staking stops, so it stays below
# KERNEL_DEPTH there: it neither stakes nor is combined, and the registration pays from it.
LATE_DEPTH = 6

POW_CHUNK = 500
POW_CHUNK_CLOCK_STEP = 100
STAKE_CLOCK_STEP = 64
STAKE_TIMEOUT = 300
RPC_INTERNAL_ERROR = -32603


class PosFeeSourceTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.extra_args = [["-staking=1", "-txindex=1", "-debug=pos", FAST_STAKING_ARG]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        if self.options.descriptors:
            self.skip_if_no_sqlite()
        else:
            self.skip_if_no_bdb()

    # ----- clock, chain and staking (as in feature_pos_stake_combine.py) -------

    def advance_clock(self, seconds):
        self.mocktime += seconds
        set_node_times(self.nodes, self.mocktime)

    def mine_pow_to(self, node, height, address):
        while node.getblockcount() < height:
            todo = min(POW_CHUNK, height - node.getblockcount())
            self.advance_clock(POW_CHUNK_CLOCK_STEP)
            self.generatetoaddress(node, todo, address)
        assert_equal(node.getblockcount(), height)

    def settled_height(self, node, quiet=4, timeout=60):
        height = node.getblockcount()
        quiet_since = time.time()
        deadline = time.time() + timeout * self.options.timeout_factor
        while time.time() < deadline:
            time.sleep(0.5)
            current = node.getblockcount()
            if current != height:
                height, quiet_since = current, time.time()
            elif time.time() - quiet_since >= quiet:
                return height
        raise AssertionError("the block count kept moving after staking was switched off")

    def wallet_id(self, node, name, timeout=30):
        deadline = time.time() + timeout * self.options.timeout_factor
        while True:
            for wid, entry in node.liststakingwallets().items():
                if entry["name"] == name:
                    return wid
            if time.time() > deadline:
                raise AssertionError("wallet %r is not a staking wallet: %s" % (name, node.liststakingwallets()))
            time.sleep(0.5)

    def staking_info(self, node, name, timeout=30):
        deadline = time.time() + timeout * self.options.timeout_factor
        while True:
            for entry in node.getstakinginfo().values():
                if entry["name"] == name:
                    return entry
            if time.time() > deadline:
                raise AssertionError("wallet %r not in getstakinginfo: %s" % (name, node.getstakinginfo()))
            time.sleep(0.5)

    def set_staking(self, node, name, on):
        wid = self.wallet_id(node, name)
        if node.liststakingwallets()[wid]["enabled"] != on:
            # setstaking is a toggle
            assert_equal(node.setstaking(int(wid)), on)
        assert_equal(self.staking_info(node, name)["staking"], on)
        if on:
            self.wait_until(lambda: self.staking_info(node, name)["minter_running"], timeout=30)

    def stake_until(self, node, name, done, max_blocks):
        """Stake with `name` until `done(blocks)` holds for the blocks staked so far (verbosity 2), at most
        `max_blocks`; switch staking off, wait for the height to settle, and return every block of the phase."""
        start = node.getblockcount()
        self.set_staking(node, name, True)
        blocks = []
        deadline = time.time() + STAKE_TIMEOUT * self.options.timeout_factor
        while not done(blocks):
            assert time.time() < deadline, "phase %s: no qualifying blocks; %s" % (name, self.staking_info(node, name))
            self.advance_clock(STAKE_CLOCK_STEP)
            time.sleep(1)
            while start + len(blocks) < node.getblockcount() and not done(blocks):
                blocks.append(node.getblock(node.getblockhash(start + len(blocks) + 1), 2))
            assert len(blocks) <= max_blocks, "phase %s: %d blocks and still not done" % (name, len(blocks))
        self.set_staking(node, name, False)
        final = self.settled_height(node)
        return [node.getblock(node.getblockhash(h), 2) for h in range(start + 1, final + 1)]

    # ----- coins ---------------------------------------------------------------

    @staticmethod
    def outpoint(vin):
        return (vin["txid"], vin["vout"])

    def fund(self, funder, address, amount):
        """One output of `amount` to `address`; returns its outpoint."""
        txid = funder.sendtoaddress(address, amount)
        # From the wallet, which knows the transaction also while a block that takes it is being connected
        tx = funder.gettransaction(txid, False, True)["decoded"]
        for out in tx["vout"]:
            spk = out["scriptPubKey"]
            if out["value"] == amount and (spk.get("address") == address or address in spk.get("addresses", [])):
                return (txid, out["n"])
        raise AssertionError("funding output not found in %s" % txid)

    def unspent(self, node, outpoint):
        return node.gettxout(outpoint[0], outpoint[1], True) is not None

    # ----- the test ------------------------------------------------------------

    def run_test(self):
        node = self.nodes[0]
        if self.mocktime == 0:
            self.mocktime = node.getblockheader(node.getbestblockhash())["time"]
            set_node_times(self.nodes, self.mocktime)
        funder = node.get_wallet_rpc(self.default_wallet_name)
        mine_to = funder.getnewaddress()
        node.createwallet(wallet_name="mn", descriptors=self.options.descriptors)
        w = node.get_wallet_rpc("mn")
        # The second staking wallet, for the last phase.
        node.createwallet(wallet_name="mn2", descriptors=self.options.descriptors)
        w2 = node.get_wallet_rpc("mn2")

        self.log.info("Mining proof-of-work blocks, funding the staking wallets on the way")
        self.mine_pow_to(node, LAST_POW_BLOCK - 200, mine_to)
        stake_key = w.getnewaddress()
        pieces = {self.fund(funder, stake_key, PIECE) for _ in range(PIECES)}
        collateral = self.fund(funder, w.getnewaddress(), COLLATERAL)
        # outpoint -> address, two of each wallet; the first wallet's second one is funded below
        kept = {}
        address = w.getnewaddress()
        kept[self.fund(funder, address, FEE_COIN)] = address
        second_key = w2.getnewaddress()
        for _ in range(SECOND_PIECES):
            self.fund(funder, second_key, PIECE)
        taken = {}
        for _ in range(2):
            address = w2.getnewaddress()
            taken[self.fund(funder, address, FEE_COIN)] = address
        self.generatetoaddress(node, 1, mine_to)
        assert_equal(node.getrawmempool(), [])
        self.mine_pow_to(node, LAST_POW_BLOCK - LATE_DEPTH, mine_to)
        address = w.getnewaddress()
        late = self.fund(funder, address, FEE_COIN)
        kept[late] = address
        self.generatetoaddress(node, 1, mine_to)
        assert_equal(node.getrawmempool(), [])
        self.mine_pow_to(node, LAST_POW_BLOCK, mine_to)
        assert_equal(w.gettransaction(late[0])["confirmations"], LATE_DEPTH)
        for coin in taken:
            assert_greater_than_or_equal(w2.gettransaction(coin[0])["confirmations"], KERNEL_DEPTH)

        force_finish_mnsync(node)
        # Only the wallet of a phase stakes.
        self.set_staking(node, "mn2", False)
        tip_time = node.getblockheader(node.getbestblockhash())["time"]
        self.mocktime = tip_time + STAKE_MIN_AGE + STAKE_CLOCK_STEP
        set_node_times(self.nodes, self.mocktime)

        # ---- the default scope keeps the fee coins -----------------------------------
        self.log.info("With the default scope, the fee coins stay through several combining wins")
        assert_equal(self.staking_info(node, "mn")["stake_combine_scope"], "key")

        def combining_wins(blocks):
            return sum(1 for b in blocks if len(b["tx"][1]["vin"]) > 1)

        def check_key_scope(blocks):
            for block in blocks:
                assert_equal(block["flags"], "proof-of-stake")
                ins = [self.outpoint(vin) for vin in block["tx"][1]["vin"]]
                # The kernel is a piece, or a fee coin's own lone stake; a win combines only the staking key's pieces.
                assert ins[0] in pieces or (ins[0] in kept and len(ins) == 1), "a win staked %s" % (ins[0],)
                for coin in ins[1:]:
                    assert coin in pieces, "a win combined %s, not a piece of the staking key" % (coin,)

        blocks = self.stake_until(node, "mn", lambda b: combining_wins(b) >= 2, max_blocks=8)
        check_key_scope(blocks)
        assert self.unspent(node, collateral)
        # The late fee coin cannot have staked or been combined, nor can it until the registration is confirmed.
        assert_greater_than(KERNEL_DEPTH, w.gettransaction(late[0])["confirmations"])
        assert self.unspent(node, late)

        self.log.info("A registration pays its fee from a fee coin alone")
        fee_coin = late
        v19 = softfork_active(node, "v19")
        # several wallets are loaded: bls generate keeps the secret in the one it is asked through
        bls = w.bls("generate") if v19 else w.bls("generate", True)
        owner, voting, payout = w.getnewaddress(), w.getnewaddress(), w.getnewaddress()
        service = "127.0.0.1:%d" % p2p_port(1)
        pro_tx = w.protx("register" if v19 else "register_legacy", collateral[0], collateral[1], service, owner,
                         bls["public"], voting, "0", payout, kept[fee_coin])
        assert_equal([self.outpoint(vin) for vin in w.gettransaction(pro_tx, False, True)["decoded"]["vin"]], [fee_coin])
        blocks = self.stake_until(node, "mn", lambda b: w.gettransaction(pro_tx)["confirmations"] >= 1, max_blocks=3)
        # The registration's blocks keep to the same scope.
        check_key_scope(blocks)
        assert_greater_than(KERNEL_DEPTH, w.gettransaction(late[0])["confirmations"])
        state = node.protx("info", pro_tx)
        assert_equal((state["collateralHash"], state["collateralIndex"]), collateral)
        assert self.unspent(node, collateral)

        # ---- the wallet scope takes them ---------------------------------------------
        self.log.info("With -stakecombinescope=wallet, the first combining win of the second wallet takes a fee coin")
        self.restart_node(0, extra_args=self.extra_args[0] + ["-stakecombinescope=wallet"])
        for name in ("mn", "mn2"):
            if name not in node.listwallets():
                node.loadwallet(name)
        w2 = node.get_wallet_rpc("mn2")
        force_finish_mnsync(node)
        # No block can come in now from the phases before: all of their blocks, the late ones too, kept to the scope.
        earlier = range(LAST_POW_BLOCK + 1, node.getblockcount() + 1)
        check_key_scope([node.getblock(node.getblockhash(h), 2) for h in earlier])
        info = self.staking_info(node, "mn2")
        assert_equal(info["stake_combine_scope"], "wallet")
        # The budget a win has, once its own piece is off it, still takes both fee coins.
        assert_greater_than(Decimal(str(info["stake_combine_rest_allowance"])), PIECE + 2 * FEE_COIN)
        blocks = self.stake_until(node, "mn2", lambda b: combining_wins(b) >= 1, max_blocks=4)
        first = next(b for b in blocks if len(b["tx"][1]["vin"]) > 1)
        combined = [coin for coin in map(self.outpoint, first["tx"][1]["vin"][1:]) if coin in taken]
        assert combined, "the first combining win did not combine a fee coin"
        address = taken[combined[0]]
        assert_raises_rpc_error(RPC_INTERNAL_ERROR, "No funds at specified address %s" % address,
                                w2.protx, "update_service", pro_tx, service, bls["secret"], "", address)
        assert self.unspent(node, collateral)
        assert_equal(node.protx("info", pro_tx)["collateralHash"], collateral[0])


if __name__ == "__main__":
    PosFeeSourceTest().main()
