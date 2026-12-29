#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""getblockreward: how a block paid out its reward.

Two nodes: node 0 mines and stakes (with -txindex, which masternode payments needs for
the fees and this test for the spent outputs), node 1 is the network's one masternode.
Every answer is held to what the test works out on its own from getblock,
getrawtransaction and masternode payments:

  1  Proof-of-work blocks: before the masternode is registered (no masternode entry, the
     miner gets the whole coinbase), the block that registers it (fees), and later ones
     (the masternode's payment, the miner the rest).
  2  Staked blocks: the staker's inputs and outputs, a block with a transaction beside the
     coinstake (its fee), and a coinstake split into several outputs (a wallet whose one
     output is above the split threshold).
  3  A staked block with no payable masternode, once the masternode is revoked: no
     masternode entry.
  4  A block taken off the chain by invalidateblock still answers the same.
  5  The errors: genesis, a height above the tip, a negative height, an unknown hash.

Beside the answers for two of the staked blocks, what getblockstats says of them: by how much they changed
the number of unspent outputs, and the average size of their ordinary transactions.

What it does not show: a platform transfer (its fee comes from its payload, as in
getblockstats), the platform share of the masternode payment (mn_rr is pushed out of
reach), and a stored block that was never connected (it has no undo data; the error is
getblockstats').
"""

import time
from decimal import Decimal

from test_framework.address import key_to_p2pkh
from test_framework.messages import COIN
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
MASTERNODE_COLLATERAL = 1000
SPLIT_STAKE = Decimal("70000")  # above the split threshold, three stake targets (feature_pos_stake_combine.py)
FUND_SPLIT_AT = 4700           # the split wallet's output is deep enough to stake by the end of proof of work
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


class GetBlockRewardTest(DashTestFramework):
    def set_test_params(self):
        rules = ["-testactivationheight=v20@%d" % NOT_IN_THIS_RUN,
                 "-testactivationheight=mn_rr@%d" % NEVER,
                 "-peertimeout=999999999"]
        self.set_dash_test_params(2, 1, extra_args=[
            rules + ["-staking=1", "-txindex=1"],
            rules + ["-staking=0"],
        ])

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    # ---- the clock and the staker -------------------------------------------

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

    # ---- the answer, worked out without getblockreward ----------------------

    def spent_output(self, node, txid, n):
        return node.getrawtransaction(txid, True)["vout"][n]

    def address_of(self, script_pub_key):
        """The address getblockreward gives a script: a pay-to-pubkey script, which the decoded script leaves
        without one, gets its key's; a script with no address an empty one."""
        if "address" in script_pub_key:
            return script_pub_key["address"]
        hex_script = script_pub_key["hex"]
        for push in ("21", "41"):
            length = int(push, 16)
            if hex_script.startswith(push) and hex_script.endswith("ac") and len(hex_script) == 2 * (length + 2):
                return key_to_p2pkh(hex_script[2:-2])
        return ""

    def output(self, out):
        return {"address": self.address_of(out["scriptPubKey"]), "script": out["scriptPubKey"]["hex"],
                "amount": sat(out["value"])}

    def expected(self, node, height):
        blockhash = node.getblockhash(height)
        block = node.getblock(blockhash, 2)
        staked = block["flags"] == "proof-of-stake"
        fees = 0
        for tx in block["tx"][2 if staked else 1:]:
            spent = sum(sat(self.spent_output(node, vin["txid"], vin["vout"])["value"]) for vin in tx["vin"])
            fees += spent - sum(sat(out["value"]) for out in tx["vout"])
        [payments] = node.masternode("payments", blockhash)
        answer = {"height": height, "blockhash": blockhash, "flags": block["flags"],
                  "subsidy": node.getblockstats(height, ["subsidy"])["subsidy"], "fees": fees}
        if staked:
            coinstake = block["tx"][1]
            assert_equal(coinstake["vout"][0]["value"], 0)
            inputs = []
            for vin in coinstake["vin"]:
                inputs.append({"txid": vin["txid"], "vout": vin["vout"],
                               **self.output(self.spent_output(node, vin["txid"], vin["vout"]))})
            outputs = [self.output(out) for out in coinstake["vout"][1:]]
            stake = sum(i["amount"] for i in inputs)
            answer["staker"] = {"address": inputs[0]["address"], "stake": stake, "inputs": inputs, "outputs": outputs,
                                "reward": sum(o["amount"] for o in outputs) - stake}
        else:
            coinbase = sum(sat(out["value"]) for out in block["tx"][0]["vout"])
            answer["miner"] = {"reward": coinbase - payments["amount"]}
        if payments["masternodes"]:
            [answer["masternode"]] = payments["masternodes"]
        assert_equal(payments["amount"], answer["masternode"]["amount"] if "masternode" in answer else 0)
        return answer

    def check(self, node, height):
        answer = node.getblockreward(height)
        expected = self.expected(node, height)
        # key by key, so that a failure names the part that differs
        for key in sorted(set(answer) | set(expected)):
            if answer.get(key) != expected.get(key):
                raise AssertionError("height %d, %s: getblockreward gives %r, expected %r" % (
                    height, key, answer.get(key), expected.get(key)))
        assert_equal(node.getblockreward(answer["blockhash"]), answer)
        return answer

    def check_stats(self, node, height, unspent_before):
        """The tip is at `height`, and the chain had so many unspent outputs before that block. Returns how many outputs with data only it has."""
        stats = node.getblockstats(height)
        ordinary = node.getblock(node.getblockhash(height), 2)["tx"][2:]
        assert_equal(stats["utxo_increase_actual"], node.gettxoutsetinfo("none")["txouts"] - unspent_before)
        # an output with data only is no unspent one; each statistic is the same when it is asked for alone
        data = [out for tx in node.getblock(node.getblockhash(height), 2)["tx"] for out in tx["vout"] if out["scriptPubKey"]["type"] == "nulldata"]
        assert_equal(stats["utxo_increase"] - stats["utxo_increase_actual"], len(data))
        # value, length of the script and the script, and what the index needs for each
        assert_equal(stats["utxo_size_inc"] - stats["utxo_size_inc_actual"], sum(8 + 1 + len(out["scriptPubKey"]["hex"]) // 2 + 41 for out in data))
        for name in ("utxo_increase", "utxo_increase_actual", "utxo_size_inc", "utxo_size_inc_actual"):
            assert_equal(node.getblockstats(height, [name]), {name: stats[name]})
        assert_equal(stats["avgtxsize"], sum(tx["size"] for tx in ordinary) // len(ordinary) if ordinary else 0)
        return len(data)

    # ---- the test -----------------------------------------------------------

    def run_test(self):
        staker, masternode = self.nodes
        mn = self.mninfo[0]
        assert_equal(mn.node.index, masternode.index)
        self.wait_for_sporks_same()
        for node in self.nodes:
            force_finish_mnsync(node)
        # the collateral must not be staked
        for utxo in staker.listunspent(0):
            if utxo["amount"] == MASTERNODE_COLLATERAL:
                staker.lockunspent(False, [{"txid": utxo["txid"], "vout": utxo["vout"]}])

        self.log.info("Proof of work up to %d, with a wallet holding one output of %s", LAST_POW_BLOCK, SPLIT_STAKE)
        staker.createwallet(wallet_name="split")
        split = staker.get_wallet_rpc("split")
        main = staker.get_wallet_rpc(self.default_wallet_name)
        funded = False
        while staker.getblockcount() < LAST_POW_BLOCK:
            if not funded and staker.getblockcount() >= FUND_SPLIT_AT:
                split_stake = main.sendtoaddress(split.getnewaddress(), SPLIT_STAKE)
                funded = True
                # the miner takes a transaction no quorum locked only once it is TX_AGE old
                self.bump_mocktime(TX_AGE)
            step = min(MINE_CHUNK, LAST_POW_BLOCK - staker.getblockcount())
            self.bump_mocktime(max(1, step // 5))
            self.generate(staker, step, sync_fun=lambda: self.sync_blocks(self.nodes, timeout=SYNC_TIMEOUT))
        assert_equal(split.getbalance(), SPLIT_STAKE)

        self.log.info("Proof-of-work blocks: before the masternode, the block registering it, and after it")
        registered_at = staker.getblockheader(staker.getrawtransaction(mn.proTxHash, True)["blockhash"])["height"]
        seen = []
        for height in (1, registered_at - 1, registered_at, registered_at + 1, LAST_POW_BLOCK):
            seen.append(self.check(staker, height))
        assert all(answer["flags"] == "proof-of-work" and "staker" not in answer for answer in seen)
        assert "masternode" not in seen[0] and seen[0]["miner"]["reward"] > 0
        assert_greater_than(seen[2]["fees"], 0)
        paid = seen[-1]["masternode"]
        assert_equal(paid["proTxHash"], mn.proTxHash)
        assert_greater_than(paid["amount"], 0)
        assert_greater_than(seen[-1]["miner"]["reward"], 0)

        for node in self.nodes:
            force_finish_mnsync(node)
        target = staker.getblockheader(staker.getbestblockhash())["time"] + STAKE_MIN_AGE + STAKE_CLOCK_STEP
        while self.mocktime < target:
            self.mocktime = min(target, self.mocktime + 120)
            set_node_times(self.nodes, self.mocktime)
            time.sleep(0.2)

        self.log.info("Staked blocks: the staker's inputs and outputs, and the masternode's payment")
        self.stake_exactly_to(staker, self.default_wallet_name, LAST_POW_BLOCK + 2)
        for height in (LAST_POW_BLOCK + 1, LAST_POW_BLOCK + 2):
            answer = self.check(staker, height)
            assert_equal(answer["flags"], "proof-of-stake")
            assert "miner" not in answer
            assert_equal(answer["masternode"]["proTxHash"], mn.proTxHash)
            assert_equal(answer["fees"], 0)

        self.log.info("A staked block with a transaction beside the coinstake: its fee")
        # its output pays the revoke's fee below: protx revoke takes the fee from the one address it is given
        fee_source = main.getnewaddress()
        # and it carries data, in an output that nobody can spend
        funded = main.fundrawtransaction(staker.createrawtransaction([], [{fee_source: 1}, {"data": "00" * 20}]))
        txid = main.sendrawtransaction(main.signrawtransactionwithwallet(funded["hex"])["hex"])
        fee = funded["fee"]
        self.advance_clock(TX_AGE)
        unspent = staker.gettxoutsetinfo("none")["txouts"]
        with_tx = self.stake_exactly_to(staker, self.default_wallet_name, LAST_POW_BLOCK + 3)
        assert txid in staker.getblock(with_tx)["tx"]
        answer = self.check(staker, LAST_POW_BLOCK + 3)
        assert_equal(answer["fees"], sat(fee))
        assert_equal(self.check_stats(staker, LAST_POW_BLOCK + 3, unspent), 1)

        self.log.info("A coinstake split into several outputs")
        unspent = staker.gettxoutsetinfo("none")["txouts"]
        split_block = self.stake_exactly_to(staker, "split", LAST_POW_BLOCK + 4)
        answer = self.check(staker, LAST_POW_BLOCK + 4)
        assert_equal(self.check_stats(staker, LAST_POW_BLOCK + 4, unspent), 0)
        assert_equal([(i["txid"], i["amount"]) for i in answer["staker"]["inputs"]], [(split_stake, sat(SPLIT_STAKE))])
        assert_greater_than(len(answer["staker"]["outputs"]), 1)
        assert all(split.getaddressinfo(o["address"])["ismine"] for o in answer["staker"]["outputs"])
        assert_equal(staker.getblock(split_block)["tx"][1], staker.getblock(split_block, 2)["tx"][1]["txid"])

        self.log.info("Once the masternode is revoked, a staked block pays none: no masternode entry")
        revoke = main.protx("revoke", mn.proTxHash, mn.keyOperator, 1, fee_source)
        self.advance_clock(TX_AGE)
        self.stake_exactly_to(staker, self.default_wallet_name, LAST_POW_BLOCK + 5)
        assert revoke in staker.getblock(staker.getbestblockhash())["tx"]
        unpaid = self.stake_exactly_to(staker, self.default_wallet_name, LAST_POW_BLOCK + 6)
        answer = self.check(staker, LAST_POW_BLOCK + 6)
        assert "masternode" not in answer
        assert_equal(answer["flags"], "proof-of-stake")

        self.log.info("A block taken off the chain still answers the same")
        staker.invalidateblock(unpaid)
        assert_equal(staker.getblockcount(), LAST_POW_BLOCK + 5)
        assert_equal(staker.getblockreward(unpaid), answer)
        staker.reconsiderblock(unpaid)
        assert_equal(staker.getbestblockhash(), unpaid)

        self.log.info("The errors")
        assert_raises_rpc_error(-8, "The genesis block pays no reward", staker.getblockreward, 0)
        assert_raises_rpc_error(-8, "The genesis block pays no reward", staker.getblockreward, staker.getblockhash(0))
        assert_raises_rpc_error(-8, "Target block height %d after current tip %d" % (LAST_POW_BLOCK + 7, LAST_POW_BLOCK + 6),
                                staker.getblockreward, LAST_POW_BLOCK + 7)
        assert_raises_rpc_error(-8, "Target block height -1 is negative", staker.getblockreward, -1)
        assert_raises_rpc_error(-5, "Block not found", staker.getblockreward, "00" * 32)


if __name__ == '__main__':
    GetBlockRewardTest().main()
