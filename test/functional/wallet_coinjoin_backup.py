#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Mixing makes the next automatic backup before a transaction can use up the keys of the last one, and goes on by itself.

A transaction that makes denominations takes a key for each output, and it can have 500 of them. With a key pool of 800 two such
transactions would use more keys than the last backup has. After a single "coinjoin start" the wallet makes a new backup between them;
before, it made the second one at once, and stopped then for good. When the backup cannot be made, there is no second transaction.
"""

import os
import re
import shutil

from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_greater_than,
    force_finish_mnsync,
)

KEY_POOL = 800             # more than COINJOIN_KEYS_THRESHOLD_EARLY, 750 (src/coinjoin/options.h)
FUNDS = 12000
TARGET = 8000              # two transactions of about 500 outputs, as many as one can have
TRANSACTION = "transaction"
FAILED = "failed"
KEYS_WARNING = 100         # COINJOIN_KEYS_THRESHOLD_WARNING


class WalletCoinJoinBackupTest(BitcoinTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 1
        self.extra_args = [[f"-keypool={KEY_POOL}", "-createwalletbackups=10", f"-coinjoinamount={TARGET}",
                            "-coinjoinmultisession=1", "-coinjoinsessions=1", "-debug=coinjoin"]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        self.skip_if_no_bdb()

    def funded_wallet(self, name):
        node = self.nodes[0]
        node.createwallet(wallet_name=name, descriptors=False)
        wallet = node.get_wallet_rpc(name)
        node.get_wallet_rpc(self.default_wallet_name).sendtoaddress(wallet.getnewaddress(), FUNDS)
        self.generate(node, 1)
        assert_equal(wallet.getbalance(), FUNDS)
        assert_greater_than(wallet.getcoinjoininfo()["keys_left"], KEY_POOL - 5)
        self.log_start = os.path.getsize(node.debug_log_path)
        return wallet

    def events(self, name):
        """What the wallet logged, in this order: a denominating transaction, few keys left, a new backup by its keys, and one that failed.
        Each thing that is repeated is named once."""
        with open(self.nodes[0].debug_log_path, encoding="utf-8", errors="replace") as log:
            log.seek(self.log_start)
            lines = [line for line in log if f"[{name}] " in line]
        found = []
        for line in lines:
            backup = re.search(r"nKeysLeftSinceAutoBackup: (-?\d+)", line)
            few = re.search(r"Very low number of keys left: (-?\d+)", line)
            if "CreateDenominated -- txid: " in line:
                found.append(TRANSACTION)
            elif backup:
                found.append(("backup", int(backup.group(1))))
            elif few and found[-1:] != [("few", int(few.group(1)))]:
                found.append(("few", int(few.group(1))))
            elif "ERROR! Failed to create automatic backup" in line and FAILED not in found:
                found.append(FAILED)
        return found

    def run_test(self):
        node = self.nodes[0]
        self.generate(node, 105)
        force_finish_mnsync(node)
        backups = os.path.join(node.datadir, self.chain, "backups")

        self.log.info("One start: a transaction, a new backup, and the second transaction")
        wallet = self.funded_wallet("mix")
        wallet.coinjoin("start")
        self.wait_until(lambda: self.events("mix").count(TRANSACTION) == 2, timeout=90)
        first, backup, second = self.events("mix")[:3]
        assert_equal([first, backup[0], second], [TRANSACTION, "backup", TRANSACTION])
        assert_greater_than(backup[1], KEY_POOL - 5)  # the key pool is refilled as its keys are used
        assert_equal(len([name for name in os.listdir(backups) if name.startswith("mix.")]), 2)
        info = wallet.getcoinjoininfo()
        assert_equal(info["running"], True)
        assert_greater_than(info["keys_left"], KEYS_WARNING)
        wallet.coinjoin("stop")

        self.log.info("The new backup cannot be made: no second transaction")
        wallet = self.funded_wallet("mix_broken")
        shutil.rmtree(backups)
        with open(backups, "w", encoding="utf-8") as file:
            file.write("not a folder")
        wallet.coinjoin("start")
        self.wait_until(lambda: FAILED in self.events("mix_broken"), timeout=90)
        assert_equal(self.events("mix_broken"), [TRANSACTION, FAILED])


if __name__ == '__main__':
    WalletCoinJoinBackupTest().main()
