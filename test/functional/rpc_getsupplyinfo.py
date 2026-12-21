#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""getsupplyinfo: the coin supply and the masternode collaterals in it.

Two nodes: node 0 mines and stakes, with -coinstatsindex (its supply comes from the index)
and -txindex (this test reads the outputs a block spends); node 1 is the network's one
masternode and has no coinstatsindex (its supply comes from reading every unspent output). At each
step both answer for the same block, and each answer is held to what the test works out
on its own:

  the supply       gettxoutsetinfo with the index switched off, on the same node; and, from
                   one block to the next, what the block's transactions created: their
                   spendable outputs less the outputs they spend
  the collaterals  protx list registered, and the collateral output of each (gettxout)
  unspendable      the genesis block's coinbase, and the one output this test burns

  1  Proof-of-work blocks: at the start, the next block, and the last proof-of-work block,
     after a transaction with an OP_RETURN output that carries an amount.
  2  Staked blocks: two plain ones.
  3  The masternode revoked: banned, still registered, its collateral still counted.
  4  The collateral spent: no masternode is left.
  5  The index's supply of each of these blocks is what reading the outputs gave when the
     block was the tip.

What it does not show: a Compute masternode (its row is there with a count of 0), and the
answer while the index is still syncing (an error, as gettxoutsetinfo's).
"""

import time
from decimal import Decimal

from test_framework.messages import COIN, CTransaction, CTxOut
from test_framework.script import CScript, OP_RETURN
from test_framework.test_framework import DashTestFramework
from test_framework.util import (
    assert_equal,
    assert_greater_than,
    assert_raises_rpc_error,
    force_finish_mnsync,
    set_node_times,
)

LAST_POW_BLOCK = 5000          # chainparams.cpp, CRegTestParams
STAKE_MIN_AGE = 10 * 60
MASTERNODE_COLLATERAL = 1000   # regularMnCollateral, CRegTestParams
COMPUTE_COLLATERAL = 4000      # computeMnCollateral, CRegTestParams
BURN = Decimal("12.5")
FUND_AT = 4700                 # the proof-of-work part's two transactions go in well before its end
NOT_IN_THIS_RUN = 6000000
NEVER = 2**31 - 1

MINE_CHUNK = 200
SYNC_TIMEOUT = 300
STAKE_CLOCK_STEP = 8
LAST_BLOCK_CLOCK_STEP = 2
STAKE_CLOCK_SLEEP = 2
STAKE_TIMEOUT = 180
TX_AGE = 130                   # WAIT_FOR_ISLOCK_TIMEOUT (120 s) plus a margin: no quorum exists to lock a transaction


def sat(value):
    return int(Decimal(value) * COIN)


class GetSupplyInfoTest(DashTestFramework):
    def set_test_params(self):
        # A registered collateral may not be spent for 8064 blocks, which no test chain reaches (as in
        # feature_dip3_deterministicmns.py): two blocks here, so the last step can spend it.
        rules = ["-testactivationheight=v20@%d" % NOT_IN_THIS_RUN,
                 "-testactivationheight=mn_rr@%d" % NEVER,
                 "-minstaticcollateral=2",
                 "-peertimeout=999999999"]
        self.set_dash_test_params(2, 1, extra_args=[
            rules + ["-staking=1", "-txindex=1", "-coinstatsindex=1"],
            rules + ["-staking=0"],
        ])

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    # ---- the clock and the staker (as in rpc_getblockreward.py) --------------

    def advance_clock(self, seconds):
        self.mocktime += seconds
        set_node_times(self.nodes, self.mocktime)

    def wallet_id(self, node, name, timeout=30):
        # the minter adds a newly loaded wallet on its next round
        deadline = time.time() + timeout * self.options.timeout_factor
        while True:
            for wid, entry in node.liststakingwallets().items():
                if entry["name"] == name:
                    return int(wid)
            assert time.time() < deadline, "wallet %r is not a staking wallet: %s" % (name, node.liststakingwallets())
            time.sleep(0.5)

    def settled_height(self, node, quiet=4, timeout=90):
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

    def stake_exactly_to(self, node, wallet, height):
        """Stake with one wallet until the chain holds `height`, then switch it off and prove not one more arrived."""
        wid = self.wallet_id(node, wallet)
        assert_equal(node.setstaking(wid), True)
        self.wait_until(lambda: node.getstakinginfo()[str(wid)]["minter_running"], timeout=30)
        last_progress = deadline = None
        while node.getblockcount() < height:
            now = node.getblockcount()
            step = STAKE_CLOCK_STEP if height - now > 1 else LAST_BLOCK_CLOCK_STEP
            budget = STAKE_TIMEOUT * self.options.timeout_factor * (STAKE_CLOCK_STEP // step)
            if now != last_progress:
                last_progress = now
                deadline = time.time() + budget
            assert time.time() < deadline, "no block above %d in %d s" % (now, budget)
            self.advance_clock(step)
            poll_until = time.time() + STAKE_CLOCK_SLEEP
            while time.time() < poll_until and node.getblockcount() < height:
                time.sleep(0.2)
        assert_equal(node.setstaking(wid), False)
        assert_equal(self.settled_height(node), height)
        return node.getblockhash(height)

    # ---- the answer, worked out without getsupplyinfo ------------------------

    def created(self, node, block_hash):
        """What a block adds to the unspent outputs: its transactions' spendable outputs less the outputs they spend."""
        total = 0
        for tx in node.getblock(block_hash, 2)["tx"]:
            for out in tx["vout"]:
                # an output whose script starts with OP_RETURN is never an unspent output
                if not out["scriptPubKey"]["hex"].startswith("6a"):
                    total += sat(out["value"])
            for spent in tx["vin"]:
                if "coinbase" not in spent:
                    total -= sat(node.getrawtransaction(spent["txid"], True)["vout"][spent["vout"]]["value"])
        return total

    def expect(self, height, what, got, expected):
        assert got == expected, "height %d, %s: getsupplyinfo gives %r, expected %r" % (height, what, got, expected)

    def check(self, masternodes, burned, previous=None):
        """Both nodes' answers for the tip; `previous` is node 0's answer for the tip's parent, where that was checked."""
        staker, masternode = self.nodes
        self.sync_blocks(self.nodes, timeout=SYNC_TIMEOUT)
        height, tip = staker.getblockcount(), staker.getbestblockhash()
        for node in self.nodes:
            answer = node.getsupplyinfo()
            self.expect(height, "block", (answer["height"], answer["bestblock"]), (height, tip))
            # the supply: every unspent output read, with the index switched off
            scan = node.gettxoutsetinfo("none", None, False)
            assert_equal(scan["bestblock"], tip)
            self.expect(height, "total_supply", answer["total_supply"], sat(scan["total_amount"]))
            # the collaterals: the registered masternodes' collateral outputs, which are unspent
            listed = node.protx("list", "registered", True)
            assert_equal(len(listed), masternodes)
            held = sum(sat(node.gettxout(mn["collateralHash"], mn["collateralIndex"], False)["value"]) for mn in listed)
            assert_equal(held, masternodes * sat(MASTERNODE_COLLATERAL))
            self.expect(height, "masternode_collateral", answer["masternode_collateral"], {
                "count": masternodes,
                "amount": held,
                "types": [
                    {"type": "Regular", "collateral": sat(MASTERNODE_COLLATERAL), "count": masternodes, "amount": held},
                    {"type": "Compute", "collateral": sat(COMPUTE_COLLATERAL), "count": 0, "amount": 0},
                ],
            })
            # unspendable: only the index knows it; without the index the field is not there at all
            if node is staker:
                self.expect(height, "unspendable", answer["unspendable"],
                            {"genesis_block": self.genesis, "scripts": sat(burned)})
            else:
                assert "unspendable" not in answer, "height %d: unspendable without the index: %r" % (height, answer)
        answer = staker.getsupplyinfo()
        if previous is not None:
            assert_equal(previous["height"], height - 1)
            self.expect(height, "the supply the block added", answer["total_supply"] - previous["total_supply"],
                        self.created(staker, tip))
        self.read_through.append((height, sat(masternode.gettxoutsetinfo("none", None, False)["total_amount"])))
        return answer

    def burn(self, node, amount):
        """A transaction with an OP_RETURN output that carries an amount: provably unspendable."""
        tx = CTransaction()
        tx.vout = [CTxOut(sat(amount), CScript([OP_RETURN, b"getsupplyinfo"]))]
        signed = node.signrawtransactionwithwallet(node.fundrawtransaction(tx.serialize().hex())["hex"])
        assert signed["complete"]
        return node.sendrawtransaction(signed["hex"])

    # ---- the test -----------------------------------------------------------

    def run_test(self):
        staker, masternode = self.nodes
        mn = self.mninfo[0]
        assert_equal(mn.node.index, masternode.index)
        self.wait_for_sporks_same()
        for node in self.nodes:
            force_finish_mnsync(node)
        self.read_through = []
        self.genesis = sum(sat(out["value"]) for out in staker.getblock(staker.getblockhash(0), 2)["tx"][0]["vout"])
        registered = staker.protx("list", "registered", True)
        assert_equal([entry["proTxHash"] for entry in registered], [mn.proTxHash])
        collateral = {"txid": registered[0]["collateralHash"], "vout": registered[0]["collateralIndex"]}
        # the collateral must not be staked
        for utxo in staker.listunspent(0):
            if utxo["amount"] == MASTERNODE_COLLATERAL:
                staker.lockunspent(False, [{"txid": utxo["txid"], "vout": utxo["vout"]}])

        self.log.info("Proof-of-work blocks: the start and the next block")
        first = self.check(masternodes=1, burned=0)
        self.bump_mocktime(1)
        self.generate(staker, 1, sync_fun=lambda: self.sync_blocks(self.nodes, timeout=SYNC_TIMEOUT))
        self.check(masternodes=1, burned=0, previous=first)

        self.log.info("Proof of work up to %d, with an OP_RETURN output of %s on the way", LAST_POW_BLOCK, BURN)
        # its output pays the revoke's fee below: protx revoke takes the fee from the one address it is given
        fee_source = staker.getnewaddress()
        sent = None
        while staker.getblockcount() < LAST_POW_BLOCK:
            if sent is None and staker.getblockcount() >= FUND_AT:
                sent = [self.burn(staker, BURN), staker.sendtoaddress(fee_source, 1)]
                # the miner takes a transaction no quorum locked only once it is TX_AGE old
                self.bump_mocktime(TX_AGE)
            step = min(MINE_CHUNK, LAST_POW_BLOCK - staker.getblockcount())
            self.bump_mocktime(max(1, step // 5))
            self.generate(staker, step, sync_fun=lambda: self.sync_blocks(self.nodes, timeout=SYNC_TIMEOUT))
        for txid in sent:
            assert_greater_than(staker.gettransaction(txid)["confirmations"], 0)
        # the fee source must not be staked: locked until the revoke spends it
        fee_utxo = [{"txid": utxo["txid"], "vout": utxo["vout"]}
                    for utxo in staker.listunspent(1, 9999999, [fee_source])]
        assert_equal(len(fee_utxo), 1)
        staker.lockunspent(False, fee_utxo)
        previous = self.check(masternodes=1, burned=BURN)
        assert_greater_than(previous["total_supply"], first["total_supply"])

        for node in self.nodes:
            force_finish_mnsync(node)
        target = staker.getblockheader(staker.getbestblockhash())["time"] + STAKE_MIN_AGE + STAKE_CLOCK_STEP
        while self.mocktime < target:
            self.mocktime = min(target, self.mocktime + 120)
            set_node_times(self.nodes, self.mocktime)
            time.sleep(0.2)

        self.log.info("Staked blocks")
        for height in (LAST_POW_BLOCK + 1, LAST_POW_BLOCK + 2):
            staked = self.stake_exactly_to(staker, self.default_wallet_name, height)
            assert_equal(staker.getblockreward(staked)["flags"], "proof-of-stake")
            previous = self.check(masternodes=1, burned=BURN, previous=previous)

        self.log.info("The masternode revoked: banned, still registered, its collateral still counted")
        staker.lockunspent(True, fee_utxo)
        revoke = staker.protx("revoke", mn.proTxHash, mn.keyOperator, 1, fee_source)
        self.advance_clock(TX_AGE)
        self.stake_exactly_to(staker, self.default_wallet_name, LAST_POW_BLOCK + 3)
        assert revoke in staker.getblock(staker.getbestblockhash())["tx"]
        assert_equal(staker.protx("list", "valid"), [])
        previous = self.check(masternodes=1, burned=BURN, previous=previous)

        self.log.info("The collateral spent: no masternode is left")
        staker.lockunspent(True, [collateral])
        raw = staker.createrawtransaction([collateral], {staker.getnewaddress(): MASTERNODE_COLLATERAL - Decimal("0.001")})
        signed = staker.signrawtransactionwithwallet(raw)
        assert signed["complete"]
        spend = staker.sendrawtransaction(signed["hex"])
        self.advance_clock(TX_AGE)
        self.stake_exactly_to(staker, self.default_wallet_name, LAST_POW_BLOCK + 4)
        assert spend in staker.getblock(staker.getbestblockhash())["tx"]
        self.check(masternodes=0, burned=BURN, previous=previous)

        self.log.info("The index's supply of each of these blocks is what reading the outputs gave")
        assert_equal(len(self.read_through), 7)
        for height, total in self.read_through:
            assert_equal(sat(staker.gettxoutsetinfo("none", height)["total_amount"]), total)

        self.log.info("The call takes no argument")
        assert_raises_rpc_error(-1, "getsupplyinfo", staker.getsupplyinfo, 1)


if __name__ == '__main__':
    GetSupplyInfoTest().main()
