#!/usr/bin/env python3
# Copyright (c) 2019-2024 The Dash Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

import os
import random
import shutil
from decimal import Decimal

from test_framework.test_framework import BitcoinTestFramework
from test_framework.messages import (
    COIN,
    CTransaction,
    CTxOut,
    uint256_to_string,
)
from test_framework.script import (
    CScript,
    OP_CHECKSIG,
)
from test_framework.util import (
    assert_equal,
    assert_greater_than,
    assert_is_hex_string,
    assert_raises_rpc_error,
    force_finish_mnsync,
)
from test_framework.wallet_util import get_generate_key

# See coinjoin/options.h
COINJOIN_ROUNDS_DEFAULT = 4
COINJOIN_ROUNDS_MAX = 16
COINJOIN_ROUNDS_MIN = 2
COINJOIN_TARGET_DEFAULT = 1000
COINJOIN_TARGET_MAX = 500_000_000  # src/coinjoin/options.h: MAX_MONEY / COIN
COINJOIN_TARGET_MIN = 2

class CoinJoinTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        # Keep automatic backups from stopping mixing before the keypool test.
        self.extra_args = [['-keypool=200', '-createwalletbackups=10']]
        if not self.options.descriptors:
            self.extra_args[0].append('-usehd=0')

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def setup_nodes(self):
        self.add_nodes(self.num_nodes, self.extra_args)
        self.start_nodes()

    def run_test(self):
        node = self.nodes[0]

        node.createwallet(wallet_name='w1', blank=True, disable_private_keys=False)
        w1 = node.get_wallet_rpc('w1')
        self.test_salt_presence(w1)
        self.test_coinjoin_start_stop(w1)
        self.test_setcoinjoinamount(w1)
        self.test_setcoinjoinrounds(w1)
        self.test_coinjoinsalt(w1)
        w1.unloadwallet()

        if not self.options.descriptors:
            node.createwallet(wallet_name='w_keypool', blank=False, disable_private_keys=False)
            w_keypool = node.get_wallet_rpc('w_keypool')
            self.generate(node, 2)
            force_finish_mnsync(node)
            self.test_newkeypool_stops_mixing(w_keypool)
            w_keypool.unloadwallet()
        else:
            self.log.info('newkeypool is incompatible with descriptor wallets')

        node.createwallet(wallet_name='w2', blank=True, disable_private_keys=True)
        w2 = node.get_wallet_rpc('w2')
        self.test_coinjoinsalt_disabled(w2)
        w2.unloadwallet()

        self.test_dfcn_scale_coin(node)

        if not self.options.descriptors:
            self.test_failed_backup(node)

    def test_salt_presence(self, node):
        self.log.info('Salt should be automatically generated in new wallet')
        # Will raise exception if no salt generated
        assert_is_hex_string(node.coinjoinsalt('get'))

    def test_coinjoin_start_stop(self, node):
        self.log.info('"coinjoin" subcommands should update mixing status')
        # Start mix session and ensure it's reported
        node.coinjoin('start')
        cj_info = node.getcoinjoininfo()
        assert_equal(cj_info['enabled'], True)
        assert_equal(cj_info['running'], True)
        assert_greater_than(cj_info['no_mix_since'], 0)
        # Repeated start should yield error
        assert_raises_rpc_error(-32603, 'Mixing has been started already.', node.coinjoin, 'start')

        # Stop mix session and ensure it's reported
        node.coinjoin('stop')
        cj_info = node.getcoinjoininfo()
        assert_equal(cj_info['enabled'], True)
        assert_equal(cj_info['running'], False)
        assert 'no_mix_since' not in cj_info
        # Repeated stop should yield error
        assert_raises_rpc_error(-32603, 'No mix session to stop', node.coinjoin, 'stop')

        # Reset mix session
        assert_equal(node.coinjoin('reset'), "Mixing was reset")

    def test_newkeypool_stops_mixing(self, node):
        self.log.info('sethdseed keypool refresh should stop mixing without reversing the wallet/map lock order')
        # The real mixing path holds the map and then cs_wallet. NewKeyPool
        # calls its stop callback with cs_wallet held (Dash #7259).
        with self.nodes[0].wait_for_debug_log([b'Not enough funds to mix.']):
            node.coinjoin('start')
            assert_equal(node.getcoinjoininfo()['running'], True)
        # This fork has no standalone newkeypool RPC. Its existing sethdseed
        # path calls NewKeyPool under cs_wallet and cs_KeyStore for a non-HD wallet.
        node.sethdseed(True)
        assert_equal(node.getcoinjoininfo()['running'], False)

    def test_failed_backup(self, node):
        self.log.info('A failed automatic backup of any wallet ends the mixing of legacy wallets, and getcoinjoininfo says so')
        node.createwallet(wallet_name='w_other', descriptors=False)
        w_other = node.get_wallet_rpc('w_other')
        assert_equal(w_other.getcoinjoininfo()['warnings'], '')
        backups = os.path.join(node.datadir, self.chain, 'backups')
        shutil.rmtree(backups)
        with open(backups, 'w', encoding='utf8') as file:
            file.write('not a folder')
        assert_raises_rpc_error(-4, 'is not a valid backup folder!', node.createwallet, 'w_broken')
        assert_equal(w_other.getcoinjoininfo()['warnings'],
                     'An automatic wallet backup failed, see debug.log for details. Legacy wallets start no new mix until the node is restarted.')

    def test_setcoinjoinamount(self, node):
        self.log.info('"setcoinjoinamount" should update mixing target')
        # Test normal and large values
        for value in [COINJOIN_TARGET_MIN, 50, 1200000, COINJOIN_TARGET_MAX]:
            node.setcoinjoinamount(value)
            assert_equal(node.getcoinjoininfo()['max_amount'], value)
            assert_equal(node.getcoinjoininfo()['automatic_amount'], False)
        # Test values below minimum and above maximum
        for value in [COINJOIN_TARGET_MIN - 1, COINJOIN_TARGET_MAX + 1]:
            assert_raises_rpc_error(-8, "Invalid amount of DFCN as mixing goal amount", node.setcoinjoinamount, value)
        # With 0 the wallet chooses the target by its balance: this one has none
        node.setcoinjoinamount(0)
        assert_equal(node.getcoinjoininfo()['max_amount'], COINJOIN_TARGET_DEFAULT)
        assert_equal(node.getcoinjoininfo()['automatic_amount'], True)

    def test_setcoinjoinrounds(self, node):
        self.log.info('"setcoinjoinrounds" should update mixing rounds')
        # Test acceptable values
        for value in [COINJOIN_ROUNDS_MIN, COINJOIN_ROUNDS_DEFAULT, COINJOIN_ROUNDS_MAX]:
            node.setcoinjoinrounds(value)
            assert_equal(node.getcoinjoininfo()['max_rounds'], value)
        # Test values below minimum and above maximum
        for value in [COINJOIN_ROUNDS_MIN - 1, COINJOIN_ROUNDS_MAX + 1]:
            assert_raises_rpc_error(-8, "Invalid number of rounds", node.setcoinjoinrounds, value)

    def test_coinjoinsalt(self, node):
        self.log.info('"coinjoinsalt generate" should fail if salt already present')
        assert_raises_rpc_error(-32600, 'Wallet "w1" already has set CoinJoin salt!', node.coinjoinsalt, 'generate')

        self.log.info('"coinjoinsalt" subcommands should succeed if no balance and not mixing')
        # 'coinjoinsalt generate' should return a new salt if overwrite enabled
        s1 = node.coinjoinsalt('get')
        assert_equal(node.coinjoinsalt('generate', True), True)
        s2 = node.coinjoinsalt('get')
        assert s1 != s2

        # 'coinjoinsalt get' should fetch newly generated value (i.e. new salt should persist)
        node.unloadwallet('w1')
        node.loadwallet('w1')
        node = self.nodes[0].get_wallet_rpc('w1')
        assert_equal(s2, node.coinjoinsalt('get'))

        # 'coinjoinsalt set' should work with random hashes
        s1 = uint256_to_string(random.getrandbits(256))
        node.coinjoinsalt('set', s1)
        assert_equal(s1, node.coinjoinsalt('get'))
        assert s1 != s2

        # 'coinjoinsalt set' shouldn't work with nonsense values
        s2 = format(0, '064x')
        assert_raises_rpc_error(-8, "Invalid CoinJoin salt value", node.coinjoinsalt, 'set', s2, True)
        s2 = s2[0:63] + 'h'
        assert_raises_rpc_error(-8, "salt must be hexadecimal string (not '%s')" % s2, node.coinjoinsalt, 'set', s2, True)

        self.log.info('"coinjoinsalt generate" and "coinjoinsalt set" should fail if mixing')
        # Start mix session
        node.coinjoin('start')
        assert_equal(node.getcoinjoininfo()['running'], True)

        # 'coinjoinsalt generate' and 'coinjoinsalt set' should fail when mixing
        assert_raises_rpc_error(-4, 'Wallet "w1" is currently mixing, cannot change salt!', node.coinjoinsalt, 'generate', True)
        assert_raises_rpc_error(-4, 'Wallet "w1" is currently mixing, cannot change salt!', node.coinjoinsalt, 'set', s1, True)

        # 'coinjoinsalt get' should still work
        assert_equal(node.coinjoinsalt('get'), s1)

        # Stop mix session
        node.coinjoin('stop')
        assert_equal(node.getcoinjoininfo()['running'], False)

        # 'coinjoinsalt generate' and 'coinjoinsalt set' should start working again
        assert_equal(node.coinjoinsalt('generate', True), True)
        assert_equal(node.coinjoinsalt('set', s1, True), True)

    def test_coinjoinsalt_disabled(self, node):
        self.log.info('"coinjoinsalt" subcommands should fail if private keys disabled')
        for subcommand in ['generate', 'get']:
            assert_raises_rpc_error(-32600, 'Wallet "w2" has private keys disabled, cannot perform CoinJoin!', node.coinjoinsalt, subcommand)
        s1 = uint256_to_string(random.getrandbits(256))
        assert_raises_rpc_error(-32600, 'Wallet "w2" has private keys disabled, cannot perform CoinJoin!', node.coinjoinsalt, 'set', s1)

    def test_dfcn_scale_coin(self, node):
        self.log.info('A DFCN-scale coin (CJ4) is listed by its rounds')
        amount = Decimal('100.001')
        miner = node.get_deterministic_priv_key()
        node.createwallet(wallet_name='w3', blank=False, disable_private_keys=False)
        w3 = node.get_wallet_rpc('w3')
        w3.importprivkey(privkey=miner.key, label='coinbase', rescan=True)
        node.createwallet(wallet_name='w4', blank=False, disable_private_keys=False)  # the other party of the mixes
        w4 = node.get_wallet_rpc('w4')
        w3.sendtoaddress(w4.getnewaddress(), 2000)
        self.generate(node, 1, sync_fun=self.no_op)
        w3.setcoinjoinrounds(COINJOIN_ROUNDS_MIN)  # fully mixed from 2 + 3 random rounds on

        def types_of(txid, vout):
            return [coin_type for coin_type in range(4)
                    if any(u['txid'] == txid and u['vout'] == vout for u in w3.listunspent(1, 9999999, [], True, {'coinType': coin_type}))]

        def entry(txid, vout):
            return next(u for u in w3.listunspent(1, 9999999, [], True) if u['txid'] == txid and u['vout'] == vout)

        # An exact-amount P2PK output to an own key: listed as ready to mix (the help says it is no mixing candidate)
        pubkey = w3.getaddressinfo(miner.address)['pubkey']
        p2pk = CTransaction()
        p2pk.vout.append(CTxOut(int(amount * COIN), CScript([bytes.fromhex(pubkey), OP_CHECKSIG])))
        signed_p2pk = w3.signrawtransactionwithwallet(w3.fundrawtransaction(p2pk.serialize().hex())['hex'])['hex']
        p2pk_tx = w3.decoderawtransaction(signed_p2pk)
        w3.sendrawtransaction(signed_p2pk)
        self.generate(node, 1, sync_fun=self.no_op)
        p2pk_vout = next(o['n'] for o in p2pk_tx['vout'] if o['scriptPubKey']['hex'] == p2pk.vout[0].scriptPubKey.hex())
        assert_equal(entry(p2pk_tx['txid'], p2pk_vout)['amount'], amount)
        assert_equal(types_of(p2pk_tx['txid'], p2pk_vout), [0, 2])
        # Spent on to the other wallet, so that later the fully mixed coin is w3's only DFCN-scale coin
        to_w4 = w3.createrawtransaction([{'txid': p2pk_tx['txid'], 'vout': p2pk_vout}], [{w4.getnewaddress(): amount - Decimal('0.001')}])
        w3.sendrawtransaction(w3.signrawtransactionwithwallet(to_w4)['hex'])
        self.generate(node, 1, sync_fun=self.no_op)

        address = w3.getnewaddress()
        txid = w4.sendtoaddress(address, amount)  # paid by another wallet: no own input
        self.generate(node, 1, sync_fun=self.no_op)
        vout = next(u['vout'] for u in w3.listunspent(1, 9999999, [address]) if u['txid'] == txid)
        assert_equal(entry(txid, vout)['coinjoin_rounds'], 0)  # an ordinary incoming DFCN-scale coin; v23.0.0 read -2
        assert_equal(types_of(txid, vout), [0, 2])  # ready to mix, not fully mixed, not an ordinary coin
        assert_equal(w3.getbalances()['mine']['coinjoin'], 0)
        assert_equal(w3.getwalletinfo()['coinjoin_balance'], 0)
        # With CoinJoin enabled the salt guard counts an unmixed DFCN-scale coin (here the only one, of zero rounds)
        salt = uint256_to_string(random.getrandbits(256))
        assert_raises_rpc_error(-4, 'Wallet "w3" has CoinJoin balance, cannot continue!', w3.coinjoinsalt, 'set', salt)

        self.log.info('Five real mixes, zero-fee and mined directly: a fully mixed DFCN-scale coin')

        def script_of(addr):
            return w3.getaddressinfo(addr)['scriptPubKey']

        def mix(own_txid, own_vout, foreign=None):
            foreign = foreign or w4.getnewaddress()
            foreign_txid = w4.sendtoaddress(foreign, amount)
            self.generate(node, 1, sync_fun=self.no_op)
            foreign_vout = next(u['vout'] for u in w4.listunspent(1, 9999999, [foreign]) if u['txid'] == foreign_txid)
            own_to, foreign_to = w3.getnewaddress(), w4.getnewaddress()
            ins = sorted([{'txid': own_txid, 'vout': own_vout}, {'txid': foreign_txid, 'vout': foreign_vout}],
                         key=lambda i: (i['txid'], i['vout']))  # BIP69: the txid as shown, then the index
            outs = sorted([own_to, foreign_to], key=script_of)  # BIP69: equal amounts, then the script
            raw = w3.createrawtransaction(ins, [{a: amount} for a in outs])
            raw = w3.signrawtransactionwithwallet(raw, [], 'ALL|ANYONECANPAY')['hex']
            signed = w4.signrawtransactionwithwallet(raw, [], 'ALL|ANYONECANPAY')
            assert signed['complete']
            self.generateblock(node, miner.address, [signed['hex']], sync_fun=self.no_op)
            tx = w3.decoderawtransaction(signed['hex'])
            return tx['txid'], next(o['n'] for o in tx['vout'] if o['scriptPubKey']['hex'] == script_of(own_to))

        # The other party's coin in the last mix is paid to a key the test holds, imported into w4 without a rescan,
        # so that w3 can import it later in either wallet type (a descriptor wallet has no dumpprivkey).
        other_key = get_generate_key()
        w4.importprivkey(other_key.privkey, '', False)
        history = [txid]  # the incoming payment, then each mix
        for r in range(1, 6):
            txid, vout = mix(txid, vout, other_key.p2pkh_addr if r == 5 else None)
            history.append(txid)
            assert_equal(entry(txid, vout)['coinjoin_rounds'], r)
        assert_equal(types_of(txid, vout), [0, 1])  # fully mixed: neither ready to mix nor an ordinary coin
        assert_equal(w3.getbalances()['mine']['coinjoin'], amount)
        assert_equal(w3.getwalletinfo()['coinjoin_balance'], amount)

        self.log.info('Reopened (unloadwallet, loadwallet), w3 reads the last mix, its round count and the mixed balance as before')

        def read():
            mix_tx = w3.gettransaction(txid)
            return (entry(txid, vout)['coinjoin_rounds'], types_of(txid, vout), w3.getbalances()['mine'],
                    w3.getwalletinfo()['coinjoin_balance'], mix_tx['amount'], mix_tx['details'])
        before = read()
        assert_equal(before[0], 5)
        w3.unloadwallet()
        node.loadwallet('w3')
        assert_equal(read(), before)

        self.log.info('The salt guard with the fully mixed coin, w3\'s only DFCN-scale coin; generate\'s own guard comes first')
        assert_raises_rpc_error(-4, 'Wallet "w3" has CoinJoin balance, cannot continue!', w3.coinjoinsalt, 'set', salt)
        assert_raises_rpc_error(-32600, 'Wallet "w3" already has set CoinJoin salt!', w3.coinjoinsalt, 'generate')
        assert_equal(w3.coinjoinsalt('set', salt, True), True)

        self.log.info('With CoinJoin disabled the salt guard leaves the DFCN-scale coin out, as it leaves the old amounts')
        self.restart_node(0, extra_args=self.extra_args[0] + ['-enablecoinjoin=0'])
        node.loadwallet('w3')
        w3 = node.get_wallet_rpc('w3')
        assert_equal(w3.coinjoinsalt('set', uint256_to_string(random.getrandbits(256))), True)

        # The history changes below make the coin no longer fully mixed, so they run after the salt guard's checks on
        # the fully mixed coin, CoinJoin enabled again (and the rounds setting, which a restart resets).
        self.restart_node(0, extra_args=self.extra_args[0])
        node.loadwallet('w3')
        w3 = node.get_wallet_rpc('w3')
        w3.setcoinjoinrounds(COINJOIN_ROUNDS_MIN)

        self.log.info('The last mix\'s history changed (note § 9.3): its ancestors removed, imported again from the '
                      'parent back, then the other party\'s key of its input imported; each time the figures change as '
                      'expected, and a reopened wallet reads them as the live one')
        # The whole own history before the last mix: the incoming payment and the four earlier mixes. All of it goes,
        # so that no removal leaves an own output its removed spender used to spend (such an output reads unspent
        # again, which a live wallet's setWalletUTXO does not learn until it is reopened: a follow-up of the note's
        # § 8, as in v23.0.0).
        ancestors = []
        for ancestor in history[:-1]:
            ancestor_tx = w3.gettransaction(ancestor)
            ancestors.append((ancestor, ancestor_tx['hex'], node.gettxoutproof([ancestor], ancestor_tx['blockhash'])))

        def figures():
            # the last mix's own output: its round count and coin types; the mixed balance, both ways
            return (entry(txid, vout)['coinjoin_rounds'], types_of(txid, vout), w3.getbalances()['mine']['coinjoin'],
                    w3.getwalletinfo()['coinjoin_balance'])

        def debit():
            # the last mix's own debit as gettransaction gives it (its fee is the outputs less the own debit when an
            # input is the wallet's, and absent otherwise), with the transaction's details
            mix_tx = w3.gettransaction(txid)
            outputs = sum(Decimal(str(o['value'])) for o in w3.decoderawtransaction(mix_tx['hex'])['vout'])
            return (outputs - mix_tx['fee'] if 'fee' in mix_tx else 0), mix_tx['details']

        def reopen():
            w3.unloadwallet()
            node.loadwallet('w3')

        fully_mixed = figures()
        assert_equal(fully_mixed, (5, [0, 1], amount, amount))
        mixed_debit = debit()
        assert_equal(mixed_debit[0], amount)  # the own input only

        self.log.info('removeprunedfunds of the ancestors: the last mix has no own input, so it is no mix: no debit, 0 '
                      'rounds, ready to mix, nothing mixed')
        for ancestor, _, _ in ancestors:
            w3.removeprunedfunds(ancestor)
        removed = (figures(), debit())
        assert_equal(removed[0], (0, [0, 2], 0, 0))
        assert_equal(removed[1][0], 0)
        reopen()
        assert_equal((figures(), debit()), removed)

        self.log.info('importprunedfunds of the ancestors, the parent first: each one known adds one round, five again '
                      'with the incoming payment, fully mixed, live and reopened')
        for rounds, (_, ancestor_hex, proof) in enumerate(reversed(ancestors), start=1):
            w3.importprunedfunds(ancestor_hex, proof)
            # the round count sums the debit from each transaction itself: the history known so far, from the end
            assert_equal(entry(txid, vout)['coinjoin_rounds'], rounds)
        assert_equal(figures(), fully_mixed)
        # gettransaction's debit is cached: a wallet keeps a transaction's cached debit when its parent arrives later
        # (AddToWallet breaks the new transaction's caches, not its children's; v23.0.0 alike, utemterv2 F33). Live it
        # is the value read with the ancestors removed or the right one, nothing else; reopened it is the right one.
        live_debit = debit()
        assert live_debit in (removed[1], mixed_debit), "the live debit after the imports is %r" % (live_debit,)
        reopen()
        assert_equal(figures(), fully_mixed)
        assert_equal(debit(), mixed_debit)

        self.log.info('The other party\'s key of the last mix\'s input imported, with a rescan: both inputs are w3\'s, one '
                      'output is not, so its own debit (both inputs) exceeds its own credit and it is no mix: 0 rounds, '
                      'nothing mixed')
        w3.importprivkey(other_key.privkey, '', True)
        imported = (figures(), debit())
        assert_equal(imported[0], (0, [0, 2], 0, 0))
        assert_equal(imported[1][0], 2 * amount)
        reopen()
        assert_equal((figures(), debit()), imported)
        w3.unloadwallet()

if __name__ == '__main__':
    CoinJoinTest().main()
