// Copyright (c) 2018-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/util/logging.h>
#include <test/util/net.h>
#include <test/util/setup_common.h>

#include <banman.h>
#include <base58.h>
#include <chainparams.h>
#include <consensus/validation.h>
#include <deploymentstatus.h>
#include <key_io.h>
#include <messagesigner.h>
#include <net.h>
#include <net_processing.h>
#include <netbase.h>
#include <netmessagemaker.h>
#include <node/chainstate.h>
#include <node/miner.h>
#include <policy/policy.h>
#include <protocol.h>
#include <script/interpreter.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/standard.h>
#include <shutdown.h>
#include <spork.h>
#include <txmempool.h>
#include <validation.h>
#include <warnings.h>

#include <evo/chainhelper.h>
#include <evo/deterministicmns.h>
#include <evo/evodb.h>
#include <governance/classes.h>
#include <masternode/node.h>
#include <masternode/payments.h>
#include <evo/simplifiedmns.h>
#include <llmq/context.h>
#include <evo/providertx.h>
#include <evo/specialtx.h>
#include <llmq/dkgsession.h>
#include <llmq/instantsend.h>
#include <llmq/utils.h>
#include <logging.h>
#include <masternode/meta.h>

#include <boost/test/unit_test.hpp>

using SimpleUTXOMap = std::map<COutPoint, std::pair<int, CAmount>>;

static SimpleUTXOMap BuildSimpleUtxoMap(const std::vector<CTransactionRef>& txs)
{
    SimpleUTXOMap utxos;
    for (size_t i = 0; i < txs.size(); i++) {
        auto& tx = txs[i];
        for (size_t j = 0; j < tx->vout.size(); j++) {
            utxos.emplace(COutPoint(tx->GetHash(), j), std::make_pair((int)i + 1, tx->vout[j].nValue));
        }
    }
    return utxos;
}

static std::vector<COutPoint> SelectUTXOs(const CChain& active_chain, SimpleUTXOMap& utoxs, CAmount amount, CAmount& changeRet)
{
    changeRet = 0;

    std::vector<COutPoint> selectedUtxos;
    CAmount selectedAmount = 0;
    while (!utoxs.empty()) {
        bool found = false;
        for (auto it = utoxs.begin(); it != utoxs.end(); ++it) {
            if (active_chain.Height() - it->second.first < 101) {
                continue;
            }

            found = true;
            selectedAmount += it->second.second;
            selectedUtxos.emplace_back(it->first);
            utoxs.erase(it);
            break;
        }
        BOOST_REQUIRE(found);
        if (selectedAmount >= amount) {
            changeRet = selectedAmount - amount;
            break;
        }
    }

    return selectedUtxos;
}

static void FundTransaction(const CChain& active_chain, CMutableTransaction& tx, SimpleUTXOMap& utoxs, const CScript& scriptPayout, CAmount amount, const CKey& coinbaseKey)
{
    CAmount change;
    auto inputs = SelectUTXOs(active_chain, utoxs, amount, change);
    for (size_t i = 0; i < inputs.size(); i++) {
        tx.vin.emplace_back(CTxIn(inputs[i]));
    }
    tx.vout.emplace_back(CTxOut(amount, scriptPayout));
    if (change != 0) {
        tx.vout.emplace_back(CTxOut(change, scriptPayout));
    }
}

static void SignTransaction(const CTxMemPool& mempool, CMutableTransaction& tx, const CKey& coinbaseKey)
{
    FillableSigningProvider tempKeystore;
    tempKeystore.AddKeyPubKey(coinbaseKey, coinbaseKey.GetPubKey());

    for (size_t i = 0; i < tx.vin.size(); i++) {
        uint256 hashBlock;
        CTransactionRef txFrom = GetTransaction(/* block_index */ nullptr, &mempool, tx.vin[i].prevout.hash, Params().GetConsensus(), hashBlock);
        BOOST_REQUIRE(txFrom);
        BOOST_REQUIRE(SignSignature(tempKeystore, *txFrom, tx, i, SIGHASH_ALL));
    }
}

static CMutableTransaction CreateProRegTx(const CChain& active_chain, const CTxMemPool& mempool, SimpleUTXOMap& utxos, int port, const CScript& scriptPayout, const CKey& coinbaseKey, CKey& ownerKeyRet, CBLSSecretKey& operatorKeyRet, uint16_t operator_reward = 0)
{
    ownerKeyRet.MakeNewKey(true);
    operatorKeyRet.MakeNewKey();

    CProRegTx proTx;
    proTx.nVersion = CProRegTx::GetVersion(!bls::bls_legacy_scheme);
    proTx.collateralOutpoint.n = 0;
    proTx.addr = LookupNumeric("1.1.1.1", port);
    proTx.keyIDOwner = ownerKeyRet.GetPubKey().GetID();
    proTx.pubKeyOperator.Set(operatorKeyRet.GetPublicKey(), bls::bls_legacy_scheme.load());
    proTx.keyIDVoting = ownerKeyRet.GetPubKey().GetID();
    proTx.nOperatorReward = operator_reward;
    proTx.scriptPayout = scriptPayout;

    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_PROVIDER_REGISTER;
    FundTransaction(active_chain, tx, utxos, scriptPayout, dmn_types::BuildMnStruct(MnType::Regular).collat_amount, coinbaseKey);
    proTx.inputsHash = CalcTxInputsHash(CTransaction(tx));
    SetTxPayload(tx, proTx);
    SignTransaction(mempool, tx, coinbaseKey);

    return tx;
}

//! `fee` is paid out of the change.
static CMutableTransaction CreateProUpServTx(const CChain& active_chain, const CTxMemPool& mempool, SimpleUTXOMap& utxos, const uint256& proTxHash, const CBLSSecretKey& operatorKey, int port, const CScript& scriptOperatorPayout, const CKey& coinbaseKey, CAmount fee = 0)
{
    CProUpServTx proTx;
    proTx.nVersion = CProUpRevTx::GetVersion(!bls::bls_legacy_scheme);
    proTx.proTxHash = proTxHash;
    proTx.addr = LookupNumeric("1.1.1.1", port);
    proTx.scriptOperatorPayout = scriptOperatorPayout;

    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_PROVIDER_UPDATE_SERVICE;
    FundTransaction(active_chain, tx, utxos, GetScriptForDestination(PKHash(coinbaseKey.GetPubKey())), 1 * COIN + fee, coinbaseKey);
    tx.vout[0].nValue -= fee;
    proTx.inputsHash = CalcTxInputsHash(CTransaction(tx));
    proTx.sig = operatorKey.Sign(::SerializeHash(proTx), bls::bls_legacy_scheme);
    SetTxPayload(tx, proTx);
    SignTransaction(mempool, tx, coinbaseKey);

    return tx;
}

//! `fee` is paid out of the change.
static CMutableTransaction CreateProUpRegTx(const CChain& active_chain, const CTxMemPool& mempool, SimpleUTXOMap& utxos, const uint256& proTxHash, const CKey& mnKey, const CBLSPublicKey& pubKeyOperator, const CKeyID& keyIDVoting, const CScript& scriptPayout, const CKey& coinbaseKey, CAmount fee = 0)
{
    CProUpRegTx proTx;
    proTx.nVersion = CProUpRegTx::GetVersion(!bls::bls_legacy_scheme);
    proTx.proTxHash = proTxHash;
    proTx.pubKeyOperator.Set(pubKeyOperator, bls::bls_legacy_scheme.load());
    proTx.keyIDVoting = keyIDVoting;
    proTx.scriptPayout = scriptPayout;

    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_PROVIDER_UPDATE_REGISTRAR;
    FundTransaction(active_chain, tx, utxos, GetScriptForDestination(PKHash(coinbaseKey.GetPubKey())), 1 * COIN + fee, coinbaseKey);
    tx.vout[0].nValue -= fee;
    proTx.inputsHash = CalcTxInputsHash(CTransaction(tx));
    CHashSigner::SignHash(::SerializeHash(proTx), mnKey, proTx.vchSig);
    SetTxPayload(tx, proTx);
    SignTransaction(mempool, tx, coinbaseKey);

    return tx;
}

//! `fee` is paid out of the change.
static CMutableTransaction CreateProUpRevTx(const CChain& active_chain, const CTxMemPool& mempool, SimpleUTXOMap& utxos, const uint256& proTxHash, const CBLSSecretKey& operatorKey, const CKey& coinbaseKey, CAmount fee = 0)
{
    CProUpRevTx proTx;
    proTx.nVersion = CProUpRevTx::GetVersion(!bls::bls_legacy_scheme);
    proTx.proTxHash = proTxHash;

    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_PROVIDER_UPDATE_REVOKE;
    FundTransaction(active_chain, tx, utxos, GetScriptForDestination(PKHash(coinbaseKey.GetPubKey())), 1 * COIN + fee, coinbaseKey);
    tx.vout[0].nValue -= fee;
    proTx.inputsHash = CalcTxInputsHash(CTransaction(tx));
    proTx.sig = operatorKey.Sign(::SerializeHash(proTx), bls::bls_legacy_scheme);
    SetTxPayload(tx, proTx);
    SignTransaction(mempool, tx, coinbaseKey);

    return tx;
}

template<typename ProTx>
static CMutableTransaction MalleateProTxPayout(const CMutableTransaction& tx)
{
    auto opt_protx = GetTxPayload<ProTx>(tx);
    BOOST_REQUIRE(opt_protx.has_value());
    auto& protx = *opt_protx;

    CKey key;
    key.MakeNewKey(false);
    protx.scriptPayout = GetScriptForDestination(PKHash(key.GetPubKey()));

    CMutableTransaction tx2 = tx;
    SetTxPayload(tx2, protx);

    return tx2;
}

// A masternode collateral cannot be spent for minStaticCollateral blocks after
// registration (8,064 -- about two weeks). Fixtures that exist to exercise what
// happens *after* a collateral is spent would have to mine that many blocks to
// reach it, so they suspend the maturity for the one block that does the spend
// and restore it immediately. The rule itself is covered by collateral_tests.
struct ScopedCollateralMaturityOverride {
    explicit ScopedCollateralMaturityOverride(Consensus::Params& params) :
        m_params(params), m_saved(params.minStaticCollateral)
    {
        m_params.minStaticCollateral = 0;
    }
    ~ScopedCollateralMaturityOverride() { m_params.minStaticCollateral = m_saved; }
    Consensus::Params& m_params;
    const int m_saved;
};

static CScript GenerateRandomAddress()
{
    CKey key;
    key.MakeNewKey(false);
    return GetScriptForDestination(PKHash(key.GetPubKey()));
}

static CDeterministicMNCPtr FindPayoutDmn(CDeterministicMNManager& dmnman, const CBlock& block)
{
    auto dmnList = dmnman.GetListAtChainTip();

    for (const auto& txout : block.vtx[0]->vout) {
        CDeterministicMNCPtr found;
        dmnList.ForEachMNShared(true, [&](const CDeterministicMNCPtr& dmn) {
            if (found == nullptr && txout.scriptPubKey == dmn->pdmnState->scriptPayout) {
                found = dmn;
            }
        });
        if (found != nullptr) {
            return found;
        }
    }
    return nullptr;
}

static bool CheckTransactionSignature(const CTxMemPool& mempool, const CMutableTransaction& tx)
{
    for (unsigned int i = 0; i < tx.vin.size(); i++) {
        const auto& txin = tx.vin[i];
        uint256 hashBlock;
        CTransactionRef txFrom = GetTransaction(/* block_index */ nullptr, &mempool, txin.prevout.hash, Params().GetConsensus(), hashBlock);
        BOOST_REQUIRE(txFrom);

        CAmount amount = txFrom->vout[txin.prevout.n].nValue;
        if (!VerifyScript(txin.scriptSig, txFrom->vout[txin.prevout.n].scriptPubKey, STANDARD_SCRIPT_VERIFY_FLAGS, MutableTransactionSignatureChecker(&tx, i, amount, MissingDataBehavior::ASSERT_FAIL))) {
            return false;
        }
    }
    return true;
}

void FuncDIP3Activation(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    CKey ownerKey;
    CBLSSecretKey operatorKey;
    CTxDestination payoutDest = DecodeDestination("yRq1Ky1AfFmf597rnotj7QRxsDUKePVWNF");
    auto tx = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1, GetScriptForDestination(payoutDest), setup.coinbaseKey, ownerKey, operatorKey);
    std::vector<CMutableTransaction> txns = {tx};

    int nHeight = chainman.ActiveChain().Height();

    // We start one block before DIP3 activation, so mining a block with a DIP3 transaction should fail
    auto block = std::make_shared<CBlock>(setup.CreateBlock(txns, setup.coinbaseKey, chainman.ActiveChainstate()));
    chainman.ProcessNewBlock(Params(), block, true, nullptr);
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight);
    BOOST_REQUIRE(block->GetHash() != chainman.ActiveChain().Tip()->GetBlockHash());
    BOOST_REQUIRE(!dmnman.GetListAtChainTip().HasMN(tx.GetHash()));

    // This block should activate DIP3
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);
    // Mining a block with a DIP3 transaction should succeed now
    block = std::make_shared<CBlock>(setup.CreateBlock(txns, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 2);
    BOOST_CHECK_EQUAL(block->GetHash(), chainman.ActiveChain().Tip()->GetBlockHash());
    BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(tx.GetHash()));
};

void FuncV19Activation(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);

    BOOST_REQUIRE(!DeploymentActiveAfter(chainman.ActiveChain().Tip(), Params().GetConsensus(), Consensus::DEPLOYMENT_V19));

    // create
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    CKey owner_key;
    CBLSSecretKey operator_key;
    CKey collateral_key;
    collateral_key.MakeNewKey(true);
    auto collateralScript = GetScriptForDestination(PKHash(collateral_key.GetPubKey()));
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1, collateralScript, setup.coinbaseKey, owner_key, operator_key);
    auto tx_reg_hash = tx_reg.GetHash();

    int nHeight = chainman.ActiveChain().Height();

    auto block = std::make_shared<CBlock>(setup.CreateBlock({tx_reg}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    BOOST_REQUIRE(!DeploymentActiveAfter(chainman.ActiveChain().Tip(), Params().GetConsensus(), Consensus::DEPLOYMENT_V19));
    ++nHeight;
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    dmnman.DoMaintenance();
    auto tip_list = dmnman.GetListAtChainTip();
    BOOST_REQUIRE(tip_list.HasMN(tx_reg_hash));
    auto pindex_create = chainman.ActiveChain().Tip();
    auto base_list = dmnman.GetListForBlock(pindex_create);
    std::vector<CDeterministicMNListDiff> diffs;

    // update
    CBLSSecretKey operator_key_new;
    operator_key_new.MakeNewKey();
    auto tx_upreg = CreateProUpRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, tx_reg_hash, owner_key, operator_key_new.GetPublicKey(), owner_key.GetPubKey().GetID(), collateralScript, setup.coinbaseKey);

    block = std::make_shared<CBlock>(setup.CreateBlock({tx_upreg}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    BOOST_REQUIRE(!DeploymentActiveAfter(chainman.ActiveChain().Tip(), Params().GetConsensus(), Consensus::DEPLOYMENT_V19));
    ++nHeight;
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    dmnman.DoMaintenance();
    tip_list = dmnman.GetListAtChainTip();
    BOOST_REQUIRE(tip_list.HasMN(tx_reg_hash));
    diffs.push_back(base_list.BuildDiff(tip_list));

    // spend
    CMutableTransaction tx_spend;
    COutPoint collateralOutpoint(tx_reg_hash, 0);
    tx_spend.vin.emplace_back(collateralOutpoint);
    tx_spend.vout.emplace_back(999.99 * COIN, collateralScript);

    FillableSigningProvider signing_provider;
    signing_provider.AddKeyPubKey(collateral_key, collateral_key.GetPubKey());
    // Use the full coin context for signing. The legacy single-transaction
    // overload does not prepare the spent-output data required by the modern
    // signature path.
    std::map<COutPoint, Coin> collateral_coins;
    collateral_coins.emplace(collateralOutpoint, Coin(tx_reg.vout[0], nHeight, /* fCoinBaseIn */ false, /* fCoinStakeIn */ false));
    std::map<int, bilingual_str> input_errors;
    BOOST_REQUIRE(::SignTransaction(tx_spend, &signing_provider, collateral_coins, SIGHASH_ALL, input_errors));
    const int expected_min_static_collateral = Params().GetConsensus().minStaticCollateral;
    {
        // This fixture verifies the pre-V19 deterministic list diff generated
        // by spending collateral. The current 8,064-block collateral maturity
        // rule is covered separately and would otherwise make this historical
        // fixture intractably slow.
        ScopedCollateralMaturityOverride collateral_maturity_override{
            const_cast<Consensus::Params&>(Params().GetConsensus())};

        block = std::make_shared<CBlock>(setup.CreateBlock({tx_spend}, setup.coinbaseKey, chainman.ActiveChainstate()));
        BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    }
    BOOST_CHECK_EQUAL(Params().GetConsensus().minStaticCollateral, expected_min_static_collateral);
    BOOST_REQUIRE(!DeploymentActiveAfter(chainman.ActiveChain().Tip(), Params().GetConsensus(), Consensus::DEPLOYMENT_V19));
    ++nHeight;
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    dmnman.DoMaintenance();
    diffs.push_back(tip_list.BuildDiff(dmnman.GetListAtChainTip()));
    tip_list = dmnman.GetListAtChainTip();
    BOOST_REQUIRE(!tip_list.HasMN(tx_reg_hash));
    BOOST_REQUIRE(dmnman.GetListForBlock(pindex_create).HasMN(tx_reg_hash));

    // mine another block so that it's not the last one before V19
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    BOOST_REQUIRE(!DeploymentActiveAfter(chainman.ActiveChain().Tip(), Params().GetConsensus(), Consensus::DEPLOYMENT_V19));
    ++nHeight;
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    dmnman.DoMaintenance();
    diffs.push_back(tip_list.BuildDiff(dmnman.GetListAtChainTip()));
    tip_list = dmnman.GetListAtChainTip();
    BOOST_REQUIRE(!tip_list.HasMN(tx_reg_hash));
    BOOST_REQUIRE(dmnman.GetListForBlock(pindex_create).HasMN(tx_reg_hash));

    // this block should activate V19
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    BOOST_REQUIRE(DeploymentActiveAfter(chainman.ActiveChain().Tip(), Params().GetConsensus(), Consensus::DEPLOYMENT_V19));
    ++nHeight;
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    dmnman.DoMaintenance();
    diffs.push_back(tip_list.BuildDiff(dmnman.GetListAtChainTip()));
    tip_list = dmnman.GetListAtChainTip();
    BOOST_REQUIRE(!tip_list.HasMN(tx_reg_hash));
    BOOST_REQUIRE(dmnman.GetListForBlock(pindex_create).HasMN(tx_reg_hash));

    // check mn list/diff
    CDeterministicMNListDiff dummy_diff = base_list.BuildDiff(tip_list);
    CDeterministicMNList dummmy_list = base_list.ApplyDiff(chainman.ActiveChain().Tip(), dummy_diff);
    // Lists should match
    BOOST_REQUIRE(dummmy_list == tip_list);

    // mine 10 more blocks
    for (int i = 0; i < 10; ++i)
    {
        setup.CreateAndProcessBlock({}, setup.coinbaseKey);
        BOOST_REQUIRE(
            DeploymentActiveAfter(chainman.ActiveChain().Tip(), Params().GetConsensus(), Consensus::DEPLOYMENT_V19));
        BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1 + i);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
        dmnman.DoMaintenance();
        diffs.push_back(tip_list.BuildDiff(dmnman.GetListAtChainTip()));
        tip_list = dmnman.GetListAtChainTip();
        BOOST_REQUIRE(!tip_list.HasMN(tx_reg_hash));
        BOOST_REQUIRE(dmnman.GetListForBlock(pindex_create).HasMN(tx_reg_hash));
    }

    // check mn list/diff
    const CBlockIndex* v19_index = chainman.ActiveChain().Tip()->GetAncestor(Params().GetConsensus().V19Height);
    auto v19_list = dmnman.GetListForBlock(v19_index);
    dummy_diff = v19_list.BuildDiff(tip_list);
    dummmy_list = v19_list.ApplyDiff(chainman.ActiveChain().Tip(), dummy_diff);
    BOOST_REQUIRE(dummmy_list == tip_list);

    // NOTE: this fails on v19/v19.1 with errors like:
    // "RemoveMN: Can't delete a masternode ... with a pubKeyOperator=..."
    dummy_diff = base_list.BuildDiff(tip_list);
    dummmy_list = base_list.ApplyDiff(chainman.ActiveChain().Tip(), dummy_diff);
    BOOST_REQUIRE(dummmy_list == tip_list);

    dummmy_list = base_list;
    for (const auto& diff : diffs) {
        dummmy_list = dummmy_list.ApplyDiff(chainman.ActiveChain().Tip(), diff);
    }
    BOOST_REQUIRE(dummmy_list == tip_list);
};

void FuncDIP3Protx(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);

    CKey sporkKey;
    sporkKey.MakeNewKey(false);
    setup.m_node.sporkman->SetSporkAddress(EncodeDestination(PKHash(sporkKey.GetPubKey())));
    setup.m_node.sporkman->SetPrivKey(EncodeSecret(sporkKey));

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    int nHeight = chainman.ActiveChain().Height();
    int port = 1;

    std::vector<uint256> dmnHashes;
    std::map<uint256, CKey> ownerKeys;
    std::map<uint256, CBLSSecretKey> operatorKeys;

    // register one MN per block
    for (size_t i = 0; i < 6; i++) {
        CKey ownerKey;
        CBLSSecretKey operatorKey;
        auto tx = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, port++, GenerateRandomAddress(), setup.coinbaseKey, ownerKey, operatorKey);
        dmnHashes.emplace_back(tx.GetHash());
        ownerKeys.emplace(tx.GetHash(), ownerKey);
        operatorKeys.emplace(tx.GetHash(), operatorKey);

        // also verify that payloads are not malleable after they have been signed
        // the form of ProRegTx we use here is one with a collateral included, so there is no signature inside the
        // payload itself. This means, we need to rely on script verification, which takes the hash of the extra payload
        // into account
        auto tx2 = MalleateProTxPayout<CProRegTx>(tx);
        TxValidationState dummy_state;
        // Technically, the payload is still valid...
        {
            LOCK(cs_main);
            BOOST_REQUIRE(CheckProRegTx(dmnman, CTransaction(tx), chainman.ActiveChain().Tip(), dummy_state,
                                        chainman.ActiveChainstate().CoinsTip(), true));
            BOOST_REQUIRE(CheckProRegTx(dmnman, CTransaction(tx2), chainman.ActiveChain().Tip(), dummy_state,
                                        chainman.ActiveChainstate().CoinsTip(), true));
        }
        // But the signature should not verify anymore
        BOOST_REQUIRE(CheckTransactionSignature(*(setup.m_node.mempool), tx));
        BOOST_REQUIRE(!CheckTransactionSignature(*(setup.m_node.mempool), tx2));

        setup.CreateAndProcessBlock({tx}, setup.coinbaseKey);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());

        BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);
        BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(tx.GetHash()));

        nHeight++;
    }

    int DIP0003EnforcementHeightBackup = Params().GetConsensus().DIP0003EnforcementHeight;
    const_cast<Consensus::Params&>(Params().GetConsensus()).DIP0003EnforcementHeight = chainman.ActiveChain().Height() + 1;
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    nHeight++;

    // check MN reward payments
    for (size_t i = 0; i < 20; i++) {
        auto dmnExpectedPayee = dmnman.GetListAtChainTip().GetMNPayee(chainman.ActiveChain().Tip());
        BOOST_ASSERT(dmnExpectedPayee);

        CBlock block = setup.CreateAndProcessBlock({}, setup.coinbaseKey);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
        BOOST_REQUIRE(!block.vtx.empty());

        auto dmnPayout = FindPayoutDmn(dmnman, block);
        BOOST_REQUIRE(dmnPayout != nullptr);
        BOOST_CHECK_EQUAL(dmnPayout->proTxHash.ToString(), dmnExpectedPayee->proTxHash.ToString());

        nHeight++;
    }

    // register multiple MNs per block
    for (size_t i = 0; i < 3; i++) {
        std::vector<CMutableTransaction> txns;
        for (size_t j = 0; j < 3; j++) {
            CKey ownerKey;
            CBLSSecretKey operatorKey;
            auto tx = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, port++, GenerateRandomAddress(), setup.coinbaseKey, ownerKey, operatorKey);
            dmnHashes.emplace_back(tx.GetHash());
            ownerKeys.emplace(tx.GetHash(), ownerKey);
            operatorKeys.emplace(tx.GetHash(), operatorKey);
            txns.emplace_back(tx);
        }
        setup.CreateAndProcessBlock(txns, setup.coinbaseKey);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
        BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);

        for (size_t j = 0; j < 3; j++) {
            BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(txns[j].GetHash()));
        }

        nHeight++;
    }

    // test ProUpServTx
    auto tx = CreateProUpServTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, dmnHashes[0], operatorKeys[dmnHashes[0]], 1000, CScript(), setup.coinbaseKey);
    setup.CreateAndProcessBlock({tx}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);
    nHeight++;

    auto dmn = dmnman.GetListAtChainTip().GetMN(dmnHashes[0]);
    BOOST_REQUIRE(dmn != nullptr && dmn->pdmnState->addr.GetPort() == 1000);

    // test ProUpRevTx
    tx = CreateProUpRevTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, dmnHashes[0], operatorKeys[dmnHashes[0]], setup.coinbaseKey);
    setup.CreateAndProcessBlock({tx}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);
    nHeight++;

    dmn = dmnman.GetListAtChainTip().GetMN(dmnHashes[0]);
    BOOST_REQUIRE(dmn != nullptr && dmn->pdmnState->GetBannedHeight() == nHeight);

    // test that the revoked MN does not get paid anymore
    for (size_t i = 0; i < 20; i++) {
        auto dmnExpectedPayee = dmnman.GetListAtChainTip().GetMNPayee(chainman.ActiveChain().Tip());
        BOOST_REQUIRE(dmnExpectedPayee && dmnExpectedPayee->proTxHash != dmnHashes[0]);

        CBlock block = setup.CreateAndProcessBlock({}, setup.coinbaseKey);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
        BOOST_REQUIRE(!block.vtx.empty());

        auto dmnPayout = FindPayoutDmn(dmnman, block);
        BOOST_REQUIRE(dmnPayout != nullptr);
        BOOST_CHECK_EQUAL(dmnPayout->proTxHash.ToString(), dmnExpectedPayee->proTxHash.ToString());

        nHeight++;
    }

    // test reviving the MN
    CBLSSecretKey newOperatorKey;
    newOperatorKey.MakeNewKey();
    dmn = dmnman.GetListAtChainTip().GetMN(dmnHashes[0]);
    tx = CreateProUpRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, dmnHashes[0], ownerKeys[dmnHashes[0]], newOperatorKey.GetPublicKey(), ownerKeys[dmnHashes[0]].GetPubKey().GetID(), dmn->pdmnState->scriptPayout, setup.coinbaseKey);
    // check malleability protection again, but this time by also relying on the signature inside the ProUpRegTx
    auto tx2 = MalleateProTxPayout<CProUpRegTx>(tx);
    TxValidationState dummy_state;
    {
        LOCK(cs_main);
        BOOST_REQUIRE(CheckProUpRegTx(dmnman, CTransaction(tx), chainman.ActiveChain().Tip(), dummy_state,
                                      chainman.ActiveChainstate().CoinsTip(), true));
        BOOST_REQUIRE(!CheckProUpRegTx(dmnman, CTransaction(tx2), chainman.ActiveChain().Tip(), dummy_state,
                                       chainman.ActiveChainstate().CoinsTip(), true));
    }
    BOOST_REQUIRE(CheckTransactionSignature(*(setup.m_node.mempool), tx));
    BOOST_REQUIRE(!CheckTransactionSignature(*(setup.m_node.mempool), tx2));
    // now process the block
    setup.CreateAndProcessBlock({tx}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);
    nHeight++;

    tx = CreateProUpServTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, dmnHashes[0], newOperatorKey, 100, CScript(), setup.coinbaseKey);
    setup.CreateAndProcessBlock({tx}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);
    nHeight++;

    dmn = dmnman.GetListAtChainTip().GetMN(dmnHashes[0]);
    BOOST_REQUIRE(dmn != nullptr && dmn->pdmnState->addr.GetPort() == 100);
    BOOST_REQUIRE(dmn != nullptr && !dmn->pdmnState->IsBanned());

    // test that the revived MN gets payments again
    bool foundRevived = false;
    for (size_t i = 0; i < 20; i++) {
        auto dmnExpectedPayee = dmnman.GetListAtChainTip().GetMNPayee(chainman.ActiveChain().Tip());
        BOOST_ASSERT(dmnExpectedPayee);
        if (dmnExpectedPayee->proTxHash == dmnHashes[0]) {
            foundRevived = true;
        }

        CBlock block = setup.CreateAndProcessBlock({}, setup.coinbaseKey);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
        BOOST_REQUIRE(!block.vtx.empty());

        auto dmnPayout = FindPayoutDmn(dmnman, block);
        BOOST_REQUIRE(dmnPayout != nullptr);
        BOOST_CHECK_EQUAL(dmnPayout->proTxHash.ToString(), dmnExpectedPayee->proTxHash.ToString());

        nHeight++;
    }
    BOOST_REQUIRE(foundRevived);

    const_cast<Consensus::Params&>(Params().GetConsensus()).DIP0003EnforcementHeight = DIP0003EnforcementHeightBackup;
}

void FuncTestMempoolReorg(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());

    int nHeight = chainman.ActiveChain().Height();
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    CKey ownerKey;
    CKey payoutKey;
    CKey collateralKey;
    CBLSSecretKey operatorKey;

    ownerKey.MakeNewKey(true);
    payoutKey.MakeNewKey(true);
    collateralKey.MakeNewKey(true);
    operatorKey.MakeNewKey();

    auto scriptPayout = GetScriptForDestination(PKHash(payoutKey.GetPubKey()));
    auto scriptCollateral = GetScriptForDestination(PKHash(collateralKey.GetPubKey()));

    // Create a MN with an external collateral
    CMutableTransaction tx_collateral;
    FundTransaction(chainman.ActiveChain(), tx_collateral, utxos, scriptCollateral, dmn_types::BuildMnStruct(MnType::Regular).collat_amount, setup.coinbaseKey);
    SignTransaction(*(setup.m_node.mempool), tx_collateral, setup.coinbaseKey);

    auto block = std::make_shared<CBlock>(setup.CreateBlock({tx_collateral}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    setup.m_node.dmnman->UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);
    BOOST_CHECK_EQUAL(block->GetHash(), chainman.ActiveChain().Tip()->GetBlockHash());

    CProRegTx payload;
    payload.nVersion = CProRegTx::GetVersion(!bls::bls_legacy_scheme);
    payload.addr = LookupNumeric("1.1.1.1", 1);
    payload.keyIDOwner = ownerKey.GetPubKey().GetID();
    payload.pubKeyOperator.Set(operatorKey.GetPublicKey(), bls::bls_legacy_scheme.load());
    payload.keyIDVoting = ownerKey.GetPubKey().GetID();
    payload.scriptPayout = scriptPayout;

    for (size_t i = 0; i < tx_collateral.vout.size(); ++i) {
        if (tx_collateral.vout[i].nValue == dmn_types::BuildMnStruct(MnType::Regular).collat_amount) {
            payload.collateralOutpoint = COutPoint(tx_collateral.GetHash(), i);
            break;
        }
    }

    CMutableTransaction tx_reg;
    tx_reg.nVersion = 3;
    tx_reg.nType = TRANSACTION_PROVIDER_REGISTER;
    FundTransaction(chainman.ActiveChain(), tx_reg, utxos, scriptPayout, dmn_types::BuildMnStruct(MnType::Regular).collat_amount, setup.coinbaseKey);
    payload.inputsHash = CalcTxInputsHash(CTransaction(tx_reg));
    CMessageSigner::SignMessage(payload.MakeSignString(), payload.vchSig, collateralKey);
    SetTxPayload(tx_reg, payload);
    SignTransaction(*(setup.m_node.mempool), tx_reg, setup.coinbaseKey);

    CTxMemPool testPool;
    if (setup.m_node.dmnman) {
        testPool.ConnectManagers(setup.m_node.dmnman.get(), setup.m_node.llmq_ctx->isman.get());
    }
    TestMemPoolEntryHelper entry;
    LOCK2(cs_main, testPool.cs);

    // Create ProUpServ and test block reorg which double-spend ProRegTx
    auto tx_up_serv = CreateProUpServTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, tx_reg.GetHash(), operatorKey, 2, CScript(), setup.coinbaseKey);
    testPool.addUnchecked(entry.FromTx(tx_up_serv));
    // A disconnected block would insert ProRegTx back into mempool
    testPool.addUnchecked(entry.FromTx(tx_reg));
    BOOST_CHECK_EQUAL(testPool.size(), 2U);

    // Create a tx that will double-spend ProRegTx
    CMutableTransaction tx_reg_ds;
    tx_reg_ds.vin = tx_reg.vin;
    tx_reg_ds.vout.emplace_back(0, CScript() << OP_RETURN);
    SignTransaction(*(setup.m_node.mempool), tx_reg_ds, setup.coinbaseKey);

    // Check mempool as if a new block with tx_reg_ds was connected instead of the old one with tx_reg
    std::vector<CTransactionRef> block_reorg;
    block_reorg.emplace_back(std::make_shared<CTransaction>(tx_reg_ds));
    testPool.removeForBlock(block_reorg, nHeight + 2);
    BOOST_CHECK_EQUAL(testPool.size(), 0U);
}

// Regression test: a ProUpRev invalidates the pending ProTxs of its masternode (here a ProUpServ and its child), and
// removeProTxKeyChangedConflicts() collects those into a std::set<uint256> before removing any of
// them. When one conflicting TX is an in-mempool descendant of another, removeRecursive() on the
// ancestor also erases the descendant, so the descendant's txid in the snapshot no longer resolves.
// Dereferencing that stale iterator aborted the node; it must be skipped instead.
//
// Reachable from CTxMemPool::removeForBlock() (any block carrying such a ProTx).
void FuncTestMempoolProTxKeyChangedConflictChain(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    const CScript scriptPayout = GetScriptForDestination(PKHash(setup.coinbaseKey.GetPubKey()));

    CKey ownerKey;
    CBLSSecretKey operatorKey;
    // Only the resulting proTxHash matters here; the registration never has to be mined because
    // none of the paths under test consult the masternode list for a ProUpServ payload.
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1, scriptPayout,
                                 setup.coinbaseKey, ownerKey, operatorKey);
    const uint256 proTxHash = tx_reg.GetHash();

    // Parent ProUpServ for that masternode.
    auto tx_parent = CreateProUpServTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, proTxHash,
                                       operatorKey, 2, CScript(), setup.coinbaseKey);
    BOOST_REQUIRE(!tx_parent.vout.empty());

    // Child ProUpServ for the same masternode, spending the parent's first output.
    FillableSigningProvider keystore;
    BOOST_REQUIRE(keystore.AddKeyPubKey(setup.coinbaseKey, setup.coinbaseKey.GetPubKey()));

    CMutableTransaction tx_child;
    tx_child.nVersion = 3;
    tx_child.nType = TRANSACTION_PROVIDER_UPDATE_SERVICE;
    tx_child.vin.emplace_back(COutPoint(tx_parent.GetHash(), 0));
    tx_child.vout.emplace_back(0, scriptPayout); // value assigned by the grind loop below

    CProUpServTx payload;
    payload.nVersion = CProUpServTx::GetVersion(!bls::bls_legacy_scheme);
    payload.proTxHash = proTxHash;
    payload.addr = LookupNumeric("1.1.1.1", 3);
    payload.inputsHash = CalcTxInputsHash(CTransaction(tx_child));
    payload.sig = operatorKey.Sign(::SerializeHash(payload), bls::bls_legacy_scheme);
    SetTxPayload(tx_child, payload);

    // Grind the child's output value until the parent's txid sorts before the child's: the
    // snapshot is an ordered set, so this makes the parent get removed first, taking the child
    // with it, and only then is the child's now-stale txid revisited. Only the output value has to
    // change -- inputsHash covers the inputs alone, so the payload and its BLS signature stay put,
    // and re-signing replaces the scriptSig outright. The child's txid is as good as random, so a
    // try succeeds with the probability that the parent's txid is below it, and a fixed number of
    // tries fails on an unlucky parent (1000 tries: about once in a thousand runs). Keep trying:
    // the loop ends with probability 1, in practice within a few tries.
    bool parent_sorts_first{false};
    for (CAmount fee = 1000; !parent_sorts_first; ++fee) {
        tx_child.vout[0].nValue = tx_parent.vout[0].nValue - fee;
        BOOST_REQUIRE(SignSignature(keystore, CTransaction(tx_parent), tx_child, 0, SIGHASH_ALL));
        parent_sorts_first = tx_parent.GetHash() < tx_child.GetHash();
    }

    // The revocation that invalidates both pending ProUpServ transactions.
    auto tx_revoke = CreateProUpRevTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, proTxHash, operatorKey,
                                      setup.coinbaseKey);

    CTxMemPool testPool;
    BOOST_REQUIRE(setup.m_node.dmnman);
    testPool.ConnectManagers(setup.m_node.dmnman.get(), setup.m_node.llmq_ctx->isman.get());
    TestMemPoolEntryHelper entry;
    LOCK2(cs_main, testPool.cs);

    testPool.addUnchecked(entry.FromTx(tx_parent));
    testPool.addUnchecked(entry.FromTx(tx_child));
    BOOST_CHECK_EQUAL(testPool.size(), 2U);

    // Pre-fix this aborted the process instead of returning.
    std::vector<CTransactionRef> block_txs{std::make_shared<CTransaction>(tx_revoke)};
    testPool.removeForBlock(block_txs, chainman.ActiveChain().Height() + 1);
    BOOST_CHECK_EQUAL(testPool.size(), 0U);
}

void FuncTestMempoolDualProregtx(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    // Create a MN
    CKey ownerKey1;
    CBLSSecretKey operatorKey1;
    auto tx_reg1 = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1, GenerateRandomAddress(), setup.coinbaseKey, ownerKey1, operatorKey1);

    // Create a MN with an external collateral that references tx_reg1
    CKey ownerKey;
    CKey payoutKey;
    CKey collateralKey;
    CBLSSecretKey operatorKey;

    ownerKey.MakeNewKey(true);
    payoutKey.MakeNewKey(true);
    collateralKey.MakeNewKey(true);
    operatorKey.MakeNewKey();

    auto scriptPayout = GetScriptForDestination(PKHash(payoutKey.GetPubKey()));

    CProRegTx payload;
    payload.addr = LookupNumeric("1.1.1.1", 2);
    payload.keyIDOwner = ownerKey.GetPubKey().GetID();
    payload.pubKeyOperator.Set(operatorKey.GetPublicKey(), bls::bls_legacy_scheme.load());
    payload.keyIDVoting = ownerKey.GetPubKey().GetID();
    payload.scriptPayout = scriptPayout;

    for (size_t i = 0; i < tx_reg1.vout.size(); ++i) {
        if (tx_reg1.vout[i].nValue == dmn_types::BuildMnStruct(MnType::Regular).collat_amount) {
            payload.collateralOutpoint = COutPoint(tx_reg1.GetHash(), i);
            break;
        }
    }

    CMutableTransaction tx_reg2;
    tx_reg2.nVersion = 3;
    tx_reg2.nType = TRANSACTION_PROVIDER_REGISTER;
    FundTransaction(chainman.ActiveChain(), tx_reg2, utxos, scriptPayout, dmn_types::BuildMnStruct(MnType::Regular).collat_amount, setup.coinbaseKey);
    payload.inputsHash = CalcTxInputsHash(CTransaction(tx_reg2));
    CMessageSigner::SignMessage(payload.MakeSignString(), payload.vchSig, collateralKey);
    SetTxPayload(tx_reg2, payload);
    SignTransaction(*(setup.m_node.mempool), tx_reg2, setup.coinbaseKey);

    CTxMemPool testPool;
    if (setup.m_node.dmnman) {
        testPool.ConnectManagers(setup.m_node.dmnman.get(), setup.m_node.llmq_ctx->isman.get());
    }
    TestMemPoolEntryHelper entry;
    LOCK2(cs_main, testPool.cs);

    testPool.addUnchecked(entry.FromTx(tx_reg1));
    BOOST_CHECK_EQUAL(testPool.size(), 1U);
    BOOST_CHECK(testPool.existsProviderTxConflict(CTransaction(tx_reg2)));
}

// dash#7489: a ProRegTx that reuses a confirmed external collateral replaces
// the live MN at block connect. An update (ProUpServ/ProUpReg/ProUpRev) for the
// replaced proTxHash is still mempool-valid against the pre-block tip list, so
// fee-ordered packaging can put the replacement before the update and make
// BuildNewListFromBlock return bad-protx-hash, aborting block assembly. The
// mempool must treat the two as conflicts, whichever arrives first.
void FuncTestMempoolProRegReplacementUpdateConflict(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    const CScript coinbase_pk = GetScriptForRawPubKey(setup.coinbaseKey.GetPubKey());
    int nHeight = chainman.ActiveChain().Height();
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    CKey ownerKey;
    CKey payoutKey;
    CKey collateralKey;
    CBLSSecretKey operatorKey;
    ownerKey.MakeNewKey(true);
    payoutKey.MakeNewKey(true);
    collateralKey.MakeNewKey(true);
    operatorKey.MakeNewKey();

    auto scriptPayout = GetScriptForDestination(PKHash(payoutKey.GetPubKey()));
    auto scriptCollateral = GetScriptForDestination(PKHash(collateralKey.GetPubKey()));

    // Mine an external collateral, then register MN X against it.
    CMutableTransaction tx_collateral;
    FundTransaction(chainman.ActiveChain(), tx_collateral, utxos, scriptCollateral,
                    dmn_types::BuildMnStruct(MnType::Regular).collat_amount, setup.coinbaseKey);
    SignTransaction(*(setup.m_node.mempool), tx_collateral, setup.coinbaseKey);
    auto block = std::make_shared<CBlock>(setup.CreateBlock({tx_collateral}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(Assert(setup.m_node.chainman)->ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_REQUIRE_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);

    COutPoint collateralOutpoint;
    for (size_t i = 0; i < tx_collateral.vout.size(); ++i) {
        if (tx_collateral.vout[i].nValue == dmn_types::BuildMnStruct(MnType::Regular).collat_amount) {
            collateralOutpoint = COutPoint(tx_collateral.GetHash(), i);
            break;
        }
    }
    BOOST_REQUIRE(!collateralOutpoint.hash.IsNull());

    auto make_external_reg = [&](int port, CKey& owner, const CKey& payout, CBLSSecretKey& op) {
        CProRegTx payload;
        payload.nVersion = CProRegTx::GetVersion(!bls::bls_legacy_scheme);
        payload.addr = LookupNumeric("1.1.1.1", port);
        payload.keyIDOwner = owner.GetPubKey().GetID();
        payload.pubKeyOperator.Set(op.GetPublicKey(), bls::bls_legacy_scheme.load());
        payload.keyIDVoting = owner.GetPubKey().GetID();
        payload.scriptPayout = GetScriptForDestination(PKHash(payout.GetPubKey()));
        payload.collateralOutpoint = collateralOutpoint;

        CMutableTransaction tx;
        tx.nVersion = 3;
        tx.nType = TRANSACTION_PROVIDER_REGISTER;
        FundTransaction(chainman.ActiveChain(), tx, utxos, payload.scriptPayout, 1 * COIN, setup.coinbaseKey);
        payload.inputsHash = CalcTxInputsHash(CTransaction(tx));
        CMessageSigner::SignMessage(payload.MakeSignString(), payload.vchSig, collateralKey);
        SetTxPayload(tx, payload);
        SignTransaction(*(setup.m_node.mempool), tx, setup.coinbaseKey);
        return tx;
    };

    auto tx_reg = make_external_reg(/*port=*/1, ownerKey, payoutKey, operatorKey);
    const uint256 proTxHash = tx_reg.GetHash();
    block = std::make_shared<CBlock>(setup.CreateBlock({tx_reg}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(Assert(setup.m_node.chainman)->ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_REQUIRE_EQUAL(chainman.ActiveChain().Height(), nHeight + 2);
    BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(proTxHash));
    BOOST_REQUIRE(dmnman.GetListAtChainTip().GetMNByCollateral(collateralOutpoint) != nullptr);

    // Replacement ProRegTx reusing the same external collateral with fresh keys.
    CKey ownerKey2;
    CKey payoutKey2;
    CBLSSecretKey operatorKey2;
    ownerKey2.MakeNewKey(true);
    payoutKey2.MakeNewKey(true);
    operatorKey2.MakeNewKey();
    auto tx_reg_replace = make_external_reg(/*port=*/3, ownerKey2, payoutKey2, operatorKey2);

    // Update for the MN the replacement would delete.
    auto tx_up_serv = CreateProUpServTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, proTxHash,
                                        operatorKey, /*port=*/2, CScript(), setup.coinbaseKey);

    // The replacement is not the only confirmed transaction that can leave updates of the MN unmineable: so does a
    // ProUpReg changing the operator key, and a spend of the collateral. A ProUpReg that keeps the key does not.
    auto tx_up_reg = CreateProUpRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, proTxHash, ownerKey,
                                      operatorKey.GetPublicKey(), ownerKey.GetPubKey().GetID(), scriptPayout,
                                      setup.coinbaseKey);
    auto tx_up_reg_new_key = CreateProUpRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, proTxHash,
                                              ownerKey, operatorKey2.GetPublicKey(), ownerKey.GetPubKey().GetID(),
                                              scriptPayout, setup.coinbaseKey);
    auto tx_up_rev = CreateProUpRevTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, proTxHash, operatorKey,
                                      setup.coinbaseKey);
    // the collateral transaction's other output is its change
    BOOST_REQUIRE_EQUAL(tx_collateral.vout.size(), 2U);
    CMutableTransaction tx_spend_other;
    tx_spend_other.vin.emplace_back(COutPoint(tx_collateral.GetHash(), 1 - collateralOutpoint.n));
    tx_spend_other.vout.emplace_back(0, CScript() << OP_RETURN);
    CMutableTransaction tx_spend_collateral;
    tx_spend_collateral.vin.emplace_back(collateralOutpoint);
    tx_spend_collateral.vout.emplace_back(0, CScript() << OP_RETURN);

    CTxMemPool testPool;
    if (setup.m_node.dmnman) {
        testPool.ConnectManagers(setup.m_node.dmnman.get(), setup.m_node.llmq_ctx->isman.get());
    }
    TestMemPoolEntryHelper entry;
    LOCK2(cs_main, testPool.cs);

    // Replacement already in mempool => update for the MN it replaces is a conflict.
    testPool.addUnchecked(entry.FromTx(tx_reg_replace));
    BOOST_CHECK_EQUAL(testPool.size(), 1U);
    BOOST_CHECK(testPool.existsProviderTxConflict(CTransaction(tx_up_serv)));
    testPool.removeRecursive(CTransaction(tx_reg_replace), MemPoolRemovalReason::MANUAL);
    BOOST_CHECK_EQUAL(testPool.size(), 0U);

    // Update already in mempool => replacement ProRegTx reusing that MN's collateral conflicts.
    testPool.addUnchecked(entry.FromTx(tx_up_serv));
    BOOST_CHECK_EQUAL(testPool.size(), 1U);
    BOOST_CHECK(testPool.existsProviderTxConflict(CTransaction(tx_reg_replace)));

    // existsProviderTxConflict only gates our own acceptance; a miner can still confirm the
    // replacement. Once that block arrives, removeForBlock must evict the now-unmineable
    // update, or it lingers and stalls our own block assembly.
    std::vector<CTransactionRef> connected{MakeTransactionRef(tx_reg_replace)};
    testPool.removeForBlock(connected, chainman.ActiveChain().Height() + 1);
    BOOST_CHECK_EQUAL(testPool.size(), 0U);

    // ProUpServ and ProUpRev are signed by the operator key, so they stay valid across a confirmed ProUpReg that keeps
    // it, and across a spend of the collateral transaction's other output.
    testPool.addUnchecked(entry.FromTx(tx_up_serv));
    testPool.addUnchecked(entry.FromTx(tx_up_rev));
    testPool.removeForBlock({MakeTransactionRef(tx_up_reg), MakeTransactionRef(tx_spend_other)},
                            chainman.ActiveChain().Height() + 1);
    BOOST_CHECK_EQUAL(testPool.size(), 2U);

    testPool.removeForBlock({MakeTransactionRef(tx_up_reg_new_key)}, chainman.ActiveChain().Height() + 1);
    BOOST_CHECK_EQUAL(testPool.size(), 0U);

    // Spending the collateral removes the MN, and no update of any kind can be mined after that.
    testPool.addUnchecked(entry.FromTx(tx_up_serv));
    testPool.addUnchecked(entry.FromTx(tx_up_reg));
    testPool.addUnchecked(entry.FromTx(tx_up_rev));
    BOOST_CHECK_EQUAL(testPool.size(), 3U);
    testPool.removeForBlock({MakeTransactionRef(tx_spend_collateral)}, chainman.ActiveChain().Height() + 1);
    BOOST_CHECK_EQUAL(testPool.size(), 0U);
}

void FuncVerifyDB(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);

    int nHeight = chainman.ActiveChain().Height();
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    CKey ownerKey;
    CKey payoutKey;
    CKey collateralKey;
    CBLSSecretKey operatorKey;

    ownerKey.MakeNewKey(true);
    payoutKey.MakeNewKey(true);
    collateralKey.MakeNewKey(true);
    operatorKey.MakeNewKey();

    auto scriptPayout = GetScriptForDestination(PKHash(payoutKey.GetPubKey()));
    auto scriptCollateral = GetScriptForDestination(PKHash(collateralKey.GetPubKey()));

    // Create a MN with an external collateral
    CMutableTransaction tx_collateral;
    FundTransaction(chainman.ActiveChain(), tx_collateral, utxos, scriptCollateral, dmn_types::BuildMnStruct(MnType::Regular).collat_amount, setup.coinbaseKey);
    SignTransaction(*(setup.m_node.mempool), tx_collateral, setup.coinbaseKey);

    auto block = std::make_shared<CBlock>(setup.CreateBlock({tx_collateral}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 1);
    BOOST_CHECK_EQUAL(block->GetHash(), chainman.ActiveChain().Tip()->GetBlockHash());

    CProRegTx payload;
    payload.nVersion = CProRegTx::GetVersion(!bls::bls_legacy_scheme);
    payload.addr = LookupNumeric("1.1.1.1", 1);
    payload.keyIDOwner = ownerKey.GetPubKey().GetID();
    payload.pubKeyOperator.Set(operatorKey.GetPublicKey(), bls::bls_legacy_scheme.load());
    payload.keyIDVoting = ownerKey.GetPubKey().GetID();
    payload.scriptPayout = scriptPayout;

    for (size_t i = 0; i < tx_collateral.vout.size(); ++i) {
        if (tx_collateral.vout[i].nValue == dmn_types::BuildMnStruct(MnType::Regular).collat_amount) {
            payload.collateralOutpoint = COutPoint(tx_collateral.GetHash(), i);
            break;
        }
    }

    CMutableTransaction tx_reg;
    tx_reg.nVersion = 3;
    tx_reg.nType = TRANSACTION_PROVIDER_REGISTER;
    FundTransaction(chainman.ActiveChain(), tx_reg, utxos, scriptPayout, dmn_types::BuildMnStruct(MnType::Regular).collat_amount, setup.coinbaseKey);
    payload.inputsHash = CalcTxInputsHash(CTransaction(tx_reg));
    CMessageSigner::SignMessage(payload.MakeSignString(), payload.vchSig, collateralKey);
    SetTxPayload(tx_reg, payload);
    SignTransaction(*(setup.m_node.mempool), tx_reg, setup.coinbaseKey);

    auto tx_reg_hash = tx_reg.GetHash();

    block = std::make_shared<CBlock>(setup.CreateBlock({tx_reg}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 2);
    BOOST_CHECK_EQUAL(block->GetHash(), chainman.ActiveChain().Tip()->GetBlockHash());
    BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(tx_reg_hash));

    // Now spend the collateral while updating the same MN
    SimpleUTXOMap collateral_utxos;
    collateral_utxos.emplace(payload.collateralOutpoint, std::make_pair(1, 1000));
    auto proUpRevTx = CreateProUpRevTx(chainman.ActiveChain(), *(setup.m_node.mempool), collateral_utxos, tx_reg_hash, operatorKey, collateralKey);

    // This fixture is about the list diff a collateral spend produces, not
    // about the maturity rule; mining 8,064 blocks to reach it would make the
    // test intractably slow. collateral_tests covers the rule itself.
    //
    // The suspension has to hold across the verification too, not just the
    // mining: VerifyDB at level 4 disconnects and reconnects the block, and
    // reconnecting runs the maturity check again. That it does is the point of
    // deriving the rule from the deterministic list -- a node reaches the same
    // verdict on a block whether it is connecting it for the first time or
    // replaying it -- so the fixture has to keep the exemption for both.
    ScopedCollateralMaturityOverride collateral_maturity_override{
        const_cast<Consensus::Params&>(Params().GetConsensus())};

    block = std::make_shared<CBlock>(setup.CreateBlock({proUpRevTx}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), nHeight + 3);
    BOOST_CHECK_EQUAL(block->GetHash(), chainman.ActiveChain().Tip()->GetBlockHash());
    BOOST_REQUIRE(!dmnman.GetListAtChainTip().HasMN(tx_reg_hash));

    // Verify db consistency
    LOCK(cs_main);
    BOOST_REQUIRE(CVerifyDB().VerifyDB(chainman.ActiveChainstate(), Params().GetConsensus(),
                                       chainman.ActiveChainstate().CoinsTip(), *(setup.m_node.evodb), 4, 2));
}

void FuncEvoDbDiffRoundTrip(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    // Keep the DIP3 activation block itself empty: the verifier anchors its
    // first snapshot at that height, and this test is about what follows it.
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);

    // Register a masternode, then update it in a later block. Verifying the
    // stored diffs must then carry state forward from one diff to the next:
    // the update names a masternode that exists only once the registration
    // diff has been applied. This is the exact shape that went undetected
    // while VerifySnapshotPair dropped ApplyDiff's return value.
    CKey owner_key;
    CBLSSecretKey operator_key;
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1,
                                 GenerateRandomAddress(), setup.coinbaseKey, owner_key, operator_key);
    auto tx_reg_hash = tx_reg.GetHash();
    auto block = std::make_shared<CBlock>(setup.CreateBlock({tx_reg}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(tx_reg_hash));

    setup.CreateAndProcessBlock({}, setup.coinbaseKey);

    auto tx_upreg = CreateProUpRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, tx_reg_hash,
                                     owner_key, operator_key.GetPublicKey(), owner_key.GetPubKey().GetID(),
                                     GenerateRandomAddress(), setup.coinbaseKey);
    block = std::make_shared<CBlock>(setup.CreateBlock({tx_upreg}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    const uint256 update_block_hash = chainman.ActiveChain().Tip()->GetBlockHash();

    // Reach the first regular snapshot (DISK_SNAPSHOT_PERIOD, 576) so the
    // range holds one complete snapshot pair for the verifier to work on.
    while (chainman.ActiveChain().Height() <= 576) {
        setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    }
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());

    // repair=false never reaches the rebuild callback.
    CDeterministicMNManager::BuildListFromBlockFunc no_rebuild =
        [](const CBlock&, gsl::not_null<const CBlockIndex*>, const CDeterministicMNList&,
           const CCoinsViewCache&, bool, BlockValidationState&, CDeterministicMNList&) { return false; };

    auto result = dmnman.RecalculateAndRepairDiffs(chainman.ActiveChain().Genesis(), chainman.ActiveChain().Tip(),
                                                   chainman, no_rebuild, /*repair=*/false);
    const std::string first_error = result.verification_errors.empty() ? "" : result.verification_errors.front();
    BOOST_REQUIRE_MESSAGE(result.verification_errors.empty(), first_error);
    BOOST_CHECK_EQUAL(result.snapshots_verified, 1);

    // The pass above must not be vacuous: emptying one stored diff has to
    // break it. The key comes from the manager rather than a literal, because
    // a literal goes stale at the next format migration and then plants the
    // damage where nothing reads it -- which looks exactly like the verifier
    // missing real corruption.
    //
    // The corruption goes into the raw database, the layer repair writes to
    // and startup reads from -- a value planted in the uncommitted transaction
    // overlay would shadow the repair's writes and fail the test for reasons
    // production never sees. Drain the overlay first so raw is what Read hits.
    BOOST_REQUIRE(setup.m_node.evodb->CommitRootTransaction());
    const auto diff_key = std::make_pair(CDeterministicMNManager::ListDiffDbKey(), update_block_hash);
    // If this record is not there, the corruption below lands on nothing and
    // every check after it would pass for the wrong reason.
    BOOST_REQUIRE(setup.m_node.evodb->GetRawDB().Exists(diff_key));
    BOOST_REQUIRE(setup.m_node.evodb->GetRawDB().Write(diff_key, CDeterministicMNListDiff{}));
    result = dmnman.RecalculateAndRepairDiffs(chainman.ActiveChain().Genesis(), chainman.ActiveChain().Tip(),
                                              chainman, no_rebuild, /*repair=*/false);
    BOOST_CHECK(!result.verification_errors.empty());
    BOOST_CHECK_EQUAL(result.snapshots_verified, 0);

    // Repair must recalculate the damaged interval from blocks and accept its
    // own replay -- the replay is the second call site the discarded ApplyDiff
    // return value broke, and verify-only coverage never reaches it.
    CDeterministicMNManager::BuildListFromBlockFunc rebuild =
        [&](const CBlock& block, gsl::not_null<const CBlockIndex*> pindexPrev,
            const CDeterministicMNList& prevList, const CCoinsViewCache& view,
            bool debugLogs, BlockValidationState& state, CDeterministicMNList& mnListRet) {
            return dmnman.RebuildListFromBlock(block, pindexPrev, prevList, state, view, mnListRet,
                                               debugLogs);
        };
    result = dmnman.RecalculateAndRepairDiffs(chainman.ActiveChain().Genesis(), chainman.ActiveChain().Tip(),
                                              chainman, rebuild, /*repair=*/true);
    const std::string first_repair_error = result.repair_errors.empty() ? "" : result.repair_errors.front();
    BOOST_REQUIRE_MESSAGE(result.repair_errors.empty(), first_repair_error);
    BOOST_CHECK(result.diffs_recalculated > 0);

    // And the database it leaves behind has to verify clean.
    result = dmnman.RecalculateAndRepairDiffs(chainman.ActiveChain().Genesis(), chainman.ActiveChain().Tip(),
                                              chainman, no_rebuild, /*repair=*/false);
    const std::string post_repair_error = result.verification_errors.empty() ? "" : result.verification_errors.front();
    BOOST_REQUIRE_MESSAGE(result.verification_errors.empty(), post_repair_error);
    BOOST_CHECK_EQUAL(result.snapshots_verified, 1);
    BOOST_CHECK_EQUAL(result.verified_through_height, 576);

    // The stretch past the last snapshot has no closing snapshot and used to
    // escape verification entirely. A diff there that cannot apply must fail
    // the walk now, while the pair section stays clean.
    CDeterministicMNListDiff poison;
    poison.updatedMNs.emplace(uint64_t{999999}, CDeterministicMNStateDiff{});
    const uint256 tip_hash = chainman.ActiveChain().Tip()->GetBlockHash();
    const auto tip_key = std::make_pair(CDeterministicMNManager::ListDiffDbKey(), tip_hash);
    BOOST_REQUIRE(setup.m_node.evodb->GetRawDB().Exists(tip_key));
    BOOST_REQUIRE(setup.m_node.evodb->GetRawDB().Write(tip_key, poison));
    result = dmnman.RecalculateAndRepairDiffs(chainman.ActiveChain().Genesis(), chainman.ActiveChain().Tip(),
                                              chainman, no_rebuild, /*repair=*/false);
    BOOST_CHECK(!result.verification_errors.empty());
    BOOST_CHECK_EQUAL(result.snapshots_verified, 1);
    BOOST_CHECK_EQUAL(result.verified_through_height, 576);
}

// dash 590236a2: PreVerifyMessage() bounded a justification's member index with
// `index > members.size()`, so the one-past-the-end index got through and
// ReceiveMessage() then read members[members.size()]. The last member must be
// accepted, and every index from members.size() on rejected with a ban. The
// justification is otherwise valid, so no earlier check decides the outcome.
void FuncDKGJustificationIndexBound(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& llmq_ctx = *Assert(setup.m_node.llmq_ctx);
    const auto llmq_params = *Assert(Params().GetLLMQ(Consensus::LLMQType::LLMQ_TEST));

    // One masternode per quorum seat, one registration per block.
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    for (int i = 0; i < llmq_params.size; ++i) {
        CKey ownerKey;
        CBLSSecretKey operatorKey;
        auto tx = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, i + 1, GenerateRandomAddress(), setup.coinbaseKey, ownerKey, operatorKey);
        setup.CreateAndProcessBlock({tx}, setup.coinbaseKey);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
        BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(tx.GetHash()));
    }
    // Up to the next quorum base block.
    do {
        setup.CreateAndProcessBlock({}, setup.coinbaseKey);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    } while (chainman.ActiveChain().Height() % llmq_params.dkgInterval != 0);
    const CBlockIndex* base = WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip());

    // The session as an observer of that quorum.
    llmq::CDKGSession session(base, llmq_params, *llmq_ctx.bls_worker, dmnman, *llmq_ctx.qdkgsman,
                              *llmq_ctx.dkg_debugman, *Assert(setup.m_node.mn_metaman),
                              /*mn_activeman=*/nullptr, *Assert(setup.m_node.sporkman));
    BOOST_REQUIRE(session.Init(/*_myProTxHash=*/uint256(), /*_quorumIndex=*/0));
    const auto members = llmq::utils::GetAllQuorumMembers(llmq_params.type, dmnman, base);
    BOOST_REQUIRE_EQUAL(members.size(), size_t(llmq_params.size));

    const auto justification = [&](size_t index) {
        llmq::CDKGJustification qj;
        qj.llmqType = llmq_params.type;
        qj.quorumHash = base->GetBlockHash();
        qj.proTxHash = members[0]->proTxHash;
        CBLSSecretKey sk;
        sk.MakeNewKey();
        qj.contributions.push_back({static_cast<uint32_t>(index), sk});
        qj.sig = sk.Sign(GetRandHash(), bls::bls_legacy_scheme.load());
        return qj;
    };

    bool ban{true};
    BOOST_CHECK(session.PreVerifyMessage(justification(members.size() - 1), ban));
    BOOST_CHECK(!ban);
    for (const size_t index : {members.size(), members.size() + 1}) {
        ban = false;
        BOOST_CHECK_MESSAGE(!session.PreVerifyMessage(justification(index), ban), "index " << index << " accepted");
        BOOST_CHECK_MESSAGE(ban, "index " << index << " not scored");
    }
}

// F-D31-MISSING-DIFF-BOUNDARY-01: GetListForBlockInternal took any block with
// neither a snapshot nor a readable diff for the point the list starts from.
// With one diff gone from the middle of the history, a manager starting cold
// returned an empty list at that height -- the registered masternode dropped --
// and cached it as real. Only the block before DIP0003 activation may lack
// both; above it the read has to fail, every time, and leave the intact
// history below the damage readable -- and a node starting on such a
// database has to stop while loading, not in the first thread that reads it.
void FuncMissingDiffIsNotListStart(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& evodb = *Assert(setup.m_node.evodb);

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    CKey owner_key;
    CBLSSecretKey operator_key;
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1,
                                 GenerateRandomAddress(), setup.coinbaseKey, owner_key, operator_key);
    const uint256 pro_tx_hash = tx_reg.GetHash();
    setup.CreateAndProcessBlock({tx_reg}, setup.coinbaseKey);
    const CBlockIndex* registered = WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip());
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    const CBlockIndex* damaged = WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip());
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip());
    dmnman.UpdatedBlockTip(tip);
    BOOST_REQUIRE(damaged->pprev == registered && tip->pprev == damaged);
    BOOST_REQUIRE(dmnman.GetListForBlock(damaged).HasMN(pro_tx_hash));

    // The damage goes into the raw database, the layer a restarted node reads
    // from; drain the transaction overlay first so that is what the reads hit.
    BOOST_REQUIRE(evodb.CommitRootTransaction());
    const auto diff_key = [](const CBlockIndex* pindex) {
        return std::make_pair(CDeterministicMNManager::ListDiffDbKey(), pindex->GetBlockHash());
    };
    // A snapshot at or above a damaged height would answer before the damaged
    // diff is ever read, and every check below would pass vacuously.
    for (const CBlockIndex* pindex : {damaged, tip}) {
        BOOST_REQUIRE(evodb.GetRawDB().Exists(diff_key(pindex)));
        BOOST_REQUIRE(!evodb.GetRawDB().Exists(
            std::make_pair(CDeterministicMNManager::ListSnapshotDbKey(), pindex->GetBlockHash())));
    }

    // What a node starting on this database runs before any other reader:
    // LoadChainstate's check of the list at the tip, on a fresh manager.
    const auto load_check = [&]() -> std::string {
        CDeterministicMNManager fresh(chainman.ActiveChainstate(), evodb);
        try {
            return VerifyMasternodeListAtTip(tip, fresh) ? "accepted" : "refused";
        } catch (const std::exception& e) {
            return std::string{"threw: "} + e.what();
        }
    };

    // Intact history: a cold manager walks back to the real start of the list.
    {
        CDeterministicMNManager cold(chainman.ActiveChainstate(), evodb);
        BOOST_CHECK(cold.GetListForBlock(damaged).HasMN(pro_tx_hash));
        BOOST_CHECK(cold.GetListForBlock(tip).HasMN(pro_tx_hash));
    }
    BOOST_CHECK_EQUAL(load_check(), "accepted");

    // One damaged diff at a time: in the middle of the history, then at the
    // tip -- where the list used to come back empty without any error at all.
    for (const CBlockIndex* target : {damaged, tip}) {
        CDeterministicMNListDiff original;
        BOOST_REQUIRE(evodb.GetRawDB().Read(diff_key(target), original));
        for (const bool missing : {true, false}) {
            const std::string damage{strprintf("%s diff at height %d", missing ? "missing" : "undecodable", target->nHeight)};
            if (missing) {
                BOOST_REQUIRE(evodb.GetRawDB().Erase(diff_key(target)));
                BOOST_REQUIRE(!evodb.GetRawDB().Exists(diff_key(target)));
            } else {
                // A record that is there but cannot be decoded reads as false
                // too: a lone 0xfd announces a two-byte count that never follows.
                BOOST_REQUIRE(evodb.GetRawDB().Write(diff_key(target), uint8_t{0xfd}));
                BOOST_REQUIRE(evodb.GetRawDB().Exists(diff_key(target)));
            }
            CDeterministicMNManager cold(chainman.ActiveChainstate(), evodb);
            // Twice over: a list invented by the first read would answer the
            // second one from the cache.
            for (int attempt = 1; attempt <= 2; ++attempt) {
                for (const CBlockIndex* pindex : {damaged, tip}) {
                    if (pindex->nHeight < target->nHeight) continue;
                    try {
                        const auto list = cold.GetListForBlock(pindex);
                        BOOST_ERROR(damage << ": height " << pindex->nHeight << " returned a list of "
                                    << list.GetAllMNsCount() << " masternode(s) on attempt " << attempt);
                    } catch (const dbwrapper_error&) {
                    } catch (const std::exception& e) {
                        BOOST_ERROR(damage << ": height " << pindex->nHeight << " failed on attempt " << attempt
                                    << " with something other than a database error: " << e.what());
                    }
                }
            }
            // Below the damage the history is intact and still reads.
            BOOST_CHECK_MESSAGE(cold.GetListForBlock(target->pprev).HasMN(pro_tx_hash), damage);
            // And the node stops at load time, where the error reaches the user.
            const std::string loaded{load_check()};
            BOOST_CHECK_MESSAGE(loaded == "refused", damage << ": load-time check " << loaded);
        }
        BOOST_REQUIRE(evodb.GetRawDB().Write(diff_key(target), original));
    }
    BOOST_CHECK_EQUAL(load_check(), "accepted");
}

// The recovery path for the same damage between two intact snapshots: the tip
// still reads from the later snapshot, so the load check passes, while an
// older list -- a quorum's work block, as the import reads for its quorum
// connections -- fails with a database error. Verification reports it, a
// repair that fails in storage leaves it as it was without an exception, and
// the repair -evodbrepair asks for (VerifyOrRepairDiffs, before the import)
// rebuilds the diff from blocks, after which that list reads exactly as before.
void FuncRepairableDiffDamage(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& evodb = *Assert(setup.m_node.evodb);

    // Keep the DIP3 activation block empty: the verifier anchors its first
    // snapshot pair there (see FuncEvoDbDiffRoundTrip).
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    CKey owner_key;
    CBLSSecretKey operator_key;
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1,
                                 GenerateRandomAddress(), setup.coinbaseKey, owner_key, operator_key);
    const uint256 pro_tx_hash = tx_reg.GetHash();
    setup.CreateAndProcessBlock({tx_reg}, setup.coinbaseKey);
    // Past the first regular snapshot (DISK_SNAPSHOT_PERIOD, 576), so the tip
    // list starts there and never reads the damaged diff below it.
    while (chainman.ActiveChain().Height() <= 580) {
        setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    }
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip());
    dmnman.UpdatedBlockTip(tip);
    const CBlockIndex* damaged = tip->GetAncestor(440);
    const CBlockIndex* work = tip->GetAncestor(448);
    const CBlockIndex* snapshot = tip->GetAncestor(576);
    const auto reference = dmnman.GetListForBlock(work);
    BOOST_REQUIRE(reference.HasMN(pro_tx_hash));

    BOOST_REQUIRE(evodb.CommitRootTransaction());
    const auto diff_key = std::make_pair(CDeterministicMNManager::ListDiffDbKey(), damaged->GetBlockHash());
    BOOST_REQUIRE(evodb.GetRawDB().Exists(diff_key));
    BOOST_REQUIRE(evodb.GetRawDB().Exists(
        std::make_pair(CDeterministicMNManager::ListSnapshotDbKey(), snapshot->GetBlockHash())));
    for (const CBlockIndex* pindex : {damaged, work}) {
        BOOST_REQUIRE(!evodb.GetRawDB().Exists(
            std::make_pair(CDeterministicMNManager::ListSnapshotDbKey(), pindex->GetBlockHash())));
    }

    for (const bool missing : {true, false}) {
        const std::string damage{strprintf("%s diff at height %d", missing ? "missing" : "undecodable", damaged->nHeight)};
        const auto damage_the_diff = [&]() {
            if (missing) {
                BOOST_REQUIRE(evodb.GetRawDB().Erase(diff_key));
            } else {
                BOOST_REQUIRE(evodb.GetRawDB().Write(diff_key, uint8_t{0xfd}));
            }
        };
        damage_the_diff();
        {
            CDeterministicMNManager cold(chainman.ActiveChainstate(), evodb);
            BOOST_CHECK_MESSAGE(VerifyMasternodeListAtTip(tip, cold), damage << ": the tip list did not load");
            try {
                const auto list = cold.GetListForBlock(work);
                BOOST_ERROR(damage << ": the work block returned a list of " << list.GetAllMNsCount() << " masternode(s)");
            } catch (const dbwrapper_error&) {
            } catch (const std::exception& e) {
                BOOST_ERROR(damage << ": the work block failed with something other than a database error: " << e.what());
            }
        }

        // What startup runs: verification in the background, the repair before
        // anything else when -evodbrepair asks for it.
        using Outcome = CDeterministicMNManager::HistoryCheck::Outcome;
        const auto work_still_damaged = [&]() {
            CDeterministicMNManager cold(chainman.ActiveChainstate(), evodb);
            try {
                (void)cold.GetListForBlock(work);
            } catch (const dbwrapper_error&) {
                return true;
            }
            return false;
        };
        CDeterministicMNManager repairer(chainman.ActiveChainstate(), evodb);
        CDeterministicMNManager::BuildListFromBlockFunc rebuild =
            [&](const CBlock& block, gsl::not_null<const CBlockIndex*> pindexPrev,
                const CDeterministicMNList& prevList, const CCoinsViewCache& view,
                bool debugLogs, BlockValidationState& state, CDeterministicMNList& mnListRet) {
                return repairer.RebuildListFromBlock(block, pindexPrev, prevList, state, view, mnListRet,
                                                     debugLogs);
            };
        // A shutdown before any diff is written ends the check without a verdict. The diffs and the
        // mark, set or unset, stay as they were. Both for the startup check and for the call
        // evodb verify and evodb repair make.
        BOOST_REQUIRE(InitShutdownState());
        for (const bool marked : {false, true}) {
            for (const bool repair : {false, true}) {
                if (marked) repairer.CompleteRepair();
                const bool mark_before{repairer.IsRepaired()};
                StartShutdown();
                const bool interrupted{repairer.RecalculateAndRepairDiffs(chainman.ActiveChain().Genesis(), tip, chainman, rebuild, repair).interrupted};
                const auto stopped = repairer.VerifyOrRepairDiffs(chainman, rebuild, repair);
                AbortShutdown();
                BOOST_CHECK(interrupted);
                BOOST_CHECK_MESSAGE(stopped.outcome == Outcome::NOT_RUN, damage << ": outcome under shutdown, repair " << repair
                                    << ": " << static_cast<int>(stopped.outcome));
                BOOST_CHECK_EQUAL(repairer.IsRepaired(), mark_before);
                BOOST_CHECK_MESSAGE(work_still_damaged(), damage << ": the stopped check changed the history, repair " << repair);
            }
        }
        // A shutdown during the last pair of a repair comes too late to stop it: the writes happen,
        // and the re-check after them runs to its end and gives a verdict on them.
        CDeterministicMNManager::BuildListFromBlockFunc stopping =
            [&](const CBlock& block, gsl::not_null<const CBlockIndex*> pindexPrev,
                const CDeterministicMNList& prevList, const CCoinsViewCache& view,
                bool debugLogs, BlockValidationState& state, CDeterministicMNList& mnListRet) {
                StartShutdown();
                return rebuild(block, pindexPrev, prevList, view, debugLogs, state, mnListRet);
            };
        for (const bool direct : {false, true}) {
            if (direct) {
                const auto finished = repairer.RecalculateAndRepairDiffs(chainman.ActiveChain().Genesis(), tip, chainman, stopping, /*repair=*/true);
                BOOST_CHECK_MESSAGE(!finished.interrupted, damage << ": the re-check stopped after the writes");
                BOOST_CHECK_MESSAGE(finished.diffs_recalculated > 0 && finished.verification_errors.empty() && finished.repair_errors.empty(),
                                    damage << ": the repair gave no clean verdict on its writes");
            } else {
                const auto finished = repairer.VerifyOrRepairDiffs(chainman, stopping, /*repair=*/true);
                BOOST_CHECK_MESSAGE(finished.outcome == Outcome::CLEAN, damage << ": outcome with a shutdown during the writes: "
                                    << static_cast<int>(finished.outcome) << " " << finished.details);
            }
            AbortShutdown();
            BOOST_CHECK_MESSAGE(!work_still_damaged(), damage << ": the repair did not write, direct " << direct);
            damage_the_diff();
        }
        // Verification alone reports the damage and writes nothing.
        auto check = repairer.VerifyOrRepairDiffs(chainman, rebuild, /*repair=*/false);
        BOOST_CHECK_MESSAGE(check.outcome == Outcome::UNRELIABLE, damage << ": verification outcome "
                            << static_cast<int>(check.outcome));
        BOOST_CHECK_MESSAGE(work_still_damaged(), damage << ": verification changed the history");
        // A repair whose block replay fails in storage ends as an outcome the
        // caller stops on -- not an exception, not a success -- and writes nothing.
        CDeterministicMNManager::BuildListFromBlockFunc failing =
            [](const CBlock&, gsl::not_null<const CBlockIndex*>, const CDeterministicMNList&, const CCoinsViewCache&,
               bool, BlockValidationState&, CDeterministicMNList&) -> bool {
                throw dbwrapper_error("injected replay failure");
            };
        try {
            check = repairer.VerifyOrRepairDiffs(chainman, failing, /*repair=*/true);
            BOOST_CHECK_MESSAGE(check.outcome == Outcome::REPAIR_FAILED || check.outcome == Outcome::FAILED,
                                damage << ": failed repair outcome " << static_cast<int>(check.outcome));
            BOOST_CHECK_MESSAGE(check.details.find("injected replay failure") != std::string::npos,
                                damage << ": failed repair details " << check.details);
        } catch (const std::exception& e) {
            BOOST_ERROR(damage << ": the failed repair escaped as an exception: " << e.what());
        }
        BOOST_CHECK_MESSAGE(work_still_damaged(), damage << ": the failed repair changed the history");
        // The repair -evodbrepair asks for rebuilds the diff and marks the history.
        check = repairer.VerifyOrRepairDiffs(chainman, rebuild, /*repair=*/true);
        BOOST_CHECK_MESSAGE(check.outcome == Outcome::CLEAN, damage << ": repair outcome "
                            << static_cast<int>(check.outcome) << " " << check.details);
        BOOST_CHECK(repairer.IsRepaired());

        CDeterministicMNManager restarted(chainman.ActiveChainstate(), evodb);
        BOOST_CHECK(VerifyMasternodeListAtTip(tip, restarted));
        try {
            const auto list = restarted.GetListForBlock(work);
            BOOST_CHECK_MESSAGE(!reference.BuildDiff(list).HasChanges(), damage << ": the repaired list differs");
        } catch (const std::exception& e) {
            BOOST_ERROR(damage << ": the repaired work block still fails: " << e.what());
        }
    }
}

// The same damage behind the same intact snapshot, reached the way a peer
// reaches it: a request for an older list than anything startup reads -- here a
// list diff whose base lies between the damaged diff and the snapshot the tip
// list starts from. The message handler logged the database error as one more
// bad message and kept the node running on the damaged history; it has to stop
// the node in order, as the block import does, and still answer a request the
// intact history can serve.
void FuncDamagedHistoryStopsMessageHandling(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& evodb = *Assert(setup.m_node.evodb);

    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    CKey owner_key;
    CBLSSecretKey operator_key;
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1,
                                 GenerateRandomAddress(), setup.coinbaseKey, owner_key, operator_key);
    setup.CreateAndProcessBlock({tx_reg}, setup.coinbaseKey);
    while (chainman.ActiveChain().Height() <= 580) {
        setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    }
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip());
    const CBlockIndex* damaged = tip->GetAncestor(440);
    const CBlockIndex* base = tip->GetAncestor(448);
    const CBlockIndex* snapshot = tip->GetAncestor(576);

    BOOST_REQUIRE(evodb.CommitRootTransaction());
    const auto diff_key = std::make_pair(CDeterministicMNManager::ListDiffDbKey(), damaged->GetBlockHash());
    BOOST_REQUIRE(evodb.GetRawDB().Exists(diff_key));
    BOOST_REQUIRE(evodb.GetRawDB().Exists(
        std::make_pair(CDeterministicMNManager::ListSnapshotDbKey(), snapshot->GetBlockHash())));
    for (const CBlockIndex* pindex : {damaged, base}) {
        BOOST_REQUIRE(!evodb.GetRawDB().Exists(
            std::make_pair(CDeterministicMNManager::ListSnapshotDbKey(), pindex->GetBlockHash())));
    }

    // The handler reads through m_node.dmnman, whose cache holds every diff it
    // wrote; a manager starting cold reads them from disk, as after a restart.
    // The rest of the node still refers to the live one, which goes back
    // however the test ends.
    struct RestoreManager {
        std::unique_ptr<CDeterministicMNManager>& slot;
        std::unique_ptr<CDeterministicMNManager> live;
        ~RestoreManager() { slot = std::move(live); }
    } restore{setup.m_node.dmnman,
              std::exchange(setup.m_node.dmnman,
                            std::make_unique<CDeterministicMNManager>(chainman.ActiveChainstate(), evodb))};
    // The abort requests a shutdown, which writes to the shutdown pipe.
    BOOST_REQUIRE(InitShutdownState());

    {
        LOCK(NetEventsInterface::g_msgproc_mutex);
        auto& connman = static_cast<ConnmanTestMsg&>(*setup.m_node.connman);
        auto& peerman = *setup.m_node.peerman;
        CNode peer{/*id=*/0,
                   /*sock=*/nullptr,
                   CAddress{},
                   /*nKeyedNetGroupIn=*/0,
                   /*nLocalHostNonceIn=*/0,
                   CAddress{},
                   /*addrNameIn=*/"",
                   ConnectionType::INBOUND,
                   /*inbound_onion=*/false};
        connman.Handshake(peer, /*successfully_connected=*/true, ServiceFlags(NODE_NETWORK),
                          ServiceFlags(NODE_NETWORK), PROTOCOL_VERSION, /*relay_txs=*/true);
        BOOST_REQUIRE(!peer.fDisconnect);

        // Returns whether the request was answered with a list diff.
        const auto request_diff = [&]() {
            connman.FlushSendBuffer(peer);
            CGetSimplifiedMNListDiff request;
            request.baseBlockHash = base->GetBlockHash();
            request.blockHash = tip->GetBlockHash();
            (void)connman.ReceiveMsgFrom(peer, CNetMsgMaker{peer.GetCommonVersion()}.Make(NetMsgType::GETMNLISTDIFF, request));
            peer.fPauseSend = false;
            connman.ProcessMessagesOnce(peer);
            LOCK(peer.cs_vSend);
            return std::any_of(peer.vSendMsg.begin(), peer.vSendMsg.end(),
                               [](const CSerializedNetMsg& msg) { return msg.m_type == NetMsgType::MNLISTDIFF; });
        };

        BOOST_CHECK_MESSAGE(request_diff(), "the intact history did not answer the request");
        BOOST_CHECK(!ShutdownRequested());

        for (const bool missing : {true, false}) {
            const std::string damage{strprintf("%s diff at height %d", missing ? "missing" : "undecodable", damaged->nHeight)};
            if (missing) {
                BOOST_REQUIRE(evodb.GetRawDB().Erase(diff_key));
            } else {
                BOOST_REQUIRE(evodb.GetRawDB().Write(diff_key, uint8_t{0xfd}));
            }
            setup.m_node.dmnman = std::make_unique<CDeterministicMNManager>(chainman.ActiveChainstate(), evodb);

            BOOST_CHECK_MESSAGE(!request_diff(), damage << ": the damaged history answered the request");
            BOOST_CHECK_MESSAGE(ShutdownRequested(), damage << ": the node kept running");
            const std::string warning{GetWarnings(/*verbose=*/true).original};
            BOOST_CHECK_MESSAGE(warning.find(strprintf("Masternode list diff at height %d", damaged->nHeight)) != std::string::npos,
                                damage << ": the abort does not name the damaged diff: " << warning);
            BOOST_CHECK_MESSAGE(warning.find("-reindex") != std::string::npos,
                                damage << ": the abort does not name the way out: " << warning);
            AbortShutdown();
            SetMiscWarning(Untranslated(""));
        }

        peerman.FinalizeNode(peer);
    }
}

//! When the address of a masternode gets marked as discouraged, one line of the log tells why, without -debug=net. There
//! is none while the address is marked already, and none for an address without a masternode.
void FuncDiscouragedMasternodeAddressIsLogged(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& banman = *Assert(setup.m_node.banman);
    // A message goes through all handlers, and the one of MNAUTH requires the masternode metadata.
    BOOST_REQUIRE(setup.m_node.mn_metaman->LoadCache(/*load_cache=*/false));

    // A connman and a peer manager of the case's own: the fixture's connman is a plain CConnman, not a ConnmanTestMsg.
    auto test_connman = std::make_unique<ConnmanTestMsg>(0x1337, 0x1337, *setup.m_node.addrman, *setup.m_node.netgroupman);
    auto test_peerman = PeerManager::make(Params(), *test_connman, *setup.m_node.addrman, &banman,
                                          chainman, *setup.m_node.mempool, *setup.m_node.mn_metaman, *setup.m_node.mn_sync,
                                          *setup.m_node.govman, *setup.m_node.sporkman, /*mn_activeman=*/nullptr, setup.m_node.dmnman,
                                          setup.m_node.cj_ctx, setup.m_node.llmq_ctx, setup.m_node.dslman, /*ignore_incoming_txs=*/false);
    CConnman::Options options;
    options.m_msgproc = test_peerman.get();
    test_connman->Init(options);
    auto& connman = *test_connman;
    auto& peerman = *test_peerman;

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    uint256 protx_hash;
    for (const int port : {1, 2}) { // two masternodes at one address
        CKey owner_key;
        CBLSSecretKey operator_key;
        const auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, port,
                                           GenerateRandomAddress(), setup.coinbaseKey, owner_key, operator_key);
        setup.CreateAndProcessBlock({tx_reg}, setup.coinbaseKey);
        protx_hash = tx_reg.GetHash();
    }
    dmnman.UpdatedBlockTip(WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()));
    const auto mn_list = dmnman.GetListAtChainTip();
    BOOST_REQUIRE_EQUAL(mn_list.GetAllMNsCount(), 2U);
    const std::string mn_address{Assert(mn_list.GetMN(protx_hash))->pdmnState->addr.ToStringAddr()};
    const std::string other_address{"192.0.2.2"}; // for documentation, RFC 5737

    struct NoNetCategory {
        const bool was_on{LogInstance().WillLogCategory(BCLog::NET)};
        NoNetCategory() { LogInstance().DisableCategory(BCLog::NET); }
        ~NoNetCategory() { if (was_on) LogInstance().EnableCategory(BCLog::NET); }
    } no_net_category;

    LOCK(NetEventsInterface::g_msgproc_mutex);
    NodeId id{0};
    // Takes a peer from `host` to the threshold, and returns what the log says about its address.
    const auto discourage = [&](const std::string& host, const uint256& verified, bool by_message)
                                EXCLUSIVE_LOCKS_REQUIRED(NetEventsInterface::g_msgproc_mutex) {
        CNode peer{/*id=*/id++,
                   /*sock=*/nullptr,
                   CAddress{LookupNumeric(host, 3), NODE_NETWORK},
                   /*nKeyedNetGroupIn=*/0,
                   /*nLocalHostNonceIn=*/0,
                   CAddress{},
                   /*addrNameIn=*/"",
                   ConnectionType::INBOUND,
                   /*inbound_onion=*/false};
        connman.Handshake(peer, /*successfully_connected=*/true, ServiceFlags(NODE_NETWORK),
                          ServiceFlags(NODE_NETWORK), PROTOCOL_VERSION, /*relay_txs=*/true);
        if (!verified.IsNull()) peer.SetVerifiedProRegTxHash(verified);
        if (by_message) {
            // An empty spork message is worth 100 points, and its handler gives no reason.
            connman.FlushSendBuffer(peer);
            (void)connman.ReceiveMsgFrom(peer, CNetMsgMaker{peer.GetCommonVersion()}.Make(NetMsgType::SPORK));
            peer.fPauseSend = false;
            connman.ProcessMessagesOnce(peer);
        } else {
            peerman.Misbehaving(peer.GetId(), DISCOURAGEMENT_THRESHOLD - 10, "the first step");
            peerman.Misbehaving(peer.GetId(), 10, "the last step");
        }
        std::vector<std::string> lines;
        {
            DebugLogHelper log{"Discouraging ", [&lines](const std::string* line) {
                if (line != nullptr) lines.push_back(*line);
                return false; // go on to the end, and none is no error
            }};
            BOOST_CHECK(peerman.SendMessages(&peer));
        }
        BOOST_CHECK(peer.fDisconnect);
        BOOST_CHECK(banman.IsDiscouraged(peer.addr));
        peerman.FinalizeNode(peer);
        return lines;
    };
    const auto is_one_line = [](const std::vector<std::string>& lines, const std::string& text) {
        BOOST_REQUIRE_EQUAL(lines.size(), 1U);
        BOOST_CHECK_MESSAGE(lines[0].find(text) != std::string::npos, lines[0] << " does not have: " << text);
    };

    is_one_line(discourage(mn_address, protx_hash, /*by_message=*/false),
                strprintf("Discouraging %s, the address of 2 masternode(s), because of peer=0 (masternode %s), "
                          "score 90 -> 100: the last step", mn_address, protx_hash.ToString()));
    BOOST_CHECK(discourage(mn_address, uint256{}, /*by_message=*/false).empty()); // marked already
    BOOST_CHECK(discourage(other_address, uint256{}, /*by_message=*/false).empty()); // no masternode there

    banman.ClearDiscouraged();
    is_one_line(discourage(mn_address, uint256{}, /*by_message=*/true),
                "because of peer=3 (not verified), score 0 -> 100: spork message");
}

//! A block shaped like a staked block past CheckBlock: a coinbase at vtx[0] with the
//! empty first output and whatever the case adds behind it, and an empty-first-output
//! coinstake at vtx[1].
static CBlock StakeShapedBlock(CAmount coinstake_out, const std::vector<CTxOut>& coinbase_added)
{
    CBlock block;
    CMutableTransaction coinbase;
    coinbase.vin.resize(1);
    coinbase.vin[0].prevout.SetNull();
    coinbase.vout.resize(1);
    coinbase.vout[0].SetEmpty();
    coinbase.vout.insert(coinbase.vout.end(), coinbase_added.begin(), coinbase_added.end());
    CMutableTransaction coinstake;
    coinstake.vin.resize(1);
    coinstake.vin[0].prevout = COutPoint(uint256S("0x01"), 0);
    coinstake.vout.resize(2);
    coinstake.vout[0].SetEmpty();
    coinstake.vout[1].nValue = coinstake_out;
    coinstake.vout[1].scriptPubKey = CScript() << OP_TRUE;
    block.vtx.push_back(MakeTransactionRef(std::move(coinbase)));
    block.vtx.push_back(MakeTransactionRef(std::move(coinstake)));
    return block;
}

// A masternode registered and then revoked leaves a list with a member and no
// payee. Below the v23.1 height nothing looks at a staked block in that state, so
// its coinbase may hold anything; from the height it holds the empty first output
// and nothing else. No network may schedule the height before superblocks retire or
// together with mn_rr (CheckV231ActivationBundle), so neither can ask for an output
// there. Both are forced here all the same, to show that the rule does not bend for
// them. `legacy` names the BLS scheme the setup stands for; the test checks it is the
// one in use.
void FuncUnresolvedPayeeBound(TestChainSetup& setup, bool legacy)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& payments = *Assert(Assert(setup.m_node.chain_helper.get())->mn_payments);
    auto& params = const_cast<Consensus::Params&>(Params().GetConsensus());
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    // The overrides below go back however the test ends, a failed BOOST_REQUIRE
    // included: the fixture's teardown still runs on these Params(), and so does
    // a later case without a fixture of its own; the next fixture selects fresh ones.
    const Consensus::Params saved_params{params};
    struct RestoreParams {
        Consensus::Params& params;
        const Consensus::Params& saved;
        ~RestoreParams() { params = saved; }
    } restore_params{params, saved_params};

    // CreateProRegTx and CreateProUpRevTx take the scheme from this flag.
    BOOST_REQUIRE_EQUAL(bls::bls_legacy_scheme.load(), legacy);

    CKey ownerKey;
    CBLSSecretKey operatorKey;
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1, GenerateRandomAddress(), setup.coinbaseKey, ownerKey, operatorKey);
    setup.CreateAndProcessBlock({tx_reg}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    params.DIP0003EnforcementHeight = chainman.ActiveChain().Height() + 1;
    auto tx_rev = CreateProUpRevTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, tx_reg.GetHash(), operatorKey, setup.coinbaseKey);
    setup.CreateAndProcessBlock({tx_rev}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());

    const CBlockIndex* tip{WITH_LOCK(cs_main, return chainman.ActiveChain().Tip())};
    const auto list = dmnman.GetListAtChainTip();
    BOOST_REQUIRE_EQUAL(list.GetAllMNsCount(), 1U);
    BOOST_REQUIRE_EQUAL(list.GetValidMNsCount(), 0U);
    BOOST_REQUIRE(list.GetMNPayee(tip) == nullptr);
    // The checked height is still on the setup's side of V19.
    BOOST_REQUIRE_EQUAL(DeploymentActiveAfter(tip, params, Consensus::DEPLOYMENT_V19), !legacy);

    const int height{tip->nHeight + 1};
    const CAmount subsidy{500 * COIN};
    const CAmount fees{0};
    const CAmount staked{12345 * COIN};
    const CAmount extra{5000 * COIN};
    const CScript mine{CScript() << OP_TRUE};
    const CScript data{CScript() << OP_RETURN << std::vector<unsigned char>{0x01}};
    params.lastPowBlock = tip->nHeight - 1;
    params.nPosCoinbaseBoundActivationHeight = 0;

    // What the honest producer adds to the coinbase at this block.
    const auto honest_outputs = [&]() {
        CMutableTransaction coinbase;
        coinbase.vout.resize(1);
        coinbase.vout[0].SetEmpty();
        std::vector<CTxOut> masternode_outputs;
        std::vector<CTxOut> superblock_outputs;
        payments.FillBlockPayments(coinbase, tip, subsidy, fees, masternode_outputs, superblock_outputs);
        BOOST_REQUIRE(superblock_outputs.empty());
        BOOST_REQUIRE_EQUAL(coinbase.vout.size(), masternode_outputs.size() + 1);
        return masternode_outputs;
    };
    const auto check = [&](const std::vector<CTxOut>& honest, const std::vector<std::vector<CTxOut>>& forged) {
        std::string err;
        const CBlock honest_block = StakeShapedBlock(staked + subsidy, honest);
        // The gap: with the height unset, or one block above this one, anything passes.
        for (const int v231 : {std::numeric_limits<int>::max(), height + 1}) {
            params.nV231ActivationHeight = v231;
            BOOST_CHECK_MESSAGE(payments.IsBlockValueValid(honest_block, tip, subsidy, fees, staked, err, /*check_superblock=*/true), err);
            for (const auto& added : forged) {
                const CBlock block = StakeShapedBlock(staked + subsidy, added);
                BOOST_CHECK_MESSAGE(payments.IsBlockValueValid(block, tip, subsidy, fees, staked, err, /*check_superblock=*/true), err);
                BOOST_CHECK(payments.IsBlockPayeeValid(*block.vtx[0], tip, subsidy, fees, /*check_superblock=*/true));
            }
        }
        // From the height: the empty first output, and nothing else. The payee check
        // stands aside as it always has; the value check does the refusing.
        for (const int v231 : {height, height - 1}) {
            params.nV231ActivationHeight = v231;
            BOOST_CHECK_MESSAGE(payments.IsBlockValueValid(honest_block, tip, subsidy, fees, staked, err, /*check_superblock=*/true), err);
            BOOST_CHECK(payments.IsBlockPayeeValid(*honest_block.vtx[0], tip, subsidy, fees, /*check_superblock=*/true));
            for (const auto& added : forged) {
                const CBlock block = StakeShapedBlock(staked + subsidy, added);
                BOOST_CHECK(!payments.IsBlockValueValid(block, tip, subsidy, fees, staked, err, /*check_superblock=*/true));
                BOOST_CHECK_MESSAGE(err.find("a block with no payable masternode may carry only") != std::string::npos, err);
                BOOST_CHECK(payments.IsBlockPayeeValid(*block.vtx[0], tip, subsidy, fees, /*check_superblock=*/true));
            }
        }
    };

    BOOST_REQUIRE(honest_outputs().empty());
    check({}, {{CTxOut(extra, mine)}, {CTxOut(0, data)}});

    // A superblock's height, superblocks still running: the rule does not care.
    // No network can set this up with the height scheduled
    // (CheckV231ActivationBundle); the consensus fields are written directly.
    CKey spork_key;
    spork_key.MakeNewKey(false);
    CSporkManager& sporkman = *Assert(setup.m_node.sporkman.get());
    BOOST_REQUIRE(sporkman.SetSporkAddress(EncodeDestination(PKHash(spork_key.GetPubKey()))));
    BOOST_REQUIRE(sporkman.SetMinSporkKeys(1));
    BOOST_REQUIRE(sporkman.SetPrivKey(EncodeSecret(spork_key)));
    BOOST_REQUIRE(sporkman.UpdateSpork(*Assert(setup.m_node.peerman.get()), SPORK_9_SUPERBLOCKS_ENABLED, 0));
    BOOST_REQUIRE(sporkman.IsSporkActive(SPORK_9_SUPERBLOCKS_ENABLED));
    const int saved_start = params.nSuperblockStartBlock;
    const int saved_cycle = params.nSuperblockCycle;
    const int saved_retired = params.nSuperblocksRetiredHeight;
    params.nV231ActivationHeight = height;
    params.nSuperblockStartBlock = height;
    params.nSuperblockCycle = height;
    params.nSuperblocksRetiredHeight = height + 1;
    BOOST_REQUIRE(CSuperblock::IsValidBlockHeight(height));
    const CBlock zero_output = StakeShapedBlock(staked + subsidy, {CTxOut(0, data)});
    std::string sb_err;
    BOOST_CHECK(!payments.IsBlockValueValid(zero_output, tip, subsidy, fees, staked, sb_err, /*check_superblock=*/true));
    BOOST_CHECK_MESSAGE(sb_err.find("a block with no payable masternode may carry only") != std::string::npos, sb_err);
    params.nSuperblockStartBlock = saved_start;
    params.nSuperblockCycle = saved_cycle;
    params.nSuperblocksRetiredHeight = saved_retired;

    // The platform share of mn_rr, forced on, which no network may do with the
    // height scheduled (CheckV231ActivationBundle). The producer adds the share
    // with no payee, as it always has, at every height, and from the height the
    // rule refuses the producer's own coinbase for it: that is why the two may
    // not be scheduled together.
    params.MN_RRHeight = height;
    for (const int v231 : {std::numeric_limits<int>::max(), height + 1, height, height - 1}) {
        params.nV231ActivationHeight = v231;
        BOOST_REQUIRE_EQUAL(honest_outputs().size(), 1U);
    }
    const CTxOut share = honest_outputs()[0];
    BOOST_REQUIRE(share.nValue > 0);
    BOOST_REQUIRE(share.scriptPubKey == CScript() << OP_RETURN);
    check({}, {{share},
               {CTxOut(share.nValue - 1, share.scriptPubKey)},
               {CTxOut(share.nValue, mine)},
               {share, CTxOut(0, data)},
               {CTxOut(extra, mine)}});

    // A proof-of-work block is not the rule's business, whatever the height: it needs
    // no platform output with no payee resolved, as it never has.
    params.nV231ActivationHeight = height;
    CBlock mined;
    mined.nNonce = 1;
    CMutableTransaction mined_coinbase;
    mined_coinbase.vin.resize(1);
    mined_coinbase.vin[0].prevout.SetNull();
    mined_coinbase.vout.emplace_back(subsidy, mine);
    mined.vtx.push_back(MakeTransactionRef(std::move(mined_coinbase)));
    std::string mined_err;
    BOOST_CHECK_MESSAGE(payments.IsBlockValueValid(mined, tip, subsidy, fees, /*stakeValueIn=*/0, mined_err, /*check_superblock=*/true), mined_err);
    BOOST_CHECK(payments.IsBlockPayeeValid(*mined.vtx[0], tip, subsidy, fees, /*check_superblock=*/true));
}

// A masternode whose operator takes half the payment, paid to the owner's own
// script, expects two equal coinbase outputs. Below the v23.1 height one output
// satisfies both, so a staked block may pay half, or pay half and keep the other
// half within the coinbase bound; from the height each expected payment needs an
// output of its own. The producer has always added both, so its block passes on
// both sides. A masternode whose operator is paid elsewhere expects two different
// outputs, and both rules give it the same verdict. `legacy` names the BLS scheme
// the setup stands for; the test checks it is the one in use.
void FuncMasternodePaymentCount(TestChainSetup& setup, bool legacy)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& payments = *Assert(Assert(setup.m_node.chain_helper.get())->mn_payments);
    auto& params = const_cast<Consensus::Params&>(Params().GetConsensus());
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    // The overrides below go back however the test ends, a failed BOOST_REQUIRE
    // included: the fixture's teardown still runs on these Params(), and so does
    // a later case without a fixture of its own; the next fixture selects fresh ones.
    const Consensus::Params saved_params{params};
    struct RestoreParams {
        Consensus::Params& params;
        const Consensus::Params& saved;
        ~RestoreParams() { params = saved; }
    } restore_params{params, saved_params};

    // CreateProRegTx and CreateProUpServTx take the scheme from this flag.
    BOOST_REQUIRE_EQUAL(bls::bls_legacy_scheme.load(), legacy);

    const CScript owner_payout{GenerateRandomAddress()};
    const CScript other_payout{GenerateRandomAddress()};
    BOOST_REQUIRE(owner_payout != other_payout);
    CKey ownerKey;
    CBLSSecretKey operatorKey;
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1, owner_payout, setup.coinbaseKey, ownerKey, operatorKey,
                                 /*operator_reward=*/5000);
    setup.CreateAndProcessBlock({tx_reg}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    const int saved_enforcement = params.DIP0003EnforcementHeight;
    params.DIP0003EnforcementHeight = chainman.ActiveChain().Height() + 1;
    // The operator's half goes to the owner's own script.
    auto tx_serv = CreateProUpServTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, tx_reg.GetHash(), operatorKey, 1, owner_payout, setup.coinbaseKey);
    setup.CreateAndProcessBlock({tx_serv}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());

    const CAmount subsidy{500 * COIN};
    const CAmount fees{0};
    const CAmount staked{12345 * COIN};
    const CScript mine{CScript() << OP_TRUE};
    const int saved_last_pow = params.lastPowBlock;
    const int saved_bound = params.nPosCoinbaseBoundActivationHeight;
    const int saved_v231 = params.nV231ActivationHeight;

    // Checks the staked blocks at the next height with the height unset, one block
    // above it, at it and one block below it. Nothing is connected meanwhile: the
    // overrides only change what the two checks and the producer read.
    const auto check = [&](const CScript& operator_payout, bool same_script) {
        const CBlockIndex* tip{WITH_LOCK(cs_main, return chainman.ActiveChain().Tip())};
        const auto payee = dmnman.GetListAtChainTip().GetMNPayee(tip);
        BOOST_REQUIRE(payee != nullptr);
        BOOST_REQUIRE(payee->proTxHash == tx_reg.GetHash());
        BOOST_REQUIRE_EQUAL(payee->nOperatorReward, 5000);
        BOOST_REQUIRE(payee->pdmnState->scriptPayout == owner_payout);
        BOOST_REQUIRE(payee->pdmnState->scriptOperatorPayout == operator_payout);
        // The checked height is still on the setup's side of V19.
        BOOST_REQUIRE_EQUAL(DeploymentActiveAfter(tip, params, Consensus::DEPLOYMENT_V19), !legacy);
        BOOST_REQUIRE_EQUAL(bls::bls_legacy_scheme.load(), legacy);

        const int height{tip->nHeight + 1};
        params.lastPowBlock = tip->nHeight - 1;
        params.nPosCoinbaseBoundActivationHeight = 0;
        for (const int v231 : {std::numeric_limits<int>::max(), height + 1, height, height - 1}) {
            params.nV231ActivationHeight = v231;
            const bool strict{v231 <= height};
            const CAmount half{(strict ? 5000 : 10000) * COIN / 2};

            // What the honest producer adds: both halves, as two outputs.
            CMutableTransaction coinbase;
            coinbase.vout.resize(1);
            coinbase.vout[0].SetEmpty();
            std::vector<CTxOut> honest;
            std::vector<CTxOut> superblock_outputs;
            payments.FillBlockPayments(coinbase, tip, subsidy, fees, honest, superblock_outputs);
            BOOST_REQUIRE(superblock_outputs.empty());
            BOOST_REQUIRE_EQUAL(coinbase.vout.size(), 3U);
            BOOST_REQUIRE_EQUAL(honest.size(), 2U);
            // The producer's coinbase carries exactly these two after its first output.
            BOOST_CHECK(coinbase.vout[1] == honest[0]);
            BOOST_CHECK(coinbase.vout[2] == honest[1]);
            BOOST_CHECK(honest[0] == CTxOut(half, owner_payout));
            BOOST_CHECK(honest[1] == CTxOut(half, operator_payout));
            BOOST_CHECK_EQUAL(honest[0] == honest[1], same_script);

            std::string err;
            const CBlock honest_block = StakeShapedBlock(staked + subsidy, honest);
            BOOST_CHECK_MESSAGE(payments.IsBlockValueValid(honest_block, tip, subsidy, fees, staked, err, /*check_superblock=*/true), err);
            BOOST_CHECK_MESSAGE(payments.IsBlockPayeeValid(*honest_block.vtx[0], tip, subsidy, fees, /*check_superblock=*/true),
                                "honest, v231=" << v231 << " height=" << height);

            // Half paid, and half paid with the other half kept: within the coinbase
            // bound either way, so only the payee check can refuse them.
            const std::vector<std::vector<CTxOut>> short_paid{{honest[0]}, {honest[0], CTxOut(half, mine)}};
            for (const auto& added : short_paid) {
                const CBlock block = StakeShapedBlock(staked + subsidy, added);
                BOOST_CHECK_MESSAGE(payments.IsBlockValueValid(block, tip, subsidy, fees, staked, err, /*check_superblock=*/true), err);
                // One output satisfies two equal expected outputs only below the height.
                const bool want{same_script && !strict};
                BOOST_CHECK_MESSAGE(payments.IsBlockPayeeValid(*block.vtx[0], tip, subsidy, fees, /*check_superblock=*/true) == want,
                                    "outputs=" << added.size() << " v231=" << v231 << " height=" << height << " want=" << want);
            }
        }
        params.nV231ActivationHeight = saved_v231;
        params.nPosCoinbaseBoundActivationHeight = saved_bound;
        params.lastPowBlock = saved_last_pow;
    };

    check(owner_payout, /*same_script=*/true);

    // The operator is paid elsewhere: two different expected outputs, the same verdict on both sides.
    auto tx_serv_other = CreateProUpServTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, tx_reg.GetHash(), operatorKey, 1, other_payout, setup.coinbaseKey);
    setup.CreateAndProcessBlock({tx_serv_other}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    check(other_payout, /*same_script=*/false);

    params.DIP0003EnforcementHeight = saved_enforcement;
}

// The change of the list that a block brings waits for the next full flush as the bytes that the database gets. A manager without
// caches builds the list from what waits and from what was written, and disconnects the block from either.
void FuncListDiffWaitsSerialized(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& evodb = *Assert(setup.m_node.evodb);
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    CKey owner_key;
    CBLSSecretKey operator_key;
    const auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1, GenerateRandomAddress(), setup.coinbaseKey, owner_key, operator_key);
    BOOST_REQUIRE(evodb.CommitRootTransaction()); // nothing waits
    const size_t before{evodb.GetMemoryUsage()};
    const auto block = std::make_shared<CBlock>(setup.CreateBlock({tx_reg}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip());
    const auto key = std::make_pair(CDeterministicMNManager::ListDiffDbKey(), tip->GetBlockHash());
    BOOST_REQUIRE(!evodb.GetRawDB().Exists(key));
    BOOST_CHECK_GT(evodb.GetMemoryUsage(), before);
    const auto cold_list = [&] { return CDeterministicMNManager{chainman.ActiveChainstate(), evodb}.GetListForBlock(tip); };
    const auto waiting = cold_list();
    BOOST_CHECK(waiting.HasMN(tx_reg.GetHash()) && waiting.GetAllMNsCount() == 1);

    BOOST_REQUIRE(evodb.CommitRootTransaction());
    CDeterministicMNListDiff stored;
    BOOST_REQUIRE(evodb.GetRawDB().Read(key, stored));
    BOOST_REQUIRE_EQUAL(stored.addedMNs.size(), 1U);
    BOOST_CHECK(stored.addedMNs.front()->proTxHash == tx_reg.GetHash() && stored.updatedMNs.empty() && stored.removedMns.empty());
    BOOST_CHECK(waiting.BuildDiff(cold_list()).addedMNs.empty() && !waiting.BuildDiff(cold_list()).HasChanges());

    // Undone while the change of another block waits, too
    std::optional<MNListUpdates> updates;
    CDeterministicMNManager cold{chainman.ActiveChainstate(), evodb};
    BOOST_CHECK(cold.UndoBlock(tip, updates) && updates.has_value());
    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    const CBlockIndex* next = WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip());
    BOOST_REQUIRE(!evodb.GetRawDB().Exists(std::make_pair(CDeterministicMNManager::ListDiffDbKey(), next->GetBlockHash())));
    updates.reset();
    BOOST_CHECK(cold.UndoBlock(next, updates));
}

// Disconnecting a block whose stored list diff is missing must stop as damaged local history, not
// pass as a block without masternode changes: taken as the latter, the disconnect reported no
// change and erased the caches as if the list were known. A block that really had no changes has
// an empty diff on disk and still undoes quietly.
void FuncUndoBlockMissingDiffStops(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);

    setup.CreateAndProcessBlock({}, setup.coinbaseKey);
    CKey owner_key;
    CBLSSecretKey operator_key;
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1,
                                 GenerateRandomAddress(), setup.coinbaseKey, owner_key, operator_key);
    auto block = std::make_shared<CBlock>(setup.CreateBlock({tx_reg}, setup.coinbaseKey, chainman.ActiveChainstate()));
    BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
    dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
    const CBlockIndex* reg_tip = chainman.ActiveChain().Tip();
    BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(tx_reg.GetHash()));

    // The damage goes into the raw database, as in FuncEvoDbDiffRoundTrip.
    BOOST_REQUIRE(setup.m_node.evodb->CommitRootTransaction());
    const auto diff_key = std::make_pair(CDeterministicMNManager::ListDiffDbKey(), reg_tip->GetBlockHash());
    BOOST_REQUIRE(setup.m_node.evodb->GetRawDB().Exists(diff_key));
    BOOST_REQUIRE(setup.m_node.evodb->GetRawDB().Erase(diff_key));

    std::optional<MNListUpdates> updates;
    BOOST_CHECK_THROW(dmnman.UndoBlock(reg_tip, updates), dbwrapper_error);
    BOOST_CHECK(!updates.has_value());

    // An empty diff is a block without changes: undone without an error and without updates.
    BOOST_REQUIRE(setup.m_node.evodb->GetRawDB().Write(diff_key, CDeterministicMNListDiff{}));
    BOOST_CHECK(dmnman.UndoBlock(reg_tip, updates));
    BOOST_CHECK(!updates.has_value());
}

// A reorg changes the masternode list under provider transactions already in the mempool: those the new tip no
// longer admits leave the mempool with their descendants, the others stay (after Dash #8214).
void FuncTestMempoolReorgRevalidatesProviderTxs(TestChainSetup& setup, bool legacy)
{
    BOOST_REQUIRE_EQUAL(bls::bls_legacy_scheme.load(), legacy);
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& mempool = *Assert(setup.m_node.mempool.get());
    auto tip_index = [&] { return WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()); };
    auto submit = [&](const CMutableTransaction& tx) {
        return WITH_LOCK(::cs_main, return chainman.ProcessTransaction(MakeTransactionRef(tx)));
    };
    auto in_mempool = [&](const CMutableTransaction& tx) { return mempool.exists(tx.GetHash()); };
    auto mine = [&](const std::vector<CMutableTransaction>& txs) {
        setup.CreateAndProcessBlock(txs, setup.coinbaseKey);
        dmnman.UpdatedBlockTip(tip_index());
        return tip_index();
    };
    auto disconnect = [&](CBlockIndex* index) {
        BlockValidationState state;
        BOOST_REQUIRE(chainman.ActiveChainstate().InvalidateBlock(state, index));
        dmnman.UpdatedBlockTip(tip_index());
    };
    // A block template from the mempool; CreateNewBlock throws if the template fails its own validity check.
    auto template_txids = [&] {
        std::set<uint256> txids;
        const auto block_template = BlockAssembler(chainman.ActiveChainstate(), setup.m_node, mempool, Params())
                                        .CreateNewBlock(GetScriptForRawPubKey(setup.coinbaseKey.GetPubKey()));
        for (const auto& tx : block_template->block.vtx) {
            txids.insert(tx->GetHash());
        }
        return txids;
    };

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    const CScript scriptPayout = GenerateRandomAddress();
    const CAmount fee{10000};

    CKey ownerKey;
    CBLSSecretKey operatorKey;
    const auto tx_reg = CreateProRegTx(chainman.ActiveChain(), mempool, utxos, /*port=*/1, scriptPayout,
                                       setup.coinbaseKey, ownerKey, operatorKey);
    const uint256 proTxHash = tx_reg.GetHash();
    CKey otherOwnerKey;
    CBLSSecretKey otherOperatorKey;
    const auto tx_other_reg = CreateProRegTx(chainman.ActiveChain(), mempool, utxos, /*port=*/9, scriptPayout,
                                             setup.coinbaseKey, otherOwnerKey, otherOperatorKey);
    mine({tx_other_reg});
    CBlockIndex* const reg_index = mine({tx_reg});

    // Signed with the key only the disconnected block sets. Left in the mempool, block assembly would select it
    // without checking its signature and then fail to validate its own template.
    CBLSSecretKey newOperatorKey;
    newOperatorKey.MakeNewKey();
    const auto tx_key_change = CreateProUpRegTx(chainman.ActiveChain(), mempool, utxos, proTxHash, ownerKey,
                                                newOperatorKey.GetPublicKey(), ownerKey.GetPubKey().GetID(),
                                                scriptPayout, setup.coinbaseKey, fee);
    CBlockIndex* const key_change_index = mine({tx_key_change});
    const auto tx_serv_new_key = CreateProUpServTx(chainman.ActiveChain(), mempool, utxos, proTxHash, newOperatorKey,
                                                   /*port=*/3, CScript(), setup.coinbaseKey, fee);
    CMutableTransaction tx_serv_new_key_child;
    tx_serv_new_key_child.vin.emplace_back(COutPoint(tx_serv_new_key.GetHash(), 0));
    tx_serv_new_key_child.vout.emplace_back(tx_serv_new_key.vout[0].nValue - fee, scriptPayout);
    FillableSigningProvider keystore;
    BOOST_REQUIRE(keystore.AddKeyPubKey(setup.coinbaseKey, setup.coinbaseKey.GetPubKey()));
    BOOST_REQUIRE(SignSignature(keystore, CTransaction(tx_serv_new_key), tx_serv_new_key_child, 0, SIGHASH_ALL));
    const auto tx_other_serv = CreateProUpServTx(chainman.ActiveChain(), mempool, utxos, tx_other_reg.GetHash(),
                                                 otherOperatorKey, /*port=*/8, CScript(), setup.coinbaseKey, fee);
    for (const auto& tx : {tx_serv_new_key, tx_serv_new_key_child, tx_other_serv}) {
        BOOST_REQUIRE(submit(tx).m_result_type == MempoolAcceptResult::ResultType::VALID);
    }
    disconnect(key_change_index);
    BOOST_CHECK(!in_mempool(tx_serv_new_key));
    BOOST_CHECK(!in_mempool(tx_serv_new_key_child));
    BOOST_CHECK(in_mempool(tx_other_serv));
    BOOST_CHECK(template_txids().count(tx_other_serv.GetHash()));

    // The chain no longer has the registration: the update goes, and with it its hold on the address it announces.
    // The registration is back in the mempool.
    const auto tx_serv = CreateProUpServTx(chainman.ActiveChain(), mempool, utxos, proTxHash, operatorKey, /*port=*/2,
                                           CScript(), setup.coinbaseKey, fee);
    BOOST_REQUIRE(submit(tx_serv).m_result_type == MempoolAcceptResult::ResultType::VALID);
    CKey sameAddrOwnerKey;
    CBLSSecretKey sameAddrOperatorKey;
    sameAddrOwnerKey.MakeNewKey(true);
    sameAddrOperatorKey.MakeNewKey();
    auto same_addr_payload = *Assert(GetTxPayload<CProRegTx>(tx_reg));
    same_addr_payload.addr = Assert(GetTxPayload<CProUpServTx>(tx_serv))->addr;
    same_addr_payload.keyIDOwner = sameAddrOwnerKey.GetPubKey().GetID();
    same_addr_payload.pubKeyOperator.Set(sameAddrOperatorKey.GetPublicKey(), bls::bls_legacy_scheme.load());
    CMutableTransaction tx_reg_same_addr_mut{tx_reg};
    SetTxPayload(tx_reg_same_addr_mut, same_addr_payload);
    const CTransaction tx_reg_same_addr{tx_reg_same_addr_mut};
    BOOST_REQUIRE(WITH_LOCK(mempool.cs, return mempool.existsProviderTxConflict(tx_reg_same_addr)));

    disconnect(reg_index);
    BOOST_CHECK(!in_mempool(tx_serv));
    BOOST_CHECK(in_mempool(tx_reg));
    BOOST_CHECK(!WITH_LOCK(mempool.cs, return mempool.existsProviderTxConflict(tx_reg_same_addr)));
    BOOST_CHECK_EQUAL(bls::bls_legacy_scheme.load(), legacy);
}

// Updates the operator signs (ProUpServ, ProUpRev) across a reorg that takes the block changing or revoking the operator
// key off the chain, and then confirms that change alone. The disconnected block's transactions come back to the mempool
// checked against the active chain, which has the key from before, while the masternode manager still has the
// disconnected tip, whose list has the key the block set. An update the new key does not verify cannot be mined once
// the change is confirmed again, and goes then: block assembly selects such an update without checking its signature,
// and its template then fails its own validity check.
void FuncTestMempoolOperatorUpdatesAcrossReorgedKeyChange(TestChainSetup& setup, bool legacy)
{
    BOOST_REQUIRE_EQUAL(bls::bls_legacy_scheme.load(), legacy);
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& mempool = *Assert(setup.m_node.mempool.get());
    auto tip_index = [&] { return WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()); };
    auto in_mempool = [&](const CMutableTransaction& tx) { return mempool.exists(tx.GetHash()); };
    auto mine = [&](const std::vector<CMutableTransaction>& txs) {
        const int height{tip_index()->nHeight};
        setup.CreateAndProcessBlock(txs, setup.coinbaseKey);
        BOOST_REQUIRE_EQUAL(tip_index()->nHeight, height + 1);
        dmnman.UpdatedBlockTip(tip_index());
        return tip_index();
    };
    // As on a node, the manager learns of the new tip after the mempool has taken the transactions back.
    auto disconnect = [&](CBlockIndex* index) {
        BlockValidationState state;
        BOOST_REQUIRE(chainman.ActiveChainstate().InvalidateBlock(state, index));
        dmnman.UpdatedBlockTip(tip_index());
    };
    // CreateNewBlock throws if the template fails its own validity check.
    auto assemble = [&] {
        BlockAssembler(chainman.ActiveChainstate(), setup.m_node, mempool, Params())
            .CreateNewBlock(GetScriptForRawPubKey(setup.coinbaseKey.GetPubKey()));
    };

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    const CScript scriptPayout = GenerateRandomAddress();
    const CAmount fee{10000};
    CKey ownerKey1, ownerKey2, ownerKey3;
    CBLSSecretKey operatorKey1, operatorKey2, operatorKey3;
    const auto tx_reg1 = CreateProRegTx(chainman.ActiveChain(), mempool, utxos, /*port=*/1, scriptPayout,
                                        setup.coinbaseKey, ownerKey1, operatorKey1);
    const auto tx_reg2 = CreateProRegTx(chainman.ActiveChain(), mempool, utxos, /*port=*/2, scriptPayout,
                                        setup.coinbaseKey, ownerKey2, operatorKey2);
    const auto tx_reg3 = CreateProRegTx(chainman.ActiveChain(), mempool, utxos, /*port=*/3, scriptPayout,
                                        setup.coinbaseKey, ownerKey3, operatorKey3);
    mine({tx_reg1, tx_reg2, tx_reg3});

    // 1. In one block, a ProUpServ before a key change, and a ProUpServ before a revocation; the block goes, and the
    // change and the revocation come back alone.
    CBLSSecretKey newOperatorKey1;
    newOperatorKey1.MakeNewKey();
    const auto tx_serv1 = CreateProUpServTx(chainman.ActiveChain(), mempool, utxos, tx_reg1.GetHash(), operatorKey1,
                                            /*port=*/11, CScript(), setup.coinbaseKey, fee);
    const auto tx_key_change1 = CreateProUpRegTx(chainman.ActiveChain(), mempool, utxos, tx_reg1.GetHash(), ownerKey1,
                                                 newOperatorKey1.GetPublicKey(), ownerKey1.GetPubKey().GetID(),
                                                 scriptPayout, setup.coinbaseKey, fee);
    const auto tx_serv2 = CreateProUpServTx(chainman.ActiveChain(), mempool, utxos, tx_reg2.GetHash(), operatorKey2,
                                            /*port=*/12, CScript(), setup.coinbaseKey, fee);
    const auto tx_rev2 = CreateProUpRevTx(chainman.ActiveChain(), mempool, utxos, tx_reg2.GetHash(), operatorKey2,
                                          setup.coinbaseKey, fee);
    disconnect(mine({tx_serv1, tx_key_change1, tx_serv2, tx_rev2}));
    for (const auto& tx : {tx_serv1, tx_key_change1, tx_serv2, tx_rev2}) {
        BOOST_REQUIRE(in_mempool(tx));
    }
    mine({tx_key_change1, tx_rev2});
    BOOST_CHECK(!in_mempool(tx_serv1));
    BOOST_CHECK(!in_mempool(tx_serv2));

    // 2. A ProUpRev, and a key change in the next block; both blocks go, and the key change comes back alone.
    CBLSSecretKey newOperatorKey3;
    newOperatorKey3.MakeNewKey();
    const auto tx_rev3 = CreateProUpRevTx(chainman.ActiveChain(), mempool, utxos, tx_reg3.GetHash(), operatorKey3,
                                          setup.coinbaseKey, fee);
    CBlockIndex* const rev3_index = mine({tx_rev3});
    const auto tx_key_change3 = CreateProUpRegTx(chainman.ActiveChain(), mempool, utxos, tx_reg3.GetHash(), ownerKey3,
                                                 newOperatorKey3.GetPublicKey(), ownerKey3.GetPubKey().GetID(),
                                                 scriptPayout, setup.coinbaseKey, fee);
    mine({tx_key_change3});
    disconnect(rev3_index);
    BOOST_REQUIRE(in_mempool(tx_rev3));
    BOOST_REQUIRE(in_mempool(tx_key_change3));
    mine({tx_key_change3});
    BOOST_CHECK(!in_mempool(tx_rev3));

    // what is left can be mined
    BOOST_CHECK_NO_THROW(assemble());
    BOOST_CHECK_EQUAL(bls::bls_legacy_scheme.load(), legacy);
}

// With V19 active a registrar update may carry its key in the legacy scheme, and the bytes of one key in the basic
// scheme can be another key's in the legacy one (masternode_status_tests, the other way round). A ProUpServ stays
// across a confirmed registrar update if the key that update sets verifies it: not across one that sets the other key
// with the same bytes, and across one that sets the same key in other bytes.
void FuncTestMempoolUpServKeyBytes(TestChainSetup& setup)
{
    BOOST_REQUIRE(!bls::bls_legacy_scheme.load());
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& mempool = *Assert(setup.m_node.mempool.get());
    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    const CScript scriptPayout = GenerateRandomAddress();

    // An operator key whose bytes in the basic scheme the legacy scheme reads as another key: about every second key (the
    // legacy scheme takes the basic scheme's compression flag for its sign, and reads the others as the same key)
    CBLSSecretKey operatorKey;
    CBLSPublicKey same_bytes;
    for (int tries{0}; tries < 64 && (!same_bytes.IsValid() || same_bytes == operatorKey.GetPublicKey()); ++tries) {
        operatorKey.MakeNewKey();
        same_bytes.SetBytes(operatorKey.GetPublicKey().ToByteVector(/*specificLegacyScheme=*/false),
                            /*specificLegacyScheme=*/true);
    }
    BOOST_REQUIRE(same_bytes.IsValid());
    BOOST_REQUIRE(!(same_bytes == operatorKey.GetPublicKey()));

    CKey ownerKey;
    CBLSSecretKey unusedKey;
    auto tx_reg = CreateProRegTx(chainman.ActiveChain(), mempool, utxos, /*port=*/1, scriptPayout, setup.coinbaseKey,
                                 ownerKey, unusedKey);
    auto reg = *Assert(GetTxPayload<CProRegTx>(tx_reg));
    reg.pubKeyOperator.Set(operatorKey.GetPublicKey(), /*specificLegacyScheme=*/false);
    SetTxPayload(tx_reg, reg);
    SignTransaction(mempool, tx_reg, setup.coinbaseKey);
    const uint256 proTxHash = tx_reg.GetHash();
    setup.CreateAndProcessBlock({tx_reg}, setup.coinbaseKey);
    dmnman.UpdatedBlockTip(WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()));
    BOOST_REQUIRE(dmnman.GetListAtChainTip().HasMN(proTxHash));

    const auto tx_serv = CreateProUpServTx(chainman.ActiveChain(), mempool, utxos, proTxHash, operatorKey, /*port=*/2,
                                           CScript(), setup.coinbaseKey);
    // a registrar update with its key in the legacy scheme
    auto legacy_up_reg = [&](const CBLSPublicKey& key) {
        auto tx = CreateProUpRegTx(chainman.ActiveChain(), mempool, utxos, proTxHash, ownerKey, key,
                                   ownerKey.GetPubKey().GetID(), scriptPayout, setup.coinbaseKey);
        auto payload = *Assert(GetTxPayload<CProUpRegTx>(tx));
        payload.nVersion = CProUpRegTx::LEGACY_BLS_VERSION;
        payload.pubKeyOperator.Set(key, /*specificLegacyScheme=*/true);
        payload.vchSig.clear();
        CHashSigner::SignHash(::SerializeHash(payload), ownerKey, payload.vchSig);
        SetTxPayload(tx, payload);
        SignTransaction(mempool, tx, setup.coinbaseKey);
        return tx;
    };
    const auto tx_other_key = legacy_up_reg(same_bytes);
    const auto tx_same_key = legacy_up_reg(operatorKey.GetPublicKey());
    // the update setting the other key carries the bytes the masternode's key has in the list; the one keeping the key,
    // other bytes
    const uint256 list_key_hash{::SerializeHash(dmnman.GetListAtChainTip().GetMN(proTxHash)->pdmnState->pubKeyOperator)};
    BOOST_REQUIRE(::SerializeHash(Assert(GetTxPayload<CProUpRegTx>(tx_other_key))->pubKeyOperator) == list_key_hash);
    BOOST_REQUIRE(::SerializeHash(Assert(GetTxPayload<CProUpRegTx>(tx_same_key))->pubKeyOperator) != list_key_hash);

    CTxMemPool testPool;
    testPool.ConnectManagers(setup.m_node.dmnman.get(), setup.m_node.llmq_ctx->isman.get());
    TestMemPoolEntryHelper entry;
    LOCK2(cs_main, testPool.cs);
    const int height{chainman.ActiveChain().Height() + 1};

    testPool.addUnchecked(entry.FromTx(tx_serv));
    testPool.removeForBlock({MakeTransactionRef(tx_other_key)}, height);
    BOOST_CHECK(!testPool.exists(tx_serv.GetHash()));

    testPool.addUnchecked(entry.FromTx(tx_serv));
    testPool.removeForBlock({MakeTransactionRef(tx_same_key)}, height);
    BOOST_CHECK(testPool.exists(tx_serv.GetHash()));
}

// The block before V19's first one switches the scheme (CSpecialTxProcessor::ProcessSpecialTxsInBlock): a ProUpServ
// signed in the legacy scheme cannot be mined after it. Such a ProUpServ leaves the mempool when a registrar update that
// keeps the key is confirmed in that block (the key does not verify it in the basic scheme), and when that update is
// confirmed a block earlier (`before_switch`: a later block can still switch the scheme, so the rule from before
// applies, which keeps no ProUpServ), as it did before an update keeping the key kept it. Then the block at V19's first
// height can be assembled.
void FuncTestMempoolUpServAtV19Boundary(TestChainSetup& setup, bool before_switch)
{
    BOOST_REQUIRE(bls::bls_legacy_scheme.load());
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    auto& mempool = *Assert(setup.m_node.mempool.get());
    const auto& consensus = Params().GetConsensus();
    auto tip_index = [&] { return WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()); };
    auto mine = [&](const std::vector<CMutableTransaction>& txs) {
        const int height{tip_index()->nHeight};
        setup.CreateAndProcessBlock(txs, setup.coinbaseKey);
        BOOST_REQUIRE_EQUAL(tip_index()->nHeight, height + 1);
        dmnman.UpdatedBlockTip(tip_index());
    };
    auto in_mempool = [&](const CMutableTransaction& tx) { return mempool.exists(tx.GetHash()); };

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    const CScript scriptPayout = GenerateRandomAddress();
    const CAmount fee{10000};
    CKey ownerKey;
    CBLSSecretKey operatorKey;
    const auto tx_reg = CreateProRegTx(chainman.ActiveChain(), mempool, utxos, /*port=*/1, scriptPayout,
                                       setup.coinbaseKey, ownerKey, operatorKey);
    const uint256 proTxHash = tx_reg.GetHash();
    mine({tx_reg});
    // to the tip whose next block is the last one in the legacy scheme (before_switch: the one before it)
    while (tip_index()->nHeight + (before_switch ? 3 : 2) < consensus.V19Height) {
        mine({});
    }
    BOOST_REQUIRE(!DeploymentActiveAfter(tip_index(), consensus, Consensus::DEPLOYMENT_V19));

    const auto tx_serv = CreateProUpServTx(chainman.ActiveChain(), mempool, utxos, proTxHash, operatorKey, /*port=*/2,
                                           CScript(), setup.coinbaseKey, fee);
    BOOST_REQUIRE(WITH_LOCK(::cs_main, return chainman.ProcessTransaction(MakeTransactionRef(tx_serv))).m_result_type ==
                  MempoolAcceptResult::ResultType::VALID);
    const auto tx_keep_key = CreateProUpRegTx(chainman.ActiveChain(), mempool, utxos, proTxHash, ownerKey,
                                              operatorKey.GetPublicKey(), ownerKey.GetPubKey().GetID(), scriptPayout,
                                              setup.coinbaseKey, fee);
    mine({tx_keep_key});
    if (before_switch) {
        BOOST_REQUIRE(bls::bls_legacy_scheme.load());
        BOOST_CHECK(!in_mempool(tx_serv));
        // the switching block, from no mempool
        mine({});
    }
    BOOST_REQUIRE(DeploymentActiveAfter(tip_index(), consensus, Consensus::DEPLOYMENT_V19));
    BOOST_REQUIRE(!bls::bls_legacy_scheme.load());
    BOOST_CHECK(!in_mempool(tx_serv));
    BOOST_CHECK_NO_THROW(BlockAssembler(chainman.ActiveChainstate(), setup.m_node, mempool, Params())
                             .CreateNewBlock(GetScriptForRawPubKey(setup.coinbaseKey.GetPubKey())));
}

// The daemons of a masternode whose operator key is changed twice, then revoked, on a chain on which DIP3 is enforced
// (the daemon's Init reads the lists there, and finds the local address): the state machine keeps POSE_BANNED once no
// masternode has the daemon's key, as before, for a key that was changed and for one that was revoked; `masternode
// status` shows it as removed from the tip's list (masternode/node.h). The snapshot of a daemon in error carries that
// error's text, and taking a snapshot changes nothing.
void FuncRemovedMasternodeStatus(TestChainSetup& setup)
{
    auto& chainman = *Assert(setup.m_node.chainman.get());
    auto& dmnman = *Assert(setup.m_node.dmnman);
    const auto mine = [&](const std::vector<CMutableTransaction>& txns) {
        const int height{chainman.ActiveChain().Height()};
        auto block = std::make_shared<CBlock>(setup.CreateBlock(txns, setup.coinbaseKey, chainman.ActiveChainstate()));
        BOOST_REQUIRE(chainman.ProcessNewBlock(Params(), block, true, nullptr));
        BOOST_REQUIRE_EQUAL(chainman.ActiveChain().Height(), height + 1);
        dmnman.UpdatedBlockTip(chainman.ActiveChain().Tip());
        return chainman.ActiveChain().Tip();
    };
    const auto unchanged = [](const CActiveMasternodeManager& daemon) {
        return std::make_tuple(daemon.GetStateString(), daemon.GetStatus(), daemon.GetProTxHash(), daemon.GetOutPoint(), daemon.GetService());
    };
    const std::string removed_status{"No masternode on the list has this operator key: it was removed, or its operator key was changed or revoked"};

    const CBlockIndex* tip{mine({})};
    BOOST_REQUIRE(DeploymentDIP0003Enforced(tip->nHeight, Params().GetConsensus()));

    auto utxos = BuildSimpleUtxoMap(setup.m_coinbase_txns);
    CKey owner_key;
    CBLSSecretKey operator_key;
    const CScript payout{GenerateRandomAddress()};
    const auto tx_reg = CreateProRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, 1, payout, setup.coinbaseKey, owner_key, operator_key);
    const uint256 protx{tx_reg.GetHash()};
    tip = mine({tx_reg});
    BOOST_REQUIRE(dmnman.GetListAtChainTip().IsMNValid(protx));

    // An error of the daemon: it does not run at the masternode's registered address
    {
        CActiveMasternodeManager daemon(operator_key, *Assert(setup.m_node.connman), setup.m_node.dmnman);
        daemon.Init(tip);
        const auto before{unchanged(daemon)};
        const auto snapshot{daemon.GetStatusSnapshot()};
        BOOST_CHECK(snapshot.state == CActiveMasternodeManager::MasternodeState::SOME_ERROR);
        BOOST_CHECK_EQUAL(snapshot.error, "Local address does not match the address from ProTx");
        BOOST_CHECK(snapshot.pubkey == operator_key.GetPublicKey());
        const MasternodeStatusText shown{DeriveMasternodeStatus(snapshot, dmnman.GetListAtChainTip(), tip->GetBlockHash())};
        BOOST_CHECK_EQUAL(shown.state, "ERROR");
        BOOST_CHECK_EQUAL(shown.status, "Error. Local address does not match the address from ProTx");
        BOOST_CHECK_EQUAL(shown.status, daemon.GetStatus());
        BOOST_CHECK(unchanged(daemon) == before);
    }

    // The owner gives the masternode another operator key: the masternode is banned, with that key. The daemon of the
    // new key is POSE_BANNED, and is shown so.
    CBLSSecretKey new_operator_key;
    new_operator_key.MakeNewKey();
    const auto tx_upreg = CreateProUpRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, protx, owner_key, new_operator_key.GetPublicKey(), owner_key.GetPubKey().GetID(), payout, setup.coinbaseKey);
    tip = mine({tx_upreg});
    const CDeterministicMNList banned_list{dmnman.GetListAtChainTip()};
    BOOST_REQUIRE(banned_list.IsMNPoSeBanned(protx));
    CActiveMasternodeManager daemon(new_operator_key, *Assert(setup.m_node.connman), setup.m_node.dmnman);
    daemon.Init(tip);
    BOOST_REQUIRE_EQUAL(daemon.GetStateString(), "POSE_BANNED");
    MasternodeStatusText shown{DeriveMasternodeStatus(daemon.GetStatusSnapshot(), banned_list, tip->GetBlockHash())};
    BOOST_CHECK_EQUAL(shown.state, "POSE_BANNED");
    BOOST_CHECK_EQUAL(shown.status, "Masternode was PoSe banned");

    // The owner gives the masternode a third operator key while it is banned: the daemon of the key before keeps
    // POSE_BANNED, and is shown as removed from the tip's list.
    CBLSSecretKey third_operator_key;
    third_operator_key.MakeNewKey();
    const auto tx_upreg_third = CreateProUpRegTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, protx, owner_key, third_operator_key.GetPublicKey(), owner_key.GetPubKey().GetID(), payout, setup.coinbaseKey);
    tip = mine({tx_upreg_third});
    daemon.UpdatedBlockTip(tip, tip->pprev, /*fInitialDownload=*/false);
    BOOST_CHECK_EQUAL(daemon.GetStateString(), "POSE_BANNED");
    BOOST_CHECK_EQUAL(daemon.GetStatus(), "Masternode was PoSe banned");
    const CDeterministicMNList third_list{dmnman.GetListAtChainTip()};
    BOOST_REQUIRE(third_list.GetBlockHash() == tip->GetBlockHash());
    BOOST_REQUIRE(third_list.IsMNPoSeBanned(protx));
    BOOST_REQUIRE(!third_list.HasOperatorKeyUnderAnyScheme(new_operator_key.GetPublicKey(), uint256{}));
    shown = DeriveMasternodeStatus(daemon.GetStatusSnapshot(), third_list, tip->GetBlockHash());
    BOOST_CHECK_EQUAL(shown.state, "REMOVED");
    BOOST_CHECK_EQUAL(shown.status, removed_status);

    // The operator revokes the third key: no masternode has it. Its daemon keeps POSE_BANNED; shown from the tip's list
    // it is REMOVED, and from the list before, which is not the tip's, as before.
    CActiveMasternodeManager third_daemon(third_operator_key, *Assert(setup.m_node.connman), setup.m_node.dmnman);
    third_daemon.Init(tip);
    BOOST_REQUIRE_EQUAL(third_daemon.GetStateString(), "POSE_BANNED");
    const auto tx_uprev = CreateProUpRevTx(chainman.ActiveChain(), *(setup.m_node.mempool), utxos, protx, third_operator_key, setup.coinbaseKey);
    tip = mine({tx_uprev});
    third_daemon.UpdatedBlockTip(tip, tip->pprev, /*fInitialDownload=*/false);
    BOOST_CHECK_EQUAL(third_daemon.GetStateString(), "POSE_BANNED");
    BOOST_CHECK_EQUAL(third_daemon.GetStatus(), "Masternode was PoSe banned");
    const auto before{unchanged(third_daemon)};
    const CDeterministicMNList tip_list{dmnman.GetListAtChainTip()};
    BOOST_REQUIRE(tip_list.GetBlockHash() == tip->GetBlockHash());
    BOOST_REQUIRE(!tip_list.HasOperatorKeyUnderAnyScheme(third_operator_key.GetPublicKey(), uint256{}));
    shown = DeriveMasternodeStatus(third_daemon.GetStatusSnapshot(), tip_list, tip->GetBlockHash());
    BOOST_CHECK_EQUAL(shown.state, "REMOVED");
    BOOST_CHECK_EQUAL(shown.status, removed_status);
    shown = DeriveMasternodeStatus(third_daemon.GetStatusSnapshot(), third_list, tip->GetBlockHash());
    BOOST_CHECK_EQUAL(shown.state, "POSE_BANNED");
    BOOST_CHECK_EQUAL(shown.status, "Masternode was PoSe banned");
    BOOST_CHECK(unchanged(third_daemon) == before);
}

BOOST_AUTO_TEST_SUITE(evo_dip3_activation_tests)

struct TestChainDIP3BeforeActivationSetup : public TestChainSetup {
    TestChainDIP3BeforeActivationSetup() :
        TestChainSetup(430)
    {
    }
};

struct TestChainDIP3Setup : public TestChainDIP3BeforeActivationSetup {
    TestChainDIP3Setup()
    {
        // Activate DIP3 here
        CreateAndProcessBlock({}, coinbaseKey);
    }
};

struct TestChainV19BeforeActivationSetup : public TestChainSetup {
    TestChainV19BeforeActivationSetup();
};

// V19 never activates, as on mainnet: the legacy scheme for good
struct TestChainV19NeverSetup : public TestChainSetup {
    TestChainV19NeverSetup() :
        TestChainSetup(494, {"-testactivationheight=v19@2147483647"})
    {
    }
};

struct TestChainV19Setup : public TestChainV19BeforeActivationSetup {
    TestChainV19Setup()
    {
        // Activate V19
        for (int i = 0; i < 5; ++i) {
            CreateAndProcessBlock({}, coinbaseKey);
        }
        bool v19_just_activated{DeploymentActiveAfter(m_node.chainman->ActiveChain().Tip(), Params().GetConsensus(),
                                                      Consensus::DEPLOYMENT_V19) &&
                                !DeploymentActiveAt(*m_node.chainman->ActiveChain().Tip(), Params().GetConsensus(),
                                                    Consensus::DEPLOYMENT_V19)};
        assert(v19_just_activated);
    }
};

// 5 blocks earlier
TestChainV19BeforeActivationSetup::TestChainV19BeforeActivationSetup() :
    TestChainSetup(494, {"-testactivationheight=v19@500"})
{
    bool v19_active{DeploymentActiveAfter(m_node.chainman->ActiveChain().Tip(), Params().GetConsensus(),
                                          Consensus::DEPLOYMENT_V19)};
    assert(!v19_active);
}

// DIP3 can only be activated with legacy scheme (v19 is activated later)
BOOST_AUTO_TEST_CASE(dip3_activation_legacy)
{
    TestChainDIP3BeforeActivationSetup setup;
    FuncDIP3Activation(setup);
}

// V19 can only be activated with legacy scheme
BOOST_AUTO_TEST_CASE(v19_activation_legacy)
{
    TestChainV19BeforeActivationSetup setup;
    FuncV19Activation(setup);
}

BOOST_AUTO_TEST_CASE(v19_boundary_validation_failure_restores_bls_scheme)
{
    TestChainV19Setup setup;
    auto& chainman = *Assert(setup.m_node.chainman);
    const CScript coinbase_pk = GetScriptForRawPubKey(setup.coinbaseKey.GetPubKey());

    BOOST_REQUIRE(!DeploymentActiveAt(*chainman.ActiveChain().Tip(), Params().GetConsensus(),
                                      Consensus::DEPLOYMENT_V19));
    BOOST_REQUIRE(DeploymentActiveAfter(chainman.ActiveChain().Tip(), Params().GetConsensus(),
                                        Consensus::DEPLOYMENT_V19));

    struct ScopedBLSLegacySchemeRestore {
        explicit ScopedBLSLegacySchemeRestore(bool saved_scheme) : m_saved_scheme(saved_scheme) {}
        ~ScopedBLSLegacySchemeRestore() { bls::bls_legacy_scheme.store(m_saved_scheme); }
        const bool m_saved_scheme;
    } bls_scheme_restore{bls::bls_legacy_scheme.load()};

    CMutableTransaction bad_tx;
    bad_tx.nVersion = 1;
    bad_tx.vin.emplace_back(COutPoint(uint256::ONE, 0));
    bad_tx.vout.emplace_back(1 * COIN, CScript{} << OP_TRUE);

    bls::bls_legacy_scheme.store(true);

    CBlock proposal_block = setup.CreateBlock({bad_tx}, coinbase_pk, chainman.ActiveChainstate());
    {
        LOCK(cs_main);
        BlockValidationState state;
        BOOST_CHECK(!TestBlockValidity(state, *Assert(setup.m_node.llmq_ctx)->clhandler, *Assert(setup.m_node.evodb),
                                       Params(), chainman.ActiveChainstate(), proposal_block,
                                       chainman.ActiveChain().Tip(), /*fCheckPOW=*/true,
                                       /*fCheckMerkleRoot=*/true));
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-txns-inputs-missingorspent");
    }
    BOOST_CHECK(bls::bls_legacy_scheme.load());

    CBlock connect_block = setup.CreateBlock({bad_tx}, coinbase_pk, chainman.ActiveChainstate());
    const int height_before_invalid_block{chainman.ActiveChain().Height()};
    (void)chainman.ProcessNewBlock(Params(), std::make_shared<const CBlock>(connect_block),
                                   /*force_processing=*/true, /*new_block=*/nullptr);
    BOOST_CHECK_EQUAL(chainman.ActiveChain().Height(), height_before_invalid_block);
    BOOST_CHECK(bls::bls_legacy_scheme.load());
}

BOOST_AUTO_TEST_CASE(dip3_protx_legacy)
{
    TestChainDIP3Setup setup;
    FuncDIP3Protx(setup);
}

BOOST_AUTO_TEST_CASE(dip3_protx_basic)
{
    TestChainV19Setup setup;
    FuncDIP3Protx(setup);
}

BOOST_AUTO_TEST_CASE(removed_masternode_status)
{
    // The next block is at 500, where DIP3 is enforced
    TestChainV19Setup setup;
    FuncRemovedMasternodeStatus(setup);
}

BOOST_AUTO_TEST_CASE(v231_unresolved_payee_coinbase_bound_legacy)
{
    // Below V19 (at 500), so the legacy scheme: TestChainDIP3Setup is past the
    // regtest V19 height already.
    TestChainV19BeforeActivationSetup setup;
    FuncUnresolvedPayeeBound(setup, /*legacy=*/true);
}

BOOST_AUTO_TEST_CASE(v231_unresolved_payee_coinbase_bound_basic)
{
    TestChainV19Setup setup;
    FuncUnresolvedPayeeBound(setup, /*legacy=*/false);
}

BOOST_AUTO_TEST_CASE(v231_masternode_payment_count_legacy)
{
    // Below V19 (at 500), so the legacy scheme: TestChainDIP3Setup is past the
    // regtest V19 height already.
    TestChainV19BeforeActivationSetup setup;
    FuncMasternodePaymentCount(setup, /*legacy=*/true);
}

BOOST_AUTO_TEST_CASE(v231_masternode_payment_count_basic)
{
    TestChainV19Setup setup;
    FuncMasternodePaymentCount(setup, /*legacy=*/false);
}

BOOST_AUTO_TEST_CASE(test_mempool_reorg_legacy)
{
    TestChainDIP3Setup setup;
    FuncTestMempoolReorg(setup);
}

BOOST_AUTO_TEST_CASE(test_mempool_reorg_basic)
{
    TestChainV19Setup setup;
    FuncTestMempoolReorg(setup);
}

BOOST_AUTO_TEST_CASE(test_mempool_protx_key_changed_conflict_chain_legacy)
{
    TestChainDIP3Setup setup;
    FuncTestMempoolProTxKeyChangedConflictChain(setup);
}

BOOST_AUTO_TEST_CASE(test_mempool_protx_key_changed_conflict_chain_basic)
{
    TestChainV19Setup setup;
    FuncTestMempoolProTxKeyChangedConflictChain(setup);
}

BOOST_AUTO_TEST_CASE(test_mempool_dual_proregtx_legacy)
{
    TestChainDIP3Setup setup;
    FuncTestMempoolDualProregtx(setup);
}

BOOST_AUTO_TEST_CASE(test_mempool_dual_proregtx_basic)
{
    TestChainV19Setup setup;
    FuncTestMempoolDualProregtx(setup);
}

BOOST_AUTO_TEST_CASE(test_mempool_proreg_replacement_update_conflict)
{
    TestChainV19Setup setup;
    FuncTestMempoolProRegReplacementUpdateConflict(setup);
}

//This one can be started only with legacy scheme, since inside undo block will switch it back to legacy resulting into an inconsistency
BOOST_AUTO_TEST_CASE(verify_db_legacy)
{
    TestChainDIP3Setup setup;
    FuncVerifyDB(setup);
}

BOOST_AUTO_TEST_CASE(evodb_diff_round_trip)
{
    TestChainDIP3Setup setup;
    FuncEvoDbDiffRoundTrip(setup);
}

BOOST_AUTO_TEST_CASE(dkg_justification_index_bound)
{
    TestChainDIP3Setup setup;
    FuncDKGJustificationIndexBound(setup);
}

BOOST_AUTO_TEST_CASE(missing_diff_is_not_list_start)
{
    TestChainDIP3Setup setup;
    FuncMissingDiffIsNotListStart(setup);
}

BOOST_AUTO_TEST_CASE(repairable_diff_damage)
{
    TestChainDIP3Setup setup;
    FuncRepairableDiffDamage(setup);
}

BOOST_AUTO_TEST_CASE(damaged_history_stops_message_handling)
{
    TestChainDIP3Setup setup;
    FuncDamagedHistoryStopsMessageHandling(setup);
}

BOOST_AUTO_TEST_CASE(discouraged_masternode_address_is_logged)
{
    TestChainDIP3Setup setup;
    FuncDiscouragedMasternodeAddressIsLogged(setup);
}

BOOST_AUTO_TEST_CASE(undo_block_missing_diff_stops)
{
    TestChainDIP3Setup setup;
    FuncUndoBlockMissingDiffStops(setup);
}

BOOST_AUTO_TEST_CASE(list_diff_waits_serialized)
{
    TestChainDIP3Setup setup;
    FuncListDiffWaitsSerialized(setup);
}

BOOST_AUTO_TEST_CASE(mempool_reorg_revalidates_provider_txs_legacy)
{
    TestChainV19BeforeActivationSetup setup;
    FuncTestMempoolReorgRevalidatesProviderTxs(setup, /*legacy=*/true);
}

BOOST_AUTO_TEST_CASE(mempool_reorg_revalidates_provider_txs_basic)
{
    TestChainV19Setup setup;
    FuncTestMempoolReorgRevalidatesProviderTxs(setup, /*legacy=*/false);
}

BOOST_AUTO_TEST_CASE(mempool_operator_updates_across_reorged_key_change_legacy)
{
    TestChainV19NeverSetup setup;
    FuncTestMempoolOperatorUpdatesAcrossReorgedKeyChange(setup, /*legacy=*/true);
}

BOOST_AUTO_TEST_CASE(mempool_operator_updates_across_reorged_key_change_basic)
{
    TestChainV19Setup setup;
    FuncTestMempoolOperatorUpdatesAcrossReorgedKeyChange(setup, /*legacy=*/false);
}

BOOST_AUTO_TEST_CASE(mempool_upserv_key_bytes)
{
    TestChainV19Setup setup;
    FuncTestMempoolUpServKeyBytes(setup);
}

BOOST_AUTO_TEST_CASE(mempool_upserv_at_v19_boundary)
{
    TestChainV19BeforeActivationSetup setup;
    FuncTestMempoolUpServAtV19Boundary(setup, /*before_switch=*/false);
}

BOOST_AUTO_TEST_CASE(mempool_upserv_before_v19_boundary)
{
    TestChainV19BeforeActivationSetup setup;
    FuncTestMempoolUpServAtV19Boundary(setup, /*before_switch=*/true);
}

//! The lists GetListForBlock can build: genesis and the blocks before DIP0003 always, any other
//! block once connected, an invalidated one included; also with DIP0003 active from genesis, as
//! regtest's -dip3params=0:<n> allows.
BOOST_FIXTURE_TEST_CASE(masternode_list_available, BasicTestingSetup)
{
    Consensus::Params params{Params().GetConsensus()};
    params.DIP0003Height = 10;
    LOCK(cs_main);
    CBlockIndex genesis;
    genesis.nHeight = 0;
    genesis.nStatus = BLOCK_VALID_TRANSACTIONS | BLOCK_HAVE_DATA;
    CBlockIndex early;
    early.nHeight = 5;
    early.pprev = &genesis;
    CBlockIndex late;
    late.nHeight = 20;
    late.pprev = &early;
    BOOST_CHECK(CDeterministicMNManager::ListAvailable(genesis, params));
    BOOST_CHECK(CDeterministicMNManager::ListAvailable(early, params));
    // stored, never connected
    late.nStatus = BLOCK_VALID_TRANSACTIONS | BLOCK_HAVE_DATA;
    BOOST_CHECK(!CDeterministicMNManager::ListAvailable(late, params));
    // connected, then invalidated
    late.nStatus = BLOCK_VALID_SCRIPTS | BLOCK_HAVE_DATA | BLOCK_HAVE_UNDO;
    BOOST_CHECK(CDeterministicMNManager::ListAvailable(late, params));
    late.nStatus |= BLOCK_FAILED_VALID;
    BOOST_CHECK(CDeterministicMNManager::ListAvailable(late, params));
    // failed before it was ever connected
    late.nStatus = BLOCK_VALID_TRANSACTIONS | BLOCK_HAVE_DATA | BLOCK_FAILED_VALID;
    BOOST_CHECK(!CDeterministicMNManager::ListAvailable(late, params));
    // DIP0003 from genesis: genesis keeps its starting list, an unconnected later block has none
    params.DIP0003Height = 0;
    BOOST_CHECK(CDeterministicMNManager::ListAvailable(genesis, params));
    BOOST_CHECK(!CDeterministicMNManager::ListAvailable(early, params));
}

BOOST_AUTO_TEST_SUITE_END()
