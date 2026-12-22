#!/usr/bin/env python3
# Copyright (c) 2014-2015 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

#
# Test addressindex generation and fetching
#

from decimal import Decimal

from test_framework.address import keyhash_to_p2pkh, scripthash_to_p2sh
from test_framework.messages import (
    COutPoint,
    CTransaction,
    CTxIn,
    CTxOut,
    COIN,
)
from test_framework.test_framework import BitcoinTestFramework
from test_framework.test_node import ErrorMatch
from test_framework.script_util import (
    keyhash_to_p2pkh_script,
    scripthash_to_p2sh_script,
)
from test_framework.util import assert_equal, assert_raises_rpc_error

class AddressIndexTest(BitcoinTestFramework):

    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 4
        self.supports_cli = False

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def setup_network(self):
        self.add_nodes(self.num_nodes)
        # Nodes 0/1 are "wallet" nodes
        self.start_node(0, [])
        self.start_node(1, ["-addressindex"])
        # Nodes 2/3 are used for testing
        self.start_node(2, ["-addressindex"])
        self.start_node(3, ["-addressindex"])
        self.connect_nodes(0, 1)
        self.connect_nodes(0, 2)
        self.connect_nodes(0, 3)
        self.sync_all()
        self.import_deterministic_coinbase_privkeys()

    def run_test(self):
        self.log.info("Test that settings can be disabled without -reindex...")
        self.restart_node(1, ["-addressindex=0"])
        self.connect_nodes(0, 1)
        self.sync_all()
        self.log.info("Test that settings can't be enabled without -reindex...")
        self.stop_node(1)
        self.nodes[1].assert_start_raises_init_error(["-addressindex"], "You need to rebuild the database using -reindex to enable -addressindex", match=ErrorMatch.PARTIAL_REGEX)
        self.start_node(1, ["-addressindex", "-reindex"])
        self.connect_nodes(0, 1)
        self.sync_all()

        self.log.info("Mining blocks...")
        mining_address = self.nodes[0].getnewaddress()
        self.generatetoaddress(self.nodes[0], 105, mining_address)

        chain_height = self.nodes[1].getblockcount()
        assert_equal(chain_height, 105)
        assert_equal(self.nodes[1].getbalance(), 0)
        assert_equal(self.nodes[2].getbalance(), 0)

        # Regtest pays 11,000,000 DFCN per PoW block; generated outputs mature after 25 blocks.
        balance0 = self.nodes[1].getaddressbalance("93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB")
        balance_mining = self.nodes[1].getaddressbalance(mining_address)
        assert_equal(balance0["balance"], 0)
        assert_equal(balance_mining["balance"], 105 * 11000000 * COIN)
        assert_equal(balance_mining["balance_immature"], 25 * 11000000 * COIN)
        assert_equal(balance_mining["balance_spendable"], 80 * 11000000 * COIN)

        # Check p2pkh and p2sh address indexes
        self.log.info("Testing p2pkh and p2sh address index...")

        txid0 = self.nodes[0].sendtoaddress("yMNJePdcKvXtWWQnFYHNeJ5u8TF2v1dfK4", 10)
        self.generate(self.nodes[0], 1, sync_fun=self.no_op)

        txidb0 = self.nodes[0].sendtoaddress("93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB", 10)
        self.generate(self.nodes[0], 1, sync_fun=self.no_op)

        txid1 = self.nodes[0].sendtoaddress("yMNJePdcKvXtWWQnFYHNeJ5u8TF2v1dfK4", 15)
        self.generate(self.nodes[0], 1, sync_fun=self.no_op)

        txidb1 = self.nodes[0].sendtoaddress("93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB", 15)
        self.generate(self.nodes[0], 1, sync_fun=self.no_op)

        txid2 = self.nodes[0].sendtoaddress("yMNJePdcKvXtWWQnFYHNeJ5u8TF2v1dfK4", 20)
        self.generate(self.nodes[0], 1, sync_fun=self.no_op)

        txidb2 = self.nodes[0].sendtoaddress("93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB", 20)
        self.generate(self.nodes[0], 1)

        txids = self.nodes[1].getaddresstxids("yMNJePdcKvXtWWQnFYHNeJ5u8TF2v1dfK4")
        assert_equal(len(txids), 3)
        assert_equal(txids[0], txid0)
        assert_equal(txids[1], txid1)
        assert_equal(txids[2], txid2)

        txidsb = self.nodes[1].getaddresstxids("93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB")
        assert_equal(len(txidsb), 3)
        assert_equal(txidsb[0], txidb0)
        assert_equal(txidsb[1], txidb1)
        assert_equal(txidsb[2], txidb2)

        # Check that limiting by height works
        self.log.info("Testing querying txids by range of block heights..")
        height_txids = self.nodes[1].getaddresstxids({
            "addresses": ["93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB"],
            "start": 105,
            "end": 110
        })
        assert_equal(len(height_txids), 2)
        assert_equal(height_txids[0], txidb0)
        assert_equal(height_txids[1], txidb1)

        # A range from the start of the chain is a range too: with start 0 the end still limits the answer
        # (the three transactions are in blocks 107, 109 and 111)
        from_start = {"addresses": ["93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB"], "start": 0, "end": 108}
        assert_equal(self.nodes[1].getaddresstxids(from_start), [txidb0])
        assert_equal([delta["txid"] for delta in self.nodes[1].getaddressdeltas(from_start)], [txidb0])
        from_start["end"] = 109
        assert_equal(self.nodes[1].getaddresstxids(from_start), [txidb0, txidb1])
        assert_equal([delta["txid"] for delta in self.nodes[1].getaddressdeltas(from_start)], [txidb0, txidb1])
        # ... and with no end (0) the whole history is returned, as before
        from_start["end"] = 0
        assert_equal(self.nodes[1].getaddresstxids(from_start), [txidb0, txidb1, txidb2])
        assert_equal(len(self.nodes[1].getaddressdeltas(from_start)), 3)

        # One address can be given as a string in every address call
        self.log.info("Testing one address given as a string..")
        single = "93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB"
        for call in (self.nodes[1].getaddressdeltas, self.nodes[1].getaddresstxids, self.nodes[1].getaddressutxos,
                     self.nodes[1].getaddressbalance, self.nodes[1].getaddressmempool):
            assert_equal(call(single), call({"addresses": [single]}))
        assert_equal([delta["txid"] for delta in self.nodes[1].getaddressdeltas(single)], [txidb0, txidb1, txidb2])
        assert_raises_rpc_error(-5, "Invalid address", self.nodes[1].getaddressdeltas, "not an address")

        # Check that multiple addresses works
        multitxids = self.nodes[1].getaddresstxids({"addresses": ["93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB", "yMNJePdcKvXtWWQnFYHNeJ5u8TF2v1dfK4"]})
        assert_equal(len(multitxids), 6)
        assert_equal(multitxids[0], txid0)
        assert_equal(multitxids[1], txidb0)
        assert_equal(multitxids[2], txid1)
        assert_equal(multitxids[3], txidb1)
        assert_equal(multitxids[4], txid2)
        assert_equal(multitxids[5], txidb2)

        # Check that balances are correct
        balance0 = self.nodes[1].getaddressbalance("93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB")
        assert_equal(balance0["balance"], 45 * 100000000)

        # Check that outputs with the same address will only return one txid
        self.log.info("Testing for txid uniqueness...")
        addressHash = bytes.fromhex("FE30B718DCF0BF8A2A686BF1820C073F8B2C3B37")
        scriptPubKey = scripthash_to_p2sh_script(addressHash)
        unspent = self.nodes[0].listunspent()
        tx = CTransaction()
        tx.vin = [CTxIn(COutPoint(int(unspent[0]["txid"], 16), unspent[0]["vout"]))]
        tx.vout = [CTxOut(10 * COIN, scriptPubKey), CTxOut(11 * COIN, scriptPubKey)]
        tx.rehash()

        signed_tx = self.nodes[0].signrawtransactionwithwallet(tx.serialize().hex())
        sent_txid = self.nodes[0].sendrawtransaction(signed_tx["hex"], 0)

        self.generate(self.nodes[0], 1)

        txidsmany = self.nodes[1].getaddresstxids("93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB")
        assert_equal(len(txidsmany), 4)
        assert_equal(txidsmany[3], sent_txid)

        # Check that balances are correct
        self.log.info("Testing balances...")
        balance0 = self.nodes[1].getaddressbalance("93bVhahvUKmQu8gu9g3QnPPa2cxFK98pMB")
        assert_equal(balance0["balance"], (45 + 21) * 100000000)

        # Check that balances are correct after spending
        self.log.info("Testing balances after spending...")
        privkey2 = "cU4zhap7nPJAWeMFu4j6jLrfPmqakDAzy8zn8Fhb3oEevdm4e5Lc"
        address2 = "yeMpGzMj3rhtnz48XsfpB8itPHhHtgxLc3"
        addressHash2 = bytes.fromhex("C5E4FB9171C22409809A3E8047A29C83886E325D")
        scriptPubKey2 = keyhash_to_p2pkh_script(addressHash2)
        self.nodes[0].importprivkey(privkey2)

        unspent = self.nodes[0].listunspent()
        tx = CTransaction()
        tx_fee_sat = 1000
        tx.vin = [CTxIn(COutPoint(int(unspent[0]["txid"], 16), unspent[0]["vout"]))]
        amount = int(unspent[0]["amount"] * 100000000) - tx_fee_sat
        tx.vout = [CTxOut(amount, scriptPubKey2)]
        tx.rehash()
        signed_tx = self.nodes[0].signrawtransactionwithwallet(tx.serialize().hex())
        spending_txid = self.nodes[0].sendrawtransaction(signed_tx["hex"], 0)
        self.generate(self.nodes[0], 1)
        balance1 = self.nodes[1].getaddressbalance(address2)
        assert_equal(balance1["balance"], amount)

        tx = CTransaction()
        tx.vin = [CTxIn(COutPoint(int(spending_txid, 16), 0))]
        send_amount = 1 * 100000000 + 12840
        change_amount = amount - send_amount - 10000
        tx.vout = [CTxOut(change_amount, scriptPubKey2), CTxOut(send_amount, scriptPubKey)]
        tx.rehash()

        signed_tx = self.nodes[0].signrawtransactionwithwallet(tx.serialize().hex())
        sent_txid = self.nodes[0].sendrawtransaction(signed_tx["hex"], 0)
        self.generate(self.nodes[0], 1)

        balance2 = self.nodes[1].getaddressbalance(address2)
        assert_equal(balance2["balance"], change_amount)

        # Check that deltas are returned correctly
        deltas = self.nodes[1].getaddressdeltas({"addresses": [address2], "start": 0, "end": 200})
        balance3 = 0
        for delta in deltas:
            balance3 += delta["satoshis"]
        assert_equal(balance3, change_amount)
        assert_equal(deltas[0]["address"], address2)
        assert_equal(deltas[0]["blockindex"], 1)

        # Check that entire range will be queried
        deltasAll = self.nodes[1].getaddressdeltas({"addresses": [address2]})
        assert_equal(len(deltasAll), len(deltas))

        # Check that deltas can be returned from range of block heights
        deltas = self.nodes[1].getaddressdeltas({"addresses": [address2], "start": 113, "end": 113})
        assert_equal(len(deltas), 1)

        # Check that unspent outputs can be queried
        self.log.info("Testing utxos...")
        utxos = self.nodes[1].getaddressutxos({"addresses": [address2]})
        assert_equal(len(utxos), 1)
        assert_equal(utxos[0]["satoshis"], change_amount)
        assert_equal(utxos[0]["outputIndex"], 0)
        # The help names every field of the answer
        utxos_help = self.nodes[1].help("getaddressutxos")
        for field in utxos[0]:
            assert f'"{field}"' in utxos_help, field

        # Check that indexes will be updated with a reorg
        self.log.info("Testing reorg...")

        best_hash = self.nodes[0].getbestblockhash()
        self.nodes[0].invalidateblock(best_hash)
        self.nodes[1].invalidateblock(best_hash)
        self.nodes[2].invalidateblock(best_hash)
        self.nodes[3].invalidateblock(best_hash)
        # Allow some time for the reorg to start
        self.bump_mocktime(2)
        self.sync_all()

        balance4 = self.nodes[1].getaddressbalance(address2)
        assert_equal(balance4, balance1)

        utxos2 = self.nodes[1].getaddressutxos({"addresses": [address2]})
        assert_equal(len(utxos2), 1)
        assert_equal(utxos2[0]["satoshis"], amount)

        # Check sorting of utxos
        self.generate(self.nodes[2], 150, sync_fun=self.no_op)

        self.nodes[2].sendtoaddress(address2, 50)
        self.generate(self.nodes[2], 1, sync_fun=self.no_op)
        self.nodes[2].sendtoaddress(address2, 50)
        self.generate(self.nodes[2], 1)

        utxos3 = self.nodes[1].getaddressutxos({"addresses": [address2]})
        assert_equal(len(utxos3), 3)
        assert_equal(utxos3[0]["height"], 114)
        assert_equal(utxos3[1]["height"], 264)
        assert_equal(utxos3[2]["height"], 265)

        # Check mempool indexing
        self.log.info("Testing mempool indexing...")

        privKey3 = "cRyrMvvqi1dmpiCmjmmATqjAwo6Wu7QTjKu1ABMYW5aFG4VXW99K"
        # Keep this key paired with its spendable address: later mempool tests
        # spend these outputs with privKey3.
        address3 = "yWB15aAdpeKuSaQHFVJpBDPbNSLZJSnDLA"
        addressHash3 = bytes.fromhex("6C186B3A308A77C779A9BB71C3B5A7EC28232A13")
        scriptPubKey3 = keyhash_to_p2pkh_script(addressHash3)
        scriptPubKey4 = scripthash_to_p2sh_script(addressHash3)
        unspent = self.nodes[2].listunspent()

        tx = CTransaction()
        tx.vin = [CTxIn(COutPoint(int(unspent[0]["txid"], 16), unspent[0]["vout"]))]
        amount1 = int(unspent[0]["amount"] * 100000000) - tx_fee_sat
        tx.vout = [CTxOut(amount1, scriptPubKey3)]
        tx.rehash()
        signed_tx = self.nodes[2].signrawtransactionwithwallet(tx.serialize().hex())
        memtxid1 = self.nodes[2].sendrawtransaction(signed_tx["hex"], 0)
        self.bump_mocktime(2)

        tx2 = CTransaction()
        tx2.vin = [CTxIn(COutPoint(int(unspent[1]["txid"], 16), unspent[1]["vout"]))]
        amount = int(unspent[1]["amount"] * 100000000) - tx_fee_sat
        tx2.vout = [
            CTxOut(int(amount / 4), scriptPubKey3),
            CTxOut(int(amount / 4), scriptPubKey3),
            CTxOut(int(amount / 4), scriptPubKey4),
            CTxOut(int(amount / 4), scriptPubKey4)
        ]
        tx2.rehash()
        signed_tx2 = self.nodes[2].signrawtransactionwithwallet(tx2.serialize().hex())
        memtxid2 = self.nodes[2].sendrawtransaction(signed_tx2["hex"], 0)
        self.bump_mocktime(2)

        # Add an unspent same-hash pair at the end of the address-type range.
        # These outputs are only queried below; privKey3 remains paired with
        # the separate, spendable address3 fixture above.
        max_hash = bytes.fromhex("ff" * 20)
        max_hash_p2pkh = keyhash_to_p2pkh(max_hash)
        max_hash_p2sh = scripthash_to_p2sh(max_hash)
        max_hash_p2pkh_script = keyhash_to_p2pkh_script(max_hash)
        max_hash_p2sh_script = scripthash_to_p2sh_script(max_hash)
        boundary_tx = CTransaction()
        boundary_tx.vin = [CTxIn(COutPoint(int(unspent[2]["txid"], 16), unspent[2]["vout"]))]
        boundary_input_amount = int(unspent[2]["amount"] * 100000000)
        boundary_amount = 1 * 100000000
        boundary_change = boundary_input_amount - 2 * boundary_amount - tx_fee_sat
        boundary_tx.vout = [
            CTxOut(boundary_amount, max_hash_p2pkh_script),
            CTxOut(boundary_amount, max_hash_p2sh_script),
            CTxOut(boundary_change, scriptPubKey2),
        ]
        boundary_tx.rehash()
        signed_boundary_tx = self.nodes[2].signrawtransactionwithwallet(boundary_tx.serialize().hex())
        self.nodes[2].sendrawtransaction(signed_boundary_tx["hex"], 0)
        self.bump_mocktime(2)

        mempool = self.nodes[2].getaddressmempool({"addresses": [address3]})
        assert_equal(len(mempool), 3)
        assert_equal(mempool[0]["txid"], memtxid1)
        assert_equal(mempool[0]["address"], address3)
        assert_equal(mempool[0]["index"], 0)
        assert_equal(mempool[1]["txid"], memtxid2)
        assert_equal(mempool[1]["index"], 0)
        assert_equal(mempool[2]["txid"], memtxid2)
        assert_equal(mempool[2]["index"], 1)

        self.generate(self.nodes[2], 1)
        mempool2 = self.nodes[2].getaddressmempool({"addresses": [address3]})
        assert_equal(len(mempool2), 0)

        # Check the same-hash disk history, height range, UTXO and balance
        # responses for the two distinct address types.
        height = self.nodes[2].getblockcount()
        p2pkh_deltas = self.nodes[2].getaddressdeltas({"addresses": [max_hash_p2pkh]})
        p2sh_deltas = self.nodes[2].getaddressdeltas({"addresses": [max_hash_p2sh]})
        assert_equal(len(p2pkh_deltas), 1)
        assert_equal(len(p2sh_deltas), 1)
        assert all(delta["address"] == max_hash_p2pkh for delta in p2pkh_deltas)
        assert all(delta["address"] == max_hash_p2sh for delta in p2sh_deltas)

        p2pkh_range = self.nodes[2].getaddressdeltas(
            {"addresses": [max_hash_p2pkh], "start": height, "end": height})
        assert_equal(len(p2pkh_range), 1)
        assert all(delta["address"] == max_hash_p2pkh for delta in p2pkh_range)
        p2sh_range = self.nodes[2].getaddressdeltas(
            {"addresses": [max_hash_p2sh], "start": height, "end": height})
        assert_equal(len(p2sh_range), 1)
        assert all(delta["address"] == max_hash_p2sh for delta in p2sh_range)

        p2pkh_utxos = self.nodes[2].getaddressutxos({"addresses": [max_hash_p2pkh]})
        p2sh_utxos = self.nodes[2].getaddressutxos({"addresses": [max_hash_p2sh]})
        assert_equal(len(p2pkh_utxos), 1)
        assert_equal(len(p2sh_utxos), 1)
        assert all(output["address"] == max_hash_p2pkh for output in p2pkh_utxos)
        assert all(output["address"] == max_hash_p2sh for output in p2sh_utxos)

        p2pkh_balance = self.nodes[2].getaddressbalance(max_hash_p2pkh)
        p2sh_balance = self.nodes[2].getaddressbalance(max_hash_p2sh)
        assert_equal(p2pkh_balance["balance"], boundary_amount)
        assert_equal(p2sh_balance["balance"], boundary_amount)

        tx = CTransaction()
        tx.vin = [
            CTxIn(COutPoint(int(memtxid2, 16), 0)),
            CTxIn(COutPoint(int(memtxid2, 16), 1))
        ]
        tx.vout = [CTxOut(int(amount / 2 - 10000), scriptPubKey2)]
        tx.rehash()
        self.nodes[2].importprivkey(privKey3)
        signed_tx3 = self.nodes[2].signrawtransactionwithwallet(tx.serialize().hex())
        self.nodes[2].sendrawtransaction(signed_tx3["hex"], 0)
        self.bump_mocktime(2)

        mempool3 = self.nodes[2].getaddressmempool({"addresses": [address3]})
        assert_equal(len(mempool3), 2)
        assert_equal(mempool3[0]["prevtxid"], memtxid2)
        assert_equal(mempool3[0]["prevout"], 0)
        assert_equal(mempool3[1]["prevtxid"], memtxid2)
        assert_equal(mempool3[1]["prevout"], 1)

        # sending and receiving to the same address
        privkey1 = "cMvZn1pVWntTEcsK36ZteGQXRAcZ8CoTbMXF1QasxBLdnTwyVQCc"
        address1 = "yM9Eed1bxjy7tYxD3yZDHxjcVT48WdRoB1"
        address1hash = bytes.fromhex("0909C84A817651502E020AAD0FBCAE5F656E7D8A")
        address1script = keyhash_to_p2pkh_script(address1hash)

        self.nodes[0].sendtoaddress(address1, 10)
        self.generate(self.nodes[0], 1)

        utxos = self.nodes[1].getaddressutxos({"addresses": [address1]})
        assert_equal(len(utxos), 1)

        tx = CTransaction()
        tx.vin = [
            CTxIn(COutPoint(int(utxos[0]["txid"], 16), utxos[0]["outputIndex"]))
        ]
        amount = int(utxos[0]["satoshis"] - 10000)
        tx.vout = [CTxOut(amount, address1script)]
        tx.rehash()
        self.nodes[0].importprivkey(privkey1)
        signed_tx = self.nodes[0].signrawtransactionwithwallet(tx.serialize().hex())
        self.nodes[0].sendrawtransaction(signed_tx["hex"], 0)

        self.sync_all()
        mempool_deltas = self.nodes[2].getaddressmempool({"addresses": [address1]})
        assert_equal(len(mempool_deltas), 2)

        self.test_address_summary(mining_address, balance_mining)
        self.test_address_paging(mining_address)

        self.log.info("Passed")

    def test_address_summary(self, mining_address, mining_at_105):
        self.log.info("Testing the summary of an address and its figures at a height...")
        sender = self.nodes[0]
        node = self.nodes[1]
        # Addresses of node 1's wallet: node 0, which pays, never spends from them
        address = node.getnewaddress()
        other = node.getnewaddress()

        def summary(height=None, addresses=None):
            request = {"addresses": addresses or [address]}
            if height is not None:
                request["height"] = height
            return node.getaddressbalance(request)

        def mine():
            self.sync_all()
            self.generate(sender, 1)
            return node.getblockcount()

        h0 = mine()
        s0 = summary()
        assert_equal(s0, {"balance": 0, "balance_immature": 0, "balance_spendable": 0, "received": 0, "sent": 0, "txcount": 0})

        txid1 = sender.sendtoaddress(address, 10)
        h1 = mine()
        s1 = summary()
        assert_equal(s1, {"balance": 10 * COIN, "balance_immature": 0, "balance_spendable": 10 * COIN, "received": 10 * COIN,
                          "sent": 0, "txcount": 1, "first_height": h1, "last_height": h1})

        sender.sendtoaddress(address, 5)
        h2 = mine()
        s2 = summary()
        assert_equal(s2, {"balance": 15 * COIN, "balance_immature": 0, "balance_spendable": 15 * COIN, "received": 15 * COIN,
                          "sent": 0, "txcount": 2, "first_height": h1, "last_height": h2})

        # The first coin is spent from the address, to the other one
        utxo = next(u for u in node.getaddressutxos({"addresses": [address]}) if u["txid"] == txid1)
        raw = node.createrawtransaction([{"txid": txid1, "vout": utxo["outputIndex"]}], {other: Decimal("9.999")})
        node.sendrawtransaction(node.signrawtransactionwithwallet(raw)["hex"], 0)
        h3 = mine()
        s3 = summary()
        assert_equal(s3, {"balance": 5 * COIN, "balance_immature": 0, "balance_spendable": 5 * COIN, "received": 15 * COIN,
                          "sent": 10 * COIN, "txcount": 3, "first_height": h1, "last_height": h3})

        # One transaction that pays both addresses
        sender.sendmany("", {address: 1, other: 1})
        h4 = mine()
        s4 = summary()
        assert_equal(s4, {"balance": 6 * COIN, "balance_immature": 0, "balance_spendable": 6 * COIN, "received": 16 * COIN,
                          "sent": 10 * COIN, "txcount": 4, "first_height": h1, "last_height": h4})
        # A transaction counts once, also where it has entries under both addresses of a request: the spend and the
        # payment to both are the other address's two transactions
        assert_equal(summary(addresses=[other])["txcount"], 2)
        both = summary(addresses=[address, other])
        assert_equal(both["txcount"], 4)
        assert_equal(both["first_height"], h1)
        assert_equal(both["last_height"], h4)
        assert_equal(both["sent"], 10 * COIN)
        assert_equal(both["balance"], s4["balance"] + summary(addresses=[other])["balance"])
        # An address given twice: its amounts are added up twice, as the balance always was; its transactions and
        # heights are not
        twice = summary(addresses=[address, address])
        for field in ("balance", "balance_immature", "balance_spendable", "received", "sent"):
            assert_equal(twice[field], 2 * s4[field])
        for field in ("txcount", "first_height", "last_height"):
            assert_equal(twice[field], s4[field])

        self.log.info("At a height the figures are the ones the chain held then")
        for height, then in ((0, s0), (h0, s0), (h1, s1), (h2, s2), (h3, s3), (h4, s4)):
            assert_equal(summary(height), then)
        # No height, a null and the string form of the request: the tip's figures
        assert_equal(node.getblockcount(), h4)
        assert_equal(node.getaddressbalance({"addresses": [address], "height": None}), s4)
        assert_equal(node.getaddressbalance(address), s4)
        # Generated outputs are as mature at a height as they were then: the figures read at height 105 above
        at_105 = summary(105, [mining_address])
        for field in ("balance", "balance_immature", "balance_spendable", "received"):
            assert_equal(at_105[field], mining_at_105[field])
        assert_equal(at_105["balance_immature"], 25 * 11000000 * COIN)
        assert_equal(at_105["sent"], 0)
        assert_equal(at_105["txcount"], 105)
        assert_equal(at_105["first_height"], 1)
        assert_equal(at_105["last_height"], 105)
        # ... and are not the tip's: the payments above spent from it since
        assert summary(addresses=[mining_address])["sent"] > 0

        # A height is a JSON number, whole, from 0 to the tip's, written without a decimal point
        for bad in (-1, h4 + 1, 2**63, 1.5, 5.0, "5", True):
            assert_raises_rpc_error(-8, "height must be a whole number from 0 to the height of the tip",
                                    node.getaddressbalance, {"addresses": [address], "height": bad})
        assert "A block height of the active chain" in node.help("getaddressbalance")

    def test_address_paging(self, mining_address):
        self.log.info("Testing pages of the address calls...")
        sender = self.nodes[0]
        node = self.nodes[1]
        address = node.getnewaddress()

        def mine():
            self.sync_all()
            self.generate(sender, 1)
            return node.getblockcount()

        # Block A: two transactions in one block
        sender.sendtoaddress(address, 3)
        sender.sendtoaddress(address, 4)
        h_a = mine()
        # Block B: one transaction with two outputs to the address
        script = bytes.fromhex(node.getaddressinfo(address)["scriptPubKey"])
        tx = CTransaction()
        tx.vout = [CTxOut(2 * COIN, script), CTxOut(5 * COIN, script)]
        funded = sender.fundrawtransaction(tx.serialize().hex())
        sender.sendrawtransaction(sender.signrawtransactionwithwallet(funded["hex"])["hex"], 0)
        h_b = mine()
        # Both of block B's outputs are unspent here: a page that ends between them, and the rest
        unspent_b = sorted(node.getaddressutxos({"addresses": [address]}), key=lambda u: (u["height"], bytes.fromhex(u["txid"])[::-1], u["outputIndex"]))
        assert_equal([u["height"] for u in unspent_b], [h_a, h_a, h_b, h_b])
        first_b = node.getaddressutxos({"addresses": [address], "limit": 3})
        rest_b = node.getaddressutxos({"addresses": [address], "limit": 3, "after": first_b["next"]})
        assert_equal(first_b["utxos"] + rest_b["utxos"], unspent_b)
        assert "next" not in rest_b
        # Block C: a spend from the address back to it, its input and its output both with index 0; it spends one of
        # block B's outputs, so block A's two outputs, of two transactions, stay unspent at one height
        coin = next(u for u in node.getaddressutxos({"addresses": [address]}) if u["satoshis"] == 5 * COIN)
        raw = node.createrawtransaction([{"txid": coin["txid"], "vout": coin["outputIndex"]}], {address: Decimal("4.999")})
        node.sendrawtransaction(node.signrawtransactionwithwallet(raw)["hex"], 0)
        h_c = mine()
        # Block D: one more payment
        sender.sendtoaddress(address, 1)
        h_d = mine()

        def read(method, key, request):
            # All the pages of a request, the next of one page as the after of the next one
            request = dict(request)
            items = []
            while True:
                answer = method(request)
                page = answer[key]
                # a next is given only while items follow: with the index unchanged between the requests it never
                # leads to an empty page
                assert page or "after" not in request, f"a next led to an empty page: {request}"
                items += page
                if "next" not in answer:
                    assert len(page) <= request["limit"]
                    return items
                assert_equal(len(page), request["limit"])
                assert answer["next"] != request.get("after"), f"a next repeated the after: {request}"
                request["after"] = answer["next"]

        deltas = node.getaddressdeltas({"addresses": [address]})
        txids = node.getaddresstxids({"addresses": [address]})
        utxos = node.getaddressutxos({"addresses": [address]})
        assert_equal(len(deltas), 7)
        assert_equal(len(txids), 5)
        assert_equal(len(utxos), 5)
        assert_equal([d["height"] for d in deltas], [h_a, h_a, h_b, h_b, h_c, h_c, h_d])
        spend = [d for d in deltas if d["height"] == h_c]
        assert_equal(sorted((d["index"], d["satoshis"] < 0) for d in spend), [(0, False), (0, True)])
        # Outputs by height, then by txid as the node orders it (its bytes from the last one) and output index
        utxo_order = sorted(utxos, key=lambda u: (u["height"], bytes.fromhex(u["txid"])[::-1], u["outputIndex"]))

        self.log.info("Pages joined are the answer without pages, at every page size, both ways")
        one = {"addresses": [address]}
        for limit in range(1, 9):
            for reverse in (False, True):
                request = {**one, "limit": limit, "reverse": reverse}
                order = (lambda items: items[::-1]) if reverse else (lambda items: items)
                assert_equal(read(node.getaddressdeltas, "deltas", request), order(deltas))
                assert_equal(read(node.getaddresstxids, "txids", request), order(txids))
                assert_equal(read(node.getaddressutxos, "utxos", request), order(utxo_order))

        self.log.info("A page ends inside a transaction: the next names the entry, its kind too")
        first = node.getaddressdeltas({**one, "limit": 5})
        assert_equal(first["deltas"], deltas[:5])
        assert_equal(first["next"]["height"], h_c)
        assert_equal(first["next"]["spending"], deltas[4]["satoshis"] < 0)
        assert_equal(first["next"]["txid"], deltas[4]["txid"])
        assert_equal(first["next"]["index"], 0)
        assert_equal(node.getaddressdeltas({**one, "limit": 1, "after": first["next"]})["deltas"], [deltas[5]])
        # A transaction's entries are one item of the txids pages
        three = node.getaddresstxids({**one, "limit": 3})
        assert_equal(three["txids"], txids[:3])
        assert_equal(three["next"], {"height": h_b, "blockindex": deltas[2]["blockindex"]})

        self.log.info("Within a range of heights")
        for start, end in ((h_a, h_c), (h_b, h_b), (h_b, h_d)):
            ranged = {**one, "start": start, "end": end}
            for limit in (1, 2, 3):
                for reverse in (False, True):
                    order = (lambda items: items[::-1]) if reverse else (lambda items: items)
                    request = {**ranged, "limit": limit, "reverse": reverse}
                    assert_equal(read(node.getaddressdeltas, "deltas", request), order(node.getaddressdeltas(ranged)))
                    assert_equal(read(node.getaddresstxids, "txids", request), order(node.getaddresstxids(ranged)))
        # An after beyond the range in the direction the walk comes from: the walk starts at the bound
        early = {"height": 0, "blockindex": 0}
        assert_equal(node.getaddresstxids({**one, "start": h_b, "end": h_c, "limit": 10, "after": early})["txids"],
                     node.getaddresstxids({**one, "start": h_b, "end": h_c}))
        late = {"height": h_d + 1000, "blockindex": 0}
        assert_equal(node.getaddresstxids({**one, "start": h_b, "end": h_c, "limit": 10, "reverse": True, "after": late})["txids"],
                     node.getaddresstxids({**one, "start": h_b, "end": h_c})[::-1])

        self.log.info("A long history: the newest first without reading it all")
        mining = {"addresses": [mining_address]}
        history = node.getaddressdeltas(mining)
        # 105 generated outputs at least: the pages of 64 below are more than one
        assert len(history) > 105
        assert_equal(node.getaddressdeltas({**mining, "limit": 5, "reverse": True})["deltas"], history[-5:][::-1])
        assert_equal(read(node.getaddressdeltas, "deltas", {**mining, "limit": 64}), history)
        assert_equal(read(node.getaddresstxids, "txids", {**mining, "limit": 64, "reverse": True}),
                     node.getaddresstxids(mining)[::-1])

        self.log.info("The next of a page holds while blocks come")
        start_page = node.getaddressdeltas({**one, "limit": 4})
        sender.sendtoaddress(address, 2)
        mine()
        rest = read(node.getaddressdeltas, "deltas", {**one, "limit": 4, "after": start_page["next"]})
        assert_equal(start_page["deltas"] + rest, node.getaddressdeltas(one))

        self.log.info("An address with no entries: an empty page and no next")
        empty = {"addresses": [node.getnewaddress()], "limit": 3}
        assert_equal(node.getaddressdeltas(empty), {"deltas": []})
        assert_equal(node.getaddresstxids(empty), {"txids": []})
        assert_equal(node.getaddressutxos(empty), {"utxos": []})

        self.log.info("Without limit the answers are the arrays they were")
        assert_equal(node.getaddressdeltas(one), node.getaddressdeltas({**one, "limit": 1000})["deltas"])
        assert isinstance(node.getaddresstxids(address), list)
        assert isinstance(node.getaddressutxos(one), list)
        # a field given as null is one left out
        assert_equal(node.getaddressdeltas({**one, "limit": None}), node.getaddressdeltas(one))
        assert_equal(node.getaddressdeltas({**one, "limit": 3, "reverse": None, "after": None}), node.getaddressdeltas({**one, "limit": 3}))

        self.log.info("Wrong paging is refused")
        for method in (node.getaddressdeltas, node.getaddresstxids, node.getaddressutxos):
            for bad in (0, -1, 1.5, 5.0, 1e16, "2", True):
                assert_raises_rpc_error(-8, "limit must be a whole number above zero", method, {**one, "limit": bad})
            assert_raises_rpc_error(-8, "limit takes exactly one address", method,
                                    {"addresses": [address, mining_address], "limit": 2})
            assert_raises_rpc_error(-8, "limit takes exactly one address", method, {"addresses": [address, address], "limit": 2})
            assert_raises_rpc_error(-8, "reverse and after go with limit", method, {**one, "reverse": True})
            assert_raises_rpc_error(-8, "reverse and after go with limit", method, {**one, "after": {}})
            assert_raises_rpc_error(-3, "reverse must be true or false", method, {**one, "limit": 2, "reverse": 1})
            assert_raises_rpc_error(-3, "after must be an object", method, {**one, "limit": 2, "after": [1]})
        full_after = {"height": h_a, "blockindex": 1, "txid": "00" * 32, "index": 0, "spending": False}
        # every field of after is required, each call's own
        for name, after in (("getaddressdeltas", full_after), ("getaddresstxids", {"height": h_a, "blockindex": 1}),
                            ("getaddressutxos", {"height": h_a, "txid": "00" * 32, "index": 0})):
            for key in after:
                assert_raises_rpc_error(-3, f"Missing {key}", getattr(node, name),
                                        {**one, "limit": 2, "after": {k: v for k, v in after.items() if k != key}})
        assert_raises_rpc_error(-3, "Unexpected key extra", node.getaddressdeltas,
                                {**one, "limit": 2, "after": {**full_after, "extra": 1}})
        for field, bad in (("height", -1), ("height", 2**31), ("blockindex", 2**32), ("index", -1), ("height", 1.5)):
            assert_raises_rpc_error(-8, f"after.{field} must be a whole number from 0 to", node.getaddressdeltas,
                                    {**one, "limit": 2, "after": {**full_after, field: bad}})
        assert_raises_rpc_error(-8, "txid must be of length 64", node.getaddressdeltas,
                                {**one, "limit": 2, "after": {**full_after, "txid": "ab"}})
        assert_raises_rpc_error(-3, "Expected type bool for spending", node.getaddressdeltas,
                                {**one, "limit": 2, "after": {**full_after, "spending": 0}})
        assert_raises_rpc_error(-8, "after.index must be a whole number from 0 to", node.getaddressutxos,
                                {**one, "limit": 2, "after": {"height": 1, "txid": "00" * 32, "index": 2**32}})
        for name in ("getaddressdeltas", "getaddresstxids", "getaddressutxos"):
            text = node.help(name)
            assert "the most items of a page" in text, name
            # the summary line shows the fields of after
            assert '"after":{"height":n,' in text.splitlines()[0], name


if __name__ == '__main__':
    AddressIndexTest().main()
