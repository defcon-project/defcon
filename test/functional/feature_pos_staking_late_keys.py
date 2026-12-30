#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A descriptor wallet stakes only what it will recognise.

A coinstake pays to the winning key's pay-to-pubkey script, which a descriptor
wallet tracks only once it is registered. Switching staking on registers it for
the keys of that moment. A block won with a coin at a later key used to be booked
as a payment to somebody else, and the staked coin left the balance. Now the
scripts follow the addresses that the wallet gives out, past the end of the key
pool of that moment, too. A coin at a key that came in another way, by an import
or when the wallet was encrypted, is not staked until staking is switched off and
on again.
"""

import time

from test_framework.address import ADDRESS_BCRT1_UNSPENDABLE
from test_framework.descriptors import descsum_create
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_greater_than_or_equal,
    force_finish_mnsync,
    set_node_times,
)
from test_framework.wallet_util import get_generate_key

# chainparams.cpp, CRegTestParams
LAST_POW_BLOCK = 5000
POW_CHUNK = 500
POW_CHUNK_CLOCK_STEP = 100
STAKE_MIN_AGE = 10 * 60
STAKE_CLOCK_STEP = 64
STAKE_TIMEOUT = 120
STAKED_BLOCKS = 2
# GetProofOfStakeReward(), validation.cpp
POS_REWARD = 500
KEYPOOL = 20
PASSPHRASE = "staking"
LATE = "late"
IMPORTED = "imported"
ENCRYPTED = "encrypted"


class PosStakingLateKeysTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.extra_args = [["-staking=1", "-stakingpollms=100", f"-keypool={KEYPOOL}"]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        self.skip_if_no_sqlite()

    def advance_clock(self, seconds):
        self.mocktime += seconds
        set_node_times(self.nodes, self.mocktime)

    def switch(self, name, on):
        """Turns the wallet's staking switch, which setstaking only flips."""
        node = self.nodes[0]
        listed = lambda: next(((int(number), wallet["enabled"]) for number, wallet in node.liststakingwallets().items() if wallet["name"] == name), None)
        self.wait_until(lambda: listed() is not None)
        number, now = listed()
        assert_equal(now, not on)
        assert_equal(node.setstaking(number), on)

    def total(self, wallet):
        mine = wallet.getbalances()["mine"]
        return mine["trusted"] + mine["untrusted_pending"] + mine["immature"]

    def height_and_total(self, wallet):
        """The height and what the wallet has at that height: read again if a block came in between."""
        node = self.nodes[0]
        height = None
        while height != node.getblockcount():
            height = node.getblockcount()
            node.syncwithvalidationinterfacequeue()
            total = self.total(wallet)
        return height, total

    def stake(self, name):
        """Lets the wallet, whose staking is on, stake a few blocks, and switches it off. What it staked is in its balance."""
        node = self.nodes[0]
        wallet = node.get_wallet_rpc(name)
        start, before = self.height_and_total(wallet)
        deadline = time.time() + STAKE_TIMEOUT * self.options.timeout_factor
        while node.getblockcount() < start + STAKED_BLOCKS:
            assert time.time() < deadline, "no block was staked"
            time.sleep(0.5)
            self.advance_clock(STAKE_CLOCK_STEP)
        self.switch(name, False)
        height, after = self.height_and_total(wallet) # the round that runs may still stake
        assert_greater_than_or_equal(height, start + STAKED_BLOCKS)
        assert_equal(after, before + (height - start) * POS_REWARD)

    def run_test(self):
        node = self.nodes[0]
        node.createwallet(LATE, descriptors=True, load_on_startup=False)
        node.createwallet(IMPORTED, blank=True, descriptors=True, load_on_startup=False)
        node.createwallet(ENCRYPTED, descriptors=True, load_on_startup=False)
        late, imported, encrypted = (node.get_wallet_rpc(name) for name in (LATE, IMPORTED, ENCRYPTED))

        self.log.info("Staking is switched on. Then one wallet gives out more addresses than it had made, and another one is encrypted")
        self.switch(LATE, True)
        address = [late.getnewaddress() for _ in range(2 * KEYPOOL + 5)][-1]
        self.switch(ENCRYPTED, True)
        encrypted.encryptwallet(PASSPHRASE)
        encrypted.walletpassphrase(PASSPHRASE, 100000, True)
        key = get_generate_key()

        self.log.info("Coins at the last of the addresses, at a new key of the encrypted wallet and at one that is in no wallet yet, and blocks up to the last one of proof of work")
        for owner in (address, encrypted.getnewaddress(), key.p2pkh_addr):
            self.generatetoaddress(node, 3, owner, sync_fun=self.no_op)
        while node.getblockcount() < LAST_POW_BLOCK:
            self.advance_clock(POW_CHUNK_CLOCK_STEP)
            self.generatetoaddress(node, min(POW_CHUNK, LAST_POW_BLOCK - node.getblockcount()), ADDRESS_BCRT1_UNSPENDABLE, sync_fun=self.no_op)
        force_finish_mnsync(node)
        self.mocktime = node.getblockheader(node.getbestblockhash())["time"] + STAKE_MIN_AGE
        self.advance_clock(STAKE_CLOCK_STEP)

        self.log.info("What the first one stakes stays in its balance, and the rewards come to it")
        self.stake(LATE)

        self.log.info("Coins at keys that came with the encryption, or by an import while staking is on, are not staked: the wallets would not know what comes back")
        self.switch(IMPORTED, True)
        result = imported.importdescriptors([{"desc": descsum_create(f"pkh({key.privkey})"), "timestamp": 0}])
        assert_equal(result[0]["success"], True)
        before, height = [self.total(wallet) for wallet in (encrypted, imported)], node.getblockcount()
        assert_greater_than_or_equal(min(before), 1)
        with node.assert_debug_log([f"wallet '{name}' does not know the script that a coinstake with" for name in (ENCRYPTED, IMPORTED)], timeout=30):
            for _ in range(10):
                self.advance_clock(STAKE_CLOCK_STEP)
                time.sleep(0.5)
        assert_equal(node.getblockcount(), height)
        assert_equal([self.total(wallet) for wallet in (encrypted, imported)], before)

        self.log.info("Switched off and on again, they are staked, and stay in the balance")
        for name in (IMPORTED, ENCRYPTED):
            self.switch(name, False)
        for name in (IMPORTED, ENCRYPTED):
            self.switch(name, True)
            self.stake(name)


if __name__ == '__main__':
    PosStakingLateKeysTest().main()
