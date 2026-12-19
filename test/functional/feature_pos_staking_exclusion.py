#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""setstakingexclusion: an address of a staking wallet kept out of staking.

One staking wallet, combining in the wallet scope (-stakecombinescope=wallet), so that a win would take a small output
of any of its addresses. Its outputs: pieces at the staking address S; three small outputs at a second address Y, which
a combining win takes; and at the excluded address X two outputs smaller than Y's, one of them pay-to-pubkey (the form
of a coinstake output), so that a combining win would reach them first, a fee coin, and a large coin that could win a
kernel.

What is checked:

- an invalid or another wallet's address is refused, a locked wallet can be changed, and liststakingexclusions lists
  the addresses in order (T6);
- a wallet with private keys disabled is refused, also where its watched descriptor counts as its own (T6);
- a descriptor wallet holding only a pk() descriptor can exclude the address of that key (T6);
- combineoutputs leaves X's outputs out (T7);
- X's fee coin pays a transaction while X is excluded, its change going back to X (T2);
- across several staked blocks, one of them combining Y's outputs, no output of X is a kernel or a combined input (T1);
- the exclusion survives a restart (T3);
- getstakinginfo reports X's value, the pay-to-pubkey output included, as excluded.staking_exclusion and leaves it out
  of the weight: clearing the exclusion adds exactly X's mature value to the weight (T5, T8);
- cleared, X stakes again: with every other output locked, X's coins win the next blocks (T4).
"""

import time
from decimal import Decimal

from test_framework.address import byte_to_base58
from test_framework.blocktools import COINBASE_MATURITY
from test_framework.descriptors import descsum_create
from test_framework.messages import COIN, CTransaction, CTxOut
from test_framework.script import CScript, OP_CHECKSIG
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    FAST_STAKING_ARG,
    assert_equal,
    assert_raises_rpc_error,
    force_finish_mnsync,
    set_node_times,
)
from test_framework.wallet_util import get_generate_key

# chainparams.cpp, CRegTestParams
LAST_POW_BLOCK = 5000
STAKE_MIN_AGE = 10 * 60
# the kernel's depth rule, in the wallet's terms (ClassifyForStaking)
KERNEL_DEPTH = COINBASE_MATURITY + 2
SATS = 100000000

PIECE = Decimal("20000")
# The first win may combine 5% of the wallet's weight less its own piece (stake_combine_rest_allowance): with these
# pieces about 10000, every small output below and none of the pieces.
PIECES = 30
Y_COIN = Decimal("5")
Y_COINS = 3
# Smaller than Y's, so that a combining win, which takes the smallest first, would reach them before Y's.
X_SMALL = Decimal("1")
X_P2PK = Decimal("2")
# At or above combineoutputs' regtest max_amount (1000), and not a collateral amount.
X_FEE = Decimal("1500")
X_BIG = Decimal("12345")
SPEND = Decimal("100")

POW_CHUNK = 500
POW_CHUNK_CLOCK_STEP = 100
STAKE_CLOCK_STEP = 64
STAKE_TIMEOUT = 300
RPC_WALLET_ERROR = -4
RPC_INVALID_ADDRESS_OR_KEY = -5
RPC_INVALID_PARAMETER = -8
NOT_OWN = "The address does not belong to this wallet"
NO_KEYS = "This wallet has private keys disabled and does not stake"
ONLY_PKH = "Only a pay-to-pubkey-hash address can be excluded: no other kind stakes"
# 48 bytes, the length of a BLS public key: what an address of that kind decodes to
BLS_KEY = bytes(range(1, 49))


class PosStakingExclusionTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.extra_args = [["-staking=1", "-txindex=1", "-debug=pos", "-stakecombinescope=wallet", FAST_STAKING_ARG]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        if self.options.descriptors:
            self.skip_if_no_sqlite()
        else:
            self.skip_if_no_bdb()

    # ----- clock, chain and staking (as in feature_pos_fee_source.py) ---------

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

    @staticmethod
    def pays_to(out, address):
        spk = out["scriptPubKey"]
        return spk.get("address") == address or address in spk.get("addresses", [])

    def fund(self, funder, address, amount):
        """One output of `amount` to `address`; returns its outpoint."""
        txid = funder.sendtoaddress(address, amount)
        tx = funder.gettransaction(txid, False, True)["decoded"]
        for out in tx["vout"]:
            if out["value"] == amount and self.pays_to(out, address):
                return (txid, out["n"])
        raise AssertionError("funding output not found in %s" % txid)

    def fund_p2pk(self, funder, pubkey, amount):
        """One pay-to-pubkey output of `amount` to `pubkey` (hex); returns its outpoint."""
        script = CScript([bytes.fromhex(pubkey), OP_CHECKSIG])
        tx = CTransaction()
        tx.vout.append(CTxOut(int(amount * COIN), script))
        funded = funder.fundrawtransaction(tx.serialize().hex())
        signed = funder.signrawtransactionwithwallet(funded["hex"])
        assert signed["complete"]
        txid = funder.sendrawtransaction(signed["hex"])
        for out in funder.decoderawtransaction(signed["hex"])["vout"]:
            if out["scriptPubKey"]["hex"] == script.hex():
                return (txid, out["n"])
        raise AssertionError("pay-to-pubkey output not found in %s" % txid)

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

        self.log.info("Mining proof-of-work blocks, funding the staking wallet on the way")
        self.mine_pow_to(node, LAST_POW_BLOCK - 200, mine_to)
        s_address, y_address, x_address = w.getnewaddress(), w.getnewaddress(), w.getnewaddress()
        # Switching staking on registers, in a descriptor wallet, the pay-to-pubkey form of the keys handed out so far,
        # so that the wallet sees the pay-to-pubkey output below. Nothing stakes before the last proof-of-work block.
        wid = int(self.wallet_id(node, "mn"))
        assert_equal(node.setstaking(wid), True)
        assert_equal(node.setstaking(wid), False)
        pieces = {self.fund(funder, s_address, PIECE) for _ in range(PIECES)}
        y_coins = {self.fund(funder, y_address, Y_COIN) for _ in range(Y_COINS)}
        x_small = self.fund(funder, x_address, X_SMALL)
        x_p2pk = self.fund_p2pk(funder, w.getaddressinfo(x_address)["pubkey"], X_P2PK)
        x_fee = self.fund(funder, x_address, X_FEE)
        x_big = self.fund(funder, x_address, X_BIG)
        self.generatetoaddress(node, 1, mine_to)
        assert_equal(node.getrawmempool(), [])
        self.mine_pow_to(node, LAST_POW_BLOCK, mine_to)
        # The address covers both forms: listunspent finds the pay-to-pubkey output by the address too.
        x_coins = {(u["txid"], u["vout"]): u for u in w.listunspent(1, 9999999, [x_address])}
        assert_equal(set(x_coins), {x_small, x_p2pk, x_fee, x_big})
        assert_equal(x_coins[x_p2pk]["amount"], X_P2PK)
        assert_equal(node.gettxout(x_p2pk[0], x_p2pk[1])["scriptPubKey"]["type"], "pubkey")
        force_finish_mnsync(node)
        tip_time = node.getblockheader(node.getbestblockhash())["time"]
        self.mocktime = tip_time + STAKE_MIN_AGE + STAKE_CLOCK_STEP
        set_node_times(self.nodes, self.mocktime)

        # ---- T6: the calls -------------------------------------------------------------
        self.log.info("Only this wallet's own valid addresses; the list is per wallet and in order")
        assert_equal(w.liststakingexclusions(), [])
        assert_raises_rpc_error(RPC_INVALID_ADDRESS_OR_KEY, "Invalid DeFCoN address",
                                w.setstakingexclusion, "not-an-address", True)
        assert_raises_rpc_error(RPC_WALLET_ERROR, NOT_OWN, w.setstakingexclusion, mine_to, True)

        self.log.info("Only a pay-to-pubkey-hash address: a BLS address and a script hash never stake")
        # A BLS address is the base58check of the 48-byte key, with no version byte.
        bls_address = byte_to_base58(BLS_KEY[1:], BLS_KEY[0])
        assert_raises_rpc_error(RPC_INVALID_PARAMETER, ONLY_PKH, w.setstakingexclusion, bls_address, True)
        s_pubkey = w.getaddressinfo(s_address)["pubkey"]
        if self.options.descriptors:
            p2sh = node.createmultisig(1, [s_pubkey])["address"]
        else:
            # The wallet's own script hash: IsMine counts it as spendable.
            p2sh = w.addmultisigaddress(1, [s_pubkey])["address"]
            assert_equal(w.getaddressinfo(p2sh)["ismine"], True)
        assert_raises_rpc_error(RPC_INVALID_PARAMETER, ONLY_PKH, w.setstakingexclusion, p2sh, True)
        assert_raises_rpc_error(RPC_INVALID_PARAMETER, ONLY_PKH, w.setstakingexclusion, p2sh, False)
        assert_equal(w.liststakingexclusions(), [])
        assert_equal(w.setstakingexclusion(x_address, True), True)
        assert_equal(w.setstakingexclusion(x_address, True), True)
        assert_equal(w.setstakingexclusion(y_address, True), True)
        assert_equal(w.liststakingexclusions(), sorted([x_address, y_address]))
        assert_equal(w.setstakingexclusion(y_address, False), False)
        assert_equal(w.setstakingexclusion(y_address, False), False)
        assert_equal(w.liststakingexclusions(), [x_address])
        assert_equal(funder.liststakingexclusions(), [])

        self.log.info("A locked wallet can be changed: the setting holds no key")
        node.createwallet(wallet_name="locked", descriptors=self.options.descriptors)
        locked = node.get_wallet_rpc("locked")
        locked_address = locked.getnewaddress()
        locked.encryptwallet("passphrase")
        assert_equal(locked.getwalletinfo()["unlocked_until"], 0)
        assert_equal(locked.setstakingexclusion(locked_address, True), True)
        assert_equal(locked.liststakingexclusions(), [locked_address])
        assert_raises_rpc_error(RPC_WALLET_ERROR, NOT_OWN, locked.setstakingexclusion, x_address, True)
        node.unloadwallet("locked")

        self.log.info("A wallet with private keys disabled is refused, even where it counts a watched address as its own")
        x_pubkey = w.getaddressinfo(x_address)["pubkey"]
        node.createwallet(wallet_name="watch", disable_private_keys=True, descriptors=self.options.descriptors)
        watch = node.get_wallet_rpc("watch")
        if self.options.descriptors:
            imported = watch.importdescriptors([{"desc": descsum_create("pkh(%s)" % x_pubkey), "timestamp": "now"}])
            assert imported[0]["success"], imported
            # A watched descriptor is "mine" here: the ownership check alone would let it through.
            assert_equal(watch.getaddressinfo(x_address)["ismine"], True)
        else:
            watch.importpubkey(x_pubkey, "", False)
            assert_equal(watch.getaddressinfo(x_address)["iswatchonly"], True)
        assert_raises_rpc_error(RPC_WALLET_ERROR, NO_KEYS, watch.setstakingexclusion, x_address, True)
        assert_equal(watch.liststakingexclusions(), [])
        node.unloadwallet("watch")

        if self.options.descriptors:
            self.log.info("A wallet holding only a pk() descriptor can exclude the address of that key")
            node.createwallet(wallet_name="pkonly", blank=True, descriptors=True)
            pkonly = node.get_wallet_rpc("pkonly")
            key = get_generate_key()
            imported = pkonly.importdescriptors([{"desc": descsum_create("pk(%s)" % key.privkey), "timestamp": "now"}])
            assert imported[0]["success"], imported
            # The wallet knows the pay-to-pubkey script only, not the address's own pay-to-pubkey-hash script ...
            assert_equal(pkonly.getaddressinfo(key.p2pkh_addr)["ismine"], False)
            # ... yet it can spend a pay-to-pubkey output, and lists it under that address.
            pk_coin = self.fund_p2pk(funder, key.pubkey, X_P2PK)
            listed = pkonly.listunspent(0, 9999999, [key.p2pkh_addr])
            assert_equal([((u["txid"], u["vout"]), u["spendable"]) for u in listed], [(pk_coin, True)])
            assert_equal(pkonly.setstakingexclusion(key.p2pkh_addr, True), True)
            assert_equal(pkonly.liststakingexclusions(), [key.p2pkh_addr])
            assert_raises_rpc_error(RPC_WALLET_ERROR, NOT_OWN, w.setstakingexclusion, key.p2pkh_addr, True)
            assert_raises_rpc_error(RPC_WALLET_ERROR, NOT_OWN, pkonly.setstakingexclusion, x_address, True)
            node.unloadwallet("pkonly")

        # ---- T7: combineoutputs --------------------------------------------------------
        self.log.info("combineoutputs leaves the excluded address's outputs out")
        preview = w.combineoutputs()
        assert_equal(preview["candidates"], Y_COINS)
        assert_equal(Decimal(str(preview["candidate_amount"])), Y_COINS * Y_COIN)
        assert_equal(w.setstakingexclusion(x_address, False), False)
        preview = w.combineoutputs()
        assert_equal(preview["candidates"], Y_COINS + 2)
        assert_equal(Decimal(str(preview["candidate_amount"])), Y_COINS * Y_COIN + X_SMALL + X_P2PK)
        assert_equal(w.setstakingexclusion(x_address, True), True)

        # ---- T2: still spendable -------------------------------------------------------
        self.log.info("The excluded address's fee coin pays a transaction, the change going back to the address")
        raw = w.createrawtransaction([{"txid": x_fee[0], "vout": x_fee[1]}], {funder.getnewaddress(): SPEND})
        funded = w.fundrawtransaction(raw, {"add_inputs": False, "changeAddress": x_address})
        signed = w.signrawtransactionwithwallet(funded["hex"])
        assert signed["complete"]
        spend = w.decoderawtransaction(signed["hex"])
        assert_equal([self.outpoint(vin) for vin in spend["vin"]], [x_fee])
        spend_txid = w.sendrawtransaction(signed["hex"])
        change = next((spend_txid, out["n"]) for out in spend["vout"] if self.pays_to(out, x_address))

        # ---- T1: never a kernel, never combined ----------------------------------------
        self.log.info("Several staked blocks: no output of the excluded address is a kernel or combined")
        x_outpoints = {x_small, x_p2pk, x_fee, x_big, change}

        def combining_wins(blocks):
            return sum(1 for b in blocks if len(b["tx"][1]["vin"]) > 1)

        def done(blocks):
            return (combining_wins(blocks) >= 1 and len(blocks) >= 3
                    and w.gettransaction(spend_txid)["confirmations"] >= 1)

        phase_start = node.getblockcount()
        self.stake_until(node, "mn", done, max_blocks=6)

        # ---- T3: a restart -------------------------------------------------------------
        # The minter can still finish a block from its earlier copy after staking is switched off, later than the
        # height looked settled. After a restart nothing stakes until it is switched on, so from here the chain stands
        # still: the blocks up to the tip are the whole phase, and the weights below are measured on one chain.
        self.log.info("The exclusion survives a restart, after which nothing stakes")
        self.restart_node(0)
        if "mn" not in node.listwallets():
            node.loadwallet("mn")
        w = node.get_wallet_rpc("mn")
        force_finish_mnsync(node)
        assert_equal(w.liststakingexclusions(), [x_address])
        assert_equal(self.staking_info(node, "mn")["staking"], False)
        height = node.getblockcount()

        self.log.info("Every block of the phase: no output of the excluded address is a kernel or combined")
        blocks = [node.getblock(node.getblockhash(h), 2) for h in range(phase_start + 1, height + 1)]
        assert len(blocks) >= 3
        combined = set()
        for block in blocks:
            assert_equal(block["flags"], "proof-of-stake")
            ins = [self.outpoint(vin) for vin in block["tx"][1]["vin"]]
            assert ins[0] in pieces or ins[0] in y_coins, "block %d staked %s" % (block["height"], ins[0])
            for coin in ins:
                assert coin not in x_outpoints, "block %d spent %s of the excluded address" % (block["height"], coin)
            combined.update(ins[1:])
        # Combining was at work, and reached Y's outputs, which are larger than X's small two.
        assert combined & y_coins, "no win combined an output of the other address"

        # ---- T5, T8: getstakinginfo ----------------------------------------------------
        self.log.info("getstakinginfo reports the excluded value, pay-to-pubkey included, and gives it no weight")
        x_coins = w.listunspent(0, 9999999, [x_address])
        assert_equal({(u["txid"], u["vout"]) for u in x_coins}, {x_small, x_p2pk, x_big, change})
        assert all(u["spendable"] for u in x_coins)
        x_total = sum(u["amount"] for u in x_coins)
        mature = [u for u in x_coins if u["confirmations"] >= KERNEL_DEPTH]
        assert_equal({(u["txid"], u["vout"]) for u in mature}, {x_small, x_p2pk, x_big})
        x_weight = int(sum(u["amount"] for u in mature) * SATS)
        excluded = self.staking_info(node, "mn")
        assert_equal(Decimal(str(excluded["excluded"]["staking_exclusion"])), x_total)
        assert_equal(w.setstakingexclusion(x_address, False), False)
        included = self.staking_info(node, "mn")
        assert "staking_exclusion" not in included.get("excluded", {})
        assert_equal(included["weight"] - excluded["weight"], x_weight)
        assert_equal(w.setstakingexclusion(x_address, True), True)
        assert_equal(self.staking_info(node, "mn")["weight"], excluded["weight"])
        assert_equal(node.getblockcount(), height)

        # ---- T4: cleared, it stakes ----------------------------------------------------
        self.log.info("Cleared, the address stakes again")
        assert_equal(w.setstakingexclusion(x_address, False), False)
        assert_equal(w.liststakingexclusions(), [])
        assert_equal(self.staking_info(node, "mn")["weight"], excluded["weight"] + x_weight)
        others = [{"txid": u["txid"], "vout": u["vout"]} for u in w.listunspent()
                  if (u["txid"], u["vout"]) not in x_outpoints]
        assert others
        assert w.lockunspent(False, others)
        # X's mature outputs are all that can stake now
        assert_equal(self.staking_info(node, "mn")["weight"], x_weight)
        blocks = self.stake_until(node, "mn", lambda b: len(b) >= 1, max_blocks=2)
        for block in blocks:
            kernel = self.outpoint(block["tx"][1]["vin"][0])
            assert kernel in {x_small, x_p2pk, x_big}, "block %d staked %s" % (block["height"], kernel)
        assert w.lockunspent(True)


if __name__ == "__main__":
    PosStakingExclusionTest().main()
