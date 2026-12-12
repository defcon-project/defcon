#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A transaction with a negative version is refused, in the mempool and in a block.

The version and the type of a transaction share one 32-bit field: the version is
its low 16 bits, the type its high 16. Earlier releases read the field ffff0000
as the version -1 with the type 0, and wrote it back sign-extended, as ffffffff:
the version -1 with the type 0xffff. They computed the transaction's id from
those bytes too, and from DIP3 on the copy they passed on was refused
(bad-txns-type) by every node that read it. So a block with such a
transaction, its merkle root made from those ids, was taken by a node that
had the block maker's own bytes and refused by a node that had a relayed copy.

After DIP3 (height 432 on regtest):
1. The id of such a transaction is that of its own bytes, and it decodes with
   the type 0 (the RPC shows the version -1 as its 16 bits unsigned, 65535).
2. The mempool refuses it: bad-txns-version.
3. A block with it, its merkle root made from the transaction's own bytes, is
   refused: bad-txns-version.
4. A block with it, its merkle root made from the sign-extended bytes (the block
   an earlier release took from its maker), is refused: the transaction's id is
   that of its own bytes (bad-txnmrklroot).
5. Both nodes stay on the same tip, and the chain goes on with a block that
   carries the same spend with the version 2.
6. A node that took such a transaction in a block from DIP3 on, before the rule
   (here, a third node with a later DIP3 height), does not start on that chain
   once the rule applies to the block: it has to validate its blocks again.
"""

import copy
import os

from test_framework.blocktools import COINBASE_MATURITY, create_block, create_coinbase
from test_framework.messages import tx_from_hex
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal
from test_framework.wallet import MiniWallet, MiniWalletMode

DIP3_HEIGHT = 432  # DIP0003Height on regtest
LATE_DIP3_HEIGHT = 600  # the third node's, below which nothing refuses the version
COINBASE_TYPE = 5
QUORUM_COMMITMENT_TYPE = 6


class TxNegativeVersionTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 3
        self.setup_clean_chain = True
        self.extra_args = [[], [], ["-dip3params=%d:%d" % (LATE_DIP3_HEIGHT, LATE_DIP3_HEIGHT + 50), "-acceptnonstdtxn=1"]]

    def setup_network(self):
        # the third node keeps a chain of its own
        self.setup_nodes()
        self.connect_nodes(0, 1)

    def block_with(self, tx, merkle_tx=None):
        """A block on the tip with the template's coinbase payload and commitments, then tx; its merkle root is
        made with merkle_tx in tx's place when one is given."""
        node = self.nodes[0]
        tmpl = node.getblocktemplate()
        assert_equal(tmpl["masternode"], [])  # no masternode and no superblock to pay: the miner takes the whole value
        assert not tmpl["superblock"]
        coinbase = create_coinbase(tmpl["height"])
        coinbase.vout[0].nValue = tmpl["coinbasevalue"]
        coinbase.nVersion = 3
        coinbase.nType = COINBASE_TYPE
        coinbase.vExtraPayload = bytes.fromhex(tmpl["coinbase_payload"])
        coinbase.rehash()
        commitments = [t for t in (tx_from_hex(t["data"]) for t in tmpl["transactions"]) if t.nType == QUORUM_COMMITMENT_TYPE]
        block = create_block(coinbase=coinbase, tmpl=tmpl, txlist=commitments + [tx])
        if merkle_tx is not None:
            block.vtx[-1] = merkle_tx
            block.hashMerkleRoot = block.calc_merkle_root()
            block.vtx[-1] = tx
        block.solve()
        return block

    def run_test(self):
        node = self.nodes[0]
        wallet = MiniWallet(node, mode=MiniWalletMode.RAW_OP_TRUE)
        self.generate(wallet, DIP3_HEIGHT + COINBASE_MATURITY, sync_fun=lambda: self.sync_blocks(self.nodes[:2]))
        tip = node.getbestblockhash()

        spend = wallet.create_self_transfer(utxo_to_spend=wallet.get_utxo(), mempool_valid=False)["tx"]
        tx = copy.deepcopy(spend)
        tx.nVersion = 0xffff  # the version field ffff0000: the version -1, the type 0
        tx.nType = 0
        tx.rehash()
        raw = tx.serialize().hex()
        assert raw.startswith("ffff0000")
        sign_extended = copy.deepcopy(tx)
        sign_extended.nVersion = -1  # written as ffffffff
        sign_extended.rehash()
        assert sign_extended.serialize().hex().startswith("ffffffff")

        self.log.info("The id of the transaction is that of its own bytes")
        decoded = node.decoderawtransaction(raw)
        # the RPC shows the version as its 16 bits unsigned (core_write.cpp): -1 is 65535, and the type stays 0
        assert_equal((decoded["version"], decoded["type"]), (0xffff, 0))
        assert_equal(decoded["txid"], tx.hash)

        self.log.info("The mempool refuses it")
        result = node.testmempoolaccept([raw])[0]
        assert_equal((result["allowed"], result["reject-reason"]), (False, "bad-txns-version"))

        self.log.info("A block with it and the merkle root of its own bytes is refused")
        assert_equal(node.submitblock(self.block_with(tx).serialize().hex()), "bad-txns-version")
        assert_equal(node.getbestblockhash(), tip)

        self.log.info("A block with it and the merkle root of its sign-extended bytes is refused")
        assert_equal(node.submitblock(self.block_with(tx, sign_extended).serialize().hex()), "bad-txnmrklroot")
        assert_equal(node.getbestblockhash(), tip)

        self.log.info("A block with its sign-extended bytes, as an earlier release passes it on, is refused by the other node")
        assert_equal(self.nodes[1].submitblock(self.block_with(sign_extended).serialize().hex()), "bad-txns-type")
        assert_equal(self.nodes[1].getbestblockhash(), tip)

        self.log.info("Both nodes stay on the same tip, and the same spend with the version 2 is taken in a block")
        self.sync_blocks(self.nodes[:2])
        assert_equal(self.nodes[1].getbestblockhash(), tip)
        good = self.block_with(spend)
        assert_equal(node.submitblock(good.serialize().hex()), None)
        self.sync_blocks(self.nodes[:2])
        for n in self.nodes[:2]:
            assert_equal(n.getbestblockhash(), good.hash)

        self.log.info("A node that took the transaction in a block from DIP3 on, before the rule, does not start on that chain with the rule")
        old = self.nodes[2]
        old_wallet = MiniWallet(old, mode=MiniWalletMode.RAW_OP_TRUE)
        self.generate(old_wallet, DIP3_HEIGHT + 8, sync_fun=self.no_op)
        # this node takes non-standard transactions: its mempool allows the spend of the padded input
        taken = old_wallet.create_self_transfer(utxo_to_spend=old_wallet.get_utxo())["tx"]
        taken.nVersion = 0xffff  # the version -1, the type 0
        taken.nType = 0
        taken.rehash()
        old.sendrawtransaction(taken.serialize().hex())
        taken_in = self.generate(old, 1, sync_fun=self.no_op)[0]
        assert taken.hash in old.getblock(taken_in)["tx"]
        height = old.getblockcount()
        assert DIP3_HEIGHT <= height < LATE_DIP3_HEIGHT
        self.generate(old, 2, sync_fun=self.no_op)
        self.stop_node(old.index)
        with old.assert_debug_log(["The active chain holds block %s at height %d, at or above the DIP3 height %d" % (taken_in, height, DIP3_HEIGHT),
                                   "Restart with -reindex"]):
            old.assert_start_raises_init_error(
                ["-acceptnonstdtxn=1"],
                ": A stored block either holds a transaction with a negative version, which an earlier version accepted, "
                "or cannot be read to check for one, and the blocks have to be validated again."
                + os.linesep + "Please restart with -reindex to recover.")

        self.log.info("With its own DIP3 height again, below which the block is, the node starts on its chain")
        self.start_node(old.index, extra_args=self.extra_args[old.index])
        assert_equal(old.getblockcount(), height + 2)


if __name__ == '__main__':
    TxNegativeVersionTest().main()
