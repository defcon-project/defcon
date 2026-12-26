#!/usr/bin/env python3
#
# Copyright (c) 2020-2022 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
#
# Check for circular dependencies

import glob
import os
import re
import subprocess
import sys

EXPECTED_CIRCULAR_DEPENDENCIES = (
    "chainparamsbase -> util/system -> chainparamsbase",
    "node/blockstorage -> validation -> node/blockstorage",
    "index/coinstatsindex -> node/coinstats -> index/coinstatsindex",
    "policy/fees -> txmempool -> policy/fees",
    "qt/addresstablemodel -> qt/walletmodel -> qt/addresstablemodel",
    "qt/recentrequeststablemodel -> qt/walletmodel -> qt/recentrequeststablemodel",
    "qt/transactiontablemodel -> qt/walletmodel -> qt/transactiontablemodel",
    "wallet/fees -> wallet/wallet -> wallet/fees",
    "wallet/wallet -> wallet/walletdb -> wallet/wallet",
    "node/coinstats -> validation -> node/coinstats",
    # Dash
    "banman -> common/bloom -> evo/assetlocktx -> llmq/quorums -> net -> banman",
    "banman -> common/bloom -> evo/assetlocktx -> llmq/signing -> net_processing -> banman",
    "coinjoin/client -> net_processing -> coinjoin/client",
    "coinjoin/client -> net_processing -> coinjoin/context -> coinjoin/client",
    "coinjoin/coinjoin -> llmq/chainlocks -> net -> coinjoin/coinjoin",
    "coinjoin/context -> coinjoin/server -> net_processing -> coinjoin/context",
    "coinjoin/server -> net_processing -> coinjoin/server",
    "common/bloom -> evo/assetlocktx -> llmq/quorums -> net -> common/bloom",
    "common/bloom -> evo/assetlocktx -> llmq/signing -> net_processing -> merkleblock -> common/bloom",
    "consensus/tx_verify -> evo/assetlocktx -> validation -> consensus/tx_verify",
    "consensus/tx_verify -> evo/assetlocktx -> validation -> txmempool -> consensus/tx_verify",
    "core_io -> evo/cbtx -> evo/simplifiedmns -> core_io",
    "dsnotificationinterface -> llmq/chainlocks -> node/blockstorage -> dsnotificationinterface",
    "evo/assetlocktx -> validation -> txmempool -> evo/assetlocktx",
    "evo/cbtx -> evo/simplifiedmns -> evo/cbtx",
    "evo/deterministicmns -> llmq/commitment -> evo/deterministicmns",
    "evo/deterministicmns -> llmq/utils -> evo/deterministicmns",
    "evo/deterministicmns -> llmq/utils -> net -> evo/deterministicmns",
    "evo/deterministicmns -> validation -> evo/deterministicmns",
    "evo/deterministicmns -> validation -> txmempool -> evo/deterministicmns",
    "evo/deterministicmns -> validationinterface -> evo/deterministicmns",
    "evo/deterministicmns -> validationinterface -> governance/vote -> evo/deterministicmns",
    "evo/mnhftx -> validation -> evo/mnhftx",
    "evo/specialtxman -> validation -> evo/specialtxman",
    "governance/governance -> governance/object -> governance/governance",
    "governance/governance -> masternode/sync -> governance/governance",
    "governance/governance -> net_processing -> governance/governance",
    "governance/vote -> masternode/node -> validationinterface -> governance/vote",
    "llmq/chainlocks -> llmq/instantsend -> llmq/chainlocks",
    "llmq/chainlocks -> llmq/instantsend -> net_processing -> llmq/chainlocks",
    "llmq/chainlocks -> validation -> llmq/chainlocks",
    "llmq/context -> llmq/instantsend -> net_processing -> llmq/context",
    "llmq/dkgsession -> llmq/dkgsessionmgr -> llmq/dkgsessionhandler -> llmq/dkgsession",
    "llmq/dkgsessionhandler -> net_processing -> llmq/dkgsessionmgr -> llmq/dkgsessionhandler",
    "llmq/instantsend -> net_processing -> llmq/instantsend",
    "llmq/instantsend -> txmempool -> llmq/instantsend",
    "llmq/signing -> llmq/signing_shares -> llmq/signing",
    "llmq/signing -> masternode/node -> validationinterface -> llmq/signing",
    "llmq/signing -> net_processing -> llmq/signing",
    "llmq/signing_shares -> net_processing -> llmq/signing_shares",
    "logging -> util/system -> logging",
    "logging -> util/system -> stacktraces -> logging",
    "logging -> util/system -> sync -> logging",
    "logging -> util/system -> sync -> logging/timer -> logging",
    "logging -> util/system -> util/getuniquepath -> random -> logging",
    "masternode/payments -> validation -> masternode/payments",
    "net -> netmessagemaker -> net",
    "net_processing -> spork -> net_processing",
    "netaddress -> netbase -> netaddress",
    "qt/appearancewidget -> qt/guiutil -> qt/appearancewidget",
    "qt/appearancewidget -> qt/guiutil -> qt/optionsdialog -> qt/appearancewidget",
    "qt/bitcoinaddressvalidator -> qt/guiutil -> qt/bitcoinaddressvalidator",
    "qt/bitcoingui -> qt/guiutil -> qt/bitcoingui",
    "qt/guiutil -> qt/optionsdialog -> qt/guiutil",
    "qt/guiutil -> qt/optionsdialog -> qt/optionsmodel -> qt/guiutil",
    "qt/guiutil -> qt/qvalidatedlineedit -> qt/guiutil",
    "rpc/blockchain -> rpc/server -> rpc/blockchain",
    # The cycles the lint reported when it entered the hosted gate (N10, 2026-12-20). It reports one cycle at a time and
    # drops an edge of each from its graph, so a cycle that shares an edge with one reported before can go unreported:
    # the gate fails on a reported cycle that is not listed, and on a listed one that is no longer reported.
    "evo/cbtx -> evo/deterministicmns -> evo/cbtx",
    "evo/cbtx -> llmq/quorums -> evo/cbtx",
    "evo/pose_service_sentinels -> evo/pose_service_sigcache -> evo/pose_service_sentinels",
    "node/miner -> validation -> node/miner",
    "pos/kernel -> rpc/blockchain -> pos/kernel",
    "pos/kernel -> validation -> pos/kernel",
    "qt/guiutil -> qt/winframetheme -> qt/guiutil",
    "evo/cbtx -> llmq/quorums -> llmq/dkgsessionmgr -> evo/cbtx",
    "evo/cbtx -> llmq/chainlocks -> llmq/instantsend -> evo/cbtx",
    "evo/cbtx -> llmq/chainlocks -> llmq/signing -> evo/cbtx",
    "evo/cbtx -> llmq/chainlocks -> llmq/signing_shares -> evo/cbtx",
    "evo/cbtx -> evo/deterministicmns -> llmq/utils -> evo/cbtx",
    "evo/chainhelper -> evo/deterministicmns -> validation -> evo/chainhelper",
    "evo/deterministicmns -> evo/pose_service -> llmq/quorums -> evo/deterministicmns",
    "evo/deterministicmns -> validation -> masternode/collateral -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> node/blockstorage -> evo/deterministicmns",
    "node/blockstorage -> pos/kernel -> rpc/blockchain -> node/blockstorage",
    "pos/kernel -> rpc/blockchain -> pos/stake -> pos/kernel",
    "pos/minter -> pos/multiwallet -> pos/stake -> pos/minter",
    "evo/cbtx -> llmq/chainlocks -> llmq/instantsend -> net_processing -> evo/cbtx",
    "evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> evo/cbtx",
    "evo/deterministicmns -> evo/pose_service -> llmq/quorums -> llmq/dkgsession -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> llmq/quorums -> llmq/dkgsessionmgr -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> llmq/signing -> llmq/signing_shares -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> llmq/quorums -> masternode/node -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> llmq/signing -> net_processing -> evo/deterministicmns",
    "evo/mnhftx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> evo/mnhftx",
    "index/blockfilterindex -> node/blockstorage -> pos/kernel -> rpc/blockchain -> index/blockfilterindex",
    "index/coinstatsindex -> node/blockstorage -> pos/kernel -> rpc/blockchain -> index/coinstatsindex",
    "index/txindex -> node/blockstorage -> pos/kernel -> rpc/blockchain -> index/txindex",
    "llmq/chainlocks -> node/blockstorage -> pos/kernel -> rpc/blockchain -> llmq/chainlocks",
    "llmq/instantsend -> node/blockstorage -> pos/kernel -> rpc/blockchain -> llmq/instantsend",
    "net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> net_processing",
    "node/blockstorage -> pos/kernel -> rpc/blockchain -> rpc/index_util -> node/blockstorage",
    "core_io -> evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> core_io",
    "evo/creditpool -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> evo/creditpool",
    "evo/deterministicmns -> evo/pose_service -> llmq/signing -> net_processing -> evo/mnauth -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> llmq/signing -> net_processing -> evo/pose_service_manager -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> llmq/signing -> net_processing -> evo/simplifiedmns -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> llmq/quorums -> llmq/dkgsession -> llmq/debug -> evo/deterministicmns",
    "evo/mnhftx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> evo/mnhftx",
    "evo/pose_service -> llmq/signing -> net_processing -> evo/pose_service_manager -> evo/pose_service_sentinels -> evo/pose_service",
    "index/txindex -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> index/txindex",
    "llmq/chainlocks -> node/blockstorage -> pos/kernel -> rpc/blockchain -> llmq/context -> llmq/chainlocks",
    "llmq/context -> llmq/instantsend -> node/blockstorage -> pos/kernel -> rpc/blockchain -> llmq/context",
    "net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> net_processing",
    "net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> rpc/server_util -> net_processing",
    "node/blockstorage -> pos/kernel -> rpc/blockchain -> rpc/util -> node/transaction -> node/blockstorage",
    "evo/assetlocktx -> llmq/signing -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> evo/assetlocktx",
    "evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/cbtx",
    "evo/chainhelper -> llmq/chainlocks -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> evo/chainhelper",
    "evo/creditpool -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/creditpool",
    "evo/deterministicmns -> evo/pose_service -> llmq/signing -> net_processing -> evo/pose_service_manager -> evo/pose_service_sentinels -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> llmq/signing -> net_processing -> evo/pose_service_manager -> evo/pose_service_store -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> evo/deterministicmns",
    "evo/mnhftx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/mnhftx",
    "evo/pose_service -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/pose_service",
    "evo/simplifiedmns -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/simplifiedmns",
    "governance/governance -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> governance/governance",
    "index/txindex -> node/blockstorage -> pos/kernel -> rpc/blockchain -> rpc/util -> node/transaction -> index/txindex",
    "llmq/chainlocks -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> llmq/chainlocks",
    "llmq/context -> llmq/instantsend -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> llmq/context",
    "llmq/instantsend -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> llmq/instantsend",
    "net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> rpc/util -> node/transaction -> net_processing",
    "coinjoin/coinjoin -> llmq/chainlocks -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> wallet/wallet -> coinjoin/coinjoin",
    "coinjoin/common -> core_io -> evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> coinjoin/common",
    "coinjoin/context -> coinjoin/server -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> coinjoin/context",
    "evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/specialtxman -> evo/cbtx",
    "evo/chainhelper -> llmq/chainlocks -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/chainhelper",
    "evo/creditpool -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/specialtxman -> evo/creditpool",
    "evo/deterministicmns -> evo/pose_service -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/deterministicmns",
    "evo/mnhftx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/specialtxman -> evo/mnhftx",
    "evo/pose_service -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/specialtxman -> evo/pose_service",
    "governance/governance -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> governance/governance",
    "llmq/context -> llmq/instantsend -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> llmq/context",
    "llmq/signing -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> llmq/signing",
    "coinjoin/common -> core_io -> evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> wallet/wallet -> coinjoin/common",
    "consensus/tx_verify -> evo/assetlocktx -> llmq/signing -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> consensus/tx_verify",
    "evo/deterministicmns -> evo/pose_service -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/specialtxman -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> node/blockstorage -> pos/kernel -> rpc/blockchain -> evo/deterministicmns",
    "evo/deterministicmns -> evo/pose_service -> node/blockstorage -> pos/kernel -> rpc/blockchain -> masternode/payments -> evo/deterministicmns",
    "evo/chainhelper -> llmq/chainlocks -> node/blockstorage -> pos/kernel -> rpc/blockchain -> evo/chainhelper",
    "governance/governance -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> masternode/payments -> governance/governance",
    "banman -> common/bloom -> evo/assetlocktx -> llmq/signing -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> node/context -> banman",
    "coinjoin/common -> core_io -> evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> wallet/wallet -> wallet/coinselection -> coinjoin/common",
    "coinjoin/common -> core_io -> evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> wallet/wallet -> coinjoin/largecoins -> coinjoin/common",
    "consensus/tx_verify -> evo/assetlocktx -> llmq/signing -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> consensus/tx_verify",
    "core_io -> evo/cbtx -> node/blockstorage -> pos/kernel -> rpc/blockchain -> masternode/payments -> governance/classes -> core_io",
    "evo/assetlocktx -> llmq/signing -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> node/miner -> evo/specialtxman -> evo/assetlocktx",
    "governance/classes -> governance/object -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> masternode/payments -> governance/classes",
    "consensus/tx_verify -> evo/assetlocktx -> llmq/signing -> net_processing -> node/blockstorage -> pos/kernel -> rpc/blockchain -> pos/stake -> wallet/scriptpubkeyman -> psbt -> consensus/tx_verify"
)

CODE_DIR = "src"


def main():
    circular_dependencies = []
    exit_code = 0
    os.chdir(
        CODE_DIR
    )  # We change dir before globbing since glob.glob's root_dir option is only available in Python 3.10

    # Using glob.glob since subprocess.run's globbing won't work without shell=True
    files = []
    for path in ["*", "*/*", "*/*/*"]:
        for extension in ["h", "cpp"]:
            files.extend(glob.glob(f"{path}.{extension}"))

    command = ["python3", "../contrib/devtools/circular-dependencies.py", *files]
    dependencies_output = subprocess.run(
        command,
        stdout=subprocess.PIPE,
        universal_newlines=True,
    )

    for dependency_str in dependencies_output.stdout.rstrip().split("\n"):
        circular_dependencies.append(
            re.sub("^Circular dependency: ", "", dependency_str)
        )

    # Check for an unexpected dependencies
    for dependency in circular_dependencies:
        if dependency not in EXPECTED_CIRCULAR_DEPENDENCIES:
            exit_code = 1
            print(
                f'A new circular dependency in the form of "{dependency}" appears to have been introduced.\n',
                file=sys.stderr,
            )

    # Check for missing expected dependencies
    for expected_dependency in EXPECTED_CIRCULAR_DEPENDENCIES:
        if expected_dependency not in circular_dependencies:
            exit_code = 1
            print(
                f'Good job! The circular dependency "{expected_dependency}" is no longer present.',
            )
            print(
                f"Please remove it from EXPECTED_CIRCULAR_DEPENDENCIES in {__file__}",
            )
            print(
                "to make sure this circular dependency is not accidentally reintroduced.\n",
            )

    sys.exit(exit_code)


if __name__ == "__main__":
    main()
