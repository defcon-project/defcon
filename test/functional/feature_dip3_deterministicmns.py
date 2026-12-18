#!/usr/bin/env python3
# Copyright (c) 2015-2024 The Dash Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

#
# Test deterministic masternodes
#

from decimal import Decimal

from test_framework.blocktools import create_block_with_mnpayments
from test_framework.messages import tx_from_hex
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, force_finish_mnsync, p2p_port, softfork_active

class Masternode(object):
    pass

# The singular form of the pre-activation message, with the trailing space that
# proves the sentence continues. Written out once so no assertion can quietly
# match nothing.
SINGULAR_PHRASE = "Mine 1 more block or restart "

class DIP3Test(BitcoinTestFramework):
    def set_test_params(self):
        self.num_initial_mn = 11 # Should be >= 11 to make sure quorums are not always the same MNs
        self.num_nodes = 1 + self.num_initial_mn + 2 # +1 for controller, +1 for mn-qt, +1 for mn created after dip3 activation
        self.setup_clean_chain = True
        self.disable_mocktime = True
        self.supports_cli = False

        self.extra_args = ["-deprecatedrpc=addresses"]
        self.extra_args += ["-budgetparams=10:10:10"]
        self.extra_args += ["-sporkkey=cP4EKFyJsHT39LDqgdcB43Y3YXjNyjb5Fuas1GQSeAtjnZWmZEQK"]
        self.extra_args += ["-dip3params=135:150"]
        # A registered collateral may not be spent for minStaticCollateral
        # blocks -- 8064 on every network, this fork's own rule with no Dash
        # counterpart. This test spends collaterals deliberately, to prove a
        # masternode leaves the list when its collateral goes, and it cannot
        # reach that depth: 8064 blocks past registration is beyond
        # lastPowBlock (5000 on regtest), and past that a block must be staked,
        # which no test generator produces. So the scenario is unreachable
        # rather than slow.
        #
        # Two blocks rather than zero, so the rule stays switched on and the
        # fixture still has to respect it. The rule's own boundary is covered by
        # collateral_tests; what this file is about is the MN list.
        self.extra_args += ["-minstaticcollateral=2"]


    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def setup_network(self):
        self.add_nodes(1)
        self.start_controller_node()
        self.import_deterministic_coinbase_privkeys()

    def start_controller_node(self):
        self.log.info("starting controller node")
        self.start_node(0, extra_args=self.extra_args)
        for node in self.nodes[1:]:
            if node is not None and node.process is not None:
                self.connect_nodes(node.index, 0)

    def run_test(self):
        self.log.info("funding controller node")
        while self.nodes[0].getbalance() < (self.num_initial_mn + 3) * 1000:
            self.generate(self.nodes[0], 10, sync_fun=self.no_op) # generate enough for collaterals
        self.log.info("controller node has {} dash".format(self.nodes[0].getbalance()))

        # Make sure we're below block 135 (which activates dip3)
        self.log.info("testing rejection of ProTx before dip3 activation")
        assert self.nodes[0].getblockchaininfo()['blocks'] < 135

        mns = []

        # prepare mn which should still be accepted later when dip3 activates
        self.log.info("creating collateral for mn-before-dip3")
        before_dip3_mn = self.prepare_mn(self.nodes[0], 1, 'mn-before-dip3')
        self.create_mn_collateral(self.nodes[0], before_dip3_mn)
        mns.append(before_dip3_mn)

        # The log line above claimed to test rejection but only asserted the
        # height. Actually submit both ProTx forms and hold the RPC to its
        # contract: code -25 and a message that names the activation height and
        # counts the blocks left. Before dash#7342 the answer here was a bare
        # "bad-tx-type", which reads like a malformed transaction when the only
        # problem is that the chain is too young.
        self.test_protx_rejected_before_activation(before_dip3_mn)

        # block 150 starts enforcing DIP3 MN payments
        self.generate(self.nodes[0], 150 - self.nodes[0].getblockcount(), sync_fun=self.no_op)
        assert self.nodes[0].getblockcount() == 150

        self.log.info("mining final block for DIP3 activation")
        self.generate(self.nodes[0], 1, sync_fun=self.no_op)

        # We have hundreds of blocks to sync here, give it more time
        self.log.info("syncing blocks for all nodes")
        self.sync_blocks(timeout=120)

        # DIP3 is fully enforced here

        self.register_mn(self.nodes[0], before_dip3_mn)
        self.start_mn(before_dip3_mn)

        self.log.info("registering MNs")
        for i in range(self.num_initial_mn):
            mn = self.prepare_mn(self.nodes[0], i + 2, "mn-%d" % i)
            mns.append(mn)

            # start a few MNs before they are registered and a few after they are registered
            start = (i % 3) == 0
            if start:
                self.start_mn(mn)

            # let a few of the protx MNs refer to the existing collaterals
            fund = (i % 2) == 0
            if fund:
                self.log.info("register_fund %s" % mn.alias)
                self.register_fund_mn(self.nodes[0], mn)
            else:
                self.log.info("create_collateral %s" % mn.alias)
                self.create_mn_collateral(self.nodes[0], mn)
                self.log.info("register %s" % mn.alias)
                self.register_mn(self.nodes[0], mn)

            self.generate(self.nodes[0], 1, sync_fun=self.no_op)

            if not start:
                self.start_mn(mn)

            self.sync_all()
            self.assert_mnlists(mns)

        self.log.info("test that MNs disappear from the list when the ProTx collateral is spent")
        # also make sure "protx info" returns correct historical data for spent collaterals
        spend_mns_count = 3
        mns_tmp = [] + mns
        dummy_txins = []
        old_tip = self.nodes[0].getblockcount()
        old_listdiff = self.nodes[0].protx("listdiff", 1, old_tip)
        for i in range(spend_mns_count):
            old_protx_hash = mns[i].protx_hash
            old_collateral_address = mns[i].collateral_address
            old_blockhash = self.nodes[0].getbestblockhash()
            old_rpc_info = self.nodes[0].protx("info", old_protx_hash)
            rpc_collateral_address = old_rpc_info["collateralAddress"]
            assert_equal(rpc_collateral_address, old_collateral_address)
            dummy_txin = self.spend_mn_collateral(mns[i], with_dummy_input_output=True)
            dummy_txins.append(dummy_txin)
            self.generate(self.nodes[0], 1)
            mns_tmp.remove(mns[i])
            self.assert_mnlists(mns_tmp)
            new_rpc_info = self.nodes[0].protx("info", old_protx_hash, old_blockhash)
            del old_rpc_info["metaInfo"]
            del new_rpc_info["metaInfo"]
            assert_equal(new_rpc_info, old_rpc_info)
        new_listdiff = self.nodes[0].protx("listdiff", 1, old_tip)
        assert_equal(new_listdiff, old_listdiff)

        self.log.info("test that reverting the blockchain on a single node results in the mnlist to be reverted as well")
        for i in range(spend_mns_count):
            self.nodes[0].invalidateblock(self.nodes[0].getbestblockhash())
            mns_tmp.append(mns[spend_mns_count - 1 - i])
            self.assert_mnlist(self.nodes[0], mns_tmp)

        self.log.info("cause a reorg with a double spend and check that mnlists are still correct on all nodes")
        self.mine_double_spend(mns, self.nodes[0], dummy_txins, self.nodes[0].getnewaddress())
        self.generate(self.nodes[0], spend_mns_count)
        self.assert_mnlists(mns_tmp)

        self.log.info("test mn payment enforcement with deterministic MNs")
        for i in range(20):
            node = self.nodes[i % len(self.nodes)]
            self.test_invalid_mn_payment(mns, node)
            self.generate(self.nodes[0], 1)

        self.log.info("testing ProUpServTx")
        for mn in mns:
            self.test_protx_update_service(mn)

        self.log.info("testing P2SH/multisig for payee addresses")

        # Create 1 of 2 multisig
        addr1 = self.nodes[0].getnewaddress()
        addr2 = self.nodes[0].getnewaddress()

        addr1Obj = self.nodes[0].getaddressinfo(addr1)
        addr2Obj = self.nodes[0].getaddressinfo(addr2)

        multisig = self.nodes[0].createmultisig(1, [addr1Obj['pubkey'], addr2Obj['pubkey']])['address']
        self.update_mn_payee(mns[0], multisig)
        found_multisig_payee = False
        for _ in range(len(mns)):
            bt = self.nodes[0].getblocktemplate()
            expected_payee = bt['masternode'][0]['payee']
            expected_amount = bt['masternode'][0]['amount']
            self.generate(self.nodes[0], 1)
            if expected_payee == multisig:
                block = self.nodes[0].getblock(self.nodes[0].getbestblockhash())
                cbtx = self.nodes[0].getrawtransaction(block['tx'][0], 1)
                for out in cbtx['vout']:
                    if 'addresses' in out['scriptPubKey']:
                        if expected_payee in out['scriptPubKey']['addresses'] and out['valueSat'] == expected_amount:
                            found_multisig_payee = True
        assert found_multisig_payee

        self.log.info("testing reusing of collaterals for replaced MNs")
        for i in range(5):
            mn = mns[i]
            # a few of these will actually refer to old ProRegTx internal collaterals,
            # which should work the same as external collaterals
            new_mn = self.prepare_mn(self.nodes[0], mn.idx, mn.alias)
            new_mn.collateral_address = mn.collateral_address
            new_mn.collateral_txid = mn.collateral_txid
            new_mn.collateral_vout = mn.collateral_vout

            self.register_mn(self.nodes[0], new_mn)
            mns[i] = new_mn
            self.generate(self.nodes[0], 1)
            self.assert_mnlists(mns)
            self.log.info("restarting MN %s" % new_mn.alias)
            self.stop_node(new_mn.idx)
            self.start_mn(new_mn)
            self.sync_all()

        self.log.info("testing masternode status updates")
        # change voting address and see if changes are reflected in `masternode status` rpc output
        mn = mns[0]
        node = self.nodes[0]
        # the masternode runs: its state and status, as `masternode status` derives them
        status = mn.node.masternode("status")
        assert_equal(status["state"], "READY")
        assert_equal(status["status"], "Ready")
        old_dmnState = status["dmnState"]
        old_voting_address = old_dmnState["votingAddress"]
        new_voting_address = node.getnewaddress()
        assert old_voting_address != new_voting_address
        # also check if funds from payout address are used when no fee source address is specified
        node.sendtoaddress(mn.rewards_address, 0.001)
        node.protx('update_registrar' if softfork_active(node, 'v19') else 'update_registrar_legacy', mn.protx_hash, "", new_voting_address, "")
        self.generate(node, 1)
        new_dmnState = mn.node.masternode("status")["dmnState"]
        new_voting_address_from_rpc = new_dmnState["votingAddress"]
        assert new_voting_address_from_rpc == new_voting_address
        # make sure payoutAddress is the same as before
        assert old_dmnState["payoutAddress"] == new_dmnState["payoutAddress"]

    def dip3_inactive_message(self, node):
        """The exact message src/rpc/evo.cpp builds for a pre-activation ProTx.

        Recomputed from the node's own height rather than hardcoded, so the
        singular and plural forms are both derived the same way the source
        derives them and the test cannot drift from a changed activation
        height.
        """
        current_height = node.getblockcount()
        next_block_height = current_height + 1
        activation_height = 135
        blocks_to_mine = max(activation_height - next_block_height, 0)
        return (
            "DIP0003 is not active yet; ProTx transactions are valid starting at block height %d "
            "(current chain height %d, next block height %d). Mine %d more block%s or restart "
            "this regtest/devnet chain with DIP3 activation parameters that are already active."
            % (activation_height, current_height, next_block_height, blocks_to_mine,
               "" if blocks_to_mine == 1 else "s")
        )

    def assert_protx_rejected(self, node, mn):
        """Both ProTx construction forms must be refused, with the same message.

        register_fund creates its own collateral inside the ProRegTx;
        register refers to an external one. They reach the gate by different
        paths, so one passing says nothing about the other.
        """
        expected = self.dip3_inactive_message(node)
        register_fund = 'register_fund' if softfork_active(node, 'v19') else 'register_fund_legacy'
        register = 'register' if softfork_active(node, 'v19') else 'register_legacy'

        assert_raises_rpc_error(
            -25, expected, node.protx, register_fund,
            node.getnewaddress(), '127.0.0.1:%d' % mn.p2p_port, mn.ownerAddr,
            mn.operatorAddr, mn.votingAddr, mn.operator_reward,
            node.getnewaddress(), mn.fundsAddr)

        assert_raises_rpc_error(
            -25, expected, node.protx, register,
            mn.collateral_txid, mn.collateral_vout, '127.0.0.1:%d' % mn.p2p_port,
            mn.ownerAddr, mn.operatorAddr, mn.votingAddr, mn.operator_reward,
            node.getnewaddress(), mn.fundsAddr)

    def test_protx_rejected_before_activation(self, mn):
        node = self.nodes[0]
        node.sendtoaddress(mn.fundsAddr, 1000.001)
        self.generate(node, 1, sync_fun=self.no_op)

        # Plural form, well below the activation height.
        assert node.getblockcount() < 133
        # The sentence continues after the count, so the phrase carries a
        # trailing space and no full stop: "Mine 12 more blocks or restart...".
        # Asserting "Mine 1 more block." here would pass for the wrong reason at
        # every height, which is how the first version of this test was wrong.
        assert SINGULAR_PHRASE not in self.dip3_inactive_message(node)
        assert " more blocks or restart " in self.dip3_inactive_message(node)
        self.log.info("ProTx is refused %d blocks before dip3 activation" %
                      (135 - node.getblockcount() - 1))
        self.assert_protx_rejected(node, mn)

        # Singular form, one block short. blocks_to_mine is
        # activation - (tip + 1), so tip 133 is the only height that produces
        # "Mine 1 more block"; at tip 134 the next block is 135 and the gate
        # already lets the call through.
        self.generate(node, 133 - node.getblockcount(), sync_fun=self.no_op)
        assert_equal(node.getblockcount(), 133)
        assert SINGULAR_PHRASE in self.dip3_inactive_message(node)
        self.log.info("ProTx is refused with the singular message at the last blocked height")
        self.assert_protx_rejected(node, mn)

        # One block later the gate opens. Nothing is submitted here: the rest
        # of this test registers both forms after activation and would fail if
        # they did not work, and registering an extra masternode at the
        # boundary would falsify the counts those later stages assert.
        self.generate(node, 1, sync_fun=self.no_op)
        assert_equal(node.getblockcount(), 134)
        assert "Mine 0 more blocks or restart " in self.dip3_inactive_message(node)

    def prepare_mn(self, node, idx, alias):
        mn = Masternode()
        mn.idx = idx
        mn.alias = alias
        mn.p2p_port = p2p_port(mn.idx)
        mn.operator_reward = (mn.idx % self.num_initial_mn)

        blsKey = node.bls('generate') if softfork_active(node, 'v19') else node.bls('generate', True)
        mn.fundsAddr = node.getnewaddress()
        mn.ownerAddr = node.getnewaddress()
        mn.operatorAddr = blsKey['public']
        mn.votingAddr = mn.ownerAddr
        mn.blsMnkey = blsKey['secret']

        return mn

    def lock_collateral(self, node, mn):
        """Keep automatic coin selection away from a masternode collateral.

        On this fork a proof-of-work coinbase pays 11,000,000 DFCN, so a
        1000-DFCN collateral parked in the controller wallet is by a wide margin
        its smallest spendable output. Knapsack's lowest-larger rule then picks
        exactly that output to fund a 0.001 fee payment, the collateral ends up
        spent in the mempool, and the following `protx register` is rejected as
        `protx-dup` by existsProviderTxConflict's
        `mapNextTx.count(proTx.collateralOutpoint)` branch -- "another tx spends
        the collateral". On Dash regtest the 500-DASH coinbases and their change
        are smaller than the collateral, so the fixture never hit this.

        Locking is the right lever because it changes only this wallet's
        selection, not the selection algorithm, and it leaves explicit inputs
        alone: spend_mn_collateral names its outpoint in createrawtransaction
        and still works while the lock is held.

        Idempotent, because the two ways a collateral comes into being do not
        agree about this: `protx register_fund` locks the output it creates,
        while a plain `sendtoaddress` of 1000 does not. That asymmetry is the
        whole of the bug -- the externally funded collateral was the unprotected
        one -- and asking twice must not be an error.
        """
        assert mn.collateral_vout is not None
        outpoint = {'txid': mn.collateral_txid, 'vout': mn.collateral_vout}
        if outpoint not in node.listlockunspent():
            node.lockunspent(False, [outpoint])
        assert outpoint in node.listlockunspent()

    def create_mn_collateral(self, node, mn):
        mn.collateral_address = node.getnewaddress()
        mn.collateral_txid = node.sendtoaddress(mn.collateral_address, 1000)
        mn.collateral_vout = None
        self.generate(node, 1, sync_fun=self.no_op)

        rawtx = node.getrawtransaction(mn.collateral_txid, 1)
        for txout in rawtx['vout']:
            if txout['value'] == Decimal(1000):
                mn.collateral_vout = txout['n']
                break
        assert mn.collateral_vout is not None
        self.lock_collateral(node, mn)

    # register a protx MN and also fund it (using collateral inside ProRegTx)
    def register_fund_mn(self, node, mn):
        node.sendtoaddress(mn.fundsAddr, 1000.001)
        mn.collateral_address = node.getnewaddress()
        mn.rewards_address = node.getnewaddress()

        mn.protx_hash = node.protx('register_fund' if softfork_active(node, 'v19') else 'register_fund_legacy', mn.collateral_address, '127.0.0.1:%d' % mn.p2p_port, mn.ownerAddr, mn.operatorAddr, mn.votingAddr, mn.operator_reward, mn.rewards_address, mn.fundsAddr)
        mn.collateral_txid = mn.protx_hash
        mn.collateral_vout = None

        rawtx = node.getrawtransaction(mn.collateral_txid, 1)
        for txout in rawtx['vout']:
            if txout['value'] == Decimal(1000):
                mn.collateral_vout = txout['n']
                break
        assert mn.collateral_vout is not None
        # The ProRegTx's own collateral output is in this wallet too, and is
        # just as attractive to coin selection as an external one.
        self.lock_collateral(node, mn)

    # create a protx MN which refers to an existing collateral
    def register_mn(self, node, mn):
        node.sendtoaddress(mn.fundsAddr, 0.001)
        mn.rewards_address = node.getnewaddress()

        mn.protx_hash = node.protx('register' if softfork_active(node, 'v19') else 'register_legacy', mn.collateral_txid, mn.collateral_vout, '127.0.0.1:%d' % mn.p2p_port, mn.ownerAddr, mn.operatorAddr, mn.votingAddr, mn.operator_reward, mn.rewards_address, mn.fundsAddr)
        self.generate(node, 1, sync_fun=self.no_op)

    def start_mn(self, mn):
        if len(self.nodes) <= mn.idx:
            self.add_nodes(mn.idx - len(self.nodes) + 1)
            assert len(self.nodes) == mn.idx + 1
        self.start_node(mn.idx, extra_args = self.extra_args + ['-masternodeblsprivkey=%s' % mn.blsMnkey])
        force_finish_mnsync(self.nodes[mn.idx])
        mn.node = self.nodes[mn.idx]
        self.connect_nodes(mn.idx, 0)
        self.sync_all()

    def spend_mn_collateral(self, mn, with_dummy_input_output=False):
        return self.spend_input(mn.collateral_txid, mn.collateral_vout, 1000, with_dummy_input_output)

    def update_mn_payee(self, mn, payee):
        self.nodes[0].sendtoaddress(mn.fundsAddr, 0.001)
        self.nodes[0].protx('update_registrar' if softfork_active(self.nodes[0], 'v19') else 'update_registrar_legacy', mn.protx_hash, '', '', payee, mn.fundsAddr)
        self.generate(self.nodes[0], 1)
        info = self.nodes[0].protx('info', mn.protx_hash)
        assert info['state']['payoutAddress'] == payee

    def test_protx_update_service(self, mn):
        self.nodes[0].sendtoaddress(mn.fundsAddr, 0.001)
        self.nodes[0].protx('update_service', mn.protx_hash, '127.0.0.2:%d' % mn.p2p_port, mn.blsMnkey, "", mn.fundsAddr)
        self.generate(self.nodes[0], 1)
        for node in self.nodes:
            protx_info = node.protx('info', mn.protx_hash)
            mn_list = node.masternode('list')
            assert_equal(protx_info['state']['service'], '127.0.0.2:%d' % mn.p2p_port)
            assert_equal(mn_list['%s-%d' % (mn.collateral_txid, mn.collateral_vout)]['address'], '127.0.0.2:%d' % mn.p2p_port)

        # undo
        self.nodes[0].protx('update_service', mn.protx_hash, '127.0.0.1:%d' % mn.p2p_port, mn.blsMnkey, "", mn.fundsAddr)
        self.generate(self.nodes[0], 1, sync_fun=self.no_op)

    def assert_mnlists(self, mns):
        for node in self.nodes:
            self.assert_mnlist(node, mns)

    def assert_mnlist(self, node, mns):
        if not self.compare_mnlist(node, mns):
            expected = []
            for mn in mns:
                expected.append('%s-%d' % (mn.collateral_txid, mn.collateral_vout))
            self.log.error('mnlist: ' + str(node.masternode('list', 'status')))
            self.log.error('expected: ' + str(expected))
            raise AssertionError("mnlists does not match provided mns")

    def compare_mnlist(self, node, mns):
        mnlist = node.masternode('list', 'status')
        for mn in mns:
            s = '%s-%d' % (mn.collateral_txid, mn.collateral_vout)
            if s not in mnlist:
                return False
            mnlist.pop(s, None)
        if len(mnlist) != 0:
            return False
        return True

    def spend_input(self, txid, vout, amount, with_dummy_input_output=False):
        # with_dummy_input_output is useful if you want to test reorgs with double spends of the TX without touching the actual txid/vout
        address = self.nodes[0].getnewaddress()

        txins = [
            {'txid': txid, 'vout': vout}
        ]
        targets = {address: amount}

        dummy_txin = None
        if with_dummy_input_output:
            dummyaddress = self.nodes[0].getnewaddress()
            unspent = self.nodes[0].listunspent(110)
            for u in unspent:
                if u['amount'] > Decimal(1):
                    dummy_txin = {'txid': u['txid'], 'vout': u['vout']}
                    txins.append(dummy_txin)
                    targets[dummyaddress] = float(u['amount'] - Decimal(0.0001))
                    break

        rawtx = self.nodes[0].createrawtransaction(txins, targets)
        rawtx = self.nodes[0].fundrawtransaction(rawtx)['hex']
        rawtx = self.nodes[0].signrawtransactionwithwallet(rawtx)['hex']
        self.nodes[0].sendrawtransaction(rawtx)

        return dummy_txin

    def mine_block(self, mns, node, vtx=None, mn_payee=None, mn_amount=None, expected_error=None):
        block = create_block_with_mnpayments(mns, node, vtx, mn_payee, mn_amount)
        result = node.submitblock(block.serialize().hex())
        if expected_error is not None and result != expected_error:
            raise AssertionError('mining the block should have failed with error %s, but submitblock returned %s' % (expected_error, result))
        elif expected_error is None and result is not None:
            raise AssertionError('submitblock returned %s' % (result))

    def mine_double_spend(self, mns, node, txins, target_address):
        amount = Decimal(0)
        for txin in txins:
            txout = node.gettxout(txin['txid'], txin['vout'], False)
            amount += txout['value']
        amount -= Decimal("0.001") # fee

        rawtx = node.createrawtransaction(txins, {target_address: amount})
        rawtx = node.signrawtransactionwithwallet(rawtx)['hex']
        tx = tx_from_hex(rawtx)

        self.mine_block(mns, node, [tx])

    def test_invalid_mn_payment(self, mns, node):
        mn_payee = self.nodes[0].getnewaddress()
        self.mine_block(mns, node, mn_payee=mn_payee, expected_error='bad-cb-payee')
        self.mine_block(mns, node, mn_amount=1, expected_error='bad-cb-payee')

if __name__ == '__main__':
    DIP3Test().main()
