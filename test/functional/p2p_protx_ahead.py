#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""An update of a masternode reaches a node that lacks the block of its registration.

The peer that relays it is one block ahead and has done nothing wrong: it is not
scored and stays connected. The transaction is refused until the block is there,
and a block that has it without the registration is refused, too. The same goes
for the spend of its collateral, one block before that is allowed.
"""

from decimal import Decimal

from test_framework.blocktools import create_block, create_coinbase
from test_framework.messages import CTransaction, from_hex, msg_tx
from test_framework.p2p import P2PInterface
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal, force_finish_mnsync, p2p_port


COLLATERAL_BLOCKS = 8


class ProTxAheadTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-dip3params=2:2", "-deprecatedrpc=banscore", f"-minstaticcollateral={COLLATERAL_BLOCKS}"]] * 2

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def mine(self, blocks=1, sync=True):
        self.bump_mocktime(601 + blocks)
        return self.generate(self.nodes[0], blocks, sync_fun=None if sync else self.no_op)

    def run_test(self):
        ahead, behind = self.nodes
        self.mine(110)
        for node in self.nodes:
            force_finish_mnsync(node)
        register_fee, *update_fees = [ahead.getnewaddress() for _ in range(4)]
        ahead.sendmany("", {address: 2000 for address in (register_fee, *update_fees)})
        self.mine()

        self.log.info("The registration is in a block that the second node does not have")
        self.disconnect_nodes(0, 1)
        key = ahead.bls("generate")
        owner = ahead.getnewaddress()
        protx = ahead.protx("register_fund", ahead.getnewaddress(), f"127.0.0.1:{p2p_port(5)}", owner, key["public"], owner, 0, ahead.getnewaddress(), register_fee)
        self.mine(sync=False)
        assert_equal(ahead.protx("info", protx)["state"]["PoSeBanHeight"], -1)
        assert_equal(ahead.getblockcount(), behind.getblockcount() + 1)

        self.log.info("Its peer relays an update of each kind of that masternode, and is not scored")
        updates = [ahead.protx("update_service", protx, f"127.0.0.2:{p2p_port(5)}", key["secret"], "", update_fees[0]),
                   ahead.protx("update_registrar", protx, "", "", "", update_fees[1]),
                   ahead.protx("revoke", protx, key["secret"], 1, update_fees[2])]
        raw = [ahead.getrawtransaction(txid) for txid in updates]
        for tx_hex in raw:
            answer, = behind.testmempoolaccept([tx_hex])
            assert_equal((answer["allowed"], answer["reject-reason"]), (False, "bad-protx-hash"))
        peer = behind.add_p2p_connection(P2PInterface())
        for tx_hex in raw:
            self.relay_unscored(behind, peer, tx_hex, "bad-protx-hash")

        self.log.info("A block with an update but without the registration is invalid")
        for tx_hex in raw:
            self.check_block_refused(behind, tx_hex, "bad-protx-hash")

        self.log.info("With the block of the registration the same transaction is taken")
        behind.submitblock(ahead.getblock(ahead.getbestblockhash(), 0))
        assert_equal(behind.getbestblockhash(), ahead.getbestblockhash())
        answer, = behind.testmempoolaccept([raw[0]])
        assert_equal(answer["allowed"], True)
        behind.sendrawtransaction(raw[0])
        assert_equal(behind.getrawmempool(), [updates[0]])

        self.log.info("The collateral may be spent some blocks later; a block that does so one block before that is invalid")
        registered = behind.getblockcount()
        vout = ahead.protx("info", protx)["collateralIndex"]
        spend = ahead.createrawtransaction([{"txid": protx, "vout": vout}], {ahead.getnewaddress(): ahead.gettxout(protx, vout)["value"] - Decimal("0.001")})
        spend = ahead.signrawtransactionwithwallet(spend)["hex"]
        self.connect_nodes(0, 1)
        self.sync_blocks()
        self.mine(COLLATERAL_BLOCKS - 2)
        assert behind.getblockcount() % 24 > 17  # the next block needs no quorum commitment
        self.check_block_refused(behind, spend, "txn-spends-premature-collateral")

        self.log.info("Its peer, for which it is late enough, relays the spend, and is not scored")
        self.mine()
        self.disconnect_nodes(0, 1)
        self.mine(sync=False)
        assert_equal((behind.getblockcount(), ahead.getblockcount()), (registered + COLLATERAL_BLOCKS - 1, registered + COLLATERAL_BLOCKS))
        answer, = behind.testmempoolaccept([spend])
        assert_equal((answer["allowed"], answer["reject-reason"]), (False, "txn-spends-premature-collateral"))
        txid = ahead.sendrawtransaction(spend)
        self.relay_unscored(behind, peer, spend, "txn-spends-premature-collateral")

        self.log.info("With the next block the same transaction is taken, from that peer, too")
        behind.submitblock(ahead.getblock(ahead.getbestblockhash(), 0))
        assert_equal(behind.getbestblockhash(), ahead.getbestblockhash())
        peer.send_message(msg_tx(from_hex(CTransaction(), spend)))
        peer.sync_with_ping()
        assert_equal(behind.getrawmempool(), [txid])

    def relay_unscored(self, node, peer, tx_hex, reason):
        """The node, which has no other peer, refuses the transaction for this reason, and the peer that sent it has no score."""
        with node.assert_debug_log([reason]):
            peer.send_message(msg_tx(from_hex(CTransaction(), tx_hex)))
            peer.sync_with_ping()
        assert peer.is_connected
        info, = node.getpeerinfo()
        assert_equal(info["banscore"], 0)
        assert_equal(node.getrawmempool(), [])

    def check_block_refused(self, node, tx_hex, reason):
        """The next block of the node with this transaction in it is invalid."""
        tip = node.getblock(node.getbestblockhash())
        block = create_block(int(tip["hash"], 16), create_coinbase(tip["height"] + 1, dip4_activated=True), tip["time"] + 1)
        block.vtx.append(from_hex(CTransaction(), tx_hex))
        block.vtx[-1].rehash()
        block.hashMerkleRoot = block.calc_merkle_root()
        block.solve()
        assert_equal(node.submitblock(block.serialize().hex()), reason)
        assert_equal(node.getbestblockhash(), tip["hash"])


if __name__ == '__main__':
    ProTxAheadTest().main()
