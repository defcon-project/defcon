#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""getblock at verbosity 3: the output each input of a block spends (prevout).

One node with -txindex mines to lastPowBlock and then stakes. In each block looked at,
every input's prevout is held to what getrawtransaction and getblock say of the
transaction whose output it spends: the output's value and script, the height of the
block that holds that transaction, and whether it is that block's coinbase (generated)
or a proof-of-stake block's coinstake (coinstake):

  1  A proof-of-work block with a transaction that spends a coinbase output, one that
     spends, in the same block, that transaction's output, and one that spends two
     coinbase outputs (its prevouts in the order of its inputs).
  2  The first staked block: its coinstake's inputs.
  3  Once a coinstake output is mature, the staked block whose transaction spends it.

In each block, the genesis too, verbosity 3 without its prevouts decodes to what
verbosity 2 decodes to; verbosity 2 has none, nor has a coinbase input; a verbosity
above 3 decodes to what verbosity 3 does.

What it does not show: a block whose undo data cannot be read (one stored and never
connected, or one whose undo file is gone), where the prevout is left out, as the help
says; rpc_blockchain.py checks the latter. A pruned block is not served at any
verbosity: getblock fails with "Block not available (pruned data)".
"""

import time
from decimal import Decimal

from test_framework.blocktools import COINBASE_MATURITY
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_greater_than,
    force_finish_mnsync,
    set_node_times,
)

LAST_POW_BLOCK = 5000          # chainparams.cpp, CRegTestParams
STAKE_MIN_AGE = 10 * 60
FEE = Decimal("0.001")
# Where InstantSend block filtering is on, the miner holds back a transaction no quorum
# locked until it is WAIT_FOR_ISLOCK_TIMEOUT (120 s) old; it is off here (the default
# sporks of regtest), and the clock steps past that age anyway, with a margin.
TX_AGE = 130

POW_CHUNK = 500
POW_CHUNK_CLOCK_STEP = 100
STAKE_CLOCK_STEP = 64
STAKE_CLOCK_SLEEP = 1
STAKE_TIMEOUT = 180


class GetBlockPrevoutTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True
        # -stakingpollms: the staking thread looks again after 250 ms, not 2.5 s (regtest and devnet only;
        # src/pos/stakingpace.h)
        self.extra_args = [["-staking=1", "-txindex=1", "-stakingpollms=250"]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        if self.options.descriptors:
            self.skip_if_no_sqlite()
        else:
            self.skip_if_no_bdb()

    # ---- the clock and the staker -------------------------------------------

    def advance_clock(self, seconds):
        self.mocktime += seconds
        set_node_times(self.nodes, self.mocktime)

    def settled_height(self, quiet=4, timeout=90):
        """The block count once it has stopped moving: with staking switched off at most one more attempt lands."""
        node = self.nodes[0]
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

    def stake_to(self, height):
        """Stake until the chain holds `height`, then switch staking off; the settled height."""
        node = self.nodes[0]
        wallet_id = int(next(iter(node.liststakingwallets())))
        assert_equal(node.setstaking(wallet_id), True)
        self.wait_until(lambda: node.getstakinginfo()[str(wallet_id)]["minter_running"], timeout=30)
        last_progress = deadline = None
        while node.getblockcount() < height:
            now = node.getblockcount()
            if now != last_progress:
                last_progress = now
                deadline = time.time() + STAKE_TIMEOUT * self.options.timeout_factor
            assert time.time() < deadline, "no block above %d in %d s" % (now, STAKE_TIMEOUT)
            self.advance_clock(STAKE_CLOCK_STEP)
            poll_until = time.time() + STAKE_CLOCK_SLEEP
            while time.time() < poll_until and node.getblockcount() < height:
                time.sleep(0.2)
        assert_equal(node.setstaking(wallet_id), False)
        return self.settled_height()

    # ---- transactions -------------------------------------------------------

    def spend(self, inputs, value):
        """Send the outputs (txid, n) of inputs, worth value, less the fee, to a new address of the wallet; the
        spending transaction's id."""
        node = self.nodes[0]
        raw = node.createrawtransaction([{"txid": txid, "vout": n} for txid, n in inputs],
                                        {node.getnewaddress(): value - FEE})
        signed = node.signrawtransactionwithwallet(raw)
        assert_equal(signed["complete"], True)
        return node.sendrawtransaction(signed["hex"])

    def block_spending(self, txid, n, start):
        """The hash of the block from `start` on whose transaction spends the output n of txid, or None."""
        node = self.nodes[0]
        for height in range(start, node.getblockcount() + 1):
            block = node.getblock(node.getblockhash(height), 2)
            for tx in block["tx"]:
                if any(vin.get("txid") == txid and vin.get("vout") == n for vin in tx["vin"]):
                    return block["hash"]
        return None

    # ---- the answer, worked out without the prevouts ------------------------

    def check_block(self, blockhash):
        """Holds every prevout of the block to the transaction it spends from; (spending txid, prevout), in order."""
        node = self.nodes[0]
        verbose = node.getblock(blockhash, 2)
        with_prevouts = node.getblock(blockhash, 3)
        assert_equal(node.getblock(blockhash, 4), with_prevouts)
        prevouts = []
        assert_equal(len(with_prevouts["tx"]), len(verbose["tx"]))
        for tx2, tx3 in zip(verbose["tx"], with_prevouts["tx"]):
            assert_equal(len(tx3["vin"]), len(tx2["vin"]))
            for vin2, vin3 in zip(tx2["vin"], tx3["vin"]):
                assert "prevout" not in vin2
                if "coinbase" in vin3:
                    assert "prevout" not in vin3
                    continue
                prevout = vin3.pop("prevout")
                source = node.getrawtransaction(vin3["txid"], True)
                out = source["vout"][vin3["vout"]]
                source_block = node.getblock(source["blockhash"], 1)
                position = source_block["tx"].index(vin3["txid"])
                expected = {
                    "generated": position == 0,
                    "coinstake": source_block["flags"] == "proof-of-stake" and position == 1,
                    "height": source_block["height"],
                    "value": out["value"],
                    "valueSat": out["valueSat"],
                    "scriptPubKey": out["scriptPubKey"],
                }
                assert_equal(prevout, expected)
                prevouts.append((tx3["txid"], prevout))
        # with the prevouts taken out, nothing else differs
        assert_equal(with_prevouts, verbose)
        return prevouts

    def run_test(self):
        node = self.nodes[0]
        if self.mocktime == 0:
            self.mocktime = node.getblockheader(node.getbestblockhash())["time"]
            set_node_times(self.nodes, self.mocktime)
        address = node.getnewaddress()

        self.log.info("The genesis block: no prevout, verbosity 3 is verbosity 2")
        assert_equal(self.check_block(node.getblockhash(0)), [])

        self.log.info("A proof-of-work block spending a coinbase output, that spend's output in the same block, "
                      "and two coinbase outputs in one transaction")
        self.generatetoaddress(node, COINBASE_MATURITY + 5, address, sync_fun=self.no_op)
        paid = []
        for height in (1, 2, 3):
            coinbase = node.getblock(node.getblockhash(height), 2)["tx"][0]
            out = next(out for out in coinbase["vout"] if out["scriptPubKey"].get("address") == address)
            paid.append((coinbase["txid"], out["n"], out["value"]))
        first = self.spend([paid[0][:2]], paid[0][2])
        second = self.spend([(first, 0)], paid[0][2] - FEE)
        both = self.spend([paid[1][:2], paid[2][:2]], paid[1][2] + paid[2][2])
        self.advance_clock(TX_AGE)
        spends = self.generatetoaddress(node, 1, address, sync_fun=self.no_op)[0]
        assert all(txid in node.getblock(spends)["tx"] for txid in (first, second, both))
        height = node.getblockcount()
        kind = {}
        for txid, p in self.check_block(spends):
            kind.setdefault(txid, []).append((p["generated"], p["coinstake"], p["height"]))
        assert_equal(kind, {first: [(True, False, 1)], second: [(False, False, height)],
                            both: [(True, False, 2), (True, False, 3)]})

        self.log.info("Mining to lastPowBlock (%d)", LAST_POW_BLOCK)
        while node.getblockcount() < LAST_POW_BLOCK:
            todo = min(POW_CHUNK, LAST_POW_BLOCK - node.getblockcount())
            self.advance_clock(POW_CHUNK_CLOCK_STEP)
            self.generatetoaddress(node, todo, address, sync_fun=self.no_op)
        assert_equal(node.getblockcount(), LAST_POW_BLOCK)

        force_finish_mnsync(node)
        tip_time = node.getblockheader(node.getbestblockhash())["time"]
        self.mocktime = tip_time + STAKE_MIN_AGE + STAKE_CLOCK_STEP
        set_node_times(self.nodes, self.mocktime)

        self.log.info("The first staked block: its coinstake's inputs")
        self.stake_to(LAST_POW_BLOCK + 1)
        staked = node.getblockhash(LAST_POW_BLOCK + 1)
        block = node.getblock(staked, 2)
        assert_equal(block["flags"], "proof-of-stake")
        coinstake = block["tx"][1]
        prevouts = self.check_block(staked)
        stake_inputs = [p for txid, p in prevouts if txid == coinstake["txid"]]
        assert_greater_than(len(stake_inputs), 0)
        assert_equal(len(stake_inputs), len(coinstake["vin"]))
        assert all(p["height"] <= LAST_POW_BLOCK and not p["coinstake"] for p in stake_inputs)

        self.log.info("Staking until the first coinstake's output is mature, and spending it")
        # The output can be spent from the block after LAST_POW_BLOCK + COINBASE_MATURITY on, and staked from two blocks
        # later (pos/kernel.cpp); stake_to has switched the staker off, so nothing spends it before this transaction.
        self.stake_to(LAST_POW_BLOCK + COINBASE_MATURITY)
        reward = coinstake["vout"][1]
        self.spend([(coinstake["txid"], 1)], reward["value"])
        self.advance_clock(TX_AGE)
        spender = None
        for _ in range(3):
            self.stake_to(node.getblockcount() + 1)
            spender = self.block_spending(coinstake["txid"], 1, LAST_POW_BLOCK + 2)
            if spender is not None:
                break
        assert spender is not None, "no block spends the first coinstake's output"
        spent = [p for _, p in self.check_block(spender) if p["coinstake"]]
        assert_equal([(p["generated"], p["height"], p["valueSat"]) for p in spent],
                     [(False, LAST_POW_BLOCK + 1, reward["valueSat"])])


if __name__ == '__main__':
    GetBlockPrevoutTest().main()
