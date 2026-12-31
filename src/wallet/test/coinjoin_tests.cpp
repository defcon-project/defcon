// Copyright (c) 2020-2024 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#if defined(HAVE_CONFIG_H)
#include <config/bitcoin-config.h>
#endif

#include <test/util/setup_common.h>

#include <coinjoin/client.h>
#include <coinjoin/coinjoin.h>
#include <coinjoin/context.h>
#include <coinjoin/largecoins.h>
#include <coinjoin/options.h>
#include <coinjoin/util.h>
#include <consensus/amount.h>
#include <consensus/consensus.h>
#include <consensus/merkle.h>
#include <interfaces/coinjoin.h>
#include <interfaces/handler.h>
#include <interfaces/wallet.h>
#include <key.h>
#include <key_io.h>
#include <llmq/context.h>
#include <llmq/instantsend.h>
#include <logging.h>
#include <masternode/meta.h>
#include <masternode/sync.h>
#include <netbase.h>
#include <net.h>
#include <netfulfilledman.h>
#include <node/context.h>
#include <protocol.h>
#include <test/util/net.h>
#include <version.h>
#include <chainparams.h>
#include <evo/deterministicmns.h>
#include <evo/dmn_types.h>
#include <evo/evodb.h>
#include <llmq/chainlocks.h>
#include <script/descriptor.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/standard.h>
#include <spork.h>
#include <util/check.h>
#include <util/moneystr.h>
#include <util/strencodings.h>
#include <util/system.h>
#include <util/time.h>
#include <util/translation.h>
#include <policy/settings.h>
#include <pow.h>
#include <rpc/request.h>
#include <rpc/server.h>
#include <random.h>
#include <validation.h>
#include <txmempool.h>
#include <consensus/validation.h>
#include <wallet/coincontrol.h>
#include <wallet/fees.h>
#include <wallet/rpcwallet.h>
#include <wallet/walletutil.h>
#include <wallet/wallet.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <future>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace llmq {
// Defined in instantsend_queue_tests.cpp, which holds the manager's test seam: stores a lock as a verified one.
void StoreInstantSendLockForTest(CInstantSendManager& manager, const CInstantSendLock& islock);
} // namespace llmq

// setcoinjoinrounds through the RPC; it goes to the one loaded wallet, and to every wallet with its effect.
static void SetRoundsByRpc(int rounds)
{
    const CRPCCommand* set{nullptr};
    for (const CRPCCommand& command : GetWalletRPCCommands()) {
        if (command.name == "setcoinjoinrounds") set = &command;
    }
    BOOST_REQUIRE(set);
    JSONRPCRequest request;
    request.params.setArray();
    request.params.push_back(rounds);
    UniValue result;
    BOOST_REQUIRE(set->actor(request, result, /*last_handler=*/true));
}

// The client session's test seams (friends of CCoinJoinClientSession): the ready step's selection and the whole ready
// step with a given session budget, one dry PrepareDenominate over a range of round counts, the collateral maker and the
// denomination creator.
bool MakeCollateralAmountsForTest(CCoinJoinClientSession& session) { return session.MakeCollateralAmounts(); }

// CJ4-B2b3: the DFCN-scale attempt's collateral maker and queue start, the automatic attempt below its height read with the
// gate and the coin toss given, and the session's collateral transaction.
bool MakeCollateralAmountsOrdinaryForTest(CCoinJoinClientSession& session) { return session.MakeCollateralAmountsOrdinary(); }

bool StartNewDfcnScaleQueueForTest(CCoinJoinClientSession& session, const std::array<CAmount, 3>& work, CConnman& connman)
{
    return session.StartNewDfcnScaleQueue(work, connman);
}

bool DoAttemptForTest(CCoinJoinClientSession& session, ChainstateManager& chainman, CConnman& connman,
                      const CTxMemPool& mempool, bool fDfcnOpen, const std::function<bool()>& toss)
{
    return session.DoAttempt(chainman, connman, mempool, /*fDryRun=*/false, fDfcnOpen, toss);
}

void SetSessionStateForTest(CCoinJoinClientManager& clientman, PoolState state, int session_id, const CDeterministicMNCPtr& masternode)
{
    LOCK(clientman.cs_deqsessions);
    clientman.deqSessions.at(0).SetState(state);
    clientman.deqSessions.at(0).nSessionID = session_id;
    clientman.deqSessions.at(0).mixingMasternode = masternode;
}
//! The masternode has accepted the session
void AcceptedByMasternodeForTest(CCoinJoinClientSession& session, int session_id) { session.nSessionID = session_id; }
//! The session has signed a mix with this input, and the masternode says that it is done.
void SignedMixIsDoneForTest(CCoinJoinClientSession& session, const COutPoint& input)
{
    WITH_LOCK(session.cs_coinjoin, session.finalMutableTransaction.vin.emplace_back(input));
    session.CompletedTransaction(MSG_SUCCESS);
}
uint256 CollateralTxHashForTest(const CCoinJoinClientSession& session) { return session.txMyCollateral.GetHash(); }
COutPoint CollateralCoinForTest(const CCoinJoinClientSession& session) { return session.txMyCollateral.vin.at(0).prevout; }

void CompletedTransactionForTest(CCoinJoinClientSession& session, const COutPoint& input, const COutPoint& collateral, PoolMessage message, bool has_signed)
{
    {
        LOCK(session.m_wallet->cs_wallet);
        BOOST_REQUIRE(session.LockCoin(collateral) && session.LockCoin(input));
    }
    if (has_signed) WITH_LOCK(session.cs_coinjoin, session.finalMutableTransaction.vin.emplace_back(input));
    session.CompletedTransaction(message);
}

bool CreateDenominatedForTest(CCoinJoinClientSession& session, CAmount nBalanceToDenominate)
{
    return session.CreateDenominated(nBalanceToDenominate);
}

bool SelectDenominateForTest(CCoinJoinClientSession& session, CAmount nBudget, std::vector<CTxDSIn>& vecTxDSInRet)
{
    session.m_session_budget = nBudget;
    LOCK(session.m_wallet->cs_wallet);
    std::string strError;
    return session.SelectDenominate(strError, vecTxDSInRet);
}

bool SubmitDenominateForTest(CCoinJoinClientSession& session, CAmount nBudget, CConnman& connman)
{
    session.m_session_budget = nBudget;
    return session.SubmitDenominate(connman);
}

bool PrepareDenominateForTest(CCoinJoinClientSession& session, int nMinRounds, int nMaxRounds,
                              const std::vector<CTxDSIn>& vecTxDSIn,
                              std::vector<std::pair<CTxDSIn, CTxOut>>& vecPSInOutPairsRet)
{
    LOCK(session.m_wallet->cs_wallet);
    std::string strError;
    return session.PrepareDenominate(nMinRounds, nMaxRounds, strError, vecTxDSIn, vecPSInOutPairsRet, /*fDryRun=*/true);
}

BOOST_FIXTURE_TEST_SUITE(coinjoin_tests, BasicTestingSetup)

BOOST_FIXTURE_TEST_CASE(coinjoin_options_tests, TestingSetup)
{
    gArgs.ForceSetArg("-enablecoinjoin", "0");
    const auto loader = interfaces::MakeCoinJoinLoader(*m_node.cj_ctx->walletman);

    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetSessions(), DEFAULT_COINJOIN_SESSIONS);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetRounds(), DEFAULT_COINJOIN_ROUNDS);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetRandomRounds(), COINJOIN_RANDOM_ROUNDS);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetAmount(), DEFAULT_COINJOIN_AMOUNT);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetDenomsGoal(), DEFAULT_COINJOIN_DENOMS_GOAL);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetDenomsHardCap(), DEFAULT_COINJOIN_DENOMS_HARDCAP);

    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::IsEnabled(), false);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::IsMultiSessionEnabled(), DEFAULT_COINJOIN_MULTISESSION);

    CCoinJoinClientOptions::SetEnabled(true);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::IsEnabled(), true);
    CCoinJoinClientOptions::SetEnabled(false);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::IsEnabled(), false);

    CCoinJoinClientOptions::SetMultiSessionEnabled(!DEFAULT_COINJOIN_MULTISESSION);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::IsMultiSessionEnabled(), !DEFAULT_COINJOIN_MULTISESSION);
    CCoinJoinClientOptions::SetMultiSessionEnabled(DEFAULT_COINJOIN_MULTISESSION);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::IsMultiSessionEnabled(), DEFAULT_COINJOIN_MULTISESSION);

    CCoinJoinClientOptions::SetRounds(DEFAULT_COINJOIN_ROUNDS + 10);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetRounds(), DEFAULT_COINJOIN_ROUNDS + 10);
    CCoinJoinClientOptions::SetAmount(DEFAULT_COINJOIN_AMOUNT + 50);
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetAmount(), DEFAULT_COINJOIN_AMOUNT + 50);
}

BOOST_AUTO_TEST_CASE(coinjoin_collateral_tests)
{
    // Good collateral values
    static_assert(CoinJoin::IsCollateralAmount(0.00010000 * COIN));
    static_assert(CoinJoin::IsCollateralAmount(0.00012345 * COIN));
    static_assert(CoinJoin::IsCollateralAmount(0.00032123 * COIN));
    static_assert(CoinJoin::IsCollateralAmount(0.00019000 * COIN));

    // Bad collateral values
    static_assert(!CoinJoin::IsCollateralAmount(0.00009999 * COIN));
    static_assert(!CoinJoin::IsCollateralAmount(0.00040001 * COIN));
    static_assert(!CoinJoin::IsCollateralAmount(0.00100000 * COIN));
    static_assert(!CoinJoin::IsCollateralAmount(0.00100001 * COIN));
}

BOOST_AUTO_TEST_CASE(coinjoin_pending_dsa_request_tests)
{
    CPendingDsaRequest dsa_request;
    BOOST_CHECK(dsa_request.GetAddr() == CService());
    BOOST_CHECK(dsa_request.GetDSA() == CCoinJoinAccept());
    BOOST_CHECK_EQUAL(dsa_request.IsExpired(), true);
    CPendingDsaRequest dsa_request_2;
    BOOST_CHECK(dsa_request == dsa_request_2);
    CCoinJoinAccept cja;
    cja.nDenom = 4;
    CService cserv(CNetAddr(), 1111);
    CPendingDsaRequest custom_request(cserv, cja);
    BOOST_CHECK(custom_request.GetAddr() == cserv);
    BOOST_CHECK(custom_request.GetDSA() == cja);
    BOOST_CHECK_EQUAL(custom_request.IsExpired(), false);
    SetMockTime(GetTime() + 15);
    BOOST_CHECK_EQUAL(custom_request.IsExpired(), false);
    SetMockTime(GetTime() + 1);
    BOOST_CHECK_EQUAL(custom_request.IsExpired(), true);

    BOOST_CHECK(dsa_request != custom_request);
    BOOST_CHECK(!(dsa_request == custom_request));
    BOOST_CHECK(!dsa_request);
    BOOST_CHECK(custom_request);
}

BOOST_AUTO_TEST_CASE(coinjoin_dstxin_tests)
{
    CTxDSIn txin;
    BOOST_CHECK(txin.prevPubKey == CScript());
    BOOST_CHECK_EQUAL(txin.fHasSig, false);
    BOOST_CHECK_EQUAL(txin.nRounds, -10);
    CTxDSIn custom_txin(txin, CScript(4), -9);
    BOOST_CHECK(custom_txin.prevPubKey == CScript(4));
    BOOST_CHECK_EQUAL(custom_txin.fHasSig, false);
    BOOST_CHECK_EQUAL(custom_txin.nRounds, -9);
}

BOOST_AUTO_TEST_CASE(coinjoin_status_update_tests)
{
    CCoinJoinStatusUpdate cjsu;
    BOOST_CHECK_EQUAL(cjsu.nSessionID, 0);
    BOOST_CHECK_EQUAL(cjsu.nState, POOL_STATE_IDLE);
    BOOST_CHECK_EQUAL(cjsu.nEntriesCount, 0);
    BOOST_CHECK_EQUAL(cjsu.nStatusUpdate, STATUS_ACCEPTED);
    BOOST_CHECK_EQUAL(cjsu.nMessageID, MSG_NOERR);
    CCoinJoinStatusUpdate custom_cjsu(1, POOL_STATE_QUEUE, 1, STATUS_REJECTED, ERR_QUEUE_FULL);
    BOOST_CHECK_EQUAL(custom_cjsu.nSessionID, 1);
    BOOST_CHECK_EQUAL(custom_cjsu.nState, POOL_STATE_QUEUE);
    BOOST_CHECK_EQUAL(custom_cjsu.nEntriesCount, 1);
    BOOST_CHECK_EQUAL(custom_cjsu.nStatusUpdate, STATUS_REJECTED);
    BOOST_CHECK_EQUAL(custom_cjsu.nMessageID, ERR_QUEUE_FULL);
}

BOOST_AUTO_TEST_CASE(coinjoin_accept_tests)
{
    CCoinJoinAccept cja;
    BOOST_CHECK_EQUAL(cja.nDenom, 0);
    BOOST_CHECK_EQUAL(cja.txCollateral.GetHash(), CMutableTransaction().GetHash());
    // CMutableTransaction custom_cmt()
}

//! A wallet's database that remembers of its batches, in their order, whether they flush when they are closed
class CountingDatabase : public WalletDatabase
{
    const std::unique_ptr<WalletDatabase> m_real{CreateMockWalletDatabase()};

public:
    std::vector<bool> flushes;

    void Open() override { m_real->Open(); }
    void AddRef() override { m_real->AddRef(); }
    void RemoveRef() override { m_real->RemoveRef(); }
    bool Rewrite(const char* skip = nullptr) override { return true; } // the mock database has no file: neither this nor a reload
    bool Backup(const std::string& dest) const override { return m_real->Backup(dest); }
    void Flush() override { m_real->Flush(); }
    void Close() override { m_real->Close(); }
    bool PeriodicFlush() override { return m_real->PeriodicFlush(); }
    void IncrementUpdateCounter() override
    {
        ++nUpdateCounter;
        m_real->IncrementUpdateCounter();
    }
    void ReloadDbEnv() override {}
    std::string Filename() override { return m_real->Filename(); }
    std::string Format() override { return m_real->Format(); }
    std::unique_ptr<DatabaseBatch> MakeBatch(bool flush_on_close = true) override
    {
        flushes.push_back(flush_on_close);
        return m_real->MakeBatch(flush_on_close);
    }
    bool SupportsAutoBackup() override { return m_real->SupportsAutoBackup(); }
};

class CTransactionBuilderTestSetup : public TestChain100Setup
{
public:
    //! The database is made here, after the chain is chosen, which an SQLite one asks for
    explicit CTransactionBuilderTestSetup(const std::function<std::unique_ptr<WalletDatabase>()>& make_database = [] { return CreateMockWalletDatabase(); },
                                          const std::vector<const char*>& extra_args = {})
        : TestChain100Setup{extra_args}
    {
        CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
        wallet = std::make_unique<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "", make_database());
        wallet->SetupLegacyScriptPubKeyMan();
        wallet->LoadWallet();
        AddWallet(wallet);
        {
            LOCK2(wallet->cs_wallet, cs_main);
            wallet->GetLegacyScriptPubKeyMan()->AddKeyPubKey(coinbaseKey, coinbaseKey.GetPubKey());
            wallet->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        }
        WalletRescanReserver reserver(*wallet);
        reserver.reserve();
        CWallet::ScanResult result = wallet->ScanForWalletTransactions(/*start_block=*/wallet->chain().getBlockHash(0),
                                                                       /*start_height=*/0, /*max_height=*/{}, reserver,
                                                                       /*fUpdate=*/true);
        BOOST_CHECK_EQUAL(result.status, CWallet::ScanResult::SUCCESS);
    }

    ~CTransactionBuilderTestSetup()
    {
        RemoveWallet(wallet, std::nullopt);
    }

    std::shared_ptr<CWallet> wallet;

    CWalletTx& AddTxToChain(uint256 nTxHash)
    {
        std::map<uint256, CWalletTx>::iterator it;
        CMutableTransaction blocktx;
        {
            LOCK(wallet->cs_wallet);
            it = wallet->mapWallet.find(nTxHash);
            assert(it != wallet->mapWallet.end());
            blocktx = CMutableTransaction(*it->second.tx);
        }
        CreateAndProcessBlock({blocktx}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
        LOCK2(wallet->cs_wallet, cs_main);
        wallet->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        CWalletTx::Confirmation confirm(CWalletTx::Status::CONFIRMED, m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash(), 1);
        it->second.m_confirm = confirm;
        return it->second;
    }
    // One transaction from the wallet's non-denominated coins paying `outputs`; mined when `confirm`, else accepted into
    // the mempool (this wallet does not broadcast) and seen there by the wallet.
    CTransactionRef PayOutputs(const std::vector<std::pair<CScript, CAmount>>& outputs, bool confirm)
    {
        std::vector<CRecipient> recipients;
        for (const auto& [script, amount] : outputs) recipients.push_back({script, amount, false});
        CTransactionRef tx;
        CAmount fee;
        int change_pos{-1};
        bilingual_str error;
        CCoinControl coin_control;
        coin_control.m_feerate = CFeeRate(1000);
        coin_control.nCoinType = CoinType::ONLY_NONDENOMINATED;
        FeeCalculation fee_calc;
        BOOST_REQUIRE(wallet->CreateTransaction(recipients, tx, fee, change_pos, error, coin_control, fee_calc));
        {
            LOCK2(wallet->cs_wallet, cs_main);
            wallet->CommitTransaction(tx, {}, {});
        }
        if (confirm) {
            Confirm(tx);
        } else {
            BOOST_REQUIRE(WITH_LOCK(cs_main, return m_node.chainman->ProcessTransaction(tx).m_result_type) ==
                          MempoolAcceptResult::ResultType::VALID);
            // This wallet is not subscribed to the chain's notifications (no CWallet::Create): tell it, as they would.
            wallet->transactionAddedToMempool(tx, /*nAcceptTime=*/GetTime(), /*mempool_sequence=*/0);
            LOCK(wallet->cs_wallet);
            const CWalletTx* wtx{wallet->GetWalletTx(tx->GetHash())};
            BOOST_REQUIRE(wtx && wtx->InMempool() && wtx->GetDepthInMainChain() == 0 && !wtx->IsLockedByInstantSend());
        }
        return tx;
    }

    // Mines the wallet's transaction through AddTxToChain, after checking that its block became the tip (the helper
    // marks the transaction confirmed by the tip it finds) and that the transaction's first output is in the UTXO set.
    void Confirm(const CTransactionRef& tx)
    {
        const int height{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height())};
        AddTxToChain(tx->GetHash());
        LOCK(cs_main);
        BOOST_REQUIRE_EQUAL(m_node.chainman->ActiveChain().Height(), height + 1);
        BOOST_REQUIRE(m_node.chainman->ActiveChainstate().CoinsTip().HaveCoin(COutPoint{tx->GetHash(), 0}));
    }

    // A zero-fee, all-denominated spend of one ready coin to `script`: its output has one round more than the coin.
    COutPoint MixOnce(const COutPoint& coin, CAmount amount, const CScript& script)
    {
        CMutableTransaction mtx;
        mtx.vin.emplace_back(coin);
        mtx.vout.emplace_back(amount, script);
        {
            LOCK(wallet->cs_wallet);
            BOOST_REQUIRE(wallet->SignTransaction(mtx));
        }
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        {
            LOCK2(wallet->cs_wallet, cs_main);
            wallet->CommitTransaction(tx, {}, {});
        }
        Confirm(tx);
        return COutPoint{tx->GetHash(), 0};
    }

    // A wallet of the test's own learns the chain's coins: the tip is its last processed block, then a full rescan.
    void Rescan(CWallet& w)
    {
        {
            LOCK2(w.cs_wallet, cs_main);
            w.SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        }
        WalletRescanReserver reserver(w);
        BOOST_REQUIRE(reserver.reserve());
        BOOST_REQUIRE_EQUAL(w.ScanForWalletTransactions(w.chain().getBlockHash(0), /*start_height=*/0, /*max_height=*/{},
                                                        reserver, /*fUpdate=*/true).status,
                            CWallet::ScanResult::SUCCESS);
    }

    // Locks every output of the wallet's transactions but `keep`: the old client's groups then hold `keep` only (its
    // tally skips a locked coin as if it were not there, and this wallet learns no coinbase of the blocks mined later).
    void LockAllBut(const std::set<COutPoint>& keep)
    {
        LOCK(wallet->cs_wallet);
        wallet->UnlockAllCoins();
        for (const auto& [hash, wtx] : wallet->mapWallet) {
            for (uint32_t i = 0; i < wtx.tx->vout.size(); ++i) {
                if (!keep.count(COutPoint{hash, i})) wallet->LockCoin(COutPoint{hash, i});
            }
        }
    }

    // A new key of this wallet.
    CKey NewWalletKey(bool compressed = true)
    {
        CKey key;
        key.MakeNewKey(compressed);
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->GetLegacyScriptPubKeyMan()->AddKeyPubKey(key, key.GetPubKey()));
        return key;
    }

    // The output of `tx` that pays `amount` to `script`.
    static COutPoint OutputOf(const CTransactionRef& tx, const CScript& script, CAmount amount)
    {
        for (uint32_t i = 0; i < tx->vout.size(); ++i) {
            if (tx->vout[i].scriptPubKey == script && tx->vout[i].nValue == amount) return COutPoint{tx->GetHash(), i};
        }
        BOOST_FAIL("no such output");
        return COutPoint{};
    }

    bool Spent(const COutPoint& outpoint) { return WITH_LOCK(wallet->cs_wallet, return wallet->IsSpent(outpoint.hash, outpoint.n)); }

    // The ready-to-mix coins AvailableCoins lists (spent, locked and fully mixed coins and other amounts left out), with
    // whether each counts as spendable.
    static std::map<COutPoint, bool> ReadyToMix(CWallet& w)
    {
        std::vector<COutput> coins;
        CCoinControl coin_control;
        coin_control.nCoinType = CoinType::ONLY_READY_TO_MIX;
        LOCK(w.cs_wallet);
        w.AvailableCoins(coins, &coin_control);
        std::map<COutPoint, bool> outpoints;
        for (const auto& out : coins) outpoints.emplace(COutPoint{out.tx->GetHash(), static_cast<uint32_t>(out.i)}, out.fSpendable);
        return outpoints;
    }

    CompactTallyItem GetTallyItem(const std::vector<CAmount>& vecAmounts)
    {
        CompactTallyItem tallyItem;
        ReserveDestination reserveDest(wallet.get());
        CAmount nFeeRet;
        int nChangePosRet = -1;
        bilingual_str strError;
        CCoinControl coinControl;
        coinControl.m_feerate = CFeeRate(1000);
        {
            LOCK(wallet->cs_wallet);
            BOOST_CHECK(reserveDest.GetReservedDestination(tallyItem.txdest, false));
        }
        for (CAmount nAmount : vecAmounts) {
            CTransactionRef tx;
            FeeCalculation fee_calc_out;
            BOOST_CHECK(wallet->CreateTransaction({{GetScriptForDestination(tallyItem.txdest), nAmount, false}}, tx, nFeeRet, nChangePosRet, strError, coinControl, fee_calc_out));
            {
                LOCK2(wallet->cs_wallet, cs_main);
                wallet->CommitTransaction(tx, {}, {});
            }
            AddTxToChain(tx->GetHash());
            for (size_t n = 0; n < tx->vout.size(); ++n) {
                if (nChangePosRet != -1 && int(n) == nChangePosRet) {
                    // Skip the change output to only return the requested coins
                    continue;
                }
                tallyItem.vecInputCoins.emplace_back(tx, n);
                tallyItem.nAmount += tx->vout[n].nValue;
            }
        }
        assert(tallyItem.vecInputCoins.size() == vecAmounts.size());
        tallyItem.nRankAmount = tallyItem.nAmount; // ordinary coins only: the rank is their sum
        reserveDest.KeepDestination();
        return tallyItem;
    }
};

namespace {
// The COINJOIN log lines while it lives: it switches the category on, and its destructor removes the callback before
// its members go and puts the category back, also when the test leaves through an exception.
class CoinJoinLogLines
{
public:
    CoinJoinLogLines()
    {
        // The callback first: if registering it throws, the category is still as it was.
        m_connection = LogInstance().PushBackCallback([this](const std::string& line) {
            const std::lock_guard<std::mutex> lock{m_mutex};
            m_lines.push_back(line);
        });
        LogInstance().EnableCategory(BCLog::COINJOIN);
    }
    ~CoinJoinLogLines()
    {
        LogInstance().DeleteCallback(m_connection);
        if (!m_was_on) LogInstance().DisableCategory(BCLog::COINJOIN);
    }
    CoinJoinLogLines(const CoinJoinLogLines&) = delete;
    CoinJoinLogLines& operator=(const CoinJoinLogLines&) = delete;

    // Whether a line with the text was logged since the last call.
    bool Logged(const std::string& text)
    {
        const std::lock_guard<std::mutex> lock{m_mutex};
        const bool found{std::any_of(m_lines.begin(), m_lines.end(), [&](const std::string& line) {
            return line.find(text) != std::string::npos;
        })};
        m_lines.clear();
        return found;
    }

private:
    const bool m_was_on{LogInstance().WillLogCategory(BCLog::COINJOIN)};
    std::mutex m_mutex;
    std::vector<std::string> m_lines;
    std::list<std::function<void(const std::string&)>>::iterator m_connection;
};
} // namespace

// The keys that a mixing session and a transaction keep leave the keypool one by one, and reach the disk with one flush.
struct CountedFlushesSetup : public CTransactionBuilderTestSetup {
    CountedFlushesSetup() : CTransactionBuilderTestSetup{[] { return std::make_unique<CountingDatabase>(); }} {}
};
BOOST_FIXTURE_TEST_CASE(coinjoin_many_keys_are_kept_with_one_flush, CountedFlushesSetup)
{
    const struct KeyPool {
        KeyPool() { gArgs.ForceSetArg("-keypool", "20"); }
        ~KeyPool() { gArgs.ForceRemoveArg("keypool"); }
    } key_pool;
    CWallet& wallet{*this->wallet};
    std::vector<bool>& flushes{static_cast<CountingDatabase&>(wallet.GetDatabase()).flushes};
    // so many batches, of which only the last one flushes
    const auto one_flush = [&](size_t batches) { return flushes.size() == batches && std::count(flushes.begin(), flushes.end(), true) == 1 && flushes.back(); };
    const auto in_the_pool = [&](int64_t index) {
        CKeyPool keypool;
        return WalletBatch(wallet.GetDatabase(), /*_fFlushOnClose=*/false).ReadPool(index, keypool);
    };
    const auto oldest = [&] {
        int64_t index{0};
        while (!in_the_pool(index)) BOOST_REQUIRE(++index < 10000);
        return index;
    };
    CKeyHolderStorage keys;
    const auto add_keys = [&](size_t count) {
        LOCK(wallet.cs_wallet); // as mixing does
        for (size_t i{0}; i < count; ++i) keys.AddKey(&wallet);
    };
    BOOST_REQUIRE(wallet.TopUpKeyPool());

    // A session's keys: the first four of the pool are kept
    const int64_t first{oldest()};
    add_keys(4);
    BOOST_CHECK(in_the_pool(first)); // reserved, not kept yet
    wallet.nKeysLeftSinceAutoBackup = 100;
    flushes.clear();
    keys.KeepAll();
    BOOST_CHECK(one_flush(4));
    BOOST_CHECK_EQUAL(wallet.nKeysLeftSinceAutoBackup, 96);
    for (int64_t index{first}; index < first + 4; ++index) BOOST_CHECK(!in_the_pool(index));
    BOOST_CHECK_EQUAL(oldest(), first + 4);

    // A transaction's keys, when it is made and when it is not
    const CompactTallyItem coins{GetTallyItem({10 * COIN})};
    for (const bool commit : {false, true}) {
        const int64_t before{oldest()};
        {
            CTransactionBuilder builder(wallet, coins);
            for (int i{0}; i < 5; ++i) BOOST_REQUIRE(builder.AddOutput(COIN));
            bilingual_str error;
            if (commit) BOOST_REQUIRE_MESSAGE(builder.Commit(error), error.original);
            wallet.nKeysLeftSinceAutoBackup = 100;
            flushes.clear();
        }
        BOOST_CHECK(commit ? one_flush(5) : flushes.empty());
        BOOST_CHECK_EQUAL(wallet.nKeysLeftSinceAutoBackup, commit ? 95 : 100);
        BOOST_CHECK_EQUAL(oldest(), commit ? before + 5 : before);
    }

    // Without keys in the pool the last holders have none: the last key is flushed all the same
    BOOST_REQUIRE(wallet.EncryptWallet("passphrase"));
    BOOST_REQUIRE(wallet.IsLocked());
    const size_t external{wallet.GetLegacyScriptPubKeyMan()->KeypoolCountExternalKeys()};
    BOOST_REQUIRE(external > 0);
    add_keys(external + 2);
    flushes.clear();
    keys.KeepAll();
    BOOST_CHECK(one_flush(external));
    BOOST_CHECK_EQUAL(wallet.GetLegacyScriptPubKeyMan()->KeypoolCountExternalKeys(), 0U);
    flushes.clear();
    keys.KeepAll(); // nothing to keep
    BOOST_CHECK(flushes.empty());
}

// The keys for a transaction with many outputs are made a few times, many at once, and are the ones that the pool would give anyway.
BOOST_FIXTURE_TEST_CASE(coinjoin_keys_for_many_outputs_are_made_together, CountedFlushesSetup)
{
    const struct KeyPool {
        KeyPool() { gArgs.ForceSetArg("-keypool", "20"); }
        ~KeyPool() { gArgs.ForceRemoveArg("keypool"); }
    } key_pool;
    CWallet& wallet{*this->wallet};
    LegacyScriptPubKeyMan& keys{*Assert(wallet.GetLegacyScriptPubKeyMan())};
    std::vector<bool>& flushes{static_cast<CountingDatabase&>(wallet.GetDatabase()).flushes};
    std::atomic<int> top_ups{0};
    const auto connection{LogInstance().PushBackCallback([&](const std::string& line) {
        if (line.find("Keypool added") != std::string::npos) ++top_ups;
    })};
    const auto pool = [&] { return WITH_LOCK(wallet.cs_wallet, return keys.KeypoolCountExternalKeys()); };
    BOOST_REQUIRE(wallet.TopUpKeyPool());
    BOOST_REQUIRE_EQUAL(pool(), 20U);
    // The keys for receiving in the pool, by their number. One that is only reserved is still among them.
    const auto keys_in_pool = [&] {
        std::vector<CScript> scripts;
        WalletBatch batch(wallet.GetDatabase(), /*_fFlushOnClose=*/false);
        for (int64_t index{0}; index < 1000; ++index) {
            if (CKeyPool entry; batch.ReadPool(index, entry) && !entry.fInternal) scripts.push_back(GetScriptForDestination(PKHash(entry.vchPubKey)));
        }
        return scripts;
    };

    const CompactTallyItem coins{GetTallyItem({500 * COIN})};
    BOOST_REQUIRE(wallet.TopUpKeyPool());
    // {outputs, top-ups at most}: one by one, or ten times one by one and then once for each forty outputs
    for (const auto& [outputs, most_top_ups] : std::vector<std::pair<size_t, int>>{{5, 5}, {200, 16}}) {
        top_ups = 0;
        flushes.clear();
        CTransactionBuilder builder(wallet, coins);
        std::vector<CScript> scripts;
        for (size_t i{0}; i < outputs; ++i) scripts.push_back(Assert(builder.AddOutput(COIN))->GetScript());
        BOOST_CHECK_LE(top_ups.load(), most_top_ups);
        BOOST_CHECK_LE(size_t(std::count(flushes.begin(), flushes.end(), true)), outputs + most_top_ups); // each key is also read once from the pool
        // Never fewer in the pool than it has to have after one is taken, and not many more
        BOOST_CHECK_GE(pool(), 19U);
        BOOST_CHECK_LE(pool(), 20U + 40U);
        // In the order of the pool, as ever
        std::vector<CScript> expected{keys_in_pool()};
        BOOST_REQUIRE_GE(expected.size(), outputs);
        expected.resize(outputs);
        BOOST_CHECK(scripts == expected);
    }
    LogInstance().DeleteCallback(connection);
}

// A mixing session releases the locks it took, and no lock that somebody else asked for before or since: the user, for
// good or not, or another session.
BOOST_FIXTURE_TEST_CASE(coinjoin_session_releases_only_its_own_locks, CTransactionBuilderTestSetup)
{
    LOCK(wallet->cs_wallet);
    const auto locked = [&](const COutPoint& coin) EXCLUSIVE_LOCKS_REQUIRED(wallet->cs_wallet) { return wallet->IsLockedCoin(coin.hash, coin.n); };
    const COutPoint own{uint256::ONE, 0}, before{uint256::ONE, 1}, since{uint256::ONE, 2}, shared{uint256::ONE, 3};

    const auto own_id{wallet->LockCoinForMixing(own)};
    BOOST_REQUIRE(own_id);
    wallet->LockCoin(before);
    BOOST_CHECK(!wallet->LockCoinForMixing(before));
    const auto since_id{wallet->LockCoinForMixing(since)};
    BOOST_REQUIRE(since_id);
    WalletBatch batch(wallet->GetDatabase());
    BOOST_REQUIRE(wallet->LockCoin(since, &batch)); // as lockunspent false [...] true
    // the user releases the coin of one session, and another one takes it
    const auto first_id{wallet->LockCoinForMixing(shared)};
    wallet->UnlockCoin(shared);
    const auto second_id{wallet->LockCoinForMixing(shared)};
    BOOST_REQUIRE(first_id && second_id && *first_id != *second_id);

    wallet->UnlockCoinForMixing(own, *own_id);
    BOOST_CHECK(!locked(own));
    wallet->UnlockCoinForMixing(since, *since_id);
    const bool users_stays{locked(since) && locked(before)};
    BOOST_CHECK(users_stays);
    wallet->UnlockCoinForMixing(shared, *first_id);
    const bool other_sessions_stays{locked(shared)};
    BOOST_CHECK(other_sessions_stays);
    wallet->UnlockCoinForMixing(shared, *second_id);
    BOOST_CHECK(!locked(shared));
}

// The inputs of a mix that succeeded stay locked until the wallet has seen the transaction that spends them, so no other
// session takes them; before the change the message of the success unlocked them. When the transaction does not come, a
// synced node unlocks them after an hour, but not one it knows a spend of: that is looked at again an hour later, unless the
// wallet knows the spend too, from a transaction it had before. The other coins of the session, and the inputs of a mix that
// failed or that the session had not signed, are unlocked at once, as before.
BOOST_FIXTURE_TEST_CASE(coinjoin_spent_inputs_stay_locked_until_seen, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            SetMockTime(0);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());

    const CAmount amount{CoinJoin::DenominationToAmount(1 << 1)}; // 1.00001
    std::vector<std::pair<CScript, CAmount>> outputs;
    for (int i{0}; i < 7; ++i) outputs.emplace_back(GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())), amount);
    outputs.emplace_back(GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())), CoinJoin::GetMaxCollateralAmount());
    const CTransactionRef pay{PayOutputs(outputs, true)};
    std::vector<COutPoint> coins;
    for (const auto& [script, value] : outputs) coins.push_back(OutputOf(pay, script, value));
    const COutPoint seen{coins[0]}, lost{coins[1]}, in_mempool{coins[2]}, users{coins[3]}, came_back{coins[4]}, failed{coins[5]},
        not_signed{coins[6]}, collateral{coins[7]};
    const auto locked = [&](const COutPoint& coin) { return WITH_LOCK(wallet->cs_wallet, return wallet->IsLockedCoin(coin.hash, coin.n)); };
    const auto spend_of = [&](const COutPoint& coin) {
        CMutableTransaction mtx;
        mtx.vin.emplace_back(coin);
        mtx.vout.emplace_back(amount - 10000, GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())));
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->SignTransaction(mtx)));
        return MakeTransactionRef(mtx);
    };
    const auto to_mempool = [&](const CTransactionRef& tx) {
        return WITH_LOCK(cs_main, return m_node.chainman->ProcessTransaction(tx).m_result_type) == MempoolAcceptResult::ResultType::VALID;
    };

    auto& walletman{*Assert(m_node.cj_ctx)->walletman};
    const std::unique_ptr<CCoinJoinClientQueueManager> no_queue;
    CCoinJoinClientManager manager(wallet, walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *Assert(m_node.llmq_ctx)->isman, no_queue, /*is_masternode=*/false);
    CCoinJoinClientSession session(wallet, walletman, manager, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *m_node.llmq_ctx->isman, no_queue, /*is_masternode=*/false);
    const auto maintain = [&] { manager.DoMaintenance(*m_node.chainman, *m_node.connman, *m_node.mempool); };
    int64_t now{GetTime()};
    SetMockTime(now);

    // the wallet has given up a spend of one coin, which can be mixed again
    const CTransactionRef abandoned{spend_of(came_back)};
    {
        LOCK2(wallet->cs_wallet, cs_main);
        wallet->CommitTransaction(abandoned, {}, {});
    }
    BOOST_REQUIRE(wallet->AbandonTransaction(abandoned->GetHash()) && !Spent(came_back));

    for (const auto& input : {seen, lost, in_mempool, users, came_back}) {
        CompletedTransactionForTest(session, input, collateral, MSG_SUCCESS, /*has_signed=*/true);
        BOOST_CHECK_MESSAGE(locked(input), "the input of a mix that succeeded was unlocked before its spend was seen");
        BOOST_CHECK(!locked(collateral));
        BOOST_CHECK_EQUAL(ReadyToMix(*wallet).count(input), 0U);
    }
    CompletedTransactionForTest(session, failed, collateral, ERR_SESSION, /*has_signed=*/true);
    CompletedTransactionForTest(session, not_signed, collateral, MSG_SUCCESS, /*has_signed=*/false);
    BOOST_CHECK(!locked(failed) && !locked(not_signed) && !locked(collateral));

    // the wallet sees the spend of one coin; another one is spent in the mempool, which the wallet is not told
    MixOnce(seen, amount, GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())));
    BOOST_CHECK(!locked(seen) && Spent(seen));
    const CTransactionRef spend{spend_of(in_mempool)};
    BOOST_REQUIRE(to_mempool(spend));
    // the spend that was given up comes back: the wallet is told, but had the transaction, so the lock does not end
    BOOST_REQUIRE(to_mempool(abandoned));
    wallet->transactionAddedToMempool(abandoned, /*nAcceptTime=*/GetTime(), /*mempool_sequence=*/0);
    BOOST_CHECK(Spent(came_back) && locked(came_back));
    // the user locks a coin of a mix for good
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, WalletBatch batch(wallet->GetDatabase()); return wallet->LockCoin(users, &batch)));

    SetMockTime(now += COINJOIN_SPENT_INPUTS_TIMEOUT - 1);
    maintain();
    const bool all_wait{locked(lost) && locked(in_mempool) && locked(users)};
    BOOST_CHECK(all_wait);
    CCoinJoinClientOptions::SetEnabled(false); // the release does not depend on it
    SetMockTime(now += 1);
    maintain();
    BOOST_CHECK_MESSAGE(!locked(lost), "a coin that nothing spent stayed locked");
    BOOST_CHECK_MESSAGE(locked(in_mempool), "a coin spent in the mempool was unlocked");
    BOOST_CHECK_MESSAGE(!locked(came_back), "a coin that the wallet knows as spent stayed locked");
    BOOST_CHECK_MESSAGE(locked(users), "the user's lock was released");

    // that spend leaves the mempool; while the node is not synced, the coin stays locked at the next look
    WITH_LOCK(m_node.mempool->cs, m_node.mempool->removeRecursive(*spend, MemPoolRemovalReason::EXPIRY));
    m_node.mn_sync->Reset(/*fForce=*/true, /*fNotifyReset=*/false);
    BOOST_REQUIRE(!m_node.mn_sync->IsBlockchainSynced());
    SetMockTime(now += COINJOIN_SPENT_INPUTS_TIMEOUT);
    maintain();
    BOOST_CHECK_MESSAGE(locked(in_mempool), "a node that is not synced unlocked a coin");
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());
    SetMockTime(now += COINJOIN_SPENT_INPUTS_TIMEOUT);
    maintain();
    BOOST_CHECK_MESSAGE(!locked(in_mempool), "a coin that nothing spends any more stayed locked");
}

// The balance the client mixes from is kept until something changes it, the release of all locks among these.
BOOST_FIXTURE_TEST_CASE(coinjoin_balance_after_all_coins_are_released, CTransactionBuilderTestSetup)
{
    struct RestoreEnabled {
        const bool before{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreEnabled() { CCoinJoinClientOptions::SetEnabled(before); }
    } restore_enabled;
    CCoinJoinClientOptions::SetEnabled(true); // the balance is 0 while mixing is disabled
    const CKey key{NewWalletKey()};
    const CScript script{GetScriptForDestination(PKHash(key.GetPubKey()))};
    const COutPoint coin{OutputOf(PayOutputs({{script, COIN}}, true), script, COIN)};
    LockAllBut({coin});
    BOOST_CHECK_EQUAL(wallet->GetAnonymizableBalance(), COIN);
    LockAllBut({});
    BOOST_CHECK_EQUAL(wallet->GetAnonymizableBalance(), 0);
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
    const bool counted_again{wallet->GetAnonymizableBalance() >= COIN};
    BOOST_CHECK(counted_again);
}

// A mix that is abandoned gives its coins back: the mixed and the denominated balance have these, and not what the mix would have paid, too. So it is with the number of
// coins that the wallet goes by when it makes others, and with the progress.
BOOST_FIXTURE_TEST_CASE(coinjoin_an_abandoned_mix_counts_once, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1);
    const auto new_script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const auto totals = [&] { // of the old and of the larger amounts: fully mixed, and all
        CAmount mixed{0}, all{0};
        const auto balance{wallet->GetBalance(/*min_depth=*/0, /*avoid_reuse=*/false, /*fAddLocked=*/false, /*coinControl=*/nullptr, &mixed, &all)};
        return std::make_pair(balance.m_anonymized + mixed, balance.m_denominated_trusted + balance.m_denominated_untrusted_pending + all);
    };
    const CAmount small{CoinJoin::DenominationToAmount(1 << 0)};
    const auto check_one_small_coin = [&] {
        BOOST_CHECK_EQUAL(wallet->CountInputsWithAmount(small), 1);
        BOOST_CHECK_EQUAL(wallet->GetMixingProgress().m_normalized, small);
    };
    std::pair<CAmount, CAmount> once{0, 0};
    for (const int bit : {0, 5}) { // 10.0001 and 100.001
        const CAmount amount{CoinJoin::DenominationToAmount(1 << bit)};
        const CScript script{new_script()};
        COutPoint coin{OutputOf(PayOutputs({{script, amount}}, true), script, amount)};
        if (bit == 0) { // a larger coin gets a round only in a mix with others: it stays unmixed here, and counts as denominated
            for (int round{0}; round < 1 + CCoinJoinClientOptions::GetRandomRounds(); ++round) coin = MixOnce(coin, amount, new_script());
            BOOST_REQUIRE(wallet->IsFullyMixed(coin));
            once.first += amount;
        }
        once.second += amount;
        BOOST_CHECK(totals() == once);
        CMutableTransaction mtx;
        mtx.vin.emplace_back(coin);
        mtx.vout.emplace_back(amount, new_script());
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->SignTransaction(mtx)));
        const CTransactionRef mix{MakeTransactionRef(mtx)};
        BOOST_REQUIRE(wallet->AddToWallet(mix, {}) != nullptr && Spent(coin));
        BOOST_CHECK(totals() == once);
        check_one_small_coin();
        BOOST_REQUIRE(wallet->AbandonTransaction(mix->GetHash()) && !Spent(coin));
        BOOST_CHECK(totals() == once);
        check_one_small_coin();
        // It can still come back: the wallet is told of it, as when it is in the mempool again.
        wallet->transactionAddedToMempool(mix, /*nAcceptTime=*/GetTime(), /*mempool_sequence=*/0);
        BOOST_REQUIRE(Spent(coin));
        BOOST_CHECK(totals() == once);
        check_one_small_coin();
    }
    // Nor do they go by somebody else's payment that is not in the mempool.
    CMutableTransaction payment;
    payment.vin.emplace_back(COutPoint{uint256::ONE, 0});
    payment.vout.emplace_back(small, new_script());
    BOOST_REQUIRE(wallet->AddToWallet(MakeTransactionRef(payment), {}) != nullptr);
    check_one_small_coin();
}

// How many rounds the wallet counts for a coin of an old amount depends on which coins it was asked for before, as in v23.0.0. So the balance still asks for the
// coins of an abandoned mix, of which it counts nothing.
BOOST_FIXTURE_TEST_CASE(coinjoin_an_abandoned_mix_is_asked_for_its_rounds, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreOptions() { CCoinJoinClientOptions::SetEnabled(enabled); }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 0)};
    const auto new_script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const auto spend = [&](const std::vector<COutPoint>& coins, const std::vector<CScript>& scripts) { // that amount to each, for no fee
        CMutableTransaction mtx;
        for (const COutPoint& coin : coins) mtx.vin.emplace_back(coin);
        for (const CScript& script : scripts) mtx.vout.emplace_back(amount, script);
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->SignTransaction(mtx)));
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        BOOST_REQUIRE(wallet->AddToWallet(tx, {}) != nullptr);
        return tx;
    };
    const CScript script{new_script()};
    const COutPoint twenty{OutputOf(PayOutputs({{script, 2 * amount}}, true), script, 2 * amount)};
    const CTransactionRef first{spend({twenty}, {new_script(), new_script()})};
    Confirm(first);
    const CTransactionRef both{spend({{first->GetHash(), 0}, {first->GetHash(), 1}}, {new_script(), new_script()})};
    Confirm(both);
    const COutPoint side{both->GetHash(), 0};
    COutPoint end{both->GetHash(), 1};
    for (int i{0}; i < 17; ++i) end = MixOnce(end, amount, new_script());
    BOOST_REQUIRE_EQUAL(MAX_COINJOIN_ROUNDS + CCoinJoinClientOptions::GetRandomRounds(), 19); // the deepest that is asked for
    // The abandoned mix has the only coin of the amount that is not spent when the balance is read.
    BOOST_REQUIRE(wallet->AbandonTransaction(spend({side}, {new_script()})->GetHash()));
    const CScript foreign{GetScriptForDestination(PKHash(uint160()))};
    const CTransactionRef payment{spend({side, end}, {foreign, foreign})};
    BOOST_CHECK_EQUAL(wallet->GetBalance().m_anonymized, 0);
    BOOST_REQUIRE(wallet->AbandonTransaction(payment->GetHash()));
    BOOST_CHECK_EQUAL(wallet->GetRealOutpointCoinJoinRounds(end), 18); // 19, if the end is the first one that is asked for
    BOOST_CHECK_EQUAL(wallet->GetRealOutpointCoinJoinRounds(side), 1);
}

// CJ4-B2b2: the selector lists the wallet's coins for a DFCN-scale bit (5-7), as for an old one (CJ4-A turned these bits
// away), while an nDenom that is no single bit of the wire table returns before any coin is listed, as in v23.0.0.
// CWallet is final, so the listing is observed through its COINJOIN log line.
BOOST_FIXTURE_TEST_CASE(coinjoin_selector_lists_coins_for_dfcn_scale_bits, CTransactionBuilderTestSetup)
{
    CoinJoinLogLines log;
    const std::string listing{"CWallet::SelectTxDSInsByDenomination -- vCoins.size():"};

    std::vector<CTxDSIn> selected;
    // An old bit lists the wallet's ready-to-mix coins and logs how many there are.
    wallet->SelectTxDSInsByDenomination(1 << 0, MAX_MONEY, selected);
    BOOST_CHECK(log.Logged(listing));
    for (const int bit : {1 << 5, 1 << 6, 1 << 7}) {
        BOOST_CHECK(!wallet->SelectTxDSInsByDenomination(bit, MAX_MONEY, selected)); // the fixture has no such coin
        BOOST_CHECK(selected.empty());
        BOOST_CHECK_MESSAGE(log.Logged(listing), "a DFCN-scale bit lists the wallet's coins");
    }
    for (const int nDenom : {0, (1 << 0) | (1 << 1), 1 << 8}) {
        BOOST_CHECK(!wallet->SelectTxDSInsByDenomination(nDenom, MAX_MONEY, selected));
        BOOST_CHECK_MESSAGE(!log.Logged(listing), "an nDenom of no single bit returns before the wallet lists its coins");
    }
}

// Each wallet keeps its own automatic denomination schedule: another wallet's maintenance does not move it (after
// dash#8113). With one schedule for all wallets each attempt went to whichever wallet's maintenance came to the tick.
BOOST_FIXTURE_TEST_CASE(coinjoin_maintenance_runs_for_every_wallet, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int backups{nWalletBackups};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            nWalletBackups = backups;
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    // the first automatic attempt of a legacy wallet then stops its mixing
    nWalletBackups = 0;
    // the maintenance runs only once the blockchain is synced, a step the sync takes with the fulfilled-request cache
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());

    auto other_wallet{std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "other", CreateMockWalletDatabase())};
    other_wallet->SetupLegacyScriptPubKeyMan();
    const std::unique_ptr<CCoinJoinClientQueueManager> no_queue;
    auto& walletman{*Assert(m_node.cj_ctx)->walletman};
    const auto& isman{*Assert(m_node.llmq_ctx)->isman};
    CCoinJoinClientManager first(wallet, walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync, isman, no_queue,
                                 /*is_masternode=*/false);
    CCoinJoinClientManager second(other_wallet, walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync, isman,
                                  no_queue, /*is_masternode=*/false);
    BOOST_REQUIRE(first.StartMixing());
    BOOST_REQUIRE(second.StartMixing());
    const auto tick = [&](CCoinJoinClientManager& manager) {
        manager.DoMaintenance(*m_node.chainman, *m_node.connman, *m_node.mempool);
    };

    for (int i{0}; i < COINJOIN_AUTO_TIMEOUT_MIN - 2; ++i) tick(second);
    BOOST_CHECK(second.IsMixing());
    for (int i{1}; i < COINJOIN_AUTO_TIMEOUT_MIN; ++i) {
        tick(first);
        BOOST_CHECK_MESSAGE(first.IsMixing(), "another wallet's maintenance brought this wallet's attempt forward, at its tick " << i);
    }
    tick(first);
    BOOST_CHECK_MESSAGE(!first.IsMixing(), "a wallet had no automatic attempt at its own tick");
    tick(second);
    BOOST_CHECK(second.IsMixing());
    tick(second);
    BOOST_CHECK_MESSAGE(!second.IsMixing(), "the other wallet had no automatic attempt at its own tick");
}

// The target is one for all wallets. The window sets it only while none of them mixes, in one step: a start that is on its way, as by a command, comes before it.
BOOST_FIXTURE_TEST_CASE(coinjoin_target_is_not_set_while_a_wallet_mixes, CTransactionBuilderTestSetup)
{
    struct RestoreAmount {
        const int amount{CCoinJoinClientOptions::GetAmount()};
        ~RestoreAmount() { CCoinJoinClientOptions::SetAmount(amount); }
    } restore_amount;
    auto& loader{*Assert(m_node.coinjoin_loader)};
    const auto other{std::make_shared<CWallet>(m_node.chain.get(), &loader, "other", CreateMockWalletDatabase())};
    other->SetupLegacyScriptPubKeyMan();
    BOOST_REQUIRE(AddWallet(other));
    const auto remove{interfaces::MakeHandler([&other] { RemoveWallet(other, std::nullopt); })};
    CCoinJoinClientOptions::SetAmount(1000);
    BOOST_CHECK(!loader.SetAmountUnlessMixing("other", 2000) && CCoinJoinClientOptions::GetAmount() == 2000);
    // It says which wallet mixes. If more of them do, it is the one that asks, if that is one of them.
    for (const auto& mixes : {wallet, other}) {
        BOOST_REQUIRE(mixes->StartMixing());
        for (const auto& asks : {wallet, other}) BOOST_CHECK(loader.SetAmountUnlessMixing(asks->GetName(), 3000) == mixes->GetName());
        mixes->StopMixing();
    }
    BOOST_REQUIRE(wallet->StartMixing() && other->StartMixing());
    for (const auto& asks : {wallet, other}) BOOST_CHECK(loader.SetAmountUnlessMixing(asks->GetName(), 3000) == asks->GetName());
    BOOST_CHECK(loader.SetAmountUnlessMixing("a third one", 3000));
    wallet->StopMixing();
    other->StopMixing();
    BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetAmount(), 2000);
    std::promise<void> on_its_way, asked;
    std::atomic<bool> started{false};
    std::thread command([&] {
        loader.walletman().DoForClient("other", [&](CCoinJoinClientManager& manager) {
            on_its_way.set_value();
            asked.get_future().wait();
            UninterruptibleSleep(std::chrono::milliseconds{50}); // for the other thread to come to the lock
            started = manager.StartMixing();
        });
    });
    on_its_way.get_future().wait();
    asked.set_value();
    BOOST_CHECK(loader.SetAmountUnlessMixing(wallet->GetName(), 3000) == "other");
    command.join();
    BOOST_CHECK(started && CCoinJoinClientOptions::GetAmount() == 2000);
    other->StopMixing();
    BOOST_CHECK(!loader.SetAmountUnlessMixing("other", 3000) && CCoinJoinClientOptions::GetAmount() == 3000);
    // However the starts and the settings follow each other, the target stays from a start on. Every start goes by the wallet's client, under the lock of all clients.
    std::atomic<bool> over{false};
    std::thread window([&] { for (int n{0}; !over; ++n) (void)loader.SetAmountUnlessMixing("other", 1000 + n % 1000); });
    int starts{0}, changes{0};
    for (int n{0}; n < 2000; ++n) {
        loader.walletman().DoForClient("other", [&](CCoinJoinClientManager& manager) { starts += manager.StartMixing(); });
        const int target{CCoinJoinClientOptions::GetAmount()};
        for (int look{0}; look < 20; ++look) {
            std::this_thread::yield();
            changes += CCoinJoinClientOptions::GetAmount() != target;
        }
        other->StopMixing();
    }
    over = true;
    window.join();
    BOOST_CHECK_EQUAL(starts, 2000);
    BOOST_CHECK_EQUAL(changes, 0);
}

// A mixing attempt that finds few keys left since the last backup, and whose new backup cannot be made, ends there: it
// would use keys that are in no backup. Before, it went on after a copy that failed, and only the next attempt saw that
// backups were off. Here the backups folder cannot be made, as its parent is a file.
BOOST_FIXTURE_TEST_CASE(coinjoin_attempt_ends_when_its_backup_fails, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int backups{nWalletBackups};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            nWalletBackups = backups;
            gArgs.ForceRemoveArg("walletbackupsdir");
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    nWalletBackups = 2;
    const fs::path file{gArgs.GetDataDirNet() / "file"};
    std::ofstream{file} << "not a folder";
    gArgs.ForceSetArg("-walletbackupsdir", fs::PathToString(file / "backups"));
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());

    const std::unique_ptr<CCoinJoinClientQueueManager> no_queue;
    CCoinJoinClientManager manager(wallet, *Assert(m_node.cj_ctx)->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *Assert(m_node.llmq_ctx)->isman, no_queue, /*is_masternode=*/false);
    BOOST_REQUIRE(manager.StartMixing());
    wallet->nKeysLeftSinceAutoBackup = COINJOIN_KEYS_THRESHOLD_STOP; // enough to go on, few enough for a new backup
    CoinJoinLogLines log;
    bool failed{false};
    const auto callback{LogInstance().PushBackCallback([&failed](const std::string& line) {
        if (line.find("Something went wrong on automatic backup") == std::string::npos) return;
        failed = nWalletBackups == -1;
        nWalletBackups = 2; // the attempt goes by its own backup, whatever the number is by now
    })};
    for (int i{0}; i < COINJOIN_AUTO_TIMEOUT_MIN; ++i) manager.DoMaintenance(*m_node.chainman, *m_node.connman, *m_node.mempool);
    LogInstance().DeleteCallback(callback);
    BOOST_CHECK(failed); // the attempt was made, and its backup failed
    BOOST_CHECK_EQUAL(wallet->nKeysLeftSinceAutoBackup, COINJOIN_KEYS_THRESHOLD_STOP);
    BOOST_CHECK_MESSAGE(!log.Logged("CheckAutomaticBackup -- Keys left since latest backup"), "the attempt went on without a backup");
}

// A database that says that it is backed up, without a file.
class BackedUpDatabase : public DummyDatabase
{
public:
    bool SupportsAutoBackup() override { return true; }
    std::optional<bool> TryBackup(const std::string&) const override { return in_use ? std::nullopt : std::make_optional(true); }
    bool in_use{false};
};

#ifdef USE_BDB // without it there are no automatic backups
// While something else uses the wallet's database, as a rescan does, an attempt that needs a new backup ends without it, and the next
// one tries again. Before, it waited for the database with the lock of the wallet held, for which the rescan waits: neither ended.
BOOST_FIXTURE_TEST_CASE(coinjoin_attempt_does_not_wait_for_the_database, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int backups{nWalletBackups};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            nWalletBackups = backups;
            gArgs.ForceRemoveArg("keypool");
        }
    } restore_options;
    constexpr int KEY_POOL{120};
    CCoinJoinClientOptions::SetEnabled(true);
    nWalletBackups = 2;
    gArgs.ForceSetArg("-keypool", ToString(KEY_POOL));
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());

    auto database{std::make_unique<BackedUpDatabase>()};
    bool& in_use{database->in_use};
    const auto mixing{std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "mixing", std::move(database))};
    WITH_LOCK(mixing->cs_wallet, mixing->SetupLegacyScriptPubKeyMan());
    BOOST_REQUIRE(mixing->TopUpKeyPool());
    mixing->nKeysLeftSinceAutoBackup = COINJOIN_KEYS_THRESHOLD_STOP; // enough to go on, few enough for a new backup
    const std::unique_ptr<CCoinJoinClientQueueManager> no_queue;
    CCoinJoinClientManager manager(mixing, *Assert(m_node.cj_ctx)->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *Assert(m_node.llmq_ctx)->isman, no_queue, /*is_masternode=*/false);
    BOOST_REQUIRE(manager.StartMixing());
    CoinJoinLogLines log;
    for (const bool busy : {true, true, false}) {
        in_use = busy;
        manager.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
        BOOST_CHECK_EQUAL(log.Logged("CheckAutomaticBackup -- Keys left since latest backup"), !busy); // the attempt went on
        BOOST_CHECK_EQUAL(mixing->nKeysLeftSinceAutoBackup, busy ? COINJOIN_KEYS_THRESHOLD_STOP : KEY_POOL);
        BOOST_CHECK(manager.IsMixing());
        BOOST_CHECK(nWalletBackups == 2);
    }
}
#endif // USE_BDB

#ifdef USE_BDB // without it there are no automatic backups
// A transaction that makes denominations can take hundreds of keys at once. When one more could take those that are left of the last backup, the next
// attempt makes a new one first and goes on, with the GUI as well. Before, the next backup came below 100 keys, and below 50, where such a
// transaction can lead at once, mixing stopped for good without one.
BOOST_FIXTURE_TEST_CASE(coinjoin_makes_the_next_backup_early, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int backups{nWalletBackups};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            nWalletBackups = backups;
            gArgs.ForceRemoveArg("keypool");
            gArgs.ForceRemoveArg("walletbackupsdir");
            SetMockTime(0);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    nWalletBackups = 10;
    gArgs.ForceSetArg("-walletbackupsdir", fs::PathToString(gArgs.GetDataDirNet() / "early-backups"));
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());

    // A database whose backup is a file
    struct FileDatabase : public DummyDatabase {
        enum class Answer { MADE, IN_USE, FAILS } answer{Answer::MADE};
        std::function<void()> meanwhile{[] {}};
        mutable int made{0};
        mutable std::string last;
        bool SupportsAutoBackup() override { return true; }
        std::optional<bool> TryBackup(const std::string& file) const override
        {
            if (answer == Answer::IN_USE) return std::nullopt;
            if (answer == Answer::FAILS) return false;
            last = file;
            std::ofstream{fs::PathFromString(file)} << ++made;
            meanwhile();
            return true;
        }
    };
    const auto wallet_with_keys = [&](const std::string& name, int keys) {
        gArgs.ForceSetArg("-keypool", ToString(keys));
        auto database{std::make_unique<FileDatabase>()};
        FileDatabase& ref{*database};
        auto mixing{std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), name, std::move(database))};
        WITH_LOCK(mixing->cs_wallet, mixing->SetupLegacyScriptPubKeyMan());
        BOOST_REQUIRE(mixing->TopUpKeyPool());
        return std::pair<std::shared_ptr<CWallet>, FileDatabase&>{mixing, ref};
    };
    const std::unique_ptr<CCoinJoinClientQueueManager> no_queue;
    const auto manager_of = [&](const std::shared_ptr<CWallet>& mixing) {
        return std::make_unique<CCoinJoinClientManager>(mixing, *Assert(m_node.cj_ctx)->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                                        *Assert(m_node.llmq_ctx)->isman, no_queue, /*is_masternode=*/false);
    };
    CoinJoinLogLines log;
    int64_t now{(GetTime() / 60 + 1) * 60};
    // Whether the attempt goes on, so many seconds after the last one
    const auto attempt = [&](CCoinJoinClientManager& manager, int64_t seconds) {
        SetMockTime(now += seconds);
        manager.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
        return log.Logged("CheckAutomaticBackup -- Keys left since latest backup");
    };
    constexpr int EARLY{COINJOIN_KEYS_THRESHOLD_EARLY};
    using Answer = FileDatabase::Answer;

    const auto [mixing, database] = wallet_with_keys("early", EARLY);
    const auto manager{manager_of(mixing)};
    BOOST_REQUIRE(manager->StartMixing());
    mixing->nKeysLeftSinceAutoBackup = EARLY;
    BOOST_CHECK(attempt(*manager, 0) && database.made == 0);
    // Also with the GUI, which makes those that are due
    for (const bool gui : {false, true}) {
        manager->fCreateAutoBackups = !gui;
        for (const int keys_left : {EARLY - 1, COINJOIN_KEYS_THRESHOLD_WARNING}) {
            const int made{database.made};
            mixing->nKeysLeftSinceAutoBackup = keys_left;
            BOOST_CHECK(attempt(*manager, 60));
            BOOST_CHECK(database.made == made + 1 && mixing->nKeysLeftSinceAutoBackup == EARLY);
        }
    }
    int made{database.made};
    mixing->nKeysLeftSinceAutoBackup = COINJOIN_KEYS_THRESHOLD_WARNING - 1;
    BOOST_CHECK(!attempt(*manager, 60) && manager->IsMixing() && database.made == made);
    manager->fCreateAutoBackups = true;
    BOOST_CHECK(attempt(*manager, 0) && database.made == ++made);

    // One that is early has a file of its own, also in the minute of one that was due
    now = (now / 60 + 1) * 60;
    mixing->nKeysLeftSinceAutoBackup = COINJOIN_KEYS_THRESHOLD_WARNING - 1;
    BOOST_CHECK(attempt(*manager, 0) && database.made == ++made);
    std::set<std::string> files{database.last};
    for (int n{0}; n < 2; ++n) {
        mixing->nKeysLeftSinceAutoBackup = EARLY - 1;
        BOOST_CHECK(attempt(*manager, 1) && database.made == ++made && files.insert(database.last).second);
    }
    for (const std::string& file : files) BOOST_CHECK(fs::exists(fs::PathFromString(file)));
    mixing->nKeysLeftSinceAutoBackup = EARLY - 1;
    BOOST_CHECK(attempt(*manager, 0) && database.made == made); // not twice in a second

    // Mixing goes on without a backup while the database is in use
    mixing->nKeysLeftSinceAutoBackup = EARLY - 1;
    database.answer = Answer::IN_USE;
    BOOST_CHECK(attempt(*manager, 60) && mixing->nKeysLeftSinceAutoBackup == EARLY - 1);
    database.answer = Answer::MADE;

    // The user stops mixing while the backup is made: the attempt ends.
    database.meanwhile = [&mixing = mixing] { mixing->StopMixing(); };
    BOOST_CHECK(!attempt(*manager, 60) && !manager->IsMixing() && database.made == ++made);
    database.meanwhile = [] {};
    BOOST_REQUIRE(manager->StartMixing());

    // No backup that would not have enough keys either
    const auto [small, small_database] = wallet_with_keys("small", EARLY - 1);
    const auto small_manager{manager_of(small)};
    BOOST_REQUIRE(small_manager->StartMixing());
    small->nKeysLeftSinceAutoBackup = COINJOIN_KEYS_THRESHOLD_WARNING;
    BOOST_CHECK(attempt(*small_manager, 0) && small_database.made == 0);
    // Nor where only this one would have, because the key pool was filled once beyond its size
    mixing->nKeysLeftSinceAutoBackup = EARLY - 1;
    BOOST_CHECK(attempt(*manager, 60) && database.made == made);
    gArgs.ForceSetArg("-keypool", ToString(EARLY));

    // The backup fails: nothing is mixed.
    mixing->nKeysLeftSinceAutoBackup = EARLY - 1;
    database.answer = Answer::FAILS;
    BOOST_CHECK(!attempt(*manager, 60) && nWalletBackups == -1 && mixing->nKeysLeftSinceAutoBackup == EARLY - 1);
    database.answer = Answer::MADE;
    BOOST_CHECK(!attempt(*manager, 60) && database.made == made);

    // A locked wallet's backup would turn mixing off for all wallets (-2): one that is not due yet is not made.
    nWalletBackups = 10;
    BOOST_REQUIRE(mixing->EncryptWallet(SecureString{"coinjoin-test-passphrase"}));
    BOOST_REQUIRE(mixing->IsLocked(/*fForMixing=*/true));
    made = database.made;
    bilingual_str error;
    std::vector<bilingual_str> warnings;
    BOOST_CHECK(!mixing->AutoBackupWallet("", error, warnings, /*made=*/nullptr, /*in_use=*/nullptr, /*early=*/true));
    BOOST_CHECK(database.made == made && nWalletBackups == 10 && warnings.empty());
}

// Once the next backup was wanted early, a transaction that makes denominations is only made of keys that are in the last one, and leaves 100 of them.
BOOST_FIXTURE_TEST_CASE(coinjoin_denominations_take_saved_keys_only, CTransactionBuilderTestSetup)
{
    struct RestoreEnabled {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreEnabled() { CCoinJoinClientOptions::SetEnabled(enabled); }
    } restore_enabled;
    CCoinJoinClientOptions::SetEnabled(true);
    const std::unique_ptr<CCoinJoinClientQueueManager> no_queue;
    CCoinJoinClientManager manager(wallet, *Assert(m_node.cj_ctx)->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *Assert(m_node.llmq_ctx)->isman, no_queue, /*is_masternode=*/false);
    CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, manager, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *m_node.llmq_ctx->isman, no_queue, /*is_masternode=*/false);
    const auto transactions = [&] { return WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.size()); };
    const size_t before{transactions()};
    manager.UseSavedKeysOnly();
    for (const int64_t keys_left : {int64_t{0}, int64_t{COINJOIN_KEYS_THRESHOLD_WARNING}}) {
        wallet->nKeysLeftSinceAutoBackup = keys_left;
        BOOST_CHECK(!CreateDenominatedForTest(session, 10 * COIN));
    }
    BOOST_CHECK_EQUAL(transactions(), before);
    wallet->nKeysLeftSinceAutoBackup = 1000;
    BOOST_CHECK(CreateDenominatedForTest(session, 10 * COIN));
    BOOST_REQUIRE_EQUAL(transactions(), before + 1);
    const int64_t used{1000 - wallet->nKeysLeftSinceAutoBackup};
    BOOST_CHECK(used > 0);
    // Just enough, and one key fewer
    LOCK(wallet->cs_wallet);
    wallet->nKeysLeftSinceAutoBackup = COINJOIN_KEYS_THRESHOLD_WARNING + 20;
    BOOST_CHECK(manager.HasSavedKeysFor(20) && !manager.HasSavedKeysFor(21));
}
#endif // USE_BDB

// A backup that failed keeps backups off, and with them mixing, until the next start. Another wallet that is locked, and
// whose backup is made at the same time, does not put its own mark (-2) in the place of that (-1), and an unlock that
// takes that mark away does not turn backups on over it. Before, both did.
BOOST_FIXTURE_TEST_CASE(coinjoin_a_failed_backup_is_not_forgotten, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const int backups{nWalletBackups};
        ~RestoreOptions() { nWalletBackups = backups; }
    } restore_options;
    gArgs.ForceSetArg("-keypool", "2");
    const SecureString passphrase{"coinjoin-test-passphrase"};
    CWallet locked(m_node.chain.get(), m_node.coinjoin_loader.get(), "locked", std::make_unique<BackedUpDatabase>());
    WITH_LOCK(locked.cs_wallet, locked.SetupLegacyScriptPubKeyMan());
    BOOST_REQUIRE(locked.EncryptWallet(passphrase));
    BOOST_REQUIRE(locked.IsLocked(/*fForMixing=*/true));
    const auto backup = [&] {
        bilingual_str error;
        std::vector<bilingual_str> warnings;
        bool made{false};
        BOOST_CHECK(!locked.AutoBackupWallet("", error, warnings, &made));
        BOOST_CHECK(made);
    };
    // Another wallet's backup fails as this wallet logs a line.
    const auto with_a_failure_at = [](const std::string& text, const std::function<void()>& work) {
        const auto callback{LogInstance().PushBackCallback([&text](const std::string& line) {
            if (line.find(text) != std::string::npos) nWalletBackups = -1;
        })};
        work();
        LogInstance().DeleteCallback(callback);
    };

    nWalletBackups = 2;
    backup();
    BOOST_CHECK(nWalletBackups == -2);
    BOOST_CHECK(locked.Unlock(passphrase));
    BOOST_CHECK(nWalletBackups > 0);

    BOOST_REQUIRE(locked.Lock());
    nWalletBackups = 2;
    with_a_failure_at("nKeysLeftSinceAutoBackup: ", backup);
    BOOST_CHECK(nWalletBackups == -1);
    nWalletBackups = -2;
    with_a_failure_at("Keypool replenished, re-initializing automatic backups.", [&] { BOOST_CHECK(locked.Unlock(passphrase)); });
    BOOST_CHECK(nWalletBackups == -1);
}

// An unlock that turns the backups on again keeps as many as the start does: as many as were asked for, ten at most, also for a number that no int holds.
BOOST_FIXTURE_TEST_CASE(coinjoin_an_unlock_keeps_as_many_backups_as_the_start, CTransactionBuilderTestSetup)
{
    // The settings that are forced here outlive a fixture: the next test in the same process would have them, too.
    struct RestoreOptions {
        const int backups{nWalletBackups};
        std::map<std::string, util::SettingsValue> forced;
        RestoreOptions() { gArgs.LockSettings([this](const util::Settings& settings) { forced = settings.forced_settings; }); }
        ~RestoreOptions()
        {
            nWalletBackups = backups;
            gArgs.LockSettings([this](util::Settings& settings) { settings.forced_settings = forced; });
        }
    } restore_options;
    gArgs.ForceSetArg("-keypool", "2");
    const SecureString passphrase{"coinjoin-test-passphrase"};
    CWallet locked(m_node.chain.get(), m_node.coinjoin_loader.get(), "locked", std::make_unique<BackedUpDatabase>());
    WITH_LOCK(locked.cs_wallet, locked.SetupLegacyScriptPubKeyMan());
    BOOST_REQUIRE(locked.EncryptWallet(passphrase));
    const std::vector<std::pair<std::string, int>> asked_and_kept{{"1", 1}, {"10", 10}, {"11", 10}, {"20", 10}, {"3000000000", 10}, {"4294967296", 10}, {"0", 0}, {"-5", 0}};
    for (const auto& [asked, kept] : asked_and_kept) {
        gArgs.ForceSetArg("-createwalletbackups", asked);
        BOOST_REQUIRE(CWallet::InitAutoBackup());
        BOOST_CHECK_EQUAL(nWalletBackups.load(), kept);
        BOOST_REQUIRE(locked.Lock());
        if (kept > 0) nWalletBackups = -2; // as the backup of a locked wallet leaves it: where none is asked for, none is made
        BOOST_CHECK(locked.Unlock(passphrase));
        BOOST_CHECK_EQUAL(nWalletBackups.load(), kept);
    }
}

// What mixing does now, and since when the wallet has finished no mix.
BOOST_FIXTURE_TEST_CASE(coinjoin_what_mixing_does, CTransactionBuilderTestSetup)
{
    using interfaces::CoinJoin::Activity;
    struct RestoreState {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int backups{nWalletBackups};
        ~RestoreState()
        {
            SetMockTime(0);
            CCoinJoinClientOptions::SetEnabled(enabled);
            nWalletBackups = backups;
        }
    } restore_state;
    CCoinJoinClientOptions::SetEnabled(true);
    nWalletBackups = 10;
    wallet->nKeysLeftSinceAutoBackup = 1000;
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());
    const std::unique_ptr<CCoinJoinClientQueueManager> no_queue;
    CCoinJoinClientManager manager(wallet, *Assert(m_node.cj_ctx)->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *Assert(m_node.llmq_ctx)->isman, no_queue, /*is_masternode=*/false);
    CBlockIndex tip;
    tip.nHeight = 100;
    manager.UpdatedBlockTip(&tip);
    int64_t now{GetTime()};
    const auto pass = [&now](int64_t seconds) { SetMockTime(now += seconds); };
    const auto is = [&](Activity activity, int64_t since) {
        manager.UpdateActivity();
        return wallet->m_mixing_activity == activity && wallet->m_no_mix_since == since;
    };
    const auto attempt = [&] { manager.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool); };
    const auto info = [&] {
        UniValue obj(UniValue::VOBJ);
        manager.GetJsonInfo(obj);
        return obj;
    };
    pass(0);
    BOOST_CHECK(!info().exists("no_mix_since"));
    BOOST_REQUIRE(manager.StartMixing());
    BOOST_CHECK(wallet->m_mixing_activity == Activity::NONE); // until the client's maintenance says what it does
    const int64_t start{now};
    pass(600);
    BOOST_CHECK(is(Activity::SEARCHING, start));
    BOOST_CHECK_EQUAL(find_value(info(), "no_mix_since").get_int64(), start);
    BOOST_CHECK(!manager.StartMixing()); // it is on already
    BOOST_CHECK(is(Activity::SEARCHING, start));

    // The attempt of a wallet with nothing to mix: all of its coins are locked
    const auto new_script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const std::vector<std::pair<CScript, CAmount>> outputs{{new_script(), COIN}, {new_script(), COIN}};
    const CTransactionRef pay{PayOutputs(outputs, true)};
    const COutPoint input{OutputOf(pay, outputs.at(0).first, COIN)}, collateral{OutputOf(pay, outputs.at(1).first, COIN)};
    LockAllBut({});
    attempt();
    BOOST_CHECK(is(Activity::NO_FUNDS, start));

    // What the session does at a masternode comes first
    const auto masternode_at = [](const std::string& address, const std::string& protx_hash) {
        const auto state = std::make_shared<CDeterministicMNState>();
        state->addr = LookupNumeric(address, 9999);
        const auto masternode = std::make_shared<CDeterministicMN>(/*_internalId=*/1);
        masternode->pdmnState = state;
        masternode->proTxHash = uint256S(protx_hash);
        return masternode;
    };
    const CDeterministicMNCPtr masternode{masternode_at("192.0.2.1", "a1")}, other_masternode{masternode_at("192.0.2.1", "a2")}, moved{masternode_at("192.0.2.3", "a1")};
    SetSessionStateForTest(manager, POOL_STATE_QUEUE, 0, masternode); // it has not been accepted yet
    BOOST_CHECK(is(Activity::SEARCHING, start));
    SetSessionStateForTest(manager, POOL_STATE_QUEUE, 7, masternode);
    BOOST_CHECK(is(Activity::WAITING, start));
    manager.QueueReady(other_masternode->proTxHash);
    BOOST_CHECK(is(Activity::WAITING, start));
    manager.QueueReady(moved->proTxHash); // the others are there, whichever session submits, also when the masternode has a new address by now
    BOOST_CHECK(is(Activity::SEARCHING, start));
    SetSessionStateForTest(manager, POOL_STATE_QUEUE, 8, masternode); // its next queue
    BOOST_CHECK(is(Activity::WAITING, start));
    for (const PoolState state : {POOL_STATE_ACCEPTING_ENTRIES, POOL_STATE_SIGNING}) {
        SetSessionStateForTest(manager, state, 8, masternode);
        BOOST_CHECK(is(Activity::MIXING, start));
    }
    SetSessionStateForTest(manager, POOL_STATE_ERROR, 0, nullptr);
    BOOST_CHECK(is(Activity::SEARCHING, start));
    SetSessionStateForTest(manager, POOL_STATE_IDLE, 0, nullptr);
    BOOST_CHECK(is(Activity::NO_FUNDS, start));

    // What an attempt found is over with the next one, also when that ends before it looks at the money: it needs a backup, or
    // it waits for a block after a mix.
    manager.fCreateAutoBackups = false;
    wallet->nKeysLeftSinceAutoBackup = COINJOIN_KEYS_THRESHOLD_WARNING - 1;
    attempt();
    BOOST_CHECK(is(Activity::NO_BACKUP, start));
    for (const int off : {-1, -2}) {
        nWalletBackups = off;
        attempt();
        BOOST_CHECK(is(Activity::NO_BACKUP, start));
    }
    nWalletBackups = 10;
    wallet->nKeysLeftSinceAutoBackup = 1000;
    manager.SetAttemptEnd(Activity::TARGET_REACHED);
    BOOST_CHECK(is(Activity::TARGET_REACHED, start));
    manager.UpdatedSuccessBlock();
    attempt();
    BOOST_CHECK(is(Activity::SEARCHING, start));

    // A mix that failed is none, one that succeeded is
    CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, manager, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *m_node.llmq_ctx->isman, no_queue, /*is_masternode=*/false);
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
    CompletedTransactionForTest(session, input, collateral, ERR_SESSION, /*has_signed=*/false);
    BOOST_CHECK_EQUAL(wallet->m_no_mix_since, start);
    pass(60);
    CompletedTransactionForTest(session, input, collateral, MSG_SUCCESS, /*has_signed=*/false);
    BOOST_CHECK_EQUAL(wallet->m_no_mix_since, now);

    // A new start begins anew
    pass(60);
    manager.StopMixing();
    BOOST_CHECK(!info().exists("no_mix_since"));
    BOOST_REQUIRE(manager.StartMixing());
    BOOST_CHECK(is(Activity::SEARCHING, now));

    // Locked, which comes before everything else. While another thread has the wallet, what was seen last holds.
    const SecureString passphrase{"coinjoin-test-passphrase"};
    const auto lockable = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "coinjoin-lockable", CreateDummyWalletDatabase());
    lockable->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    WITH_LOCK(lockable->cs_wallet, lockable->SetupDescriptorScriptPubKeyMans());
    BOOST_REQUIRE(lockable->EncryptWallet(passphrase) && lockable->Unlock(passphrase));
    CCoinJoinClientManager its_manager(lockable, *m_node.cj_ctx->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                       *m_node.llmq_ctx->isman, no_queue, /*is_masternode=*/false);
    BOOST_REQUIRE(its_manager.StartMixing());
    const auto it_is = [&](Activity activity) {
        its_manager.UpdateActivity();
        return lockable->m_mixing_activity == activity;
    };
    BOOST_CHECK(it_is(Activity::SEARCHING));
    BOOST_REQUIRE(lockable->Lock());
    BOOST_CHECK(it_is(Activity::LOCKED));
    std::promise<void> held, looked;
    std::thread other{[&] {
        LOCK(lockable->cs_wallet);
        BOOST_CHECK(lockable->Unlock(passphrase));
        held.set_value();
        looked.get_future().wait();
    }};
    held.get_future().wait();
    BOOST_CHECK(it_is(Activity::LOCKED));
    looked.set_value();
    other.join();
    BOOST_CHECK(it_is(Activity::SEARCHING));
}

BOOST_FIXTURE_TEST_CASE(coinjoin_manager_start_stop_tests, CTransactionBuilderTestSetup)
{
    BOOST_CHECK(m_node.cj_ctx->walletman->DoForClient("", [](auto& manager) {
        BOOST_CHECK_EQUAL(manager.IsMixing(), false);
        BOOST_CHECK_EQUAL(manager.StartMixing(), true);
        BOOST_CHECK_EQUAL(manager.IsMixing(), true);
        BOOST_CHECK_EQUAL(manager.StartMixing(), false);
        manager.StopMixing();
        BOOST_CHECK_EQUAL(manager.IsMixing(), false);
    }));
}

static bool WithCoinJoinForTest(interfaces::CoinJoin::Loader& loader, const std::string& name,
                               const std::function<void(interfaces::CoinJoin::Client&)>& func)
{
    return loader.WithClient(name, func);
}

BOOST_FIXTURE_TEST_CASE(coinjoin_callback_excludes_wallet_removal, CTransactionBuilderTestSetup)
{
    auto& loader = *m_node.coinjoin_loader;
    std::promise<void> entered;
    auto entered_future = entered.get_future();
    std::promise<void> removing;
    auto removing_future = removing.get_future();
    std::promise<void> removed;
    auto removed_future = removed.get_future();
    std::thread remover([&] {
        entered_future.wait();
        removing.set_value();
        try {
            if (!RemoveWallet(wallet, std::nullopt)) throw std::runtime_error("wallet removal failed");
            removed.set_value();
        } catch (...) {
            removed.set_exception(std::current_exception());
        }
    });
    bool removed_during_callback{false};
    const bool visited = WithCoinJoinForTest(loader, "", [&](auto& client) {
        entered.set_value();
        removing_future.wait();
        removed_during_callback = removed_future.wait_for(std::chrono::milliseconds{250}) == std::future_status::ready;
        // Avoid touching the legacy dangling reference in the failing control.
        if (!removed_during_callback) client.isMixing();
    });
    if (!visited) entered.set_value();
    remover.join();
    BOOST_CHECK(visited);
    BOOST_CHECK_MESSAGE(!removed_during_callback, "wallet removal completed while the CoinJoin client was in use");
    BOOST_CHECK_NO_THROW(removed_future.get());
    bool called{false};
    BOOST_CHECK(!WithCoinJoinForTest(loader, "", [&](auto&) { called = true; }));
    BOOST_CHECK(!called);
}

BOOST_FIXTURE_TEST_CASE(coinjoin_callback_missing_and_exception, CTransactionBuilderTestSetup)
{
    auto& loader = *m_node.coinjoin_loader;
    bool called{false};
    BOOST_CHECK(!WithCoinJoinForTest(loader, "missing", [&](auto&) { called = true; }));
    BOOST_CHECK(!called);
    BOOST_CHECK_THROW(WithCoinJoinForTest(loader, "", [](auto&) { throw std::runtime_error("callback error"); }), std::runtime_error);
    BOOST_CHECK(WithCoinJoinForTest(loader, "", [&](auto&) { called = true; }));
    BOOST_CHECK(called);
}

BOOST_FIXTURE_TEST_CASE(coinjoin_newkeypool_lock_order, CTransactionBuilderTestSetup)
{
    // Establish the same map -> wallet order used by mixing maintenance before
    // NewKeyPool invokes its callback while holding cs_wallet (Dash #7259).
    m_node.cj_ctx->walletman->ForEachCJClientMan([&](auto& client) {
        BOOST_REQUIRE(client->StartMixing());
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(!wallet->IsLocked());
    });
    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->GetLegacyScriptPubKeyMan()->NewKeyPool());
    }
    m_node.cj_ctx->walletman->ForEachCJClientMan([](auto& client) {
        BOOST_CHECK(!client->IsMixing());
    });
}

BOOST_FIXTURE_TEST_CASE(coinjoin_locked_wallet_cannot_start, CTransactionBuilderTestSetup)
{
    auto locked_wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                   "coinjoin-locked", CreateDummyWalletDatabase());
    locked_wallet->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    {
        LOCK(locked_wallet->cs_wallet);
        locked_wallet->SetupDescriptorScriptPubKeyMans();
    }
    BOOST_REQUIRE(locked_wallet->EncryptWallet(SecureString{"coinjoin-test-passphrase"}));
    BOOST_REQUIRE(locked_wallet->Lock());
    BOOST_REQUIRE(locked_wallet->IsLocked(/*fForMixing=*/true));
    BOOST_REQUIRE(AddWallet(locked_wallet));
    BOOST_CHECK(WithCoinJoinForTest(*m_node.coinjoin_loader, locked_wallet->GetName(), [](auto& client) {
        BOOST_CHECK(!client.startMixing());
        BOOST_CHECK(!client.isMixing());
    }));
    BOOST_CHECK(RemoveWallet(locked_wallet, std::nullopt));
}

// Unlocked for mixing and staking only, the wallet signs for CoinJoin and for nothing else that asks for a signature: a
// message, the payload of a provider transaction or a vote, a payment from the GUI, the fee of a proposal. Their callers
// check the mode when they start; this is the check of the wallet itself, which a change of the mode since then meets.
BOOST_FIXTURE_TEST_CASE(mixing_only_unlock_signs_for_coinjoin_alone, CTransactionBuilderTestSetup)
{
    gArgs.ForceSetArg("-keypool", "10");
    const SecureString passphrase{"coinjoin-test-passphrase"};
    // The fixture's mock database cannot be encrypted. A descriptor wallet: the dummy database reads nothing back, and
    // a legacy keypool reads the key it reserves for the change.
    const auto encrypted = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "coinjoin-signs-alone", CreateDummyWalletDatabase());
    encrypted->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    {
        LOCK2(encrypted->cs_wallet, ::cs_main);
        encrypted->SetupDescriptorScriptPubKeyMans(); // the change comes from its active descriptors
        FlatSigningProvider provider;
        std::string error;
        std::unique_ptr<Descriptor> desc{Parse("combo(" + EncodeSecret(coinbaseKey) + ")", provider, error)};
        BOOST_REQUIRE_MESSAGE(desc, error);
        WalletDescriptor w_desc(std::move(desc), /*creation_time=*/0, /*range_start=*/0, /*range_end=*/0, /*next_index=*/0);
        BOOST_REQUIRE(encrypted->AddWalletDescriptor(w_desc, provider, "", /*internal=*/false));
        encrypted->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
    }
    {
        WalletRescanReserver reserver(*encrypted);
        BOOST_REQUIRE(reserver.reserve());
        BOOST_REQUIRE_EQUAL(encrypted->ScanForWalletTransactions(encrypted->chain().getBlockHash(0), 0, {}, reserver, /*fUpdate=*/true).status,
                            CWallet::ScanResult::SUCCESS);
    }
    BOOST_REQUIRE(encrypted->EncryptWallet(passphrase));

    const PKHash address{coinbaseKey.GetPubKey()};
    const std::vector<CRecipient> recipients{{GetScriptForDestination(address), COIN, /*fSubtractFeeFromAmount=*/false}};
    const std::unique_ptr<interfaces::Wallet> gui = interfaces::MakeWallet(encrypted);
    const auto gui_payment = [&](bool sign, bilingual_str& reason) {
        int change{-1};
        CAmount fee{0};
        return gui->createTransaction(recipients, CCoinControl(), sign, change, fee, reason) != nullptr;
    };
    for (const bool full : {false, true}) {
        BOOST_TEST_CONTEXT((full ? "unlocked fully" : "unlocked for mixing only"))
        {
            BOOST_REQUIRE(encrypted->Lock());
            BOOST_REQUIRE(encrypted->Unlock(passphrase, /*fForMixingOnly=*/!full));
            std::string message_signature;
            BOOST_CHECK(encrypted->SignMessage("message", address, message_signature) == (full ? SigningResult::OK : SigningResult::PRIVATE_KEY_NOT_AVAILABLE));
            BOOST_CHECK_EQUAL(message_signature.empty(), !full);
            std::vector<unsigned char> payload_signature;
            BOOST_CHECK_EQUAL(encrypted->SignSpecialTxPayload(uint256::ONE, ToKeyID(address), payload_signature), full);
            BOOST_CHECK_EQUAL(payload_signature.empty(), !full);
            bilingual_str reason;
            BOOST_CHECK_EQUAL(gui_payment(/*sign=*/true, reason), full);
            BOOST_CHECK_EQUAL(reason.original.empty(), full);
            BOOST_CHECK_MESSAGE(gui_payment(/*sign=*/false, reason), reason.original);
            CTransactionRef proposal_fee;
            BOOST_CHECK_EQUAL(encrypted->GetBudgetSystemCollateralTX(proposal_fee, uint256::ONE, COIN), full);
            // What CoinJoin's transaction builder calls.
            CTransactionRef tx;
            CAmount fee{0};
            int change{-1};
            FeeCalculation calculation;
            BOOST_CHECK_MESSAGE(encrypted->CreateTransaction(recipients, tx, fee, change, reason, CCoinControl(), calculation), reason.original);
        }
    }
}

BOOST_FIXTURE_TEST_CASE(coinjoin_wallet_add_preserves_disabled_option, CTransactionBuilderTestSetup)
{
    const bool enabled_before = CCoinJoinClientOptions::IsEnabled();
    CCoinJoinClientOptions::SetEnabled(false);
    m_node.coinjoin_loader->AddWallet(wallet);
    BOOST_CHECK(!CCoinJoinClientOptions::IsEnabled());
    CCoinJoinClientOptions::SetEnabled(enabled_before);
}

BOOST_FIXTURE_TEST_CASE(coinjoin_loader_applies_enable_option, CTransactionBuilderTestSetup)
{
    const bool enabled_before = CCoinJoinClientOptions::IsEnabled();
    const bool had_arg = gArgs.IsArgSet("-enablecoinjoin");
    const std::string old_arg = gArgs.GetArg("-enablecoinjoin", "");
    CCoinJoinClientOptions::SetEnabled(false);
    gArgs.ForceSetArg("-enablecoinjoin", "1");
    auto enabled_loader = interfaces::MakeCoinJoinLoader(*m_node.cj_ctx->walletman);
    BOOST_CHECK(CCoinJoinClientOptions::IsEnabled());
    gArgs.ForceSetArg("-enablecoinjoin", "0");
    auto disabled_loader = interfaces::MakeCoinJoinLoader(*m_node.cj_ctx->walletman);
    BOOST_CHECK(!CCoinJoinClientOptions::IsEnabled());
    if (had_arg) gArgs.ForceSetArg("-enablecoinjoin", old_arg);
    else gArgs.ForceRemoveArg("enablecoinjoin");
    CCoinJoinClientOptions::SetEnabled(enabled_before);
    BOOST_CHECK_EQUAL(gArgs.IsArgSet("-enablecoinjoin"), had_arg);
    BOOST_CHECK_EQUAL(gArgs.GetArg("-enablecoinjoin", ""), old_arg);
}

// Nothing is mixed by itself unless -coinjoinautostart says so.
BOOST_FIXTURE_TEST_CASE(coinjoin_does_not_start_by_itself, CTransactionBuilderTestSetup)
{
    const bool enabled_before = CCoinJoinClientOptions::IsEnabled();
    CCoinJoinClientOptions::SetEnabled(true);
    BOOST_REQUIRE(!gArgs.IsArgSet("-coinjoinautostart"));
    auto added_wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                  "coinjoin-added", CreateDummyWalletDatabase());
    BOOST_REQUIRE(AddWallet(added_wallet));
    BOOST_CHECK(WithCoinJoinForTest(*m_node.coinjoin_loader, added_wallet->GetName(), [](auto& client) {
        BOOST_CHECK(!client.isMixing());
    }));
    BOOST_CHECK(RemoveWallet(added_wallet, std::nullopt));
    CCoinJoinClientOptions::SetEnabled(enabled_before);
}

BOOST_FIXTURE_TEST_CASE(coinjoin_autostart_only_initializes_added_wallet, CTransactionBuilderTestSetup)
{
    const bool had_arg = gArgs.IsArgSet("-coinjoinautostart");
    const std::string old_arg = gArgs.GetArg("-coinjoinautostart", "");
    const bool enabled_before = CCoinJoinClientOptions::IsEnabled();
    CCoinJoinClientOptions::SetEnabled(true);
    gArgs.ForceSetArg("-coinjoinautostart", "1");
    auto added_wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                  "coinjoin-added", CreateDummyWalletDatabase());
    BOOST_REQUIRE(AddWallet(added_wallet));
    BOOST_CHECK(WithCoinJoinForTest(*m_node.coinjoin_loader, "", [](auto& client) {
        BOOST_CHECK(!client.isMixing());
    }));
    BOOST_CHECK(WithCoinJoinForTest(*m_node.coinjoin_loader, added_wallet->GetName(), [](auto& client) {
        BOOST_CHECK(client.isMixing());
    }));
    BOOST_CHECK(RemoveWallet(added_wallet, std::nullopt));
    BOOST_CHECK(WithCoinJoinForTest(*m_node.coinjoin_loader, "", [](auto& client) {
        BOOST_CHECK(!client.isMixing());
    }));
    if (had_arg) gArgs.ForceSetArg("-coinjoinautostart", old_arg);
    else gArgs.ForceRemoveArg("coinjoinautostart");
    CCoinJoinClientOptions::SetEnabled(enabled_before);
    BOOST_CHECK_EQUAL(gArgs.IsArgSet("-coinjoinautostart"), had_arg);
    BOOST_CHECK_EQUAL(gArgs.GetArg("-coinjoinautostart", ""), old_arg);
}

// CJ4-B1: both selectors take only a coin a mixing entry can use (P2PKH, the wallet's private key, present in the node's
// chain and mempool now, not spent in its mempool, and there confirmed or InstantSend-locked now), from a wallet that is
// not fully locked, before the coin takes any of the budget, and count the budget and the scripts per round count (the
// ready step builds its entry from one round count). Every other coin here is ready to mix by AvailableCoins, so it is
// the selectors' own rule that leaves it out. The fixture's wallet is not subscribed to the chain's notifications, so
// what the node does after a coin was recorded (a block disconnected, a transaction evicted or added) reaches the wallet
// late, as notifications can. One coin per transaction: an entry takes one output of a transaction.
BOOST_FIXTURE_TEST_CASE(coinjoin_selectors_take_only_mixing_candidates, CTransactionBuilderTestSetup)
{
    const int bit{1 << 0};
    const CAmount amount{CoinJoin::DenominationToAmount(bit)};          // 10.0001
    const CAmount small_amount{CoinJoin::DenominationToAmount(1 << 1)}; // 1.00001
    const auto new_key = [&](bool in_wallet) {
        CKey key;
        key.MakeNewKey(true);
        if (in_wallet) {
            LOCK(wallet->cs_wallet);
            BOOST_REQUIRE(wallet->GetLegacyScriptPubKeyMan()->AddKeyPubKey(key, key.GetPubKey()));
        }
        return key;
    };
    const auto p2pkh = [](const CKey& key) { return GetScriptForDestination(PKHash(key.GetPubKey())); };
    const CKey key_a{new_key(true)}, key_b{new_key(true)}, key_c{new_key(true)}, key_s1{new_key(true)},
        key_s2{new_key(true)}, key_late{new_key(true)}, key_c1{new_key(true)}, key_c2{new_key(true)},
        key_small{new_key(true)}, key_watched{new_key(false)}, key_d{new_key(false)}, key_l{new_key(false)};
    {
        LOCK(wallet->cs_wallet);
        auto* spkm{wallet->GetLegacyScriptPubKeyMan()};
        LOCK(spkm->cs_KeyStore);
        BOOST_REQUIRE(spkm->AddWatchOnly(p2pkh(key_watched), /*nCreateTime=*/1));
    }

    // Confirmed first (a later payment must not spend an unconfirmed change). Round 0: A twice, B; round 1 (a zero-fee,
    // all-denominated spend of a round-0 coin): A, B. Not candidates: pay to pubkey, watch-only. For the wallets of their
    // own below: D (public keys only) and L (lockable). Last, in the tip block: LATE.
    const COutPoint a1{PayOutputs({{p2pkh(key_a), amount}}, true)->GetHash(), 0};
    const COutPoint a2{PayOutputs({{p2pkh(key_a), amount}}, true)->GetHash(), 0};
    const COutPoint b{PayOutputs({{p2pkh(key_b), amount}}, true)->GetHash(), 0};
    const COutPoint s1{PayOutputs({{p2pkh(key_s1), amount}}, true)->GetHash(), 0};
    const COutPoint s2{PayOutputs({{p2pkh(key_s2), amount}}, true)->GetHash(), 0};
    const COutPoint a_r1{MixOnce(s1, amount, p2pkh(key_a))};
    const COutPoint b_r1{MixOnce(s2, amount, p2pkh(key_b))};
    const COutPoint pay_to_pubkey{PayOutputs({{GetScriptForRawPubKey(key_c.GetPubKey()), amount}}, true)->GetHash(), 0};
    const COutPoint watched{PayOutputs({{p2pkh(key_watched), amount}}, true)->GetHash(), 0};
    const COutPoint d{PayOutputs({{p2pkh(key_d), amount}}, true)->GetHash(), 0};
    const COutPoint l{PayOutputs({{p2pkh(key_l), amount}}, true)->GetHash(), 0};
    const COutPoint late{PayOutputs({{p2pkh(key_late), amount}}, true)->GetHash(), 0};
    // In the mempool, own, no InstantSend lock yet: C1 and C2 of 10.0001, SMALL of 1.00001.
    const CTransactionRef c1_tx{PayOutputs({{p2pkh(key_c1), amount}}, false)};
    const CTransactionRef c2_tx{PayOutputs({{p2pkh(key_c2), amount}}, false)};
    const CTransactionRef small_tx{PayOutputs({{p2pkh(key_small), small_amount}}, false)};
    const COutPoint c1{c1_tx->GetHash(), 0}, c2{c2_tx->GetHash(), 0}, small{small_tx->GetHash(), 0};
    const std::set<COutPoint> round0{a1, a2, b, late}, round1{a_r1, b_r1};
    {
        const auto ready{ReadyToMix(*wallet)};
        for (const auto& [outpoint, name] : std::vector<std::pair<COutPoint, std::string>>{
                 {a1, "A, round 0"}, {a2, "A again, round 0"}, {b, "B, round 0"}, {late, "LATE, round 0"},
                 {a_r1, "A, round 1"}, {b_r1, "B, round 1"}, {pay_to_pubkey, "pay to pubkey"}, {watched, "watch-only"},
                 {c1, "C1 in the mempool"}, {c2, "C2 in the mempool"}, {small, "SMALL in the mempool"}}) {
            BOOST_REQUIRE_MESSAGE(ready.count(outpoint), "ready to mix by AvailableCoins: " + name);
        }
        BOOST_REQUIRE_EQUAL(wallet->GetRealOutpointCoinJoinRounds(a1), 0);
        BOOST_REQUIRE_EQUAL(wallet->GetRealOutpointCoinJoinRounds(a_r1), 1);
        BOOST_REQUIRE_EQUAL(wallet->GetRealOutpointCoinJoinRounds(b_r1), 1);
    }

    // The entry selector's choice, with the return value checked against the outcome and an entry's scripts (one round
    // count each) told apart.
    const auto inputs = [&](CWallet& w, CAmount budget) {
        std::vector<CTxDSIn> selected;
        const bool found{w.SelectTxDSInsByDenomination(bit, budget, selected)};
        BOOST_CHECK_EQUAL(found, !selected.empty());
        std::vector<COutPoint> outpoints;
        std::map<int, std::set<CScript>> scripts;
        for (const auto& in : selected) {
            outpoints.push_back(in.prevout);
            BOOST_CHECK_MESSAGE(scripts[in.nRounds].insert(in.prevPubKey).second, "an entry names each script once");
        }
        return outpoints;
    };
    const auto count = [](const std::vector<COutPoint>& v, const COutPoint& o) { return std::count(v.begin(), v.end(), o); };
    const auto count_of = [](const std::vector<COutPoint>& v, const std::set<COutPoint>& set) {
        return std::count_if(v.begin(), v.end(), [&](const COutPoint& o) { return set.count(o) > 0; });
    };
    const auto denominated_amounts = [](CWallet& w, CAmount budget) {
        std::set<CAmount> amounts;
        const bool enough{w.SelectDenominatedAmounts(budget, amounts)};
        return std::make_pair(enough, amounts);
    };

    // Any budget: only candidates; round 0 gives B, LATE and one of A's two coins, round 1 keeps its own A and B.
    for (int i = 0; i < 20; ++i) {
        const auto chosen{inputs(*wallet, MAX_MONEY)};
        BOOST_CHECK_MESSAGE(chosen.size() == 5, "every round count keeps its own scripts");
        for (const auto& outpoint : chosen) {
            BOOST_CHECK_MESSAGE(round0.count(outpoint) || round1.count(outpoint), "the entry selector takes only mixing candidates");
        }
        BOOST_CHECK_EQUAL(count(chosen, b) + count(chosen, late) + count(chosen, a_r1) + count(chosen, b_r1), 4);
        BOOST_CHECK_EQUAL(count(chosen, a1) + count(chosen, a2), 1);
    }
    // A budget of one coin, per round count: exactly one candidate of round 0 and one of round 1.
    for (int i = 0; i < 20; ++i) {
        const auto chosen{inputs(*wallet, amount)};
        BOOST_CHECK_MESSAGE(chosen.size() == 2 && count_of(chosen, round0) == 1 && count_of(chosen, round1) == 1,
                            "the budget is counted per round count");
    }
    BOOST_CHECK(denominated_amounts(*wallet, MAX_MONEY) == std::make_pair(true, std::set<CAmount>{amount}));

    // InstantSend on, and C1, C2 and SMALL locked: the mempool coins are candidates.
    CKey spork_key;
    spork_key.MakeNewKey(false);
    auto& sporkman{*m_node.sporkman};
    BOOST_REQUIRE(sporkman.SetSporkAddress(EncodeDestination(PKHash(spork_key.GetPubKey()))));
    BOOST_REQUIRE(sporkman.SetMinSporkKeys(1));
    BOOST_REQUIRE(sporkman.SetPrivKey(EncodeSecret(spork_key)));
    BOOST_REQUIRE(sporkman.UpdateSpork(*Assert(m_node.peerman.get()), SPORK_2_INSTANTSEND_ENABLED, 0));
    for (const CTransactionRef& tx : {c1_tx, c2_tx, small_tx}) {
        llmq::CInstantSendLock islock;
        islock.txid = tx->GetHash();
        for (const auto& in : tx->vin) islock.inputs.push_back(in.prevout);
        islock.cycleHash = WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        llmq::StoreInstantSendLockForTest(*m_node.llmq_ctx->isman, islock);
        BOOST_REQUIRE(m_node.llmq_ctx->isman->IsLocked(islock.txid));
    }
    {
        const auto chosen{inputs(*wallet, MAX_MONEY)};
        BOOST_CHECK_EQUAL(count(chosen, c1), 1);
        BOOST_CHECK_EQUAL(count(chosen, c2), 1);
    }
    BOOST_CHECK(denominated_amounts(*wallet, MAX_MONEY) == std::make_pair(true, std::set<CAmount>{amount, small_amount}));
    // A budget of one 10.0001: the larger amount comes first, and then SMALL no longer fits.
    BOOST_CHECK_MESSAGE(denominated_amounts(*wallet, amount) == std::make_pair(true, std::set<CAmount>{amount}),
                        "the amounts a new queue may be started for stay within the budget");

    // C2 evicted from the node's mempool, the wallet not told yet (it still has C2 in the mempool, locked): the node no
    // longer has the coin, so it is no candidate; C1 still is.
    {
        LOCK2(cs_main, m_node.mempool->cs);
        m_node.mempool->removeRecursive(*c2_tx, MemPoolRemovalReason::SIZELIMIT);
    }
    BOOST_REQUIRE(!m_node.mempool->exists(c2_tx->GetHash()));
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->GetWalletTx(c2_tx->GetHash())->InMempool()));
    BOOST_REQUIRE(m_node.llmq_ctx->isman->IsLocked(c2_tx->GetHash()));
    BOOST_REQUIRE(ReadyToMix(*wallet).count(c2));
    {
        const auto chosen{inputs(*wallet, MAX_MONEY)};
        BOOST_CHECK_MESSAGE(count(chosen, c2) == 0, "a coin the node no longer has is not a candidate");
        BOOST_CHECK_EQUAL(count(chosen, c1), 1);
    }

    // The 10.0001 candidates locked by the user: the 10.0001 coins left (pay to pubkey, watch-only, C2) take none of a
    // 10.0001 budget, which goes to the locked SMALL in the mempool.
    {
        LOCK(wallet->cs_wallet);
        for (const auto& outpoint : {a1, a2, b, late, a_r1, b_r1, c1}) BOOST_REQUIRE(wallet->LockCoin(outpoint));
    }
    BOOST_CHECK_MESSAGE(denominated_amounts(*wallet, amount) == std::make_pair(true, std::set<CAmount>{small_amount}),
                        "coins no entry can use take none of the budget");

    // InstantSend off: C1 (unlocked by the user again) is in the node's mempool, its lock ended, while the wallet's
    // cached answer still says locked.
    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->UnlockCoin(c1));
    }
    SetMockTime(GetTime() + 60);
    BOOST_REQUIRE(sporkman.UpdateSpork(*Assert(m_node.peerman.get()), SPORK_2_INSTANTSEND_ENABLED, 4070908800ULL));
    BOOST_REQUIRE(!m_node.llmq_ctx->isman->IsLocked(c1_tx->GetHash()));
    BOOST_REQUIRE(m_node.mempool->exists(c1_tx->GetHash()));
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->GetWalletTx(c1_tx->GetHash())->IsLockedByInstantSend()));
    BOOST_REQUIRE(ReadyToMix(*wallet).count(c1));
    BOOST_CHECK_MESSAGE(count(inputs(*wallet, MAX_MONEY), c1) == 0,
                        "a mempool coin whose InstantSend lock ended is not a candidate");

    // Nothing usable left: neither selector finds anything, so no queue is joined or started. Unlocking B brings
    // exactly B back.
    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->LockCoin(c1));
    }
    BOOST_CHECK(inputs(*wallet, MAX_MONEY).empty());
    BOOST_CHECK_MESSAGE(!denominated_amounts(*wallet, MAX_MONEY).first, "a new queue is not started for coins no entry can use");
    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->UnlockCoin(b));
    }
    BOOST_CHECK(inputs(*wallet, MAX_MONEY) == std::vector<COutPoint>{b});
    BOOST_CHECK(denominated_amounts(*wallet, MAX_MONEY) == std::make_pair(true, std::set<CAmount>{amount}));

    // B's spend in the node's mempool, the wallet not told yet (it still lists B): a final transaction with B would
    // conflict with it, so B is no candidate for either selector. With the spend evicted, B is back.
    CMutableTransaction spend_b;
    spend_b.vin.emplace_back(b);
    spend_b.vout.emplace_back(amount - 10000, p2pkh(key_c));
    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->SignTransaction(spend_b));
    }
    const CTransactionRef spend_b_tx{MakeTransactionRef(spend_b)};
    BOOST_REQUIRE(WITH_LOCK(cs_main, return m_node.chainman->ProcessTransaction(spend_b_tx).m_result_type) ==
                  MempoolAcceptResult::ResultType::VALID);
    BOOST_REQUIRE(ReadyToMix(*wallet).count(b));
    BOOST_CHECK_MESSAGE(inputs(*wallet, MAX_MONEY).empty(), "a coin spent in the node's mempool is not a candidate");
    BOOST_CHECK_MESSAGE(!denominated_amounts(*wallet, MAX_MONEY).first, "a coin spent in the node's mempool starts no queue");
    {
        LOCK2(cs_main, m_node.mempool->cs);
        m_node.mempool->removeRecursive(*spend_b_tx, MemPoolRemovalReason::SIZELIMIT);
    }
    BOOST_REQUIRE(!m_node.mempool->exists(spend_b_tx->GetHash()));
    BOOST_CHECK(inputs(*wallet, MAX_MONEY) == std::vector<COutPoint>{b});

    // A descriptor wallet without private keys: its public-key descriptor's coin D counts as spendable, yet cannot be
    // signed, so it is no candidate.
    auto public_only = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "cj4b1-public-only",
                                                 CreateMockWalletDatabase());
    public_only->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    public_only->SetWalletFlag(WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    {
        FlatSigningProvider provider;
        std::string error;
        std::unique_ptr<Descriptor> desc{Parse("pkh(" + HexStr(key_d.GetPubKey()) + ")", provider, error)};
        BOOST_REQUIRE_MESSAGE(desc, error);
        WalletDescriptor w_desc(std::move(desc), /*creation_time=*/0, /*range_start=*/0, /*range_end=*/0, /*next_index=*/0);
        LOCK(public_only->cs_wallet);
        BOOST_REQUIRE(public_only->AddWalletDescriptor(w_desc, provider, "", /*internal=*/false));
    }
    Rescan(*public_only);
    const auto public_ready{ReadyToMix(*public_only)};
    BOOST_REQUIRE(public_ready.count(d) && public_ready.at(d));
    BOOST_CHECK_MESSAGE(inputs(*public_only, MAX_MONEY).empty(), "a wallet without private keys offers no mixing input");
    BOOST_CHECK(!denominated_amounts(*public_only, MAX_MONEY).first);

    // A fully locked wallet offers nothing, also while its coin L is listed; unlocked for mixing only, it offers L. A
    // wallet of its own, on a database that encryption can rewrite (the fixture's mock database has no path).
    auto lockable = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "cj4b1-lockable",
                                              CreateDummyWalletDatabase());
    {
        LOCK(lockable->cs_wallet);
        lockable->SetupLegacyScriptPubKeyMan();
        BOOST_REQUIRE(lockable->GetLegacyScriptPubKeyMan()->AddKeyPubKey(key_l, key_l.GetPubKey()));
    }
    Rescan(*lockable);
    BOOST_REQUIRE(inputs(*lockable, MAX_MONEY) == std::vector<COutPoint>{l});
    BOOST_REQUIRE(lockable->EncryptWallet(SecureString{"cj4b1-passphrase"}));
    BOOST_REQUIRE(lockable->Lock());
    BOOST_REQUIRE(lockable->IsLocked(/*fForMixing=*/true));
    BOOST_REQUIRE(ReadyToMix(*lockable).count(l));
    BOOST_CHECK_MESSAGE(inputs(*lockable, MAX_MONEY).empty(), "a fully locked wallet offers no mixing input");
    BOOST_CHECK_MESSAGE(!denominated_amounts(*lockable, MAX_MONEY).first, "a fully locked wallet starts no queue");
    BOOST_REQUIRE(lockable->Unlock(SecureString{"cj4b1-passphrase"}, /*fForMixingOnly=*/true));
    BOOST_REQUIRE(!lockable->IsLocked(/*fForMixing=*/true));
    BOOST_CHECK(inputs(*lockable, MAX_MONEY) == std::vector<COutPoint>{l});
    BOOST_CHECK(denominated_amounts(*lockable, MAX_MONEY).first);

    // LATE's block disconnected, the wallet not told yet (it still counts LATE confirmed): the node holds LATE only in
    // its mempool, without a lock, so it is no candidate.
    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->UnlockCoin(late));
    }
    BOOST_REQUIRE(count(inputs(*wallet, MAX_MONEY), late) == 1);
    {
        BlockValidationState state;
        CBlockIndex* tip{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
        BOOST_REQUIRE(m_node.chainman->ActiveChainstate().InvalidateBlock(state, tip));
    }
    BOOST_REQUIRE(m_node.mempool->exists(late.hash));
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->GetWalletTx(late.hash)->GetDepthInMainChain()) > 0);
    BOOST_REQUIRE(ReadyToMix(*wallet).count(late));
    BOOST_CHECK_MESSAGE(inputs(*wallet, MAX_MONEY) == std::vector<COutPoint>{b},
                        "a coin the node holds unconfirmed and unlocked is not a candidate");
}

// CJ4-B1b: the ready step takes no more than the budget its session joined or started the queue with (at most what one
// session of its bit mixes, GetMaxPoolAmount(nDenom)), refuses a session without one, and an entry names a script once
// also when a range of round counts meets one script twice. A session of the fixture's wallet without a masternode:
// SendDenominate stops at the empty collateral after PrepareDenominate has locked the entry's inputs, so the wallet's
// locked coins show what the ready step took.
BOOST_FIXTURE_TEST_CASE(coinjoin_ready_step_keeps_session_budget, CTransactionBuilderTestSetup)
{
    // The process-wide CoinJoin switch is put back however the case ends.
    struct RestoreEnabled {
        const bool before{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreEnabled() { CCoinJoinClientOptions::SetEnabled(before); }
    } restore_enabled;
    CCoinJoinClientOptions::SetEnabled(true);
    const int bit{1 << 0};
    const CAmount amount{CoinJoin::DenominationToAmount(bit)}; // 10.0001

    // One session's most: v23.0.0's 90.0009 DFCN for the five old bits, nine coins of the amount for a DFCN-scale bit.
    for (int b = 0; b < 5; ++b) BOOST_CHECK_EQUAL(CoinJoin::GetMaxPoolAmount(1 << b), CoinJoin::GetMaxPoolAmount());
    for (int b = 5; b < 8; ++b) {
        BOOST_CHECK_EQUAL(CoinJoin::GetMaxPoolAmount(1 << b), 9 * CoinJoin::DenominationToAmount(1 << b));
    }

    // Twelve confirmed round-0 coins of 10.0001, each to a script of its own.
    std::map<COutPoint, CScript> coins;
    for (int i = 0; i < 12; ++i) {
        CKey key;
        key.MakeNewKey(true);
        {
            LOCK(wallet->cs_wallet);
            BOOST_REQUIRE(wallet->GetLegacyScriptPubKeyMan()->AddKeyPubKey(key, key.GetPubKey()));
        }
        const CScript script{GetScriptForDestination(PKHash(key.GetPubKey()))};
        coins.emplace(COutPoint{PayOutputs({{script, amount}}, true)->GetHash(), 0}, script);
    }
    const auto locked = [&]() { return WITH_LOCK(wallet->cs_wallet, return wallet->ListLockedCoins()); };
    BOOST_REQUIRE(locked().empty());

    BOOST_REQUIRE(m_node.cj_ctx->walletman->DoForClient(wallet->GetName(), [&](CCoinJoinClientManager& clientman) {
        CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, clientman, *m_node.dmnman, *m_node.mn_metaman,
                                       *m_node.mn_sync, *m_node.llmq_ctx->isman, m_node.cj_ctx->queueman,
                                       /*is_masternode=*/false);
        session.nSessionDenom = bit;

        // The ready step's selection, before its random skips: exactly three of the twelve coins for a budget of
        // three, each a fixture coin; v23.0.0's fixed 90.0009 DFCN selects nine.
        std::vector<CTxDSIn> selected;
        BOOST_CHECK(SelectDenominateForTest(session, 3 * amount, selected));
        BOOST_CHECK_MESSAGE(selected.size() == 3, "the ready step selects within the session's budget");
        for (const auto& in : selected) BOOST_CHECK(coins.count(in.prevout));
        BOOST_CHECK(locked().empty());

        // The ready step with a budget of three coins (each run: the inputs it locked, then unlocked again): never
        // more than three, each a candidate of this denomination, each script once. v23.0.0's fixed 90.0009 DFCN
        // would take up to nine of the twelve.
        for (int i = 0; i < 5; ++i) {
            BOOST_CHECK(!SubmitDenominateForTest(session, 3 * amount, *m_node.connman)); // stops at the empty collateral
            const auto taken{locked()};
            std::set<CScript> scripts;
            for (const auto& outpoint : taken) {
                BOOST_CHECK(coins.count(outpoint));
                if (coins.count(outpoint)) scripts.insert(coins.at(outpoint));
            }
            BOOST_CHECK_MESSAGE(!taken.empty() && taken.size() <= 3, "the ready step keeps the session's budget");
            BOOST_CHECK_EQUAL(scripts.size(), taken.size());
            session.UnlockCoins();
            BOOST_REQUIRE(locked().empty());
        }

        // A session without a budget takes nothing.
        BOOST_CHECK(!SubmitDenominateForTest(session, 0, *m_node.connman));
        BOOST_CHECK_MESSAGE(locked().empty(), "a session without a budget takes no input");

        // One script in two round counts (A's coin of round 0 and A's coin of round 1) with B's of round 0: over the
        // range 0-1 the entry takes A once and B, never A twice.
        const auto it{coins.begin()};
        const COutPoint a0{it->first}, a1{std::next(it)->first}, b0{std::next(it, 2)->first};
        const CScript script_a{it->second}, script_b{std::next(it, 2)->second};
        const std::vector<CTxDSIn> ins{CTxDSIn(CTxIn(a0), script_a, 0), CTxDSIn(CTxIn(a1), script_a, 1),
                                       CTxDSIn(CTxIn(b0), script_b, 0)};
        std::vector<std::pair<CTxDSIn, CTxOut>> pairs;
        BOOST_CHECK(PrepareDenominateForTest(session, 0, 1, ins, pairs));
        std::set<CScript> entry_scripts;
        for (const auto& [in, out] : pairs) entry_scripts.insert(in.prevPubKey);
        BOOST_CHECK_MESSAGE(pairs.size() == 2 && entry_scripts.size() == 2, "an entry names each script once");
        BOOST_CHECK(locked().empty());
    }));
}

// CJ4-B2a: the wallet recognises the DFCN-scale amounts (bits 5-7) from the binary's start. A DFCN-scale output counts
// its rounds on a branch of its own (0 unless its transaction is a real mix of its amount; exact, never cached), the old
// amounts keep v23.0.0's count, the mixing target's balance keeps the five old amounts while two new fields carry the
// DFCN-scale coins, and the client still starts no DFCN-scale queue. Every transaction here is valid and mined; the mixes
// spend own coins and coins of keys outside the wallet.
BOOST_FIXTURE_TEST_CASE(coinjoin_dfcn_scale_rounds_and_balances, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1); // fully mixed from 1 + GetRandomRounds() rounds on
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 5)};     // 100.001
    const CAmount old_amount{CoinJoin::DenominationToAmount(1 << 0)}; // 10.0001
    BOOST_REQUIRE_EQUAL(10 * old_amount, amount);
    const int acp{SIGHASH_ALL | SIGHASH_ANYONECANPAY};

    const auto new_key = [&](bool mine) {
        CKey key;
        key.MakeNewKey(true);
        if (mine) {
            LOCK(wallet->cs_wallet);
            BOOST_REQUIRE(wallet->GetLegacyScriptPubKeyMan()->AddKeyPubKey(key, key.GetPubKey()));
        }
        return key;
    };
    const auto p2pkh = [](const CKey& key) { return GetScriptForDestination(PKHash(key.GetPubKey())); };
    const auto out_of = [](const CTransactionRef& tx, const CScript& script) {
        for (uint32_t i = 0; i < tx->vout.size(); ++i) {
            if (tx->vout[i].scriptPubKey == script) return COutPoint{tx->GetHash(), i};
        }
        BOOST_FAIL("no output to the script");
        return COutPoint{};
    };
    const auto rounds = [&](const COutPoint& outpoint) { return wallet->GetRealOutpointCoinJoinRounds(outpoint); };
    struct In {
        COutPoint prevout;
        CTransactionRef prev_tx;
        CKey key;
        CScript redeem{}; // for a P2SH coin
    };
    // A confirmed coin of `value` to `key` (P2PKH, P2PK, or P2SH of `redeem`), paid from the wallet's ordinary funds. The
    // own DFCN-scale coins the test still holds for a later spend are locked while it pays, so the payment never takes
    // one of them, whatever its coin type (ONLY_NONDENOMINATED) leaves out.
    const auto coin = [&](const CKey& key, CAmount value, bool p2pk = false, const CScript& redeem = CScript()) {
        const CScript script{!redeem.empty() ? GetScriptForDestination(ScriptHash(redeem)) :
                             p2pk ? GetScriptForRawPubKey(key.GetPubKey()) : p2pkh(key)};
        std::vector<COutPoint> locked_now;
        {
            LOCK(wallet->cs_wallet);
            std::vector<COutput> available;
            wallet->AvailableCoins(available);
            for (const auto& out : available) {
                if (!CoinJoin::IsDfcnScaleDenomination(CoinJoin::AmountToDenomination(out.tx->tx->vout[out.i].nValue))) continue;
                const COutPoint outpoint{out.tx->GetHash(), static_cast<uint32_t>(out.i)};
                if (wallet->LockCoin(outpoint)) locked_now.push_back(outpoint);
            }
        }
        const CTransactionRef tx{PayOutputs({{script, value}}, true)};
        {
            LOCK(wallet->cs_wallet);
            for (const auto& outpoint : locked_now) BOOST_REQUIRE(wallet->UnlockCoin(outpoint));
        }
        return In{out_of(tx, script), tx, key, redeem};
    };
    // A mined, zero-fee spend of `ins` to `outs`, each input signed with its key and `hash_type`; inputs and outputs in
    // BIP69 order, or the outputs in reverse BIP69 order when `bip69` is false. A non-empty `own_prefix` goes before the
    // signature of every own input (valid in a block: the signatures do not cover scriptSigs). make_spend builds and
    // checks it, mine gives it to the wallet and mines it, spend does both.
    const auto make_spend = [&](std::vector<In> ins, std::vector<CTxOut> outs, bool bip69, int hash_type, const CScript& own_prefix = CScript()) {
        std::sort(ins.begin(), ins.end(), [](const In& a, const In& b) { return CompareInputBIP69()(CTxIn(a.prevout), CTxIn(b.prevout)); });
        std::sort(outs.begin(), outs.end(), CompareOutputBIP69());
        if (!bip69) std::reverse(outs.begin(), outs.end());
        CMutableTransaction mtx;
        for (const auto& in : ins) mtx.vin.emplace_back(in.prevout);
        mtx.vout = outs;
        for (size_t i = 0; i < ins.size(); ++i) {
            FillableSigningProvider provider;
            BOOST_REQUIRE(provider.AddKey(ins[i].key));
            if (!ins[i].redeem.empty()) BOOST_REQUIRE(provider.AddCScript(ins[i].redeem));
            BOOST_REQUIRE(SignSignature(provider, *ins[i].prev_tx, mtx, i, hash_type));
        }
        for (size_t i = 0; i < ins.size() && !own_prefix.empty(); ++i) {
            if (WITH_LOCK(wallet->cs_wallet, return wallet->IsMine(ins[i].prev_tx->vout[ins[i].prevout.n]) & ISMINE_SPENDABLE)) {
                mtx.vin[i].scriptSig.insert(mtx.vin[i].scriptSig.begin(), own_prefix.begin(), own_prefix.end());
            }
        }
        {
            // The block that will mine it is valid; if not, the reject reason says why.
            const CBlock block{CreateBlock({mtx}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()), m_node.chainman->ActiveChainstate())};
            LOCK(cs_main);
            BlockValidationState state;
            BOOST_REQUIRE_MESSAGE(TestBlockValidity(state, *Assert(m_node.llmq_ctx)->clhandler, *Assert(m_node.evodb), Params(),
                                                    m_node.chainman->ActiveChainstate(), block,
                                                    m_node.chainman->ActiveChain().Tip(), /*fCheckPOW=*/true,
                                                    /*fCheckMerkleRoot=*/true),
                                  "the spend's block is valid: " + state.ToString());
        }
        return mtx;
    };
    const auto mine = [&](const CMutableTransaction& mtx) {
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        {
            LOCK2(wallet->cs_wallet, cs_main);
            wallet->CommitTransaction(tx, {}, {});
        }
        Confirm(tx);
        return tx;
    };
    const auto spend = [&](std::vector<In> ins, std::vector<CTxOut> outs, bool bip69, int hash_type, const CScript& own_prefix = CScript()) {
        return mine(make_spend(std::move(ins), std::move(outs), bip69, hash_type, own_prefix));
    };
    // A real mix of one own coin and one foreign coin to a new own and a new foreign address.
    const auto mix_once = [&](const In& own, const CKey& own_to) {
        const In foreign{coin(new_key(false), amount)};
        const CTransactionRef tx{spend({own, foreign}, {CTxOut(amount, p2pkh(own_to)), CTxOut(amount, p2pkh(new_key(false)))}, true, acp)};
        return In{out_of(tx, p2pkh(own_to)), tx, own_to};
    };

    // An ordinary incoming DFCN-scale coin, paid by another party (no own input), reads 0 (v23.0.0 read -2: no
    // denomination) and is recognised.
    const CKey a_key{new_key(true)};
    const CTransactionRef a_tx{spend({coin(new_key(false), amount)}, {CTxOut(amount, p2pkh(a_key))}, true, SIGHASH_ALL)};
    const In a{out_of(a_tx, p2pkh(a_key)), a_tx, a_key};
    BOOST_CHECK_MESSAGE(rounds(a.prevout) == 0, "an ordinary incoming DFCN-scale coin reads 0");
    BOOST_CHECK(wallet->IsDenominated(a.prevout));

    // Real mixes: one round each, four in a row (fully mixed at 1 + GetRandomRounds() rounds).
    In chain{a};
    std::vector<CKey> chain_keys{a_key};
    for (int r = 1; r <= 4; ++r) {
        chain = mix_once(chain, new_key(true));
        chain_keys.push_back(chain.key);
        BOOST_CHECK_MESSAGE(rounds(chain.prevout) == r, "each real DFCN-scale mix counts one round more");
    }
    BOOST_REQUIRE_GE(4, 1 + CCoinJoinClientOptions::GetRandomRounds());
    BOOST_CHECK(wallet->IsFullyMixed(chain.prevout));

    // The mixing progress counts it. A wallet without private keys that knows the same history calls it fully mixed too, but
    // can mix no coin and takes it for ordinary funds: there it counts once, with those.
    {
        const auto progress{wallet->GetMixingProgress()};
        BOOST_CHECK_EQUAL(progress.m_dfcn_scale, amount);
        BOOST_CHECK_EQUAL(progress.m_dfcn_scale_mixed, amount);
        auto public_only = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "cj4b2-public-only", CreateMockWalletDatabase());
        public_only->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
        public_only->SetWalletFlag(WALLET_FLAG_DISABLE_PRIVATE_KEYS);
        for (const CKey& key : chain_keys) {
            FlatSigningProvider provider;
            std::string error;
            std::unique_ptr<Descriptor> desc{Parse("pkh(" + HexStr(key.GetPubKey()) + ")", provider, error)};
            BOOST_REQUIRE_MESSAGE(desc, error);
            WalletDescriptor w_desc(std::move(desc), /*creation_time=*/0, /*range_start=*/0, /*range_end=*/0, /*next_index=*/0);
            LOCK(public_only->cs_wallet);
            BOOST_REQUIRE(public_only->AddWalletDescriptor(w_desc, provider, "", /*internal=*/false));
        }
        Rescan(*public_only);
        BOOST_REQUIRE(public_only->IsFullyMixed(chain.prevout));
        BOOST_CHECK_EQUAL(public_only->GetAnonymizableBalance(/*fSkipDenominated=*/false, /*fSkipUnconfirmed=*/false), amount);
        BOOST_CHECK_EQUAL(public_only->GetMixingProgress().m_dfcn_scale, 0);
        BOOST_CHECK_EQUAL(public_only->GetMixingProgress().m_dfcn_scale_mixed, 0);
    }

    // Not a real mix, each 0: outputs out of BIP69 order; an output to an own input's script; an own P2PK input; an own
    // P2SH input in the client's scriptSig shape; an own input signed without ANYONECANPAY, also behind an extra push;
    // own debit unequal to own credit (two own inputs, one own output).
    std::vector<COutPoint> unmixed;
    {
        const In own{coin(new_key(true), amount)};
        const CKey to{new_key(true)};
        const auto tx{spend({own, coin(new_key(false), amount)}, {CTxOut(amount, p2pkh(to)), CTxOut(amount, p2pkh(new_key(false)))}, false, acp)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(to))) == 0, "outputs out of BIP69 order give 0");
        unmixed.push_back(out_of(tx, p2pkh(to)));
    }
    {
        const In own{coin(new_key(true), amount)};
        const auto tx{spend({own, coin(new_key(false), amount)}, {CTxOut(amount, p2pkh(own.key)), CTxOut(amount, p2pkh(new_key(false)))}, true, acp)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(own.key))) == 0, "an output to an own input's script gives 0");
        unmixed.push_back(out_of(tx, p2pkh(own.key)));
    }
    {
        const In own{coin(new_key(true), amount, /*p2pk=*/true)};
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->IsMine(own.prev_tx->vout[own.prevout.n]) & ISMINE_SPENDABLE));
        const CKey to{new_key(true)};
        const auto tx{spend({own, coin(new_key(false), amount)}, {CTxOut(amount, p2pkh(to)), CTxOut(amount, p2pkh(new_key(false)))}, true, acp)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(to))) == 0, "an own P2PK input gives 0");
        unmixed.push_back(out_of(tx, p2pkh(to)));
    }
    {
        // An own P2SH input in the client's two-push shape (<signature> <redeem script>, the redeem script a P2PK of an
        // own key): the P2PKH check, not the shape, gives 0 here.
        const CKey key{new_key(true)};
        const CScript redeem{GetScriptForRawPubKey(key.GetPubKey())};
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->GetLegacyScriptPubKeyMan()->AddCScript(redeem)));
        const In own{coin(key, amount, /*p2pk=*/false, redeem)};
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->IsMine(own.prev_tx->vout[own.prevout.n]) & ISMINE_SPENDABLE));
        const CKey to{new_key(true)};
        const auto tx{spend({own, coin(new_key(false), amount)}, {CTxOut(amount, p2pkh(to)), CTxOut(amount, p2pkh(new_key(false)))}, true, acp)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(to))) == 0, "an own P2SH input in the client's shape gives 0");
        unmixed.push_back(out_of(tx, p2pkh(to)));
    }
    {
        const In own{coin(new_key(true), amount)};
        const CKey to{new_key(true)};
        const auto tx{spend({own, coin(new_key(false), amount)}, {CTxOut(amount, p2pkh(to)), CTxOut(amount, p2pkh(new_key(false)))}, true, SIGHASH_ALL)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(to))) == 0, "an own input signed without ANYONECANPAY gives 0");
        unmixed.push_back(out_of(tx, p2pkh(to)));
    }
    {
        // The same, behind a push that ends in the ANYONECANPAY hash type: OP_CHECKSIG still reads the SIGHASH_ALL one.
        const In own{coin(new_key(true), amount)};
        const CKey to{new_key(true)};
        const CScript prefix{CScript() << std::vector<unsigned char>{0x01, SIGHASH_ALL | SIGHASH_ANYONECANPAY}};
        const auto tx{spend({own, coin(new_key(false), amount)}, {CTxOut(amount, p2pkh(to)), CTxOut(amount, p2pkh(new_key(false)))}, true, SIGHASH_ALL, prefix)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(to))) == 0, "an own SIGHASH_ALL input behind an extra push gives 0");
        unmixed.push_back(out_of(tx, p2pkh(to)));
    }
    {
        const CKey to{new_key(true)};
        const auto tx{spend({coin(new_key(true), amount), coin(new_key(true), amount), coin(new_key(false), amount)},
                            {CTxOut(amount, p2pkh(to)), CTxOut(amount, p2pkh(new_key(false))), CTxOut(amount, p2pkh(new_key(false)))}, true, acp)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(to))) == 0, "own debit unequal to own credit gives 0");
        unmixed.push_back(out_of(tx, p2pkh(to)));
    }

    // Old amounts keep v23.0.0's count: a zero-fee, all-old spend of an old coin counts one round (the control); an old
    // coin beside a DFCN-scale sibling reads 0; an old coin whose parent is a DFCN-scale mix output reads 0 (the parent
    // is no denomination to the old count), while the parent still reads its own count.
    const In old_coin{coin(new_key(true), old_amount)};
    const CKey old_to{new_key(true)};
    const COutPoint old_mixed{MixOnce(old_coin.prevout, old_amount, p2pkh(old_to))};
    BOOST_CHECK_EQUAL(rounds(old_mixed), 1);
    {
        const CKey to_old{new_key(true)}, to_new{new_key(true)};
        const auto tx{spend({coin(new_key(true), old_amount), coin(new_key(true), amount)}, {CTxOut(old_amount, p2pkh(to_old)), CTxOut(amount, p2pkh(to_new))}, true, SIGHASH_ALL)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(to_old))) == 0, "an old coin beside a DFCN-scale sibling reads 0");
        unmixed.push_back(out_of(tx, p2pkh(to_new)));
    }
    {
        const In parent{mix_once(coin(new_key(true), amount), new_key(true))};
        BOOST_REQUIRE_EQUAL(rounds(parent.prevout), 1);
        std::vector<CTxOut> outs;
        std::vector<CKey> keys;
        for (int i = 0; i < 10; ++i) {
            keys.push_back(new_key(true));
            outs.emplace_back(old_amount, p2pkh(keys.back()));
        }
        const auto tx{spend({parent}, outs, true, SIGHASH_ALL)};
        BOOST_CHECK_MESSAGE(rounds(out_of(tx, p2pkh(keys.front()))) == 0, "an old coin with a DFCN-scale parent reads 0");
        BOOST_CHECK_MESSAGE(rounds(parent.prevout) == 1, "the DFCN-scale parent keeps its own count");
    }

    // Balances: the target's figure keeps the five old amounts (here only the old mixed coin can be fully mixed: the
    // other old coins have 0 rounds); the fully mixed DFCN-scale coin and all unspent own DFCN-scale coins fill the two
    // DFCN-scale sums a caller asks GetBalance for. A transaction with a DFCN-scale output caches no mixed credit.
    {
        LOCK(wallet->cs_wallet);
        CAmount dfcn_mixed{-1}, dfcn_all{-1};
        const auto bal{wallet->GetBalance(0, true, false, nullptr, &dfcn_mixed, &dfcn_all)};
        const CAmount old_anonymized{wallet->IsFullyMixed(old_mixed) ? old_amount : 0};
        BOOST_CHECK_MESSAGE(bal.m_anonymized == old_anonymized, "the target's mixed balance keeps the five old amounts");
        BOOST_CHECK_EQUAL(wallet->GetBalance().m_anonymized, bal.m_anonymized); // asking for the DFCN-scale sums changes nothing else
        BOOST_CHECK_MESSAGE(dfcn_mixed == amount, "the fully mixed DFCN-scale coin is the DFCN-scale mixed balance");
        BOOST_CHECK_MESSAGE(dfcn_all == amount * CAmount(1 + unmixed.size()), "every unspent own DFCN-scale coin counts");
        BOOST_CHECK_MESSAGE(!wallet->GetWalletTx(chain.prevout.hash)->m_amounts[CWalletTx::ANON_CREDIT].m_cached[ISMINE_SPENDABLE],
                            "a transaction with a DFCN-scale output caches no mixed credit");
        BOOST_CHECK(wallet->GetWalletTx(old_mixed.hash)->m_amounts[CWalletTx::ANON_CREDIT].m_cached[ISMINE_SPENDABLE]);
    }

    // Coin types: a DFCN-scale coin is ready to mix or fully mixed by its rounds; the client still starts no queue of a
    // DFCN-scale bit (the amounts it may start one for are the old ones only).
    const auto ready{ReadyToMix(*wallet)};
    for (const auto& outpoint : unmixed) BOOST_CHECK_MESSAGE(ready.count(outpoint), "an unmixed DFCN-scale coin is ready to mix");
    BOOST_CHECK(!ready.count(chain.prevout));
    {
        std::vector<COutput> mixed;
        CCoinControl coin_control;
        coin_control.nCoinType = CoinType::ONLY_FULLY_MIXED;
        LOCK(wallet->cs_wallet);
        wallet->AvailableCoins(mixed, &coin_control);
        BOOST_CHECK_MESSAGE(std::any_of(mixed.begin(), mixed.end(), [&](const COutput& out) { return COutPoint{out.tx->GetHash(), static_cast<uint32_t>(out.i)} == chain.prevout; }),
                            "a fully mixed DFCN-scale coin is fully mixed for a mixed-only payment");
    }
    {
        // A real mixed-only payment of most of the coin: its input is the fully mixed DFCN-scale coin (no change; the
        // rest is its fee).
        std::vector<CRecipient> recipients{{p2pkh(new_key(false)), amount - 50000, false}};
        CTransactionRef tx;
        CAmount fee;
        int change_pos{-1};
        bilingual_str error;
        CCoinControl coin_control;
        coin_control.UseCoinJoin(true);
        coin_control.m_feerate = CFeeRate(1000);
        FeeCalculation fee_calc;
        const bool created{wallet->CreateTransaction(recipients, tx, fee, change_pos, error, coin_control, fee_calc)};
        BOOST_CHECK_MESSAGE(created && tx->vin.size() == 1 && tx->vin[0].prevout == chain.prevout && tx->vout.size() == 1 && fee == 50000,
                            "a mixed-only payment spends the fully mixed DFCN-scale coin: " + error.original);
    }
    {
        // The same coin paid with the fee subtracted from the amount. The recipient pays the fee the transaction needs,
        // and what the coin holds beyond the amount goes to the fee once, as it does without subtracting: the fee the
        // wallet reports, and holds against the ceiling, is the fee the transaction pays (its input less its output).
        BOOST_REQUIRE_EQUAL(wallet->m_default_max_tx_fee, COIN / 10);
        wallet->m_max_mixed_surplus = 0; // as with -maxtxfee, for this and what follows
        const auto pay = [&](CAmount rest, CTransactionRef& tx, CAmount& fee) {
            std::vector<CRecipient> recipients{{p2pkh(new_key(false)), amount - rest, /*fSubtractFeeFromAmount=*/true}};
            int change_pos{-1};
            bilingual_str error;
            CCoinControl coin_control;
            coin_control.UseCoinJoin(true);
            coin_control.m_feerate = CFeeRate(1000);
            FeeCalculation fee_calc;
            return wallet->CreateTransaction(recipients, tx, fee, change_pos, error, coin_control, fee_calc);
        };
        CAmount needed{0}; // the fee the transaction needs: the same whatever the rest, its size is the same
        for (const CAmount rest : {CAmount{0}, CAmount{4000000}, CAmount{6000000}}) { // nothing, 0.04 and 0.06 DFCN
            CTransactionRef tx;
            CAmount fee{0};
            const bool paid{pay(rest, tx, fee)};
            BOOST_CHECK_MESSAGE(paid, "a mixed-only payment with the fee subtracted from the amount");
            if (!paid) continue;
            BOOST_REQUIRE(tx->vin.size() == 1 && tx->vin[0].prevout == chain.prevout && tx->vout.size() == 1);
            BOOST_CHECK_MESSAGE(fee == amount - tx->vout[0].nValue, "the reported fee is the input less the output");
            BOOST_CHECK_MESSAGE(fee - rest > 0 && fee - rest < 1000, "the fee holds the rest of the coin once, beside the fee the transaction needs");
            if (rest == 0) needed = fee;
        }
        // At the ceiling and one duff above it: the fee held against the ceiling is the fee the transaction pays.
        const CAmount at_ceiling{wallet->m_default_max_tx_fee - needed};
        CTransactionRef tx;
        CAmount fee{0};
        BOOST_CHECK_MESSAGE(pay(at_ceiling, tx, fee) && fee == wallet->m_default_max_tx_fee && fee == amount - tx->vout[0].nValue,
                            "a payment whose fee is the ceiling is made, and pays the ceiling");
        CTransactionRef refused;
        BOOST_CHECK_MESSAGE(!pay(at_ceiling + 1, refused, fee), "one duff above the ceiling is refused");
    }
    {
        // Funding a transaction as a mixed-only payment when one of its inputs is not fully mixed: coin selection leaves
        // that input out, so the fee it works out is not the transaction's. The call is refused.
        const auto fund = [&](const COutPoint& given) {
            CMutableTransaction mtx;
            mtx.vin.emplace_back(given);
            mtx.vout.emplace_back(amount - 50000, p2pkh(new_key(false)));
            CAmount fee{0};
            int change_pos{-1};
            bilingual_str error;
            CCoinControl coin_control;
            coin_control.UseCoinJoin(true);
            coin_control.m_feerate = CFeeRate(1000);
            return wallet->FundTransaction(mtx, fee, change_pos, error, /*lockUnspents=*/false, {}, coin_control);
        };
        BOOST_CHECK_MESSAGE(fund(chain.prevout), "the fully mixed coin funds the payment it is an input of");
        BOOST_REQUIRE(!unmixed.empty());
        BOOST_CHECK_MESSAGE(!fund(*unmixed.begin()), "an input that is not fully mixed is refused, not left to the fee");
    }
    {
        // The old client never funds from a DFCN-scale candidate, mixed or not (CJ4-B2b): locking the fully mixed coin
        // leaves both anonymizable balances as they were, while the wallet's ordinary funds still count.
        const auto funding = [&] {
            return std::make_pair(wallet->GetAnonymizableBalance(/*fSkipDenominated=*/false),
                                  wallet->GetAnonymizableBalance(/*fSkipDenominated=*/true));
        };
        const auto with_coin{funding()};
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->LockCoin(chain.prevout)));
        const auto without_coin{funding()};
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->UnlockCoin(chain.prevout)));
        BOOST_CHECK(with_coin.second > 0);
        BOOST_CHECK_MESSAGE(with_coin == without_coin, "the old client does not fund from a fully mixed DFCN-scale candidate");
        // Nor is it DFCN-scale mixing work (CJ4-B2b2): locking it leaves the work as it was.
        const auto work_with{wallet->GetDfcnScaleMixingWork()};
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->LockCoin(chain.prevout)));
        const auto work_without{wallet->GetDfcnScaleMixingWork()};
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->UnlockCoin(chain.prevout)));
        BOOST_CHECK_MESSAGE(work_with == work_without, "a fully mixed DFCN-scale coin is no mixing work");
    }
    {
        std::vector<COutput> nondenominated;
        CCoinControl coin_control;
        coin_control.nCoinType = CoinType::ONLY_NONDENOMINATED;
        LOCK(wallet->cs_wallet);
        wallet->AvailableCoins(nondenominated, &coin_control);
        BOOST_CHECK(!nondenominated.empty()); // the wallet's ordinary funds
        BOOST_CHECK_MESSAGE(std::none_of(nondenominated.begin(), nondenominated.end(), [](const COutput& out) { return CoinJoin::IsDfcnScaleDenomination(CoinJoin::AmountToDenomination(out.tx->tx->vout[out.i].nValue)); }),
                            "coin type 3 leaves the DFCN-scale coins out");
    }
    std::set<CAmount> amounts;
    wallet->SelectDenominatedAmounts(MAX_MONEY, amounts);
    BOOST_CHECK_MESSAGE(!amounts.count(amount), "the client starts no DFCN-scale queue yet");

    // What the GUI reads: a mixed-only payment may spend the fully mixed DFCN-scale coin, and a DFCN-scale mix shows as a
    // mixing transaction.
    {
        const auto gui_wallet{interfaces::MakeWallet(wallet)};
        CCoinControl coin_control;
        coin_control.UseCoinJoin(true);
        const auto bal{WITH_LOCK(wallet->cs_wallet, return wallet->GetBalance(0, coin_control.m_avoid_address_reuse, false, &coin_control))};
        BOOST_CHECK_MESSAGE(gui_wallet->getAvailableBalance(coin_control) == bal.m_anonymized + amount,
                            "a mixed-only payment can spend the fully mixed DFCN-scale coin");
        // A coin the user locked stays in the mixed balance, but a payment cannot spend it, so it is not available.
        std::vector<COutput> mixed;
        WITH_LOCK(wallet->cs_wallet, wallet->AvailableCoins(mixed, &coin_control));
        BOOST_REQUIRE(!mixed.empty());
        CAmount left{gui_wallet->getAvailableBalance(coin_control)};
        for (const auto& coin : mixed) {
            const COutPoint outpoint{coin.tx->GetHash(), static_cast<uint32_t>(coin.i)};
            WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(outpoint));
            left -= coin.tx->tx->vout[coin.i].nValue;
            BOOST_CHECK_EQUAL(gui_wallet->getAvailableBalance(coin_control), left);
        }
        BOOST_CHECK_EQUAL(left, 0);
        CAmount dfcn_locked{0};
        const auto bal_locked{WITH_LOCK(wallet->cs_wallet, return wallet->GetBalance(0, coin_control.m_avoid_address_reuse, false, &coin_control, &dfcn_locked))};
        BOOST_CHECK_EQUAL(bal_locked.m_anonymized + dfcn_locked, bal.m_anonymized + amount);
        const interfaces::WalletBalances shown{gui_wallet->getBalances()};
        BOOST_CHECK_EQUAL(shown.anonymized_balance + shown.dfcn_scale_anonymized_balance, bal.m_anonymized + amount);
        WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
        BOOST_CHECK_EQUAL(gui_wallet->getAvailableBalance(coin_control), bal.m_anonymized + amount);
        // Turned off with the CoinJoin Send page still open: nothing is offered; turned on again, all of it.
        CCoinJoinClientOptions::SetEnabled(false);
        const CAmount turned_off{gui_wallet->getAvailableBalance(coin_control)};
        CCoinJoinClientOptions::SetEnabled(true);
        BOOST_CHECK_EQUAL(turned_off, 0);
        BOOST_CHECK_EQUAL(gui_wallet->getAvailableBalance(coin_control), bal.m_anonymized + amount);
        BOOST_CHECK_MESSAGE(gui_wallet->getWalletTx(chain.prevout.hash).is_denominate, "a DFCN-scale mix shows as a mixing transaction");
        // The balances the GUI shows (QT-CJ4): the fully mixed DFCN-scale coin in a field of its own, from the same
        // walk as the old mixed balance, which keeps the five old amounts; a change of that field alone is a change.
        CAmount dfcn_mixed{-1};
        const auto all{WITH_LOCK(wallet->cs_wallet, return wallet->GetBalance(0, true, false, nullptr, &dfcn_mixed))};
        const interfaces::WalletBalances balances{gui_wallet->getBalances()};
        BOOST_CHECK_EQUAL(dfcn_mixed, amount);
        BOOST_CHECK_EQUAL(balances.dfcn_scale_anonymized_balance, dfcn_mixed);
        BOOST_CHECK_EQUAL(balances.anonymized_balance, all.m_anonymized);
        interfaces::WalletBalances without_dfcn{balances};
        without_dfcn.dfcn_scale_anonymized_balance = 0;
        BOOST_CHECK(balances.balanceChanged(without_dfcn));
        // All CoinJoin coins, those too that are not mixed yet: what shows the CoinJoin card after a restart.
        CAmount dfcn_all{-1};
        WITH_LOCK(wallet->cs_wallet, return wallet->GetBalance(0, true, false, nullptr, nullptr, &dfcn_all));
        BOOST_CHECK_EQUAL(balances.denominated_balance, all.m_denominated_trusted + all.m_denominated_untrusted_pending);
        BOOST_CHECK_EQUAL(balances.dfcn_scale_denominated_balance, dfcn_all);
        BOOST_CHECK(dfcn_all >= amount);
        interfaces::WalletBalances other_coins{balances};
        ++other_coins.denominated_balance;
        other_coins.dfcn_scale_denominated_balance -= amount;
        BOOST_CHECK(!balances.balanceChanged(other_coins)); // these alone are no change of the balance
    }

    // Generated coins: an own DFCN-scale coinbase output counts only once mature, as the old denominated balance holds
    // generated coins (the salt guards read both).
    {
        const auto dfcn_denominated = [&] {
            CAmount all{-1};
            wallet->GetBalance(0, true, false, nullptr, nullptr, &all);
            return all;
        };
        const auto tell_wallet = [&] {
            LOCK2(wallet->cs_wallet, cs_main);
            wallet->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        };
        const CAmount before{dfcn_denominated()};
        const CScript miner{GetScriptForRawPubKey(coinbaseKey.GetPubKey())};
        CBlock block{CreateBlock({}, miner, m_node.chainman->ActiveChainstate())};
        CMutableTransaction coinbase{*block.vtx[0]};
        const auto miner_out{std::find_if(coinbase.vout.begin(), coinbase.vout.end(), [&](const CTxOut& out) { return out.scriptPubKey == miner; })};
        BOOST_REQUIRE(miner_out != coinbase.vout.end() && miner_out->nValue > amount);
        miner_out->nValue -= amount;
        coinbase.vout.emplace_back(amount, p2pkh(new_key(true)));
        block.vtx[0] = MakeTransactionRef(coinbase);
        block.hashMerkleRoot = BlockMerkleRoot(block);
        while (!CheckProofOfWork(block.GetHash(), block.nBits, Params().GetConsensus())) ++block.nNonce;
        BOOST_REQUIRE(Assert(m_node.chainman)->ProcessNewBlock(Params(), std::make_shared<const CBlock>(block), true, nullptr));
        const int height{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height())};
        BOOST_REQUIRE(WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip()->GetBlockHash()) == block.GetHash());
        wallet->blockConnected(block, height);
        tell_wallet();
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->GetWalletTx(block.vtx[0]->GetHash()) != nullptr));
        BOOST_CHECK_MESSAGE(dfcn_denominated() == before, "an immature generated DFCN-scale coin does not count");
        for (int i = 0; i < COINBASE_MATURITY; ++i) CreateAndProcessBlock({}, miner);
        tell_wallet();
        BOOST_CHECK_MESSAGE(dfcn_denominated() == before + amount, "a mature generated DFCN-scale coin counts");
    }

    // A DFCN-scale output asked about before the wallet knows its transaction (the old code keeps -1 for it) reads its
    // own count once the wallet learns the transaction.
    {
        const In own{mix_once(coin(new_key(true), amount), new_key(true))}; // one round
        const CKey to{new_key(true)};
        const CMutableTransaction mtx{make_spend({own, coin(new_key(false), amount)}, {CTxOut(amount, p2pkh(to)), CTxOut(amount, p2pkh(new_key(false)))}, true, acp)};
        const CTransactionRef preview{MakeTransactionRef(mtx)};
        const COutPoint later{out_of(preview, p2pkh(to))};
        BOOST_REQUIRE_EQUAL(rounds(later), -1);
        mine(mtx);
        BOOST_CHECK_MESSAGE(rounds(later) == 2, "a DFCN-scale output asked about before its transaction was known reads its count");
    }

    // The old amounts keep v23.0.0's query order, on which their round cache depends: a zero-fee own spend of 20.0002 to
    // two 10.0001 coins, the first spent on through eighteen zero-fee old spends. Coin type 2, held to the first spend's
    // depth, asks the spent coin's rounds before skipping it, as v23.0.0 does, and caches 0, so the chain's end reads 18;
    // asked first, the end would read 19, the depth guard answering for the first spend's ordinary input.
    {
        const In twenty{coin(new_key(true), 2 * old_amount)};
        const CKey key_a{new_key(true)}, key_b{new_key(true)};
        const CTransactionRef split{spend({twenty}, {CTxOut(old_amount, p2pkh(key_a)), CTxOut(old_amount, p2pkh(key_b))}, true, SIGHASH_ALL)};
        In link{out_of(split, p2pkh(key_a)), split, key_a};
        for (int i = 0; i < 18; ++i) {
            const CKey next{new_key(true)};
            const CTransactionRef tx{spend({link}, {CTxOut(old_amount, p2pkh(next))}, true, SIGHASH_ALL)};
            link = In{out_of(tx, p2pkh(next)), tx, next};
        }
        BOOST_REQUIRE_EQUAL(MAX_COINJOIN_ROUNDS + CCoinJoinClientOptions::GetRandomRounds(), 19);
        {
            std::vector<COutput> ready;
            CCoinControl coin_control;
            coin_control.nCoinType = CoinType::ONLY_READY_TO_MIX;
            LOCK(wallet->cs_wallet);
            coin_control.m_min_depth = coin_control.m_max_depth = wallet->GetWalletTx(split->GetHash())->GetDepthInMainChain();
            wallet->AvailableCoins(ready, &coin_control);
        }
        BOOST_CHECK_MESSAGE(rounds(link.prevout) == 18, "the old amounts' round count follows v23.0.0's query order");
        // setcoinjoinrounds changes what counts as mixed, not how many rounds a coin has behind it
        const int rounds_before{CCoinJoinClientOptions::GetRounds()};
        SetRoundsByRpc(MAX_COINJOIN_ROUNDS);
        CCoinJoinClientOptions::SetRounds(rounds_before);
        const bool count_kept{rounds(link.prevout) == 18};
        BOOST_CHECK(count_kept);
    }

    // Coin types 1 and 2 walk and limit every other coin as v23.0.0 does, and the DFCN-scale coins join after the walk
    // under the same limits. One transaction, alone at its depth, pays two DFCN-scale coins and then two 10.0001 coins,
    // in that fixed output order: a count limit of three, or a sum limit one duff above the two old coins, lists both
    // old coins and the first DFCN-scale coin only (inline, the walk would meet the DFCN-scale coins first; without the
    // limits after the walk, both DFCN-scale coins would join).
    {
        const CKey d1{new_key(true)}, d2{new_key(true)}, o1{new_key(true)}, o2{new_key(true)};
        const In funds{coin(new_key(true), 2 * amount + 2 * old_amount)};
        const CTransactionRef four{spend({funds}, {CTxOut(amount, p2pkh(d1)), CTxOut(amount, p2pkh(d2)), CTxOut(old_amount, p2pkh(o1)), CTxOut(old_amount, p2pkh(o2))},
                                         /*bip69=*/false, SIGHASH_ALL)}; // reverse BIP69: the large amounts first
        BOOST_REQUIRE(four->vout[0].nValue == amount && four->vout[1].nValue == amount && four->vout[2].nValue == old_amount && four->vout[3].nValue == old_amount);
        const auto list = [&](CAmount min_sum, uint64_t max_count) {
            LOCK(wallet->cs_wallet);
            std::vector<COutput> coins;
            CCoinControl coin_control;
            coin_control.nCoinType = CoinType::ONLY_READY_TO_MIX;
            coin_control.m_min_depth = coin_control.m_max_depth = wallet->GetWalletTx(four->GetHash())->GetDepthInMainChain();
            wallet->AvailableCoins(coins, &coin_control, 1, MAX_MONEY, min_sum, max_count);
            std::vector<int> ret;
            for (const auto& out : coins) {
                BOOST_REQUIRE(out.tx->GetHash() == four->GetHash());
                ret.push_back(out.i);
            }
            std::sort(ret.begin(), ret.end());
            return ret;
        };
        BOOST_REQUIRE(list(MAX_MONEY, 0) == std::vector<int>({0, 1, 2, 3}));
        const std::vector<int> expected{0, 2, 3};
        BOOST_CHECK_MESSAGE(list(MAX_MONEY, 3) == expected, "a count limit meets the old coins first and stops at the first DFCN-scale coin");
        BOOST_CHECK_MESSAGE(list(2 * old_amount + 1, 0) == expected, "a sum limit meets the old coins first and stops at the first DFCN-scale coin");
    }

    // The fee ceiling of a mixed-only payment on the multi-coin path (the note's one hundred 10 000.1 coins paying
    // 1 000 000 DFCN, scaled to the fixture's funds): two fully mixed DFCN-scale coins, each smaller than the payment,
    // cover all but 0.101 DFCN of it, which without change would be the fee. Refused at the ceiling of 0.1 DFCN that holds
    // for all of the fee here; with the ceiling raised, the same payment takes two DFCN-scale coins and leaves exactly that fee.
    {
        In second{coin(new_key(true), amount)};
        for (int r = 1; r <= 4; ++r) second = mix_once(second, new_key(true));
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->IsFullyMixed(second.prevout)));
        BOOST_REQUIRE_EQUAL(wallet->m_default_max_tx_fee, COIN / 10);
        CAmount target{2 * amount - 10100000};
        CCoinControl coin_control;
        coin_control.UseCoinJoin(true);
        coin_control.m_feerate = CFeeRate(1000);
        bilingual_str error;
        const auto pay = [&](CTransactionRef& tx, CAmount& fee) {
            tx.reset(); // one that is refused for its fee is left there, and CreateTransaction takes none that is set
            std::vector<CRecipient> recipients{{p2pkh(new_key(false)), target, false}};
            int change_pos{-1};
            FeeCalculation fee_calc;
            return wallet->CreateTransaction(recipients, tx, fee, change_pos, error, coin_control, fee_calc);
        };
        CTransactionRef tx;
        CAmount fee{0};
        BOOST_CHECK_MESSAGE(!pay(tx, fee), "a mixed-only payment above the fee ceiling is refused");
        // The message says why: the mixed coins are enough, but none fit. Before the change it said that there are too few and advised to mix more.
        const std::string do_not_fit{"Mixed coins are spent whole and without change. The wallet found none that pay this amount with a fee of at most 0.10 DFCN. Please try another amount."};
        BOOST_CHECK_EQUAL(error.original.substr(0, do_not_fit.size()), do_not_fit);
        // A coin that the user picked is spent without a search, and the message names the limit, as before.
        const std::string over_limit{"Fee exceeds maximum configured by user (e.g. -maxtxfee, maxfeerate)"};
        coin_control.Select(chain.prevout);
        target = amount - COIN;
        BOOST_CHECK(!pay(tx, fee));
        BOOST_CHECK_EQUAL(error.original, over_limit);
        coin_control.UnSelectAll();
        // Where the network alone asks for more than the limit, here 0.11 for one coin that holds 0.05 more, the limit is the reason.
        coin_control.m_feerate = CFeeRate(60000000);
        target = amount - COIN / 20;
        BOOST_CHECK(!pay(tx, fee));
        BOOST_CHECK_EQUAL(error.original, over_limit);
        coin_control.m_feerate = CFeeRate(1000);
        // With too few it says so, as before.
        target = 1000 * amount;
        BOOST_CHECK(!pay(tx, fee));
        const std::string too_few{"Unable to locate enough mixed funds for this transaction. CoinJoin uses exact denominated amounts to send funds, you might simply need to mix some more coins."};
        BOOST_CHECK_EQUAL(error.original.substr(0, too_few.size()), too_few);
        target = 2 * amount - 10100000;
        wallet->m_default_max_tx_fee = COIN;
        const bool paid{pay(tx, fee)};
        wallet->m_default_max_tx_fee = COIN / 10;
        BOOST_REQUIRE_MESSAGE(paid, "the same payment under a raised ceiling");
        BOOST_CHECK_EQUAL(tx->vin.size(), 2U);
        BOOST_CHECK_EQUAL(tx->vout.size(), 1U);
        BOOST_CHECK_EQUAL(fee, 10100000);
        LOCK(wallet->cs_wallet);
        for (const auto& in : tx->vin) {
            BOOST_CHECK(wallet->GetWalletTx(in.prevout.hash)->tx->vout[in.prevout.n].nValue == amount && wallet->IsFullyMixed(in.prevout));
        }
    }

    // CJ4-B2b2: the DFCN-scale selector keeps the budget per round count, with each coin's own count: a 0-round and a
    // 1-round coin of one amount, neither fully mixed (16 rounds wanted here), every other coin locked; a budget of one
    // coin returns both, each with its count. A common budget, or every DFCN-scale coin read as round 0, returns one.
    {
        CCoinJoinClientOptions::SetRounds(16);
        const In zero{coin(new_key(true), amount)};
        const In one{mix_once(coin(new_key(true), amount), new_key(true))};
        BOOST_REQUIRE(rounds(zero.prevout) == 0 && rounds(one.prevout) == 1);
        LockAllBut({zero.prevout, one.prevout});
        std::vector<CTxDSIn> selected;
        BOOST_CHECK(wallet->SelectTxDSInsByDenomination(1 << 5, amount, selected));
        std::map<COutPoint, int> by_outpoint;
        for (const auto& in : selected) by_outpoint.emplace(in.prevout, in.nRounds);
        BOOST_CHECK_MESSAGE(by_outpoint == (std::map<COutPoint, int>{{zero.prevout, 0}, {one.prevout, 1}}),
                            "the DFCN-scale selector keeps the budget per round count");
        WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
        CCoinJoinClientOptions::SetRounds(1);
    }

    // F04: the round count's memo has one entry per transaction and budget, whichever output of the transaction is asked,
    // and a caller that asks about many coins under one lock shares one memo among them, each coin with the answer it
    // gets alone.
    {
        // Two own coins, one with a round behind it and one with none, mixed with a foreign coin: both own outputs read the
        // fewest rounds among the own inputs plus one, and the second one asked adds nothing to the caller's memo.
        const In one_round{mix_once(coin(new_key(true), amount), new_key(true))};
        const In no_round{coin(new_key(true), amount)};
        const CKey to_a{new_key(true)}, to_b{new_key(true)};
        const CTransactionRef joint{spend({one_round, no_round, coin(new_key(false), amount)},
                                          {CTxOut(amount, p2pkh(to_a)), CTxOut(amount, p2pkh(to_b)), CTxOut(amount, p2pkh(new_key(false)))}, true, acp)};
        const COutPoint out_a{out_of(joint, p2pkh(to_a))}, out_b{out_of(joint, p2pkh(to_b))};
        BOOST_CHECK_MESSAGE(rounds(out_a) == 1 && rounds(out_b) == 1, "a mix's own outputs read the fewest rounds among its own inputs plus one");
        {
            LOCK(wallet->cs_wallet);
            DfcnScaleRoundsMemo memo;
            BOOST_CHECK_EQUAL(wallet->GetRealOutpointCoinJoinRounds(out_a, 0, &memo), 1);
            const size_t walked{memo.size()};
            BOOST_CHECK_MESSAGE(walked > 0, "the caller's memo holds the walk");
            BOOST_CHECK_EQUAL(wallet->GetRealOutpointCoinJoinRounds(out_b, 0, &memo), 1);
            BOOST_CHECK_MESSAGE(memo.size() == walked, "a transaction's second output adds nothing to the walk");
        }

        // Twenty real mixes in a row (the other party's coin is carried along): the count stops at the cap of 19, and one
        // memo shared by the last coin and its parent, which the last coin's walk reaches with a smaller budget, gives the
        // parent the answer it gets alone.
        In own{coin(new_key(true), amount)}, other{coin(new_key(false), amount)};
        std::vector<COutPoint> line;
        for (int r = 1; r <= 20; ++r) {
            const CKey own_to{new_key(true)}, other_to{new_key(false)};
            const CTransactionRef tx{spend({own, other}, {CTxOut(amount, p2pkh(own_to)), CTxOut(amount, p2pkh(other_to))}, true, acp)};
            own = In{out_of(tx, p2pkh(own_to)), tx, own_to};
            other = In{out_of(tx, p2pkh(other_to)), tx, other_to};
            line.push_back(own.prevout);
        }
        BOOST_REQUIRE_EQUAL(MAX_COINJOIN_ROUNDS + CCoinJoinClientOptions::GetRandomRounds(), 19);
        BOOST_CHECK_MESSAGE(rounds(line[17]) == 18 && rounds(line[18]) == 19 && rounds(line[19]) == 19, "the count stops at the cap");
        {
            LOCK(wallet->cs_wallet);
            DfcnScaleRoundsMemo memo;
            BOOST_CHECK_EQUAL(wallet->GetRealOutpointCoinJoinRounds(line[19], 0, &memo), 19);
            BOOST_CHECK_MESSAGE(wallet->GetRealOutpointCoinJoinRounds(line[18], 0, &memo) == 19,
                                "a walk shared with a deeper coin keeps each budget's answer apart");
        }

        // The balance's and the list's one walk: the fully mixed DFCN-scale coins are those each coin's own count names.
        {
            LOCK(wallet->cs_wallet);
            std::vector<COutput> all, listed;
            wallet->AvailableCoins(all);
            std::set<COutPoint> expected, got;
            CAmount expected_sum{0};
            for (const auto& out : all) {
                const CAmount value{out.tx->tx->vout[out.i].nValue};
                const COutPoint outpoint{out.tx->GetHash(), static_cast<uint32_t>(out.i)};
                if (!out.fSpendable || !CoinJoin::IsDfcnScaleDenomination(CoinJoin::AmountToDenomination(value)) || !wallet->IsFullyMixed(outpoint)) continue;
                expected.insert(outpoint);
                expected_sum += value;
            }
            BOOST_REQUIRE(expected.count(line[19]) && expected.count(chain.prevout) && expected.size() >= 3);
            CCoinControl coin_control;
            coin_control.nCoinType = CoinType::ONLY_FULLY_MIXED;
            coin_control.m_dfcn_scale_only = true;
            wallet->AvailableCoins(listed, &coin_control);
            for (const auto& out : listed) {
                if (out.fSpendable) got.emplace(out.tx->GetHash(), static_cast<uint32_t>(out.i));
            }
            CAmount dfcn_mixed{-1};
            wallet->GetBalance(0, true, false, nullptr, &dfcn_mixed);
            BOOST_CHECK_MESSAGE(got == expected && dfcn_mixed == expected_sum, "one walk for all coins gives each coin the answer it gets alone");
        }

        // The work itself, counted in the transactions a walk examines. The two deepest own coins and a foreign coin mixed
        // once more: two fully mixed sibling outputs with one history. Asked one by one, each walks that history. Preset
        // for a mixed-only payment that may take other inputs too (as FundTransaction asks), SelectCoins walks it once for
        // both. And a balance examines as much the second time as the first: nothing of a walk is kept between queries.
        const CKey to_c{new_key(true)}, to_d{new_key(true)};
        const CTransactionRef deep{spend({chain, own, coin(new_key(false), amount)},
                                         {CTxOut(amount, p2pkh(to_c)), CTxOut(amount, p2pkh(to_d)), CTxOut(amount, p2pkh(new_key(false)))}, true, acp)};
        const COutPoint sib_a{out_of(deep, p2pkh(to_c))}, sib_b{out_of(deep, p2pkh(to_d))};
        LOCK(wallet->cs_wallet);
        uint64_t mark{DfcnScaleRoundsExaminedForTest()};
        const auto examined = [&mark] { // the transactions examined since the last call
            const uint64_t now{DfcnScaleRoundsExaminedForTest()}, since{now - mark};
            mark = now;
            return since;
        };
        BOOST_REQUIRE(wallet->IsFullyMixed(sib_a));
        const uint64_t alone{examined()};
        BOOST_REQUIRE(alone > 1);
        BOOST_REQUIRE(wallet->IsFullyMixed(sib_b));
        BOOST_CHECK_EQUAL(examined(), alone);
        CCoinControl preset;
        preset.UseCoinJoin(true);
        preset.fAllowOtherInputs = true;
        preset.Select(sib_a);
        preset.Select(sib_b);
        std::set<CInputCoin> selected;
        CAmount selected_value{0};
        CoinSelectionParams selection_params;
        bool bnb_used{false};
        const bool selected_ok{wallet->SelectCoins({}, amount, selected, selected_value, preset, selection_params, bnb_used)};
        const uint64_t for_presets{examined()};
        BOOST_CHECK(selected_ok && selected.size() == 2 && selected_value == 2 * amount);
        BOOST_CHECK_MESSAGE(for_presets == alone, "the preset coins' common history is walked once");
        CAmount sum_first{-1}, sum_again{-2};
        wallet->GetBalance(0, true, false, nullptr, &sum_first);
        const uint64_t first{examined()};
        wallet->GetBalance(0, true, false, nullptr, &sum_again);
        const uint64_t again{examined()};
        BOOST_CHECK_MESSAGE(first > 0 && again == first && sum_again == sum_first, "nothing of a walk is kept for the next query");
    }

    // With CoinJoin disabled the DFCN-scale sums are zero, as GetBalance's mixing fields are (the salt guards read both).
    CCoinJoinClientOptions::SetEnabled(false);
    {
        CAmount dfcn_mixed{-1}, dfcn_all{-1};
        wallet->GetBalance(0, true, false, nullptr, &dfcn_mixed, &dfcn_all);
        BOOST_CHECK_MESSAGE(dfcn_mixed == 0 && dfcn_all == 0, "with CoinJoin disabled the balance has no DFCN-scale coins");
    }
}

// CJ4-B2b1: the old client never funds from a DFCN-scale candidate (a P2PKH output of exactly a DFCN-scale amount whose
// key the wallet holds). The tally keeps a candidate out of what its group may spend and in the group's rank, the total
// v23.0.0 computes: the spendable coins and the balances are v23.0.0's for the wallet without its candidates (the
// control locks them), the rank is v23.0.0's for the wallet with them, each under v23.0.0's cut of 400 coins per address.
BOOST_FIXTURE_TEST_CASE(coinjoin_tally_leaves_dfcn_scale_candidates_out, CTransactionBuilderTestSetup)
{
    struct RestoreEnabled {
        const bool before{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreEnabled() { CCoinJoinClientOptions::SetEnabled(before); }
    } restore_enabled;
    CCoinJoinClientOptions::SetEnabled(true);
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 5)}; // 100.001
    const auto p2pkh = [](const CKey& key) { return GetScriptForDestination(PKHash(key.GetPubKey())); };
    const auto groups = [&](bool anonymizable) {
        std::map<CTxDestination, CompactTallyItem> ret;
        for (const auto& item : wallet->SelectCoinsGroupedByAddresses(/*fSkipDenominated=*/false, anonymizable,
                                                                      /*fSkipUnconfirmed=*/true,
                                                                      anonymizable ? -1 : 400)) {
            ret.emplace(item.txdest, item);
        }
        return ret;
    };
    const auto members = [](const CompactTallyItem& item) {
        std::set<COutPoint> ret;
        for (const auto& coin : item.vecInputCoins) ret.insert(coin.outpoint);
        return ret;
    };

    // A: a candidate and 3 DFCN; B: a candidate alone; C: a P2PK 100.001 (no candidate, r13/R8) and 2 DFCN.
    const CKey a{NewWalletKey()}, b{NewWalletKey()}, c{NewWalletKey()};
    const CScript p2pk_c_script{GetScriptForRawPubKey(c.GetPubKey())};
    const CTransactionRef pay{PayOutputs({{p2pkh(a), amount}, {p2pkh(a), 3 * COIN}, {p2pkh(b), amount},
                                          {p2pk_c_script, amount}, {p2pkh(c), 2 * COIN}}, true)};
    const COutPoint cand_a{OutputOf(pay, p2pkh(a), amount)}, ord_a{OutputOf(pay, p2pkh(a), 3 * COIN)},
        cand_b{OutputOf(pay, p2pkh(b), amount)}, p2pk_c{OutputOf(pay, p2pk_c_script, amount)},
        ord_c{OutputOf(pay, p2pkh(c), 2 * COIN)};
    const CTxDestination dest_a{PKHash(a.GetPubKey())}, dest_b{PKHash(b.GetPubKey())}, dest_c{PKHash(c.GetPubKey())};
    const auto balances = [&] {
        return std::make_pair(wallet->GetAnonymizableBalance(/*fSkipDenominated=*/false),
                              wallet->GetAnonymizableBalance(/*fSkipDenominated=*/true));
    };

    LockAllBut({cand_a, ord_a, cand_b, p2pk_c, ord_c});
    std::map<bool, std::map<CTxDestination, CompactTallyItem>> with;
    for (const bool anonymizable : {false, true}) {
        const auto& g{with[anonymizable] = groups(anonymizable)};
        BOOST_REQUIRE(g.size() == 3 && g.count(dest_a) && g.count(dest_b) && g.count(dest_c));
        // A candidate counts toward its group's rank, never toward what the group may spend.
        BOOST_CHECK(members(g.at(dest_a)) == std::set<COutPoint>{ord_a});
        BOOST_CHECK_EQUAL(g.at(dest_a).nAmount, 3 * COIN);
        BOOST_CHECK_EQUAL(g.at(dest_a).nRankAmount, 3 * COIN + amount);
        // A group of candidates only is listed with its rank, so the sort sees v23.0.0's list, and has nothing to spend.
        BOOST_CHECK(g.at(dest_b).vecInputCoins.empty());
        BOOST_CHECK_EQUAL(g.at(dest_b).nAmount, 0);
        BOOST_CHECK_EQUAL(g.at(dest_b).nRankAmount, amount);
        // A P2PK coin of a DFCN-scale amount is no candidate: funds, as in v23.0.0.
        BOOST_CHECK(members(g.at(dest_c)) == (std::set<COutPoint>{p2pk_c, ord_c}));
        BOOST_CHECK_EQUAL(g.at(dest_c).nAmount, amount + 2 * COIN);
        BOOST_CHECK_EQUAL(g.at(dest_c).nRankAmount, amount + 2 * COIN);
    }
    const auto with_balances{balances()};
    BOOST_CHECK_EQUAL(with_balances.first, 3 * COIN + amount + 2 * COIN);
    BOOST_CHECK_EQUAL(with_balances.second, 3 * COIN + amount + 2 * COIN); // the P2PK coin funds the creator's list too

    // Five-amount control, the wallet without its candidates: the same spendable coins and balances, each rank its sum.
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(cand_a); wallet->LockCoin(cand_b));
    for (const bool anonymizable : {false, true}) {
        const auto g{groups(anonymizable)};
        BOOST_REQUIRE(g.size() == 2 && g.count(dest_a) && g.count(dest_c));
        for (const auto& dest : {dest_a, dest_c}) {
            BOOST_CHECK(members(g.at(dest)) == members(with[anonymizable].at(dest)));
            BOOST_CHECK_EQUAL(g.at(dest).nAmount, with[anonymizable].at(dest).nAmount);
            BOOST_CHECK_EQUAL(g.at(dest).nRankAmount, g.at(dest).nAmount);
        }
    }
    BOOST_CHECK_MESSAGE(balances() == with_balances, "the balances are v23.0.0's for the wallet without its candidates");

    // r19/R3: the spendable list is built without the candidate before the cut, so a candidate followed by 400 coins at
    // one address leaves 400 inputs, not 399, while the rank is v23.0.0's: the candidate and 399 coins.
    const CKey d{NewWalletKey()}, e{NewWalletKey()};
    const CAmount piece{COIN / 10};
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins()); // the fixture's funds pay again
    const CTransactionRef fund{PayOutputs({{p2pkh(d), amount + 400 * piece}}, true)};
    CMutableTransaction mtx;
    mtx.vin.emplace_back(OutputOf(fund, p2pkh(d), amount + 400 * piece));
    mtx.vout.emplace_back(amount, p2pkh(e)); // first in the tally's walk over the transaction's outputs
    for (int i = 0; i < 400; ++i) mtx.vout.emplace_back(piece, p2pkh(e));
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->SignTransaction(mtx)));
    const CTransactionRef fan{MakeTransactionRef(mtx)};
    {
        LOCK2(wallet->cs_wallet, cs_main);
        wallet->CommitTransaction(fan, {}, {});
    }
    Confirm(fan);
    std::set<COutPoint> fan_outputs;
    for (uint32_t i = 0; i < fan->vout.size(); ++i) fan_outputs.emplace(fan->GetHash(), i);
    LockAllBut(fan_outputs);
    const CTxDestination dest_e{PKHash(e.GetPubKey())};
    const auto cut{groups(/*anonymizable=*/false)};
    BOOST_REQUIRE(cut.size() == 1 && cut.count(dest_e));
    BOOST_CHECK_EQUAL(cut.at(dest_e).vecInputCoins.size(), 400U);
    BOOST_CHECK(!members(cut.at(dest_e)).count(COutPoint{fan->GetHash(), 0}));
    BOOST_CHECK_EQUAL(cut.at(dest_e).nAmount, 400 * piece);
    BOOST_CHECK_EQUAL(cut.at(dest_e).nRankAmount, amount + 399 * piece);
    // A cut of 0 lets each count take its first coin, as v23.0.0 lets a new group take its first: the rank the candidate,
    // the spendable list the first coin of 0.1 DFCN, as for the wallet without the candidate.
    const auto first{wallet->SelectCoinsGroupedByAddresses(/*fSkipDenominated=*/false, /*fAnonymizable=*/false,
                                                           /*fSkipUnconfirmed=*/true, /*nMaxOupointsPerAddress=*/0)};
    BOOST_REQUIRE_EQUAL(first.size(), 1U);
    BOOST_CHECK(members(first[0]) == std::set<COutPoint>{COutPoint(fan->GetHash(), 1)});
    BOOST_CHECK_EQUAL(first[0].nAmount, piece);
    BOOST_CHECK_EQUAL(first[0].nRankAmount, amount);
    // Five-amount control: without the candidate the same 400 coins, ranked by their sum.
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(COutPoint{fan->GetHash(), 0}));
    const auto cut_without{groups(/*anonymizable=*/false)};
    BOOST_REQUIRE(cut_without.count(dest_e));
    BOOST_CHECK(members(cut_without.at(dest_e)) == members(cut.at(dest_e)));
    BOOST_CHECK_EQUAL(cut_without.at(dest_e).nRankAmount, 400 * piece);
}

// At a high fee rate a second output costs so much that funds can be too little for two collateral amounts and too much for one. The maker leaves these alone,
// as it does those of which something is left over that is no dust, for the rates of dust can be set to next to nothing.
BOOST_FIXTURE_TEST_CASE(coinjoin_no_collateral_above_its_maximum, CTransactionBuilderTestSetup)
{
    struct Restore {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const CFeeRate dust{dustRelayFee};
        ~Restore()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            dustRelayFee = dust;
        }
    } restore;
    CCoinJoinClientOptions::SetEnabled(true);
    // 1000 duffs a byte: about 191000 for one input and one output, 34000 for another output. The rate for dust is per kB.
    struct Case { CAmount amount; size_t collaterals; CAmount dust; };
    const CAmount usual{dustRelayFee.GetFeePerK()};
    const std::vector<Case> cases{{207000, 1, usual}, {239000, 0, usual}, {252000, 2, usual}, {252001, 2, usual}, {252001, 0, 1}, {207000, 0, 0}};
    std::vector<std::pair<CScript, CAmount>> outputs;
    for (const auto& [amount, collaterals, dust] : cases) outputs.emplace_back(GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())), amount);
    const CTransactionRef pay{PayOutputs(outputs, true)};
    wallet->m_pay_tx_fee = CFeeRate(COIN / 100);
    BOOST_REQUIRE(m_node.cj_ctx->walletman->DoForClient(wallet->GetName(), [&](CCoinJoinClientManager& clientman) {
        CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, clientman, *m_node.dmnman, *m_node.mn_metaman,
                                       *m_node.mn_sync, *m_node.llmq_ctx->isman, m_node.cj_ctx->queueman,
                                       /*is_masternode=*/false);
        for (size_t i{0}; i < cases.size(); ++i) {
            const COutPoint coin{OutputOf(pay, outputs[i].first, cases[i].amount)};
            LockAllBut({coin});
            dustRelayFee = wallet->m_discard_rate = CFeeRate(cases[i].dust);
            BOOST_CHECK_EQUAL(MakeCollateralAmountsForTest(session), cases[i].collaterals > 0);
            BOOST_CHECK_EQUAL(Spent(coin), cases[i].collaterals > 0);
            LOCK(wallet->cs_wallet);
            for (const auto& [txid, wtx] : wallet->mapWallet) {
                if (wtx.tx->vin.at(0).prevout != coin) continue;
                BOOST_CHECK_EQUAL(wtx.tx->vout.size(), cases[i].collaterals);
                for (const CTxOut& out : wtx.tx->vout) BOOST_CHECK_MESSAGE(CoinJoin::IsCollateralAmount(out.nValue), out.nValue);
            }
        }
    }));
}

// CJ4-B2b1: the collateral maker and the denomination creator try the groups in v23.0.0's order, ranked with the
// candidates, and never spend a candidate (design note § 2, § 8, § 9.4). Each scenario runs on its own coins, every other
// coin locked; a session of the fixture's wallet without a masternode.
BOOST_FIXTURE_TEST_CASE(coinjoin_old_makers_leave_dfcn_scale_candidates, CTransactionBuilderTestSetup)
{
    struct RestoreEnabled {
        const bool before{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreEnabled() { CCoinJoinClientOptions::SetEnabled(before); }
    } restore_enabled;
    CCoinJoinClientOptions::SetEnabled(true);
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 5)};    // 100.001
    const CAmount small{CoinJoin::DenominationToAmount(1 << 4)};     // 0.00100001, an old denomination
    const CAmount one{CoinJoin::DenominationToAmount(1 << 1)};       // 1.00001, an old denomination
    const CAmount tiny{COIN / 2000};                                 // 0.0005
    const auto p2pkh = [](const CKey& key) { return GetScriptForDestination(PKHash(key.GetPubKey())); };

    // r17/R2, twice: F a candidate, a small denomination and 0.0005; G the recipe's 0.01 DFCN at an address of its own.
    // r18/R1: X a candidate alone, Y 110 DFCN and a 1.00001 denomination, Z 150 DFCN; X2, Y2, Z2 the same with a P2PK
    // 100.001, which every path treats as ordinary funds, in the candidate's place: the base (v23.0.0) emulated.
    // For the creator, twice: J a candidate and 20 DFCN, L 50 DFCN; P a P2PK 100.001 alone (r13/R8). K a candidate
    // alone; K2 a candidate and 0.0005.
    const CKey f0{NewWalletKey()}, g0{NewWalletKey()}, f1{NewWalletKey()}, g1{NewWalletKey()}, x{NewWalletKey()},
        y{NewWalletKey()}, z{NewWalletKey()}, x2{NewWalletKey()}, y2{NewWalletKey()}, z2{NewWalletKey()},
        j0{NewWalletKey()}, l0{NewWalletKey()}, j1{NewWalletKey()}, l1{NewWalletKey()}, p{NewWalletKey()},
        k{NewWalletKey()}, k2{NewWalletKey()};
    const CScript p2pk_x2{GetScriptForRawPubKey(x2.GetPubKey())}, p2pk_p{GetScriptForRawPubKey(p.GetPubKey())};
    const CTransactionRef pay{PayOutputs({{p2pkh(f0), amount}, {p2pkh(f0), small}, {p2pkh(f0), tiny}, {p2pkh(g0), COIN / 100},
                                          {p2pkh(f1), amount}, {p2pkh(f1), small}, {p2pkh(f1), tiny}, {p2pkh(g1), COIN / 100},
                                          {p2pkh(x), amount}, {p2pkh(y), 110 * COIN}, {p2pkh(y), one}, {p2pkh(z), 150 * COIN},
                                          {p2pk_x2, amount}, {p2pkh(y2), 110 * COIN}, {p2pkh(y2), one}, {p2pkh(z2), 150 * COIN},
                                          {p2pkh(j0), amount}, {p2pkh(j0), 20 * COIN}, {p2pkh(l0), 50 * COIN},
                                          {p2pkh(j1), amount}, {p2pkh(j1), 20 * COIN}, {p2pkh(l1), 50 * COIN},
                                          {p2pk_p, amount}, {p2pkh(k), amount}, {p2pkh(k2), amount}, {p2pkh(k2), tiny}},
                                         true)};
    const auto out = [&](const CKey& key, CAmount value) { return OutputOf(pay, p2pkh(key), value); };
    CoinJoinLogLines log;

    BOOST_REQUIRE(m_node.cj_ctx->walletman->DoForClient(wallet->GetName(), [&](CCoinJoinClientManager& clientman) {
        CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, clientman, *m_node.dmnman, *m_node.mn_metaman,
                                       *m_node.mn_sync, *m_node.llmq_ctx->isman, m_node.cj_ctx->queueman,
                                       /*is_masternode=*/false);

        // r17/R2: F ranks above G with its candidate, so the maker spends the 0.01 and the small denomination stays.
        LockAllBut({out(f0, amount), out(f0, small), out(f0, tiny), out(g0, COIN / 100)});
        BOOST_CHECK(MakeCollateralAmountsForTest(session));
        BOOST_CHECK(Spent(out(g0, COIN / 100)));
        BOOST_CHECK_MESSAGE(!Spent(out(f0, small)) && !Spent(out(f0, tiny)) && !Spent(out(f0, amount)),
                            "the maker tries the groups in v23.0.0's order, the candidate counted");
        // Control, the wallet without its candidate: F is the smaller group, and v23.0.0 spends its small denomination.
        LockAllBut({out(f1, small), out(f1, tiny), out(g1, COIN / 100)});
        BOOST_CHECK(MakeCollateralAmountsForTest(session));
        BOOST_CHECK(Spent(out(f1, small)) && Spent(out(f1, tiny)));
        BOOST_CHECK(!Spent(out(g1, COIN / 100)));

        // r18/R1, the stated residual (§ 8): the base makes the collateral from X, the smallest group, and keeps Y's old
        // denomination; with X a candidate group with nothing to spend, the maker spends Y, its denomination with it,
        // while the candidate and Z's ordinary funds stay untouched.
        LockAllBut({OutputOf(pay, p2pk_x2, amount), out(y2, 110 * COIN), out(y2, one), out(z2, 150 * COIN)});
        BOOST_CHECK(MakeCollateralAmountsForTest(session));
        BOOST_CHECK_MESSAGE(Spent(OutputOf(pay, p2pk_x2, amount)) && !Spent(out(y2, one)) && !Spent(out(y2, 110 * COIN)) &&
                                !Spent(out(z2, 150 * COIN)),
                            "the base makes the collateral from X and keeps Y's old denomination");
        LockAllBut({out(x, amount), out(y, 110 * COIN), out(y, one), out(z, 150 * COIN)});
        BOOST_CHECK(MakeCollateralAmountsForTest(session));
        BOOST_CHECK_MESSAGE(Spent(out(y, one)) && Spent(out(y, 110 * COIN)) && !Spent(out(x, amount)) &&
                                !Spent(out(z, 150 * COIN)),
                            "with X's candidate left out the maker spends Y's old denomination, as § 8 states");

        // The creator starts from the largest group as v23.0.0 ranks it: J with its candidate ranks above L, so it funds
        // denominations from J's 20 DFCN, never from the candidate (at every height, r13/R5), and L stays untouched.
        LockAllBut({out(j0, amount), out(j0, 20 * COIN), out(l0, 50 * COIN)});
        BOOST_CHECK(CreateDenominatedForTest(session, 15 * COIN));
        BOOST_CHECK_MESSAGE(Spent(out(j0, 20 * COIN)) && !Spent(out(l0, 50 * COIN)),
                            "the creator tries the groups in v23.0.0's order, the candidate counted");
        BOOST_CHECK_MESSAGE(!Spent(out(j0, amount)), "the creator never spends a candidate");
        // Control, the wallet without its candidate: L is the larger group.
        LockAllBut({out(j1, 20 * COIN), out(l1, 50 * COIN)});
        BOOST_CHECK(CreateDenominatedForTest(session, 15 * COIN));
        BOOST_CHECK(Spent(out(l1, 50 * COIN)) && !Spent(out(j1, 20 * COIN)));
        // A P2PK coin of a DFCN-scale amount is no candidate: the creator funds old denominations from it, as v23.0.0.
        LockAllBut({OutputOf(pay, p2pk_p, amount)});
        BOOST_CHECK(CreateDenominatedForTest(session, 15 * COIN));
        BOOST_CHECK_MESSAGE(Spent(OutputOf(pay, p2pk_p, amount)), "the creator funds from a P2PK 100.001, as v23.0.0");

        // A wallet whose only coin is a candidate: the maker tries no group, as v23.0.0 for the wallet without it.
        LockAllBut({out(k, amount)});
        log.Logged(""); // forget the lines so far
        BOOST_CHECK(!MakeCollateralAmountsForTest(session));
        BOOST_CHECK_MESSAGE(log.Logged("MakeCollateralAmounts -- SelectCoinsGroupedByAddresses can't find any inputs!"),
                            "the maker finds no group with anything to spend");
        BOOST_CHECK(!Spent(out(k, amount)));
        // A candidate and 0.0005 DFCN: the group ranks above the smallest denomination but has less than it to spend, a
        // group v23.0.0 would not list for the wallet without the candidate, so the creator tries none either.
        LockAllBut({out(k2, amount), out(k2, tiny)});
        BOOST_CHECK(!CreateDenominatedForTest(session, 15 * COIN));
        BOOST_CHECK_MESSAGE(log.Logged("CreateDenominated -- SelectCoinsGroupedByAddresses can't find any inputs!"),
                            "the creator finds no group with anything to spend");
        BOOST_CHECK(!Spent(out(k2, amount)) && !Spent(out(k2, tiny)));
    }));
}

// The denominations for `target` DFCN from a coin of `money` DFCN, by default 20 more than the target, with the given goal per
// denomination, in a wallet without any: the creator returns, and what it made is worth about the smaller of the two, if the
// outputs that one transaction may have are enough for that.
static void CreatesDenominationsFor(CTransactionBuilderTestSetup& setup, int goal, int target, int money = 0)
{
    if (money == 0) money = target + 20;
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int goal{CCoinJoinClientOptions::GetDenomsGoal()};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetDenomsGoal(goal);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetDenomsGoal(goal);
    auto& node{setup.m_node};
    const CScript script{GetScriptForDestination(PKHash(setup.NewWalletKey().GetPubKey()))};
    const CAmount amount{money * COIN};
    const COutPoint coin{setup.OutputOf(setup.PayOutputs({{script, amount}}, true), script, amount)};
    setup.LockAllBut({coin});
    BOOST_REQUIRE(node.cj_ctx->walletman->DoForClient(setup.wallet->GetName(), [&](CCoinJoinClientManager& clientman) {
        CCoinJoinClientSession session(setup.wallet, *node.cj_ctx->walletman, clientman, *node.dmnman, *node.mn_metaman,
                                       *node.mn_sync, *node.llmq_ctx->isman, node.cj_ctx->queueman,
                                       /*is_masternode=*/false);
        BOOST_CHECK(CreateDenominatedForTest(session, target * COIN));
    }));
    BOOST_CHECK(setup.Spent(coin));
    CAmount made{0};
    for (const auto& denomination : CoinJoin::GetStandardDenominations()) {
        made += denomination * WITH_LOCK(setup.wallet->cs_wallet, return setup.wallet->CountInputsWithAmount(denomination));
    }
    // short of the target by less than the smallest denomination, or over it by less than the largest; where the money is used
    // up, the collateral and the fee are missing as well
    BOOST_CHECK_GT(made, money < target ? money * COIN - 2 * CoinJoin::GetSmallestDenomination() : target * COIN - CoinJoin::GetSmallestDenomination());
    BOOST_CHECK_LT(made, target * COIN + CoinJoin::GetStandardDenominations().front());
}

// The creator of denominations comes to an end also when what is left of the target is below every denomination still short
// of the goal and the one attempt at a final output is used up. Before the change it then went round for ever with the
// wallet locked: with a goal of 10 for 12 DFCN, and with the default goal of 50 for example for 130, 250, 370 and 490 DFCN.
BOOST_FIXTURE_TEST_CASE(coinjoin_creating_denominations_ends, CTransactionBuilderTestSetup)
{
    CreatesDenominationsFor(*this, /*goal=*/10, /*target=*/12);
}

BOOST_FIXTURE_TEST_CASE(coinjoin_creating_denominations_ends_with_the_default_goal, CTransactionBuilderTestSetup)
{
    CreatesDenominationsFor(*this, DEFAULT_COINJOIN_DENOMS_GOAL, /*target=*/130);
}

// A target of 3 000 000 DFCN is 2 999 970 000 of the smallest denomination, more than an int holds. The creator uses up the
// money there is. Before the change the count turned negative and an exception ended the node.
BOOST_FIXTURE_TEST_CASE(coinjoin_creating_denominations_for_a_very_large_target, CTransactionBuilderTestSetup)
{
    CreatesDenominationsFor(*this, /*goal=*/10, /*target=*/3000000, /*money=*/32);
}

// CJ4-B2b2: the wallet side of the DFCN-scale attempt, which no caller uses yet. For a DFCN-scale bit the selector takes
// durable candidates of that amount within the budget per round count and each script once (B1a's and B1b's rules); the
// work function sums each bit's durable candidates that are not fully mixed; neither asks a coin of the five old amounts
// about its rounds, so the old round cache's queries stay v23.0.0's. Five-amount control: an old bit asks the old coin.
BOOST_FIXTURE_TEST_CASE(coinjoin_dfcn_scale_selector_and_work, CTransactionBuilderTestSetup)
{
    struct RestoreEnabled {
        const bool before{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreEnabled() { CCoinJoinClientOptions::SetEnabled(before); }
    } restore_enabled;
    CCoinJoinClientOptions::SetEnabled(true);
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 5)};     // 100.001
    const CAmount amount6{CoinJoin::DenominationToAmount(1 << 6)};    // 1000.01
    const CAmount old_amount{CoinJoin::DenominationToAmount(1 << 0)}; // 10.0001
    const auto p2pkh = [](const CKey& key) { return GetScriptForDestination(PKHash(key.GetPubKey())); };

    // A: two 100.001 to one script; B, C: one each; D: 1000.01; E: 100.001 the user locks; P: a P2PK 100.001; O: an old
    // 10.0001. F: 100.001 in the mempool, neither confirmed nor InstantSend-locked. The selector takes one coin per
    // transaction (inherited), so A's coins, B and C come in transactions of their own.
    const CKey a{NewWalletKey()}, b{NewWalletKey()}, c{NewWalletKey()}, d{NewWalletKey()}, e{NewWalletKey()},
        p{NewWalletKey()}, o{NewWalletKey()}, f{NewWalletKey()};
    const CScript p2pk_p{GetScriptForRawPubKey(p.GetPubKey())};
    const auto pay_one = [&](const CScript& script, CAmount value) {
        return OutputOf(PayOutputs({{script, value}}, true), script, value);
    };
    const std::set<COutPoint> candidates_a{pay_one(p2pkh(a), amount), pay_one(p2pkh(a), amount)};
    BOOST_REQUIRE_EQUAL(candidates_a.size(), 2U);
    const COutPoint coin_b{pay_one(p2pkh(b), amount)}, coin_c{pay_one(p2pkh(c), amount)};
    const CTransactionRef pay{PayOutputs({{p2pkh(d), amount6}, {p2pkh(e), amount}, {p2pk_p, amount}, {p2pkh(o), old_amount}},
                                         true)};
    const COutPoint coin_d{OutputOf(pay, p2pkh(d), amount6)}, coin_e{OutputOf(pay, p2pkh(e), amount)},
        old_coin{OutputOf(pay, p2pkh(o), old_amount)};
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->LockCoin(coin_e)));
    PayOutputs({{p2pkh(f), amount}}, false);

    // The work: A's two coins, B and C for bit 5, D for bit 6, nothing for bit 7; not the locked, the P2PK or the
    // mempool coin.
    BOOST_CHECK_MESSAGE(wallet->GetDfcnScaleMixingWork() == (std::array<CAmount, 3>{4 * amount, amount6, 0}),
                        "the work is each bit's durable candidates");

    // The selector for bit 5: one of A's coins, B and C (a script once per round count), within the budget.
    std::vector<CTxDSIn> selected;
    for (const auto& [budget, expected] : std::vector<std::pair<CAmount, size_t>>{{MAX_MONEY, 3}, {3 * amount, 3}, {2 * amount, 2}}) {
        BOOST_CHECK(wallet->SelectTxDSInsByDenomination(1 << 5, budget, selected));
        std::set<CScript> scripts;
        for (const auto& in : selected) {
            BOOST_CHECK(candidates_a.count(in.prevout) || in.prevout == coin_b || in.prevout == coin_c);
            BOOST_CHECK_EQUAL(in.nRounds, 0);
            scripts.insert(in.prevPubKey);
        }
        BOOST_CHECK_MESSAGE(selected.size() == expected && scripts.size() == expected,
                            "the DFCN-scale selector keeps the budget and takes a script once");
    }
    BOOST_CHECK(wallet->SelectTxDSInsByDenomination(1 << 6, MAX_MONEY, selected));
    BOOST_CHECK(selected.size() == 1 && selected[0].prevout == coin_d);
    BOOST_CHECK(!wallet->SelectTxDSInsByDenomination(1 << 7, MAX_MONEY, selected));

    // No question to the old round cache: after clearing it, the work and a DFCN-scale selection log no round count for
    // the old coin; an old bit's selection does (the control).
    CoinJoinLogLines log;
    wallet->ClearCoinJoinRoundsCache();
    log.Logged(""); // forget the lines so far
    (void)wallet->GetDfcnScaleMixingWork();
    wallet->SelectTxDSInsByDenomination(1 << 5, MAX_MONEY, selected);
    BOOST_CHECK_MESSAGE(!log.Logged(old_coin.ToStringShort()), "the DFCN-scale work and selector do not ask an old coin");
    wallet->SelectTxDSInsByDenomination(1 << 0, MAX_MONEY, selected);
    BOOST_CHECK_MESSAGE(log.Logged(old_coin.ToStringShort()), "an old bit asks the old coin about its rounds");
    // The flag keeps ONLY_FULLY_MIXED off the old coins as well.
    wallet->ClearCoinJoinRoundsCache();
    log.Logged("");
    {
        std::vector<COutput> coins;
        CCoinControl coin_control;
        coin_control.nCoinType = CoinType::ONLY_FULLY_MIXED;
        coin_control.m_dfcn_scale_only = true;
        LOCK(wallet->cs_wallet);
        wallet->AvailableCoins(coins, &coin_control);
    }
    BOOST_CHECK_MESSAGE(!log.Logged(old_coin.ToStringShort()), "ONLY_FULLY_MIXED with the flag does not ask an old coin");

    // No cut in the work: six more bit-5 candidates make ten, past one session's nine.
    PayOutputs({{p2pkh(NewWalletKey()), amount}, {p2pkh(NewWalletKey()), amount}, {p2pkh(NewWalletKey()), amount},
                {p2pkh(NewWalletKey()), amount}, {p2pkh(NewWalletKey()), amount}, {p2pkh(NewWalletKey()), amount}},
               true);
    BOOST_CHECK_MESSAGE(wallet->GetDfcnScaleMixingWork()[0] == 10 * amount, "the work has no cut");
}

// CJ4-B2b1: the old client's queue walk asks for the five bits of v23.0.0. A queue of a DFCN-scale bit stays untried; an
// nDenom that is no single bit of the wire table is tried and turned away as in v23.0.0, and so is an old bit.
BOOST_AUTO_TEST_CASE(coinjoin_old_queue_walk_leaves_dfcn_scale_queues)
{
    class Queues : public CCoinJoinBaseManager
    {
    public:
        void Add(int nDenom) EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue)
        {
            LOCK(cs_vecqueue);
            vecCoinJoinQueue.emplace_back(nDenom, COutPoint{uint256::ONE, uint32_t(vecCoinJoinQueue.size())}, uint256{},
                                          GetAdjustedTime(), /*fReady=*/false);
        }
        bool Tried(int nDenom) EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue)
        {
            LOCK(cs_vecqueue);
            for (const auto& dsq : vecCoinJoinQueue) {
                if (dsq.nDenom == nDenom) return dsq.fTried;
            }
            BOOST_FAIL("no queue of this nDenom");
            return false;
        }
    } queues;
    const int several{(1 << 0) | (1 << 1)};
    for (const int nDenom : {1 << 5, several, 1 << 0, 1 << 7, 1 << 6}) queues.Add(nDenom);

    std::vector<int> walked;
    CCoinJoinQueue dsq;
    while (queues.GetQueueItemAndTry(dsq)) walked.push_back(dsq.nDenom);
    BOOST_CHECK(walked == (std::vector<int>{several, 1 << 0}));
    BOOST_CHECK(queues.Tried(several) && queues.Tried(1 << 0));
    for (const int bit : {1 << 5, 1 << 6, 1 << 7}) {
        BOOST_CHECK_MESSAGE(!queues.Tried(bit), "the old walk leaves a DFCN-scale queue untried");
    }

    // CJ4-B2b3: the DFCN-scale attempt's walk takes, of the queues not tried, only one of a bit it asks for. The bit-5 and
    // bit-7 queues the old walk left come back; the bit-6 queue, not asked for, stays, and so do a queue of two DFCN-scale
    // bits, an nDenom past the table and an old bit, which the old walk then tries as in v23.0.0.
    const int several_new{(1 << 5) | (1 << 7)};
    for (const int nDenom : {several_new, 1 << 8, 1 << 1}) queues.Add(nDenom);
    walked.clear();
    while (queues.GetQueueItemAndTry(dsq, (1 << 5) | (1 << 7))) walked.push_back(dsq.nDenom);
    BOOST_CHECK_MESSAGE(walked == (std::vector<int>{1 << 5, 1 << 7}), "the DFCN-scale walk takes the queues of its bits only");
    BOOST_CHECK(!queues.Tried(1 << 6) && !queues.Tried(several_new) && !queues.Tried(1 << 8) && !queues.Tried(1 << 1));
    walked.clear();
    while (queues.GetQueueItemAndTry(dsq)) walked.push_back(dsq.nDenom);
    BOOST_CHECK(walked == (std::vector<int>{several_new, 1 << 8, 1 << 1}));
    BOOST_CHECK(!queues.Tried(1 << 6));
}

// CJ4-B2b3: which attempt (design note § 2). From U, with work, the DFCN-scale attempt runs where the old path would stop,
// and otherwise by a coin toss, which is made only then; a new DFCN-scale queue takes a bit with work, any of them.
BOOST_AUTO_TEST_CASE(coinjoin_dfcn_scale_attempt_choice)
{
    int tosses{0};
    const auto toss = [&tosses](bool result) {
        return std::function<bool()>{[&tosses, result] {
            ++tosses;
            return result;
        }};
    };
    for (const bool old_would_stop : {true, false}) {
        for (const bool result : {true, false}) {
            BOOST_CHECK(!CoinJoin::ChooseDfcnScaleAttempt(/*open=*/false, /*has_work=*/true, old_would_stop, toss(result)));
            BOOST_CHECK(!CoinJoin::ChooseDfcnScaleAttempt(/*open=*/true, /*has_work=*/false, old_would_stop, toss(result)));
            BOOST_CHECK(!CoinJoin::ChooseDfcnScaleAttempt(/*open=*/false, /*has_work=*/false, old_would_stop, toss(result)));
        }
    }
    BOOST_CHECK_MESSAGE(tosses == 0, "no toss when closed or without work");
    BOOST_CHECK(CoinJoin::ChooseDfcnScaleAttempt(true, true, /*old_would_stop=*/true, toss(false)));
    BOOST_CHECK_MESSAGE(tosses == 0, "where the old path stops the DFCN-scale attempt runs without a toss");
    BOOST_CHECK(CoinJoin::ChooseDfcnScaleAttempt(true, true, /*old_would_stop=*/false, toss(true)));
    BOOST_CHECK(!CoinJoin::ChooseDfcnScaleAttempt(true, true, /*old_would_stop=*/false, toss(false)));
    BOOST_CHECK_MESSAGE(tosses == 2, "where the old path goes on one toss decides");

    BOOST_CHECK_EQUAL(CoinJoin::DfcnScaleWorkBits({0, 0, 0}), 0);
    BOOST_CHECK_EQUAL(CoinJoin::DfcnScaleWorkBits({1, 0, 1}), (1 << 5) | (1 << 7));
    BOOST_CHECK_EQUAL(CoinJoin::DfcnScaleWorkBits({0, 1, 0}), 1 << 6);
    BOOST_CHECK_EQUAL(CoinJoin::RandomDfcnScaleWorkBit({0, 0, 0}), 0);
    std::set<int> seen;
    for (int i = 0; i < 200; ++i) seen.insert(CoinJoin::RandomDfcnScaleWorkBit({1, 0, 1}));
    BOOST_CHECK_MESSAGE(seen == (std::set<int>{1 << 5, 1 << 7}), "the new queue takes a bit with work, any of them");
    for (int i = 0; i < 20; ++i) BOOST_CHECK_EQUAL(CoinJoin::RandomDfcnScaleWorkBit({0, 1, 0}), 1 << 6);
}

// CJ4-B2b3: the DFCN-scale attempt's collateral maker runs v23.0.0's first pass in rank order over the address groups that
// hold no old denomination: it skips a smaller group with an old denomination, which v23.0.0's maker spends first (the
// control), and treats a P2PK coin of a DFCN-scale amount, which is no candidate, as ordinary funds.
BOOST_FIXTURE_TEST_CASE(coinjoin_dfcn_scale_maker_spares_old_denominations, CTransactionBuilderTestSetup)
{
    struct RestoreEnabled {
        const bool before{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreEnabled() { CCoinJoinClientOptions::SetEnabled(before); }
    } restore_enabled;
    CCoinJoinClientOptions::SetEnabled(true);
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 5)}; // 100.001
    const CAmount small{CoinJoin::DenominationToAmount(1 << 4)};  // 0.00100001, an old denomination
    const CAmount tiny{COIN / 2000};                              // 0.0005
    const auto p2pkh = [](const CKey& key) { return GetScriptForDestination(PKHash(key.GetPubKey())); };

    // F: a small denomination and 0.0005, the smallest group; G: 0.01 and, for the DFCN-scale maker, a candidate (G ranks
    // 100.011 with 0.01 to spend); H: 0.02; twice (0 for the DFCN-scale maker, 1 for the control). P: a P2PK 100.001
    // alone.
    const CKey f0{NewWalletKey()}, g0{NewWalletKey()}, h0{NewWalletKey()}, f1{NewWalletKey()}, g1{NewWalletKey()},
        h1{NewWalletKey()}, p{NewWalletKey()};
    const CScript p2pk_p{GetScriptForRawPubKey(p.GetPubKey())};
    const CTransactionRef pay{PayOutputs({{p2pkh(f0), small}, {p2pkh(f0), tiny}, {p2pkh(g0), COIN / 100}, {p2pkh(g0), amount},
                                          {p2pkh(h0), COIN / 50}, {p2pkh(f1), small}, {p2pkh(f1), tiny},
                                          {p2pkh(g1), COIN / 100}, {p2pkh(h1), COIN / 50}, {p2pk_p, amount}},
                                         true)};
    const auto out = [&](const CKey& key, CAmount value) { return OutputOf(pay, p2pkh(key), value); };

    BOOST_REQUIRE(m_node.cj_ctx->walletman->DoForClient(wallet->GetName(), [&](CCoinJoinClientManager& clientman) {
        CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, clientman, *m_node.dmnman, *m_node.mn_metaman,
                                       *m_node.mn_sync, *m_node.llmq_ctx->isman, m_node.cj_ctx->queueman,
                                       /*is_masternode=*/false);

        LockAllBut({out(f0, small), out(f0, tiny), out(g0, COIN / 100), out(g0, amount), out(h0, COIN / 50)});
        BOOST_CHECK(MakeCollateralAmountsOrdinaryForTest(session));
        BOOST_CHECK_MESSAGE(!Spent(out(f0, small)) && !Spent(out(f0, tiny)),
                            "the DFCN-scale maker leaves a group with an old denomination out");
        BOOST_CHECK_MESSAGE(Spent(out(h0, COIN / 50)) && !Spent(out(g0, COIN / 100)) && !Spent(out(g0, amount)),
                            "the DFCN-scale maker tries the other groups by rank, the candidate counted");
        // Control: v23.0.0's maker spends F first, its small denomination with it.
        LockAllBut({out(f1, small), out(f1, tiny), out(g1, COIN / 100), out(h1, COIN / 50)});
        BOOST_CHECK(MakeCollateralAmountsForTest(session));
        BOOST_CHECK(Spent(out(f1, small)) && Spent(out(f1, tiny)) && !Spent(out(g1, COIN / 100)));
        // A P2PK coin of a DFCN-scale amount is no candidate: ordinary funds to this maker too.
        LockAllBut({OutputOf(pay, p2pk_p, amount)});
        BOOST_CHECK(MakeCollateralAmountsOrdinaryForTest(session));
        BOOST_CHECK_MESSAGE(Spent(OutputOf(pay, p2pk_p, amount)), "a P2PK 100.001 is ordinary funds to the DFCN-scale maker");
    }));
}

// The same maker leaves a group out also when its old denomination comes after the 400 coins a group is cut at. Such a
// denomination marks its group and is not tallied; a locked one does not count.
BOOST_FIXTURE_TEST_CASE(coinjoin_dfcn_scale_maker_sees_a_denomination_past_the_cut, CTransactionBuilderTestSetup)
{
    struct RestoreEnabled {
        const bool before{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreEnabled() { CCoinJoinClientOptions::SetEnabled(before); }
    } restore_enabled;
    CCoinJoinClientOptions::SetEnabled(true);
    constexpr int CUT{400};
    const CAmount small{CoinJoin::DenominationToAmount(1 << 4)}; // 0.00100001, an old denomination
    const CAmount tiny{COIN / 2000};                             // 0.0005: a transaction pays its smaller outputs first
    const CKey f{NewWalletKey()}, h{NewWalletKey()};
    const CScript f_script{GetScriptForDestination(PKHash(f.GetPubKey()))}, h_script{GetScriptForDestination(PKHash(h.GetPubKey()))};
    std::vector<std::pair<CScript, CAmount>> outputs(CUT, {f_script, tiny});
    outputs.emplace_back(f_script, small);
    outputs.emplace_back(h_script, COIN); // ranks after F's 0.2
    const CTransactionRef pay{PayOutputs(outputs, true)};
    const COutPoint denomination{OutputOf(pay, f_script, small)}, ordinary_h{OutputOf(pay, h_script, COIN)};
    std::set<COutPoint> all{ordinary_h}, ordinary_f;
    for (uint32_t i = 0; i < pay->vout.size(); ++i) {
        if (pay->vout[i].scriptPubKey != f_script) continue;
        all.emplace(pay->GetHash(), i);
        if (pay->vout[i].nValue == tiny) ordinary_f.emplace(pay->GetHash(), i);
    }
    BOOST_REQUIRE_EQUAL(ordinary_f.size(), size_t{CUT});
    const auto group = [&](const CKey& key) {
        for (const auto& item : wallet->SelectCoinsGroupedByAddresses(/*fSkipDenominated=*/false, /*fAnonymizable=*/false,
                                                                      /*fSkipUnconfirmed=*/true, CUT)) {
            if (item.txdest == CTxDestination{PKHash(key.GetPubKey())}) return item;
        }
        return CompactTallyItem{};
    };

    LockAllBut(all);
    CompactTallyItem group_f{group(f)};
    BOOST_CHECK_EQUAL(group_f.vecInputCoins.size(), size_t{CUT});
    BOOST_CHECK_EQUAL(group_f.nAmount, CUT * tiny); // the denomination is the 401st coin
    BOOST_CHECK(group_f.fHasDenominated);
    BOOST_CHECK(!group(h).fHasDenominated);

    all.erase(denomination);
    LockAllBut(all);
    BOOST_CHECK_EQUAL(group(f).nAmount, CUT * tiny);
    BOOST_CHECK(!group(f).fHasDenominated);
    all.insert(denomination);
    LockAllBut(all);

    BOOST_REQUIRE(m_node.cj_ctx->walletman->DoForClient(wallet->GetName(), [&](CCoinJoinClientManager& clientman) {
        CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, clientman, *m_node.dmnman, *m_node.mn_metaman,
                                       *m_node.mn_sync, *m_node.llmq_ctx->isman, m_node.cj_ctx->queueman,
                                       /*is_masternode=*/false);
        BOOST_CHECK(MakeCollateralAmountsOrdinaryForTest(session));
        BOOST_CHECK_MESSAGE(Spent(ordinary_h), "the maker spends the group without a denomination");
        for (const auto& coin : ordinary_f) BOOST_REQUIRE_MESSAGE(!Spent(coin), "the maker leaves the other group out");
    }));
}

// CJ4-B2b3: the automatic attempt, with the DFCN-scale gate given below its height read. Open (from U) and with work, it is
// the DFCN-scale attempt where the old path stops ("Nothing to do", "Not enough funds to mix"); that attempt is v23.0.0's
// from its collateral step on, with the maker of ordinary funds in groups without an old denomination, and its queue walk
// asks for the bits it has work for. Closed, every attempt is the old one. Design note § 9.4: r13/R3, r16/R1, the recipe's
// 0.01 DFCN, r13/R4, r13/R7, r19/R2.
BOOST_FIXTURE_TEST_CASE(coinjoin_dfcn_scale_attempt, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        const int amount{CCoinJoinClientOptions::GetAmount()};
        const bool multi_session{CCoinJoinClientOptions::IsMultiSessionEnabled()};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
            CCoinJoinClientOptions::SetAmount(amount);
            CCoinJoinClientOptions::SetMultiSessionEnabled(multi_session);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1);
    CCoinJoinClientOptions::SetAmount(MIN_COINJOIN_AMOUNT); // the old target, which one fully mixed 10.0001 reaches
    CCoinJoinClientOptions::SetMultiSessionEnabled(false);
    BOOST_REQUIRE(m_node.mn_metaman->LoadCache(/*load_cache=*/false)); // a new queue's start asserts a loaded cache

    const CAmount amount{CoinJoin::DenominationToAmount(1 << 5)};     // 100.001
    const CAmount old_amount{CoinJoin::DenominationToAmount(1 << 0)}; // 10.0001
    const CAmount small{CoinJoin::DenominationToAmount(1 << 4)};      // 0.00100001
    const auto p2pkh = [](const CKey& key) { return GetScriptForDestination(PKHash(key.GetPubKey())); };

    // M: a fully mixed 10.0001 (four real rounds), with 0.001 DFCN paid to its address later; C: a candidate; R, R2: the
    // recipe's 0.01 DFCN, each at an address of its own; Q: one collateral input; T: 0.0005; S: a small denomination;
    // F: 5 DFCN that later pay an old denomination into the mempool; F2: 2 DFCN that later pay an own collateral into
    // the mempool; X: 0.002 DFCN to a key of another party, which later pays a collateral to the wallet; D: a 1.00001
    // denomination.
    const CKey m{NewWalletKey()}, c{NewWalletKey()}, r{NewWalletKey()}, r2{NewWalletKey()}, q{NewWalletKey()},
        t{NewWalletKey()}, s{NewWalletKey()}, f{NewWalletKey()}, f2{NewWalletKey()}, d{NewWalletKey()};
    CKey x;
    x.MakeNewKey(true);
    const CAmount one{CoinJoin::DenominationToAmount(1 << 1)}; // 1.00001
    const CTransactionRef pay{PayOutputs({{p2pkh(m), old_amount}, {p2pkh(c), amount}, {p2pkh(r), COIN / 100},
                                          {p2pkh(r2), COIN / 100}, {p2pkh(q), CoinJoin::GetMaxCollateralAmount()},
                                          {p2pkh(t), COIN / 2000}, {p2pkh(s), small}, {p2pkh(f), 5 * COIN},
                                          {p2pkh(f2), 2 * COIN}, {p2pkh(x), COIN / 500}, {p2pkh(d), one}},
                                         true)};
    const auto out = [&](const CKey& key, CAmount value) { return OutputOf(pay, p2pkh(key), value); };
    COutPoint mixed{out(m, old_amount)};
    CKey mixed_key;
    for (int round = 1; round <= 4; ++round) {
        mixed_key = NewWalletKey();
        mixed = MixOnce(mixed, old_amount, p2pkh(mixed_key));
    }
    BOOST_REQUIRE_GE(4, 1 + CCoinJoinClientOptions::GetRandomRounds());
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->IsFullyMixed(mixed)));
    // The 0.001 DFCN is paid with the test's coins locked, so that the payment takes none of them.
    {
        LOCK(wallet->cs_wallet);
        for (uint32_t i = 0; i < pay->vout.size(); ++i) wallet->LockCoin(COutPoint{pay->GetHash(), i});
        wallet->LockCoin(mixed);
    }
    const COutPoint mixed_small{OutputOf(PayOutputs({{p2pkh(mixed_key), COIN / 1000}}, true), p2pkh(mixed_key), COIN / 1000)};
    {
        LOCK(wallet->cs_wallet);
        wallet->UnlockAllCoins();
    }
    const COutPoint cand{out(c, amount)}, recipe{out(r, COIN / 100)}, recipe2{out(r2, COIN / 100)},
        collateral{out(q, CoinJoin::GetMaxCollateralAmount())}, tiny{out(t, COIN / 2000)}, small_denom{out(s, small)},
        d_denom{out(d, one)};

    // The session's queues are the test's: their masternodes are in no list, so a walk only marks what it takes.
    class Queues : public CCoinJoinClientQueueManager
    {
    public:
        using CCoinJoinClientQueueManager::CCoinJoinClientQueueManager;
        void Add(int nDenom) EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue)
        {
            LOCK(cs_vecqueue);
            vecCoinJoinQueue.emplace_back(nDenom, COutPoint{uint256::ONE, uint32_t(vecCoinJoinQueue.size())}, uint256{},
                                          GetAdjustedTime(), /*fReady=*/false);
        }
        bool Tried(int nDenom) EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue)
        {
            LOCK(cs_vecqueue);
            for (const auto& dsq : vecCoinJoinQueue) {
                if (dsq.nDenom == nDenom) return dsq.fTried;
            }
            BOOST_FAIL("no queue of this nDenom");
            return false;
        }
    };
    Queues queues{*m_node.cj_ctx->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync, /*is_masternode=*/false};
    // The session reads its queue manager through a unique_ptr; this one only points at `queues` and is released before
    // it goes, so nothing is deleted through the base class (it has no virtual destructor).
    std::unique_ptr<CCoinJoinClientQueueManager> queueman{&queues};
    struct Release {
        std::unique_ptr<CCoinJoinClientQueueManager>& ptr;
        ~Release() { (void)ptr.release(); }
    } release_queueman{queueman};

    // A client manager of the test's own, which lives as long as the session, so no manager borrowed from DoForClient
    // outlives its callback (and the manager map's lock is free while the test mines a block between attempts).
    CCoinJoinClientManager clientman(wallet, *m_node.cj_ctx->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                     *m_node.llmq_ctx->isman, queueman, /*is_masternode=*/false);
    CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, clientman, *m_node.dmnman, *m_node.mn_metaman,
                                   *m_node.mn_sync, *m_node.llmq_ctx->isman, queueman, /*is_masternode=*/false);
    CoinJoinLogLines log;
    // The coin toss is the test's: it counts the tosses and answers toss_result.
    int tosses{0};
    bool toss_result{false};
    const auto attempt = [&](bool open) {
        log.Logged(""); // forget the lines so far
        return DoAttemptForTest(session, *m_node.chainman, *m_node.connman, *m_node.mempool, open, [&] {
            ++tosses;
            return toss_result;
        });
    };
    const auto tx_count = [&] { return WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.size()); };
    const auto locked = [&](const COutPoint& outpoint) {
        return WITH_LOCK(wallet->cs_wallet, return wallet->IsLockedCoin(outpoint.hash, outpoint.n));
    };
    const auto spender = [&](const COutPoint& outpoint) {
        LOCK(wallet->cs_wallet);
        for (const auto& [hash, wtx] : wallet->mapWallet) {
            for (const auto& in : wtx.tx->vin) {
                if (in.prevout == outpoint) return wtx.tx;
            }
        }
        BOOST_FAIL("no transaction spends the outpoint");
        return CTransactionRef{};
    };

    // r13/R3: the target reached, the fully mixed 10.0001 and a candidate, no other funds, no collateral. Closed, the old
    // path has nothing to do. Open, the DFCN-scale attempt's maker finds no group it may use, and the 10.0001 stays.
    LockAllBut({mixed, cand});
    size_t txes{tx_count()};
    BOOST_CHECK(!attempt(false));
    BOOST_CHECK(log.Logged("DoAutomaticDenominating -- Nothing to do"));
    clientman.UpdateActivity();
    BOOST_CHECK(wallet->m_mixing_activity == interfaces::CoinJoin::Activity::TARGET_REACHED);
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(log.Logged("MakeCollateralAmountsOrdinary -- no collateral from ordinary funds"),
                        "the open attempt is the DFCN-scale attempt, whose maker finds nothing");
    BOOST_CHECK_MESSAGE(tx_count() == txes && !Spent(mixed) && !Spent(cand), "the DFCN-scale attempt never breaks an old denomination");

    // r16/R1: 0.001 DFCN at the 10.0001's address, which v23.0.0's first pass would spend with it (the control at the end).
    LockAllBut({mixed, mixed_small, cand});
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(tx_count() == txes && !Spent(mixed) && !Spent(mixed_small),
                        "the DFCN-scale attempt leaves a group with an old denomination out");

    // The recipe's 0.01 DFCN at an address of its own: closed, nothing to do; open, the maker makes the collateral from
    // it, and the attempt ends there.
    LockAllBut({mixed, mixed_small, cand, recipe});
    BOOST_CHECK(!attempt(false));
    BOOST_CHECK_MESSAGE(tx_count() == txes && !Spent(recipe), "a closed attempt is the old one, with nothing to do");
    BOOST_CHECK(attempt(true));
    BOOST_CHECK_MESSAGE(Spent(recipe) && !Spent(mixed) && !Spent(mixed_small) && !Spent(cand),
                        "the DFCN-scale attempt makes the collateral from the recipe's 0.01 DFCN");

    // A candidate the user locked is no work: the open attempt is the old one, with nothing to do.
    LockAllBut({mixed, recipe2});
    txes = tx_count();
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(log.Logged("DoAutomaticDenominating -- Nothing to do") && tx_count() == txes && !Spent(recipe2),
                        "a candidate the user locked gives no DFCN-scale work");

    // r13/R4 and r13/R7, one collateral input Q. The first attempt takes Q for its collateral transaction and walks the
    // queues: it takes the bit-5 queue, which the old walk leaves untried, and leaves the old bit's; no new queue starts,
    // and Q is free again. Then the user locks Q: the second has no free collateral and makes one from the recipe's
    // second 0.01 DFCN. Once that is mined, the third passes the presence check, makes a collateral transaction without Q
    // in place of the one it kept, and reaches the queue search.
    queues.Add(1 << 0);
    queues.Add(1 << 5);
    LockAllBut({mixed, cand, collateral, recipe2});
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK(log.Logged("JoinExistingDfcnScaleQueue -- dsq masternode is not in masternode list"));
    BOOST_CHECK_MESSAGE(queues.Tried(1 << 5) && !queues.Tried(1 << 0),
                        "the DFCN-scale walk takes the bit-5 queue and leaves the old bit's");
    BOOST_CHECK_EQUAL(session.GetStatus(/*fWaitForBlock=*/true).original, "No compatible Masternode found.");
    const bool free_after_no_queue{!locked(collateral)};
    BOOST_CHECK(free_after_no_queue);
    BOOST_CHECK(tx_count() == txes && !Spent(collateral));
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(collateral));
    const uint256 kept{CollateralTxHashForTest(session)};
    BOOST_CHECK(attempt(true));
    BOOST_CHECK_MESSAGE(Spent(recipe2) && !Spent(collateral) && locked(collateral) && !Spent(mixed) && !Spent(cand),
                        "without a free collateral the DFCN-scale attempt makes one from the 0.01 DFCN");
    BOOST_REQUIRE_EQUAL(tx_count(), txes + 1);
    const CTransactionRef made{spender(recipe2)};
    Confirm(made);
    txes = tx_count();
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(log.Logged("StartNewDfcnScaleQueue -- Can't find random Masternode."),
                        "with the new collateral the next attempt reaches the queue search");
    BOOST_CHECK_MESSAGE(tx_count() == txes && locked(collateral) && CollateralTxHashForTest(session) != kept,
                        "the third attempt makes another collateral transaction");
    const COutPoint third_coin{CollateralCoinForTest(session)};
    BOOST_CHECK_MESSAGE(third_coin != collateral, "the third attempt's collateral does not spend the coin the user locked");
    // The user frees Q and spends the coin of the third attempt's collateral, in a payment only the wallet knows of: the
    // fourth attempt does not keep that collateral, and takes Q.
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockCoin(collateral));
    CMutableTransaction payment;
    payment.vin.emplace_back(third_coin);
    payment.vout.emplace_back(CoinJoin::GetCollateralAmount(), p2pkh(NewWalletKey()));
    {
        LOCK2(wallet->cs_wallet, cs_main);
        BOOST_REQUIRE(wallet->SignTransaction(payment));
        wallet->CommitTransaction(MakeTransactionRef(payment), {}, {});
    }
    BOOST_REQUIRE(Spent(third_coin));
    BOOST_CHECK(!attempt(true));
    const bool spent_coin_left_out{CollateralCoinForTest(session) == collateral};
    BOOST_CHECK(spent_coin_left_out);
    txes = tx_count();
    BOOST_CHECK_MESSAGE(tosses == 0, "the old path's stops take no toss");

    // A new DFCN-scale queue starts only for a bit the wallet can still fill: the work read while C was free, C then
    // locked by the user, the start stops before it looks for a masternode; with C free again it looks for one.
    const auto work{wallet->GetDfcnScaleMixingWork()};
    BOOST_REQUIRE(work[0] == amount);
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(cand));
    BOOST_CHECK(!StartNewDfcnScaleQueueForTest(session, work, *m_node.connman));
    BOOST_CHECK_MESSAGE(session.GetStatus(/*fWaitForBlock=*/true).original == "Can't mix: no compatible inputs found!",
                        "a new DFCN-scale queue starts only for a bit the wallet can still fill");
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockCoin(cand));
    BOOST_CHECK(!StartNewDfcnScaleQueueForTest(session, work, *m_node.connman));
    BOOST_CHECK_EQUAL(session.GetStatus(/*fWaitForBlock=*/true).original, "Can't find random Masternode.");

    // r18/R3 and r19/R1: an unconfirmed 0.0004 collateral without an InstantSend lock. Paid by another party (X), it is
    // not present to HasCollateralInputs() but is to HasCollateralInputs(false): the attempt waits, before the maker.
    // Made by the wallet from its own confirmed coins (F2), it is present, and the attempt goes on past its collateral
    // step to the queue search.
    CMutableTransaction ext;
    ext.vin.emplace_back(out(x, COIN / 500));
    const CScript ext_script{p2pkh(NewWalletKey())};
    ext.vout.emplace_back(CoinJoin::GetMaxCollateralAmount(), ext_script);
    FillableSigningProvider x_keys;
    BOOST_REQUIRE(x_keys.AddKey(x));
    BOOST_REQUIRE(SignSignature(x_keys, *pay, ext, 0, SIGHASH_ALL));
    const CTransactionRef ext_tx{MakeTransactionRef(ext)};
    BOOST_REQUIRE(WITH_LOCK(cs_main, return m_node.chainman->ProcessTransaction(ext_tx).m_result_type) ==
                  MempoolAcceptResult::ResultType::VALID);
    wallet->transactionAddedToMempool(ext_tx, /*nAcceptTime=*/GetTime(), /*mempool_sequence=*/0);
    LockAllBut({mixed, cand, OutputOf(ext_tx, ext_script, CoinJoin::GetMaxCollateralAmount())});
    BOOST_REQUIRE(!wallet->HasCollateralInputs() && wallet->HasCollateralInputs(/*fOnlyConfirmed=*/false));
    txes = tx_count();
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(!log.Logged("MakeCollateralAmountsOrdinary") && tx_count() == txes,
                        "an unconfirmed collateral from another party makes the attempt wait before the maker");
    LockAllBut({out(f2, 2 * COIN)});
    const CScript own_script{p2pkh(NewWalletKey())};
    const CTransactionRef own_tx{PayOutputs({{own_script, CoinJoin::GetMaxCollateralAmount()}}, false)};
    LockAllBut({mixed, cand, OutputOf(own_tx, own_script, CoinJoin::GetMaxCollateralAmount())});
    BOOST_REQUIRE(wallet->HasCollateralInputs());
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(session.GetStatus(/*fWaitForBlock=*/true).original == "No compatible Masternode found.",
                        "an unconfirmed collateral the wallet made is present, and the attempt goes on");

    // Plan decision 2: an unconfirmed old denomination of the wallet's own (F pays 1.00001 into the mempool) makes the
    // DFCN-scale attempt wait in single-session mode, as v23.0.0's attempt waits; with several sessions it goes on.
    LockAllBut({out(f, 5 * COIN)});
    PayOutputs({{p2pkh(NewWalletKey()), CoinJoin::DenominationToAmount(1 << 1)}}, false);
    std::set<COutPoint> keep{mixed, cand, collateral};
    for (uint32_t i = 0; i < made->vout.size(); ++i) keep.emplace(made->GetHash(), i);
    LockAllBut(keep);
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->GetBalance().m_denominated_untrusted_pending) > 0);
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(session.GetStatus(/*fWaitForBlock=*/true).original ==
                            "Found unconfirmed denominated outputs, will wait till they confirm to continue.",
                        "the DFCN-scale attempt waits for unconfirmed old denominations too");
    CCoinJoinClientOptions::SetMultiSessionEnabled(true);
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_EQUAL(session.GetStatus(/*fWaitForBlock=*/true).original, "No compatible Masternode found.");
    CCoinJoinClientOptions::SetMultiSessionEnabled(false);

    // Not enough funds to mix (the old target raised, nothing to mix but 0.0005): closed, the old path stops; open, the
    // DFCN-scale attempt makes a collateral from the 0.0005.
    CCoinJoinClientOptions::SetAmount(DEFAULT_COINJOIN_AMOUNT);
    LockAllBut({cand, tiny});
    txes = tx_count();
    BOOST_CHECK(!attempt(false));
    BOOST_CHECK(log.Logged("DoAutomaticDenominating -- Not enough funds to mix.") && tx_count() == txes && !Spent(tiny));
    BOOST_CHECK(attempt(true));
    BOOST_CHECK_MESSAGE(Spent(tiny) && !Spent(cand), "where the old path has not enough funds the DFCN-scale attempt runs");
    BOOST_CHECK_MESSAGE(session.GetStatus(/*fWaitForBlock=*/true).original.empty(),
                        "the DFCN-scale attempt clears an earlier stop status");

    // The coin toss where the old path goes on (the old target not reached, the 1.00001 denomination D to mix, no
    // collateral, a candidate), one toss each: heads, the DFCN-scale attempt, whose maker leaves D's group out; tails,
    // the old path, whose maker breaks D in its second pass, as v23.0.0. (Right after a new transaction, so that the
    // wallet's cached anonymizable groups are this wallet's: a lock does not refresh them, inherited.)
    LockAllBut({cand, d_denom});
    BOOST_CHECK_MESSAGE(tosses == 0, "the not-enough-funds stop takes no toss either");
    toss_result = true;
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(log.Logged("MakeCollateralAmountsOrdinary -- no collateral from ordinary funds") && !Spent(d_denom) &&
                            tosses == 1,
                        "on heads the DFCN-scale attempt runs where the old path goes on");
    toss_result = false;
    BOOST_CHECK(attempt(true));
    BOOST_CHECK_MESSAGE(Spent(d_denom) && !Spent(cand) && tosses == 2, "on tails the old path runs where it goes on");

    // r19/R2: a small old denomination and a candidate. Closed: not enough funds, no maker; open: the DFCN-scale maker
    // leaves the denomination's group out. Either way the denomination stays.
    LockAllBut({cand, small_denom});
    txes = tx_count();
    BOOST_CHECK(!attempt(false));
    BOOST_CHECK(log.Logged("DoAutomaticDenominating -- Not enough funds to mix."));
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK_MESSAGE(log.Logged("MakeCollateralAmountsOrdinary -- no collateral from ordinary funds") &&
                            tx_count() == txes && !Spent(small_denom),
                        "neither attempt breaks the small old denomination, and the open one asks the maker");
    BOOST_CHECK_MESSAGE(tosses == 2, "the two tosses of the third point are the case's only tosses");

    // Control, v23.0.0's maker on the r16/R1 wallet: its first pass spends the 10.0001 with the 0.001 DFCN.
    LockAllBut({mixed, mixed_small});
    BOOST_CHECK(MakeCollateralAmountsForTest(session));
    BOOST_CHECK(Spent(mixed) && Spent(mixed_small));
}

// A payment from fully mixed coins has no change: what they hold more than the amount is the fee, 0.1 at most here, as with -maxtxfee. The choice of coins
// tries sums at random.
// Where it fails for its coins, the wallet goes through the sums that they make, from the least up. The payments here failed before the change, whatever
// the random numbers were.
BOOST_FIXTURE_TEST_CASE(coinjoin_a_mixed_payment_is_looked_for, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        const CFeeRate min_relay_fee{minRelayTxFee}; // which another test may have changed
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
            minRelayTxFee = min_relay_fee;
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1);
    minRelayTxFee = CFeeRate(DEFAULT_MIN_RELAY_TX_FEE);
    const auto new_script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const auto foreign = [](unsigned char n) { return GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, n)))); };
    // Coins of an amount, and mixes of them that are made up, as the wallet counts them
    const auto new_mixed_coins = [&](CAmount amount, size_t number, bool compressed = true) {
        std::vector<COutPoint> coins;
        while (coins.size() < number) {
            const CScript script{new_script()};
            COutPoint coin{OutputOf(PayOutputs({{script, amount}}, true), script, amount)};
            for (int round{0}; round < 1 + CCoinJoinClientOptions::GetRandomRounds(); ++round) {
                const CScript to{GetScriptForDestination(PKHash(NewWalletKey(compressed).GetPubKey()))};
                CMutableTransaction mtx;
                mtx.vin.emplace_back(coin, CScript() << std::vector<unsigned char>(71, SIGHASH_ALL | SIGHASH_ANYONECANPAY) << std::vector<unsigned char>(33, 2));
                mtx.vin.emplace_back(COutPoint{InsecureRand256(), 0});
                mtx.vout.emplace_back(amount, to);
                mtx.vout.emplace_back(amount, foreign(2));
                std::sort(mtx.vin.begin(), mtx.vin.end(), CompareInputBIP69());
                std::sort(mtx.vout.begin(), mtx.vout.end(), CompareOutputBIP69());
                const CTransactionRef tx{MakeTransactionRef(mtx)};
                const CBlockIndex* block{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain()[m_node.chainman->ActiveChain().Height() - 10])};
                BOOST_REQUIRE(wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)));
                coin = OutputOf(tx, to, amount);
            }
            BOOST_REQUIRE(wallet->IsFullyMixed(coin));
            coins.push_back(coin);
        }
        return coins;
    };
    wallet->m_max_mixed_surplus = 0;
    const CAmount tenth{CoinJoin::DenominationToAmount(1 << 2)}, hundredth{CoinJoin::DenominationToAmount(1 << 3)};
    BOOST_REQUIRE(tenth == 10000100 && hundredth == 1000010);
    const std::vector<COutPoint> large{new_mixed_coins(CoinJoin::DenominationToAmount(1 << 5), 1)}, one{new_mixed_coins(CoinJoin::DenominationToAmount(1 << 1), 1)},
                                 tenths{new_mixed_coins(tenth, 9)}, hundredths{new_mixed_coins(hundredth, 9)};
    // The payments can take these coins, and no others.
    const auto only = [&](const std::vector<std::pair<const std::vector<COutPoint>&, size_t>>& coins) {
        LOCK(wallet->cs_wallet);
        for (const auto* all : {&large, &one, &tenths, &hundredths}) {
            for (const COutPoint& coin : *all) wallet->LockCoin(coin);
        }
        for (const auto& [all, number] : coins) {
            for (size_t n{0}; n < number; ++n) wallet->UnlockCoin(all[n]);
        }
    };
    CCoinControl coin_control;
    coin_control.UseCoinJoin(true);
    CTransactionRef tx;
    bilingual_str error;
    const auto pay = [&](const std::vector<CRecipient>& recipients, CAmount rate) -> CAmount { // the fee, or -1
        tx.reset();
        coin_control.m_feerate = CFeeRate(rate);
        CAmount fee{0};
        int change_pos{-1};
        FeeCalculation fee_calc;
        return wallet->CreateTransaction(recipients, tx, fee, change_pos, error, coin_control, fee_calc) ? fee : -1;
    };
    const auto keys = [&] { LOCK(wallet->cs_wallet); return std::make_pair(wallet->GetKeyPoolSize(), int64_t{wallet->nKeysLeftSinceAutoBackup}); };

    // The eighteen small coins hold just the amount, and the network asks for 2690 * 3500 = 9415000 for them. The choice at random looks from there on, for
    // at least 108415990 then, and has nothing within the limit. One coin of 1.00001 pays: the network asks for 191 * 3500 = 668500, and it holds 1000010 more.
    only({{one, 1}, {tenths, 9}, {hundredths, 9}});
    const CAmount small{9 * tenth + 9 * hundredth};
    BOOST_REQUIRE(wallet->TopUpKeyPool()); // as the first try does
    const auto keys_before{keys()};
    BOOST_CHECK_EQUAL(pay({{foreign(1), small, false}}, 3500000), hundredth);
    BOOST_REQUIRE(tx && tx->vin.size() == 1);
    BOOST_CHECK(tx->vin[0].prevout == one[0]);
    BOOST_CHECK(keys() == keys_before); // for a change that there is not
    // To a BLS address the first try makes a key for that, as before, and the second one none.
    const CScript bls{wallet->GenerateNewBLSChangeAddress()};
    BOOST_REQUIRE(!bls.empty());
    const size_t bls_keys{wallet->GetBLSAddresses().size()};
    BOOST_CHECK_EQUAL(pay({{bls, small, false}}, 3500000), hundredth);
    BOOST_CHECK_EQUAL(wallet->GetBLSAddresses().size(), bls_keys + 1);
    // Not for coins that the user picked, which are all spent, nor where the coins of an address have to go together
    coin_control.Select(one[0]);
    coin_control.Select(tenths[0]);
    BOOST_CHECK_EQUAL(pay({{foreign(1), small, false}}, 3500000), -1);
    coin_control.UnSelectAll();
    coin_control.m_avoid_partial_spends = true;
    BOOST_CHECK_EQUAL(pay({{foreign(1), small, false}}, 3500000), -1);
    coin_control.m_avoid_partial_spends = false;

    // The coin holds 100000 more, and the network asks for 191 * 523.566 = 100001: the choice at random takes it again and again.
    only({{large, 1}, {hundredths, 1}});
    BOOST_CHECK_EQUAL(pay({{foreign(1), 100 * COIN, false}}, 523566), 100000 + hundredth);
    BOOST_CHECK(tx && tx->vin.size() == 2);

    // Nine coins hold the amount, but the payment with 2920 outputs is too large with them: 12 + 2920 * 34 + 9 * 147 = 100615.
    only({{tenths, 1}, {hundredths, 9}});
    BOOST_CHECK_EQUAL(pay(std::vector<CRecipient>(2920, {foreign(1), 3080, false}), 1000), tenth - 2920 * 3080);
    BOOST_CHECK(tx && tx->vin.size() == 1);

    // The recipient who pays the network has 1000, less than the 1401 that it asks for with nine coins, and more than the 225 with one.
    BOOST_CHECK_EQUAL(pay({{foreign(1), 2920 * 3080 - 1000, false}, {foreign(2), 1000, true}}, 1000), tenth - 2920 * 3080 + 225);
    BOOST_CHECK(tx && tx->vin.size() == 1);
    // No second search where two pay it
    BOOST_CHECK_EQUAL(pay({{foreign(1), 2920 * 3080 - 1000, true}, {foreign(2), 1000, true}}, 2000), -1);

    // Where no sum does, the payment fails as before, and the message names an amount that the coin can pay.
    only({{large, 1}});
    const std::string do_not_fit{"Mixed coins are spent whole and without change. The wallet found none that pay this amount with a fee of at most 0.10 DFCN. Please try another amount."};
    BOOST_CHECK_EQUAL(pay({{foreign(1), 95 * COIN, false}}, 1000), -1);
    BOOST_CHECK_EQUAL(error.original, do_not_fit + " The mixed coins can make up 100.00 DFCN.");

    // It names a round one below, too, and each can be sent then. The trials take no key of the wallet.
    const auto named = [&](CAmount amount, CAmount rate) {
        BOOST_CHECK_EQUAL(pay({{foreign(1), amount, false}}, rate), -1);
        std::vector<CAmount> amounts;
        const size_t at{error.original.find("The mixed coins can make up ")};
        if (at == std::string::npos) return amounts;
        std::istringstream words{error.original.substr(at)};
        for (std::string word; words >> word;) {
            if (const auto money{ParseMoney(word)}) amounts.push_back(*money);
        }
        return amounts;
    };
    only({{large, 1}, {one, 1}, {tenths, 9}, {hundredths, 9}});
    const auto keys_left{keys()};
    // All small coins hold 1.9900199, and 1.99 leaves less than the 2837 that the network asks for with them.
    BOOST_CHECK(named(50 * COIN, 1000) == (std::vector<CAmount>{COIN * 1989 / 1000, 100 * COIN}));
    BOOST_CHECK(keys() == keys_left);
    for (const CAmount amount : {2 * COIN, 5 * COIN, 50 * COIN, 99 * COIN, 103 * COIN}) {
        const auto amounts{named(amount, 1000)};
        // While the amount is typed they are named without a payment, but where all coins are not enough, as for 103.
        const auto typed{WITH_LOCK(wallet->cs_wallet, return wallet->MixedAmountsInstead({foreign(1), amount, false}, CFeeRate(1000)))};
        BOOST_CHECK(typed == (amount == 103 * COIN ? std::pair<CAmount, CAmount>{0, 0} : std::make_pair(amounts.at(0), amounts.at(1))));
        BOOST_CHECK_EQUAL(amounts.size(), amount == 103 * COIN ? 1U : 2U);
        for (const CAmount can : amounts) BOOST_CHECK_MESSAGE(pay({{foreign(1), can, false}}, 1000) >= 0, FormatMoney(can));
    }
    // Coins for an amount that the choice at random fails for again and again are found by the search after it.
    only({{large, 1}, {hundredths, 1}});
    BOOST_CHECK(named(150 * COIN, 523566) == std::vector<CAmount>{100 * COIN});
    BOOST_CHECK_EQUAL(pay({{foreign(1), 100 * COIN, false}}, 523566), 100000 + hundredth);
    // None is named where the payment of it could cost more: under a higher limit, and, last, with a coin of another size among them.
    wallet->m_default_max_tx_fee = DEFAULT_TRANSACTION_MAXFEE + 1;
    BOOST_CHECK(named(150 * COIN, 1000).empty());
    wallet->m_default_max_tx_fee = DEFAULT_TRANSACTION_MAXFEE;
    BOOST_CHECK(!named(150 * COIN, 1000).empty());
    // Nor for an amount that there cannot be
    BOOST_CHECK(named(std::numeric_limits<CAmount>::max(), 1000).empty());
    // The highest rate that there can be is no reason for a number that does not fit.
    BOOST_CHECK_EQUAL(pay({{foreign(1), 100 * COIN, false}}, MAX_MONEY), -1);
    BOOST_CHECK_EQUAL(GetMinimumFee(*wallet, 191, coin_control, nullptr), MAX_MONEY / 1000 * 191);
    BOOST_CHECK(named(150 * COIN, MAX_MONEY).empty());
    BOOST_CHECK(!named(150 * COIN, 1000).empty());
    new_mixed_coins(hundredth, 1, /*compressed=*/false);
    BOOST_CHECK(named(150 * COIN, 1000).empty());
}

// What the coins of a payment from fully mixed coins only hold more than it needs can be 1 DFCN more than -maxtxfee, unless the user gave that, but no more
// than a hundredth of the payment. Before
// the change it was 0.1 with what the network asks for. That has the same limit as before. Such a payment
// goes to the node before anything else, and only then.
BOOST_FIXTURE_TEST_CASE(coinjoin_a_mixed_payment_can_hold_more, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        const CFeeRate min_relay_fee{minRelayTxFee}; // which another test may have changed
        const CFeeRate dust_relay_fee{::dustRelayFee};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
            minRelayTxFee = min_relay_fee;
            ::dustRelayFee = dust_relay_fee;
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1);
    minRelayTxFee = CFeeRate(DEFAULT_MIN_RELAY_TX_FEE);
    const CAmount large{CoinJoin::DenominationToAmount(1 << 5)}, smaller{CoinJoin::DenominationToAmount(1 << 1)}; // 100.001 and 1.00001
    const auto new_script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const auto foreign = [](unsigned char n) { return GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, n)))); };
    // A coin, and mixes of it that are made up, as the wallet counts them; the last one can be unconfirmed.
    const auto new_mixed_coin = [&](CAmount amount, bool compressed = true, bool final = true, bool confirmed = true) {
        COutPoint coin;
        const int rounds{1 + CCoinJoinClientOptions::GetRandomRounds()};
        for (int round{-1}; round < rounds; ++round) {
            const CScript to{GetScriptForDestination(PKHash(NewWalletKey(compressed).GetPubKey()))};
            CMutableTransaction mtx;
            mtx.vin.emplace_back(COutPoint{InsecureRand256(), 0}, CScript(), final ? CTxIn::SEQUENCE_FINAL : 0);
            mtx.vout.emplace_back(amount, to);
            if (!final) mtx.nLockTime = 1000; // more than the height here
            if (round >= 0) {
                mtx.vin.emplace_back(coin, CScript() << std::vector<unsigned char>(71, SIGHASH_ALL | SIGHASH_ANYONECANPAY) << std::vector<unsigned char>(33, 2));
                mtx.vout.emplace_back(amount, foreign(2));
            }
            std::sort(mtx.vin.begin(), mtx.vin.end(), CompareInputBIP69());
            std::sort(mtx.vout.begin(), mtx.vout.end(), CompareOutputBIP69());
            const CTransactionRef tx{MakeTransactionRef(mtx)};
            const CBlockIndex* block{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain()[m_node.chainman->ActiveChain().Height() - 10])};
            BOOST_REQUIRE(wallet->AddToWallet(tx, confirmed || round + 1 < rounds ? CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, block->nHeight, block->GetBlockHash(), 1) : CWalletTx::Confirmation()));
            coin = OutputOf(tx, to, amount);
        }
        BOOST_REQUIRE(wallet->IsFullyMixed(coin));
        return coin;
    };
    for (int n{0}; n < 2; ++n) new_mixed_coin(large);
    CCoinControl coin_control;
    coin_control.UseCoinJoin(true);
    bool sends{true}; // as without -walletbroadcast=0
    const auto pay = [&](CAmount amount, CAmount rate = 1000, bool subtract_fee = false) -> std::pair<CAmount, std::string> { // the fee, or why there is no payment
        CTransactionRef tx;
        CAmount fee{0};
        int change_pos{-1};
        bilingual_str error;
        coin_control.m_feerate = CFeeRate(rate);
        FeeCalculation fee_calc;
        wallet->SetBroadcastTransactions(sends);
        const bool made{wallet->CreateTransaction({{foreign(1), amount, subtract_fee}}, tx, fee, change_pos, error, coin_control, fee_calc)};
        wallet->SetBroadcastTransactions(false); // the test's own transactions go into blocks only
        if (made) return {fee, ""};
        return {-1, error.original};
    };
    const auto refused = [&](const std::pair<CAmount, std::string>& paid, const std::string& limit) {
        return paid.first == -1 && paid.second.rfind("Mixed coins are spent whole and without change. The wallet found none that pay this amount with a fee of at most " + limit + " DFCN. Please try another amount.", 0) == 0;
    };
    const std::string too_high{"Fee exceeds maximum configured by user (e.g. -maxtxfee, maxfeerate)"};
    BOOST_CHECK(pay(2 * large - COIN / 2) == std::make_pair(COIN / 2, std::string{}));
    const CAmount most{COIN / 10 + COIN};
    BOOST_CHECK(pay(2 * large - most) == std::make_pair(most, std::string{}));
    BOOST_CHECK(refused(pay(2 * large - most - 1), "1.10"));
    // What is said while an amount is typed: with the same limit, and only where the coins hold enough
    const auto typed = [&](CAmount amount, CAmount rate = 1000, bool subtract_fee = false) {
        LOCK(wallet->cs_wallet);
        wallet->SetBroadcastTransactions(sends);
        const auto amounts{wallet->MixedAmountsInstead({foreign(1), amount, subtract_fee}, CFeeRate(rate))};
        wallet->SetBroadcastTransactions(false);
        return amounts;
    };
    const std::pair<CAmount, CAmount> none{0, 0}, both{100 * COIN, 200 * COIN};
    BOOST_CHECK(typed(150 * COIN) == both && typed(2 * large - most - 1) == both);
    BOOST_CHECK(typed(2 * large - most) == none && typed(2 * large) == none && typed(250 * COIN) == none && typed(std::numeric_limits<CAmount>::max()) == none);
    // All that a coin holds can be paid by it only if the recipient pays the fee.
    BOOST_CHECK(typed(large) == both && typed(large, 1000, /*subtract_fee=*/true) == none);
    // Such a recipient gets no such payment as above, that holds more than the 0.1 of all others: other amounts are named, and these can be paid so.
    for (const CAmount more : {COIN / 2, most, COIN / 10 + 1}) {
        BOOST_CHECK(typed(2 * large - more) == none);
        BOOST_CHECK(typed(2 * large - more, 1000, /*subtract_fee=*/true) == both);
        BOOST_CHECK(refused(pay(2 * large - more, 1000, /*subtract_fee=*/true), "0.10"));
    }
    BOOST_CHECK(typed(2 * large - COIN / 10, 1000, /*subtract_fee=*/true) == none);
    for (const CAmount amount : {both.first, both.second}) BOOST_CHECK_GE(pay(amount, 1000, /*subtract_fee=*/true).first, 0);
    {
        // Nor is one named that leaves the recipient less than this node takes (-dustrelayfee): of 100 and 200 only the second is more here.
        ::dustRelayFee = CFeeRate{600 * COIN};
        BOOST_CHECK(typed(2 * large - COIN / 2, 1000, /*subtract_fee=*/true) == std::make_pair(CAmount{0}, both.second));
        BOOST_CHECK_LT(pay(both.first, 1000, /*subtract_fee=*/true).first, 0);
        BOOST_CHECK_GE(pay(both.second, 1000, /*subtract_fee=*/true).first, 0);
        BOOST_CHECK(typed(150 * COIN) == std::make_pair(CAmount{0}, both.second));
        ::dustRelayFee = restore_options.dust_relay_fee;
    }
    // The amounts leave the network what it asks for: 191 bytes at 0.01 for a kB are more than the 0.001 beside 100. Nothing is named where it asks for more than 0.1.
    const auto dear{typed(150 * COIN, COIN / 100)};
    BOOST_CHECK(dear == std::make_pair(COIN * 9999 / 100, COIN * 19999 / 100));
    for (const CAmount amount : {dear.first, dear.second}) BOOST_CHECK_GE(pay(amount, COIN / 100).first, 191000);
    BOOST_CHECK(typed(150 * COIN, 100000000) == none);
    // A coin that is locked, or not confirmed, is in no amount that is named. But one that would pay lets nobody say that the amount cannot be paid: it can be free soon.
    const COutPoint locked{new_mixed_coin(smaller)};
    // A small payment has the limit of all others and a hundredth of itself: the coin of 1.00001 pays no 0.01, for a fee of 0.99. The wallet has no other
    // amount near it to name, but the one that the coin is made for.
    BOOST_CHECK(refused(pay(COIN / 100), "0.1001") && typed(COIN / 100) == std::make_pair(CAmount{0}, COIN));
    BOOST_CHECK(refused(pay(COIN / 2), "0.105") && typed(COIN / 2) == std::make_pair(CAmount{0}, COIN));
    const CAmount enough{smaller - (COIN / 10 + COIN * 89 / 10000)}; // 0.89111: the coin holds 0.1089 more, and the limit is 0.1089111
    BOOST_CHECK(pay(enough) == std::make_pair(smaller - enough, std::string{}) && typed(enough) == none);
    BOOST_CHECK(pay(enough - COIN / 1000).first == -1 && typed(enough - COIN / 1000) == std::make_pair(CAmount{0}, COIN));
    for (const CAmount more : {COIN / 2, COIN * 1089 / 1000}) BOOST_CHECK(pay(large - more) == std::make_pair(more, std::string{}));
    BOOST_CHECK(refused(pay(large - COIN * 109 / 100), "1.08911") && typed(large - COIN * 109 / 100) == std::make_pair(COIN, 100 * COIN));
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(locked));
    BOOST_CHECK(typed(50 * COIN) == std::make_pair(CAmount{0}, 100 * COIN) && typed(COIN) == none);
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockCoin(locked));
    BOOST_CHECK(typed(50 * COIN) == std::make_pair(COIN, 100 * COIN) && typed(COIN) == none);
    // The rounds of a small coin are those that the wallet has worked out for its balance: they are not asked for here.
    wallet->ClearCoinJoinRoundsCache();
    BOOST_CHECK(typed(50 * COIN) == none);
    wallet->GetBalance();
    BOOST_CHECK(typed(50 * COIN) == std::make_pair(COIN, 100 * COIN));
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(locked));
    BOOST_CHECK(typed(10 * COIN) == std::make_pair(CAmount{0}, 100 * COIN));
    const COutPoint unconfirmed{new_mixed_coin(CoinJoin::DenominationToAmount(1 << 0), /*compressed=*/true, /*final=*/true, /*confirmed=*/false)}; // 10.0001
    BOOST_CHECK(typed(10 * COIN) == none && typed(50 * COIN) == std::make_pair(CAmount{0}, 100 * COIN));
    { // Confirmed, and locked: the wallet pays no more than 0.1 for want of a coin that can come any moment
        LOCK(wallet->cs_wallet);
        const CBlockIndex* block{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain()[m_node.chainman->ActiveChain().Height() - 10])};
        const CTransactionRef last{wallet->mapWallet.at(unconfirmed.hash).tx};
        BOOST_REQUIRE(wallet->AddToWallet(last, CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)));
        BOOST_REQUIRE(wallet->LockCoin(unconfirmed));
    }
    // A recipient who pays the fee gets something of an amount that is named: not for a coin that is worth less than that fee.
    const COutPoint least{new_mixed_coin(CoinJoin::DenominationToAmount(1 << 3))}; // 0.0100001
    BOOST_CHECK(typed(50 * COIN, 1000, /*subtract_fee=*/true) == std::make_pair(COIN / 100, 100 * COIN));
    BOOST_CHECK(typed(50 * COIN, 6000000, /*subtract_fee=*/true) == std::make_pair(CAmount{0}, 100 * COIN));
    // Also where this node takes any output (-dustrelayfee=0): at the first of these rates the fee is just the 0.01, at the other one 1 less.
    ::dustRelayFee = CFeeRate{0};
    BOOST_CHECK(typed(50 * COIN, 5235603, /*subtract_fee=*/true) == std::make_pair(CAmount{0}, 100 * COIN));
    BOOST_CHECK(typed(50 * COIN, 5235602, /*subtract_fee=*/true) == std::make_pair(COIN / 100, 100 * COIN));
    ::dustRelayFee = restore_options.dust_relay_fee;
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(least));
    // Nothing is said while CoinJoin is off, nor under a higher limit that the user gave, nor where used addresses are avoided or another wallet signs.
    CCoinJoinClientOptions::SetEnabled(false);
    BOOST_CHECK(typed(150 * COIN) == none);
    CCoinJoinClientOptions::SetEnabled(true);
    wallet->m_default_max_tx_fee = DEFAULT_TRANSACTION_MAXFEE + 1;
    BOOST_CHECK(typed(150 * COIN) == none);
    wallet->m_default_max_tx_fee = DEFAULT_TRANSACTION_MAXFEE;
    for (const uint64_t flag : {WALLET_FLAG_AVOID_REUSE, WALLET_FLAG_DISABLE_PRIVATE_KEYS}) {
        wallet->SetWalletFlag(flag);
        BOOST_CHECK(typed(150 * COIN) == none);
        wallet->UnsetWalletFlag(flag);
        BOOST_CHECK(typed(150 * COIN) == both);
    }
    // Not if the recipient pays the fee
    BOOST_CHECK(refused(pay(large - COIN / 2, 1000, /*subtract_fee=*/true), "0.10"));
    // What the network asks for has its limit of 0.1, though the coin would hold enough for it: 191 * 100000 = 19100000 here.
    BOOST_CHECK(refused(pay(large - COIN / 2, 100000000), "0.10"));
    BOOST_CHECK(refused(pay(large - COIN / 2, MAX_MONEY), "0.10"));
    // Not for coins that the user picked
    const COutPoint picked{new_mixed_coin(large)};
    coin_control.Select(picked);
    BOOST_CHECK_EQUAL(pay(large - COIN / 2).second, too_high);
    coin_control.UnSelectAll();
    // With -maxtxfee given, and where the wallet does not send it now: whoever does later has the limit of all payments.
    wallet->m_max_mixed_surplus = 0;
    BOOST_CHECK(refused(pay(2 * large - COIN / 2), "0.10"));
    wallet->m_max_mixed_surplus = DEFAULT_MAX_MIXED_SURPLUS;
    sends = false;
    BOOST_CHECK(refused(pay(2 * large - COIN / 2), "0.10"));
    sends = true;
    BOOST_CHECK(pay(2 * large - COIN / 2) == std::make_pair(COIN / 2, std::string{}));

    // Beside smaller coins, too, the payment takes those that hold the least more, and the next sum where that is not enough for the network.
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(picked));
    for (int n{0}; n < 9; ++n) new_mixed_coin(smaller);
    for (int n{0}; n < 10; ++n) BOOST_CHECK(pay(2 * large - COIN / 2) == std::make_pair(COIN / 2, std::string{}));
    BOOST_CHECK(pay(2 * large - 100) == std::make_pair(smaller + 100, std::string{}));

    // Two coins of 10000.1 pay 20000 with what they hold more. The message names amounts within the limit of all payments, as before.
    std::set<COutPoint> free;
    for (int n{0}; n < 2; ++n) free.insert(new_mixed_coin(CoinJoin::DenominationToAmount(1 << 7)));
    LockAllBut(free);
    const auto names = [&](const std::string& amounts) {
        const std::string message{pay(15000 * COIN).second};
        BOOST_CHECK_MESSAGE(message.find(" The mixed coins can make up " + amounts + " DFCN.") != std::string::npos, message);
    };
    BOOST_CHECK(pay(20000 * COIN) == std::make_pair(COIN / 5, std::string{}));
    names("10000.00 or 20000.10");
    BOOST_CHECK(typed(15000 * COIN) == std::make_pair(10000 * COIN, 20000 * COIN + COIN / 10));

    // A coin of an uncompressed key is larger, and the search leaves it out. As it could cost less, the limit is what it was: below, one of these would pay with
    // 0.02, which no search finds, and the payment is not made with 0.92 instead.
    free.insert(new_mixed_coin(CoinJoin::DenominationToAmount(1 << 2), /*compressed=*/false));
    LockAllBut(free);
    BOOST_CHECK(refused(pay(20000 * COIN), "0.10"));
    const COutPoint uncompressed{new_mixed_coin(CoinJoin::DenominationToAmount(1 << 2), /*compressed=*/false)};
    std::set<COutPoint> hundredths;
    while (hundredths.size() < 99) hundredths.insert(new_mixed_coin(CoinJoin::DenominationToAmount(1 << 3)));
    const COutPoint one{new_mixed_coin(smaller)};
    free = hundredths;
    free.insert({one, uncompressed});
    LockAllBut(free);
    BOOST_CHECK_EQUAL(pay(8000080, 8000000).first, -1);

    // Of nineteen coins of one size the eighteen small ones hold less, but cost a recipient who pays the fee more than the large one. The search within the
    // limit of all payments goes on to that, as before: 0.01901 that it holds more, and 191 bytes.
    free = {one};
    for (int n{0}; n < 9; ++n) free.insert({*std::next(hundredths.begin(), n), new_mixed_coin(CoinJoin::DenominationToAmount(1 << 2))});
    LockAllBut(free);
    BOOST_CHECK(pay(98100000, 3700000, /*subtract_fee=*/true) == std::make_pair(CAmount{1901000 + 706700}, std::string{}));

    // Without an estimate, and without a rate for that, there is no payment.
    LockAllBut({one});
    const CFeeRate fallback_fee{wallet->m_fallback_fee};
    const bool allow_fallback_fee{wallet->m_allow_fallback_fee};
    wallet->m_fallback_fee = CFeeRate(0);
    wallet->m_allow_fallback_fee = false;
    {
        CCoinControl estimates;
        estimates.UseCoinJoin(true);
        CTransactionRef tx;
        CAmount fee{0};
        int change_pos{-1};
        bilingual_str error;
        FeeCalculation fee_calc;
        wallet->SetBroadcastTransactions(true);
        BOOST_CHECK(!wallet->CreateTransaction({{foreign(1), COIN * 895 / 1000, false}}, tx, fee, change_pos, error, estimates, fee_calc)); // 1.00001 would do
        wallet->SetBroadcastTransactions(false);
        BOOST_CHECK_EQUAL(error.original, "Fee estimation failed. Fallbackfee is disabled. Wait a few blocks or enable -fallbackfee.");
    }
    wallet->m_fallback_fee = fallback_fee;
    wallet->m_allow_fallback_fee = allow_fallback_fee;
    // A coin that cannot be spent at this height yet could cost less, too, by the time that the payment is made.
    BOOST_CHECK(pay(COIN * 895 / 1000) == std::make_pair(smaller - COIN * 895 / 1000, std::string{}));
    new_mixed_coin(CoinJoin::DenominationToAmount(1 << 2), /*compressed=*/true, /*final=*/false);
    BOOST_CHECK(refused(pay(COIN * 895 / 1000), "0.10"));
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());

    // Such a payment is recorded and sent once. If the node does not accept it, it stays, and whoever made it is told, and can abandon it. These are coins that the
    // node has.
    const CAmount ten{CoinJoin::DenominationToAmount(1 << 0)}; // 10.0001
    const auto real_coin = [&] {
        WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
        const CScript script{new_script()};
        COutPoint coin{OutputOf(PayOutputs({{script, ten}}, true), script, ten)};
        for (int round{0}; round < 1 + CCoinJoinClientOptions::GetRandomRounds(); ++round) coin = MixOnce(coin, ten, new_script());
        BOOST_REQUIRE(wallet->IsFullyMixed(coin));
        return coin;
    };
    CScript payee{foreign(1)};
    const CAmount high_fee{COIN * 15 / 100}; // over the 0.1 of all payments, and within the hundredth more of one of ten
    const auto make = [&](const COutPoint& coin, CAmount fee, bilingual_str& error) { // a payment from this coin, null if there is none
        LockAllBut({coin});
        CTransactionRef tx;
        CAmount paid{0};
        int change_pos{-1};
        FeeCalculation fee_calc;
        coin_control.m_feerate = CFeeRate(1000);
        wallet->SetBroadcastTransactions(true);
        const bool made{wallet->CreateTransaction({{payee, ten - fee, false}}, tx, paid, change_pos, error, coin_control, fee_calc)};
        wallet->SetBroadcastTransactions(false);
        if (!made) return CTransactionRef{};
        BOOST_CHECK(paid == fee && tx->vin.size() == 1 && tx->vin.at(0).prevout == coin);
        return tx;
    };
    const auto commit = [&](const CTransactionRef& tx, const mapValue_t& marks, bilingual_str& why) {
        wallet->SetBroadcastTransactions(true);
        const auto result{wallet->CommitTransaction(tx, marks, {}, &why)};
        wallet->SetBroadcastTransactions(false);
        return result;
    };
    const auto evict = [&](const CTransactionRef& tx) { WITH_LOCK(m_node.mempool->cs, m_node.mempool->removeRecursive(*tx, MemPoolRemovalReason::EXPIRY)); };
    const auto again = [&](const CTransactionRef& tx) { // whether the wallet sends it again
        evict(tx);
        wallet->SetBroadcastTransactions(true);
        const bool sent{wallet->ResendTransaction(tx->GetHash())};
        wallet->SetBroadcastTransactions(false);
        BOOST_CHECK_EQUAL(m_node.mempool->exists(tx->GetHash()), sent);
        evict(tx);
        return sent;
    };
    const auto known = [&](const CTransactionRef& tx) { return WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.count(tx->GetHash()) > 0); };
    using Result = CWallet::CommitResult;
    const mapValue_t mixed_mark{{"DS", "1"}};
    bilingual_str error, why;
    const COutPoint coin{real_coin()};
    // Its lock time is chosen at random, and is mostly the same: this is the one that comes twice in a row.
    CTransactionRef half, next{make(coin, high_fee, error)};
    do {
        half = next;
        BOOST_REQUIRE_MESSAGE(half, error.original);
        next = make(coin, high_fee, error);
    } while (!next || next->GetHash() != half->GetHash());
    const auto abandoned = [&](const CTransactionRef& tx) { return WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.at(tx->GetHash()).isAbandoned()); };
    const auto spent = [&](const COutPoint& coin) { return WITH_LOCK(wallet->cs_wallet, return wallet->IsSpent(coin.hash, coin.n)); };
    minRelayTxFee = CFeeRate(10 * COIN); // 1.91 for these 191 bytes
    BOOST_CHECK(commit(half, mixed_mark, why) == Result::REJECTED);
    BOOST_CHECK_MESSAGE(why.original.rfind("The node did not accept the payment: min relay fee not met", 0) == 0 &&
                        why.original.find(". It stays in the list of transactions and keeps its coins, and it can still be confirmed. Abandoning it there frees its coins, but does not call it back: if you pay again, now or later, you can pay twice.") != std::string::npos, why.original);
    BOOST_REQUIRE(known(half));
    BOOST_CHECK(!abandoned(half) && !m_node.mempool->exists(half->GetHash()) && spent(coin));
    minRelayTxFee = CFeeRate(DEFAULT_MIN_RELAY_TX_FEE);
    BOOST_CHECK(!again(half)); // though the node would take it now
    BOOST_CHECK(wallet->TransactionCanBeAbandoned(half->GetHash()) && wallet->AbandonTransaction(half->GetHash()) && abandoned(half) && !spent(coin));
    // The wallet does not make the same one again: that would be taken for the abandoned one.
    CTransactionRef same;
    int tries{0};
    do {
        same = make(coin, high_fee, error);
        BOOST_CHECK(!same || same->GetHash() != half->GetHash());
    } while (same && ++tries < 100);
    BOOST_CHECK(!same);
    BOOST_CHECK_MESSAGE(error.original.find("with a fee of at most 0.10 ") != std::string::npos, error.original);
    // One that the node takes
    const COutPoint another{real_coin()};
    const CTransactionRef sent{make(another, high_fee, error)};
    BOOST_REQUIRE_MESSAGE(sent, error.original);
    BOOST_CHECK(commit(sent, mixed_mark, why) == Result::SUBMITTED && m_node.mempool->exists(sent->GetHash()));
    BOOST_REQUIRE(known(sent));
    {
        LOCK(wallet->cs_wallet);
        const CWalletTx& wtx{wallet->mapWallet.at(sent->GetHash())};
        BOOST_CHECK(wtx.InMempool() && !wtx.isAbandoned() && wtx.mapValue == mixed_mark && wtx.fFromMe && wallet->IsSpent(another.hash, another.n));
    }
    // Where the wallet has it by then, as a command can have made the same one while the user was asked, there is no second one, and the first stays.
    why = {};
    BOOST_CHECK(commit(sent, mixed_mark, why) == Result::REFUSED && m_node.mempool->exists(sent->GetHash()));
    BOOST_CHECK_MESSAGE(why.original.rfind("The wallet has this very payment already.", 0) == 0, why.original);
    BOOST_CHECK(WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.at(sent->GetHash()).mapValue) == mixed_mark && !abandoned(sent) && spent(another));
    // Later it has the limit of all others.
    BOOST_CHECK(!again(sent));
    // One that a block has already stays, too: the wallet is told of the block later. The node says that it does not accept it if the next block has spent what
    // it pays, by which it cannot tell it from a payment of spent coins.
    CKey payee_key;
    payee_key.MakeNewKey(true);
    payee = GetScriptForDestination(PKHash(payee_key.GetPubKey()));
    for (const bool is_spent : {false, true}) {
        const CTransactionRef mined{make(real_coin(), high_fee, error)};
        BOOST_REQUIRE_MESSAGE(mined, error.original);
        CreateAndProcessBlock({CMutableTransaction{*mined}}, coinbaseKey);
        if (is_spent) {
            CMutableTransaction spend;
            spend.vin.emplace_back(COutPoint{mined->GetHash(), 0});
            spend.vout.emplace_back(ten - COIN, foreign(1));
            FillableSigningProvider keystore;
            BOOST_REQUIRE(keystore.AddKey(payee_key) && SignSignature(keystore, *mined, spend, 0, SIGHASH_ALL));
            CreateAndProcessBlock({spend}, coinbaseKey);
        }
        BOOST_REQUIRE(!known(mined));
        BOOST_REQUIRE_EQUAL(WITH_LOCK(cs_main, return m_node.chainman->ActiveChainstate().CoinsTip().HaveCoin(COutPoint{mined->GetHash(), 0})), !is_spent);
        why = {};
        BOOST_CHECK(commit(mined, mixed_mark, why) == (is_spent ? Result::REJECTED : Result::UNKNOWN) && why.original.empty() == !is_spent);
        BOOST_CHECK(known(mined) && !abandoned(mined) && spent(mined->vin.at(0).prevout));
    }
    payee = foreign(1);
    // Within the limit of all others a payment is recorded first and sent again, as before.
    const CTransactionRef usual{make(real_coin(), COIN / 10, error)};
    BOOST_REQUIRE_MESSAGE(usual, error.original);
    minRelayTxFee = CFeeRate(COIN);
    why = {};
    BOOST_CHECK(commit(usual, mixed_mark, why) == Result::REJECTED && why.original.empty() && known(usual));
    minRelayTxFee = CFeeRate(DEFAULT_MIN_RELAY_TX_FEE);
    BOOST_CHECK(again(usual));
    // So is every other transaction, whatever its fee is: with one of 0.15 that is not such a payment the wallet does as before, and does not send it.
    CMutableTransaction mtx;
    mtx.vin.emplace_back(real_coin());
    mtx.vout.emplace_back(ten - high_fee, foreign(1));
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->SignTransaction(mtx)));
    const CTransactionRef other{MakeTransactionRef(mtx)};
    BOOST_CHECK(commit(other, {}, why) == Result::UNKNOWN && known(other) && !m_node.mempool->exists(other->GetHash())); // the limit of the fee is no reason that is given
    BOOST_CHECK(!again(other));
    // Nor is one sent or recorded of a coin whose transaction was removed from the wallet meanwhile.
    const COutPoint last_coin{real_coin()};
    const CTransactionRef orphan{make(last_coin, high_fee, error)};
    BOOST_REQUIRE_MESSAGE(orphan, error.original);
    {
        LOCK(wallet->cs_wallet);
        std::vector<uint256> hashes{last_coin.hash}, removed;
        BOOST_REQUIRE(wallet->ZapSelectTx(hashes, removed) == DBErrors::LOAD_OK && wallet->mapWallet.count(last_coin.hash) == 0);
    }
    why = {};
    BOOST_CHECK(commit(orphan, mixed_mark, why) == Result::REFUSED);
    BOOST_CHECK_MESSAGE(why.original.rfind("The payment was not sent: a transaction whose coins it spends was removed", 0) == 0, why.original);
    BOOST_CHECK(!known(orphan) && !m_node.mempool->exists(orphan->GetHash()));
}

// The mixed balance follows the number of rounds that setcoinjoinrounds sets, also right after a balance was read, and
// each call counts as a change that the user interface has to read the balance again for.
BOOST_FIXTURE_TEST_CASE(coinjoin_balance_follows_the_rounds, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true); // the mixed balance is 0 while mixing is disabled
    // the call goes to the one loaded wallet, which must be this one
    BOOST_REQUIRE_EQUAL(GetWallets().size(), 1u);
    BOOST_REQUIRE_EQUAL(GetWallets()[0].get(), wallet.get());

    // the lowest setting from the start: what the wallet works out while the coin is mixed is for this number
    CCoinJoinClientOptions::SetRounds(MIN_COINJOIN_ROUNDS);
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 1)}; // 1.00001
    const auto script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const CScript first{script()};
    COutPoint coin{OutputOf(PayOutputs({{first, amount}}, true), first, amount)};
    // enough rounds to be fully mixed at the lowest setting for sure, and not at a high one
    const int rounds{MIN_COINJOIN_ROUNDS + CCoinJoinClientOptions::GetRandomRounds()};
    for (int i = 0; i < rounds; ++i) coin = MixOnce(coin, amount, script());

    const uint64_t dirty{wallet->GetDirtyCount()};
    SetRoundsByRpc(MIN_COINJOIN_ROUNDS);
    BOOST_CHECK_EQUAL(wallet->GetBalance().m_anonymized, amount);
    BOOST_CHECK_EQUAL(wallet->GetDirtyCount(), dirty + 1);
    SetRoundsByRpc(MAX_COINJOIN_ROUNDS);
    const CAmount after_more_rounds{wallet->GetBalance().m_anonymized};
    BOOST_CHECK_EQUAL(after_more_rounds, 0);
    BOOST_CHECK_EQUAL(wallet->GetDirtyCount(), dirty + 2);
    SetRoundsByRpc(MIN_COINJOIN_ROUNDS);
    BOOST_CHECK_EQUAL(wallet->GetDirtyCount(), dirty + 3);
    const CAmount after_fewer_rounds{wallet->GetBalance().m_anonymized};
    BOOST_CHECK_EQUAL(after_fewer_rounds, amount);
}

// How many coins of 10000.1, 1000.01 and 100.001 a target has, and which money makes them: on wallets drawn at random, transaction
// after transaction until nothing is missing, never past the target.
BOOST_AUTO_TEST_CASE(coinjoin_plan_of_large_coins)
{
    using namespace CoinJoin;
    const CAmount plenty{10000000 * COIN};
    const auto plan = [&](int target, CAmount small_coins = 0, LargeCoins have = {}) {
        const LargeCoins coins{PlanLargeCoins(target * COIN, GetSmallTarget(target * COIN, small_coins), plenty, have)};
        return std::vector<int64_t>{coins.begin(), coins.end()};
    };
    using Plan = std::vector<int64_t>;
    BOOST_CHECK(plan(2000) == Plan({0, 0, 15}));
    BOOST_CHECK(plan(10000) == Plan({0, 8, 15}));
    BOOST_CHECK(plan(53300) == Plan({0, 51, 18}));
    BOOST_CHECK(plan(100000) == Plan({8, 18, 15}));
    BOOST_CHECK(plan(53300, 40000 * COIN) == Plan({0, 11, 23})); // the small coins that are there have their part
    BOOST_CHECK(plan(53300, 60000 * COIN) == Plan({0, 0, 0}));
    BOOST_CHECK(plan(20000000) == Plan({1000, 1000, 1000}));
    // What is there already, also more of an amount than the plan has
    BOOST_CHECK(plan(53300, 0, {0, 20, 0}) == Plan({0, 31, 18}));
    BOOST_CHECK(plan(100000, 0, {0, 0, 40}) == Plan({8, 15, 5}));
    BOOST_CHECK(plan(10000, 0, {1, 0, 0}) == Plan({0, 0, 0}));
    // Without a coin that is enough for one, the lesser amounts take its place.
    const LargeCoins small_money{PlanLargeCoins(100000 * COIN, 500 * COIN, 9000 * COIN, /*have=*/{})};
    BOOST_CHECK(small_money[0] == 0 && small_money[1] == 98 && small_money[2] == 15);

    BOOST_CHECK_EQUAL(GetSmallTarget(2000 * COIN, 0), 500 * COIN);
    BOOST_CHECK_EQUAL(GetSmallTarget(10000 * COIN, 700 * COIN), 700 * COIN - 1); // all of them are mixed, and no more are made
    BOOST_CHECK_EQUAL(GetSmallTarget(10000 * COIN, 20000 * COIN), 10000 * COIN);
    BOOST_CHECK_EQUAL(GetSmallTarget(10000 * COIN, 0, {0, 8, 14}), 600 * COIN); // what the large ones leave
    BOOST_CHECK_EQUAL(GetSmallTarget(10000 * COIN, 700 * COIN, {0, 8, 15}), 700 * COIN - 1);
    // An automatic target asks for no more than the large coins leave of it, also when they are more than all of it.
    BOOST_CHECK_EQUAL(GetAutomaticSmallTarget(1000 * COIN, 0, {0, 0, 0}), 1000 * COIN);
    BOOST_CHECK_EQUAL(GetAutomaticSmallTarget(10000 * COIN, 0, {0, 8, 15}), 500 * COIN);
    BOOST_CHECK_EQUAL(GetAutomaticSmallTarget(10000 * COIN, 0, {0, 8, 19}), 100 * COIN);
    BOOST_CHECK_EQUAL(GetAutomaticSmallTarget(10000 * COIN, 700 * COIN, {0, 8, 14}), 700 * COIN - 1);
    BOOST_CHECK_EQUAL(GetAutomaticSmallTarget(1000 * COIN, 0, {0, 1, 0}), -1);
    BOOST_CHECK_EQUAL(GetAutomaticSmallTarget(1000 * COIN, 0, {0, 8, 15}), -1);
    BOOST_CHECK_EQUAL(GetAutomaticSmallTarget(1000 * COIN, 500 * COIN, {0, 8, 15}), 500 * COIN - 1);
    BOOST_CHECK_EQUAL(GetAutomaticSmallTarget(1000 * COIN, 20000 * COIN, {0, 8, 15}), 1000 * COIN);

    BOOST_CHECK_EQUAL(GetLargePart({1, 2, 3}), 12300 * COIN);
    const CAmount stake_min{10000 * COIN};
    // What is left of staking money stakes if it can. All of what is missing of the second one, and the coin for the small amounts, would
    // leave less than that of either; so would the coin for the small amounts of the last one.
    const auto first = [&](const std::vector<CAmount>& stakes, int target) {
        std::vector<CoinSource> sources;
        for (const CAmount coin : stakes) sources.push_back({true, true, {coin * COIN}});
        const auto tx{ChooseLargeCoinsTx(sources, /*have=*/{}, target * COIN, /*small_coins=*/0, stake_min, /*max_outputs=*/500)};
        BOOST_REQUIRE(tx && tx->for_small == 0);
        BOOST_CHECK(stakes[tx->source] * COIN - tx->stake_lost >= stake_min);
        return std::make_pair(tx->source, std::vector<int64_t>{tx->made.begin(), tx->made.end()});
    };
    BOOST_CHECK(first({31700, 32646}, 22980) == std::make_pair(size_t{1}, Plan({0, 20, 24})));
    BOOST_CHECK(first({31700}, 22980) == std::make_pair(size_t{0}, Plan({0, 20, 16})));
    BOOST_CHECK(first({13928}, 3920) == std::make_pair(size_t{0}, Plan({0, 0, 34})));
    // No more coins are spent than the large ones take.
    const auto inputs = [&](const CoinSource& source, int target) {
        const auto tx{ChooseLargeCoinsTx({source}, /*have=*/{}, target * COIN, /*small_coins=*/0, stake_min, /*max_outputs=*/500)};
        return tx ? tx->inputs : 0;
    };
    BOOST_CHECK_EQUAL(inputs({false, false, {201 * COIN, COIN}}, 2000), 1U);
    BOOST_CHECK_EQUAL(inputs({true, true, {6000000 * COIN, 6000000 * COIN}}, 10000000), 1U);
    BOOST_CHECK_EQUAL(inputs({false, false, {60 * COIN, 60 * COIN}}, 2000), 2U);
    BOOST_CHECK_EQUAL(inputs({false, false, {60 * COIN}}, 2000), 0U);
    // The coin for the small amounts is never one to mix itself. It is left to them, also after a collateral was made of it.
    for (const CAmount more : {CAmount{0}, GetMaxCollateralAmount() + 225, GetMaxCollateralAmount() + COIN / 100}) {
        const CAmount money{MoneyForSmallCoins(LARGE_AMOUNTS[2] - MoneyForSmallCoins(0) + more)};
        BOOST_CHECK(money - GetMaxCollateralAmount() - COIN / 100 > LARGE_AMOUNTS[2] && money < LARGE_AMOUNTS[2] + COIN / 50);
    }
    BOOST_CHECK_EQUAL(MoneyForSmallCoins(LARGE_AMOUNTS[2] - MoneyForSmallCoins(0) - 1), LARGE_AMOUNTS[2] - 1);
    const CAmount left_to_small{MoneyForSmallCoins(550 * COIN)};
    const auto makes = [&](CAmount coin) {
        return ChooseLargeCoinsTx({{false, false, {coin}}}, /*have=*/{}, 2550 * COIN, /*small_coins=*/0, stake_min, /*max_outputs=*/500).has_value();
    };
    BOOST_CHECK(!makes(left_to_small));
    BOOST_CHECK(!makes(left_to_small - GetMaxCollateralAmount() - 226));
    BOOST_CHECK(makes(left_to_small + 1));
    BOOST_CHECK(makes(left_to_small - COIN / 50));
    int lost{0}, enough{0};
    std::array<int, 2> made_for_small{}; // of ordinary money at the address of a coin that stakes, and of such a coin
    for (int n{0}; n < 400; ++n) {
        const CAmount target{std::array<int, 8>{2000, 2550, 3000, 5000, 10000, 53300, 100000, 250000}[InsecureRandRange(8)] * COIN};
        std::vector<CoinSource> sources;
        for (int address = 1 + InsecureRandRange(8); address > 0; --address) {
            CoinSource stakes{true, true, {}}, others{false, false, {}};
            for (int coin = 1 + InsecureRandRange(6); coin > 0; --coin) {
                const CAmount amount = (1 + InsecureRandRange(9999)) * (InsecureRandBool() ? COIN / 10 : 50 * COIN) + InsecureRandRange(COIN);
                (amount >= stake_min ? stakes : others).coins.push_back(amount);
            }
            others.spared = !stakes.coins.empty();
            for (CoinSource* source : {&stakes, &others}) {
                std::sort(source->coins.rbegin(), source->coins.rend());
                if (!source->coins.empty()) sources.push_back(*source);
            }
        }
        const CAmount small_coins{InsecureRandBool() ? 0 : CAmount(InsecureRandRange(2 * target))};
        const CAmount small_target{GetSmallTarget(target, small_coins)};
        CAmount for_small{0};
        LargeCoins have{};
        if (InsecureRandBool()) have = {int64_t(InsecureRandRange(4)), int64_t(InsecureRandRange(20)), int64_t(InsecureRandRange(20))};
        const CAmount before{GetLargePart(have)};
        const int64_t max_outputs = InsecureRandBool() ? 500 : 1 + InsecureRandRange(20);
        for (int transactions{0};; ++transactions) {
            BOOST_REQUIRE_LT(transactions, 1000);
            // A coin of just what the small amounts will lack is left to them.
            CAmount largest{0};
            for (const CoinSource& source : sources) largest = std::max(largest, std::accumulate(source.coins.begin(), source.coins.end(), CAmount{0}));
            LargeCoins all{PlanLargeCoins(target, small_target, largest, have)};
            for (size_t i{0}; i < all.size(); ++i) all[i] += have[i];
            const CAmount lacking{GetSmallTarget(target, small_coins, all) - small_coins};
            const auto left_alone = [&](const CoinSource& source, CAmount sum) {
                return lacking > 0 && !source.spared && source.coins.size() == 1 && sum <= MoneyForSmallCoins(lacking) && IsEnoughForSmallCoins(sum, lacking);
            };
            const auto tx{ChooseLargeCoinsTx(sources, have, target, small_coins, stake_min, max_outputs)};
            if (!tx) break;
            CoinSource& source{sources[tx->source]};
            CAmount in{0}, out{tx->for_small};
            for (size_t i{0}; i < tx->inputs; ++i) in += source.coins[i];
            for (size_t i{0}; i < have.size(); ++i) {
                BOOST_REQUIRE_GE(tx->made[i], 0);
                out += tx->made[i] * LARGE_AMOUNTS[i];
                have[i] += tx->made[i];
            }
            BOOST_REQUIRE(GetLargePart(tx->made) > 0 && tx->made[0] + tx->made[1] + tx->made[2] + (tx->for_small > 0) <= max_outputs);
            BOOST_REQUIRE_GE(in - out, LARGE_COINS_REST + COIN / 100); // what stays at the address, and the fee
            BOOST_REQUIRE_EQUAL(tx->stake_lost > 0, source.staking);
            // Once, or again when they will lack more: where the money that is left makes only fewer large coins than were planned.
            BOOST_REQUIRE(tx->for_small == 0 || (tx->for_small > for_small && source.spared));
            for_small = std::max(for_small, tx->for_small);
            made_for_small[source.staking] += tx->for_small > 0;
            if (source.staking) {
                ++lost;
                // No other money makes a coin of what is missing.
                for (const CoinSource& other : sources) {
                    CAmount sum{0};
                    for (const CAmount coin : other.coins) sum += coin;
                    BOOST_REQUIRE(other.staking || sum < LARGE_AMOUNTS[2] + LARGE_COINS_REST + COIN / 100 || tx->made[2] == 0 || left_alone(other, sum));
                }
            }
            // The change goes back to the address.
            source.coins.erase(source.coins.begin(), source.coins.begin() + tx->inputs);
            const CAmount change{in - out - COIN / 100};
            if (source.staking && change < stake_min) {
                sources.push_back({false, source.spared, {change}});
            } else {
                source.coins.push_back(change);
                std::sort(source.coins.rbegin(), source.coins.rend());
            }
            if (tx->for_small > 0) sources.push_back({false, false, {tx->for_small}}); // at an address of its own
        }
        BOOST_REQUIRE_LE(GetLargePart(have), std::max(before, target - small_target));
        // With all of the large coins made, the coin for the small amounts is enough for what they lack, whatever the target is.
        if (for_small > 0 && target - small_target - GetLargePart(have) < 100 * COIN) {
            BOOST_REQUIRE_EQUAL(for_small, MoneyForSmallCoins(GetSmallTarget(target, small_coins, have) - small_coins));
            ++enough;
        }
    }
    BOOST_CHECK(lost > 0 && enough > 0 && made_for_small[0] > 0 && made_for_small[1] > 0);
}

// How much staking money the coins to mix cost: the coins that are split, but for what is left of them if that still stakes
BOOST_AUTO_TEST_CASE(coinjoin_stake_lost_to_mixing)
{
    using namespace CoinJoin;
    const CAmount stake_min{10000 * COIN};
    // The coins of each address, the largest first
    const auto lost = [&](const std::vector<std::vector<int>>& addresses, int target, bool large_coins, int small_coins = 0, LargeCoins have = {},
                          bool automatic = false) {
        std::vector<CoinSource> sources;
        for (size_t address{0}; address < addresses.size(); ++address) {
            CoinSource stakes{true, true, {}, address}, others{false, false, {}, address};
            for (const int coin : addresses[address]) (coin * COIN >= stake_min ? stakes : others).coins.push_back(coin * COIN);
            others.spared = !stakes.coins.empty();
            for (const CoinSource& source : {stakes, others}) {
                if (!source.coins.empty()) sources.push_back(source);
            }
        }
        return double(GetStakeLost(sources, have, target * COIN, small_coins * COIN, stake_min, /*stake_max=*/12500000 * COIN, large_coins, automatic)) / COIN;
    };
    const auto about = [](double value, double expected) { return value >= expected && value < expected + 15; }; // the coins hold a little more than their amounts
    // Before the network opens the large amounts: all coins of the address with the most money are spent, and the change stakes again.
    BOOST_CHECK(about(lost({{50000, 50000, 50000}, {900}}, 1000, false), 1000));
    BOOST_CHECK(about(lost({{10500}, {2000}}, 1000, false), 10500)); // what is left is too little
    BOOST_CHECK(about(lost({{11000}}, 1000, false), 11000)); // the small coins go past the target a little
    BOOST_CHECK(about(lost({{6300000, 6300000}}, 1000, false), 12600000)); // what is left is too much for one coin
    BOOST_CHECK_EQUAL(lost({{10500}, {20, 20}}, 1000, false, /*small_coins=*/1000), 0);
    BOOST_CHECK_EQUAL(lost({{9000}, {8000}}, 1000, false), 0);
    BOOST_CHECK_EQUAL(lost({}, 1000, false), 0);
    // With them, money that does not stake is taken first, for the small coins, too.
    BOOST_CHECK_EQUAL(lost({{50000}, {9900}, {600}}, 10000, true), 0);
    BOOST_CHECK(about(lost({{50000, 50000}}, 10000, true), 10000));
    BOOST_CHECK(about(lost({std::vector<int>(50, 20000)}, 100000, true), 100000));
    BOOST_CHECK(about(lost(std::vector<std::vector<int>>(50, {20000}), 100000, true), 8 * 20000)); // what is left of eight of them is too little
    // Only the small coins are missing: all coins of the address are spent, and what is left stakes again if it is enough.
    BOOST_CHECK_EQUAL(lost({{22000, 600}}, 10000, true, 0, {0, 8, 15}), 0);
    BOOST_CHECK(about(lost({{10400}}, 10000, true, 0, {0, 8, 15}), 10400));
    BOOST_CHECK_EQUAL(lost({{22000}}, 10000, true, 600, {0, 8, 15}), 0);
    // An automatic target asks for nothing beyond what the large coins leave of it, without the floor of 500.
    BOOST_CHECK(about(lost({{10400}}, 10000, true, 0, {0, 9, 9}), 10400)); // set by hand: 500, though 9900 is there
    BOOST_CHECK(about(lost({{10400}}, 10000, true, 0, {0, 9, 9}, true), 110)); // 100 and the last coin: what is left stakes
    BOOST_CHECK(about(lost({{10400}}, 10000, true, 0, {1, 0, 0}), 10400));
    BOOST_CHECK_EQUAL(lost({{10400}}, 10000, true, 0, {1, 0, 0}, true), 0);
    BOOST_CHECK_EQUAL(lost({{10500}}, 1000, false, 0, {0, 1, 0}, true), 0); // also below the targets that large coins are made for
    // There, too, money that does not stake is taken first once large coins count.
    BOOST_CHECK(about(lost({{10500}, {2000}}, 1000, false, 0, {0, 0, 5}), 10500));
    BOOST_CHECK_EQUAL(lost({{10500}, {2000}}, 1000, false, 0, {0, 0, 5}, true), 0);
    BOOST_CHECK(about(lost({{10500}, {2000}}, 1000, false, 0, {}, true), 10500));
}

// The target that a wallet chooses itself: 1000, 10000 or 100000, the largest that is a tenth of its money at most. Immature money
// counts, and a coin that a mixing session has locked, but not one that is locked otherwise.
BOOST_FIXTURE_TEST_CASE(coinjoin_automatic_target, CTransactionBuilderTestSetup)
{
    for (const auto& [money, target] : std::vector<std::pair<CAmount, CAmount>>{{0, 1000}, {100000 * COIN - 1, 1000}, {100000 * COIN, 10000},
                                                                                {1000000 * COIN - 1, 10000}, {1000000 * COIN, 100000}, {MAX_MONEY, 100000}}) {
        BOOST_CHECK_EQUAL(CoinJoin::GetAutomaticTarget(money), target * COIN);
        BOOST_CHECK(target == DEFAULT_COINJOIN_AMOUNT || target * COIN <= money / 10);
    }
    struct RestoreAmount {
        const int amount{CCoinJoinClientOptions::GetAmount()};
        ~RestoreAmount() { CCoinJoinClientOptions::SetAmount(amount); }
    } restore_amount;
    const CAmount collateral{GetMnType(MnType::Regular).collat_amount};
    const auto new_script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const CScript most{new_script()}, rest{new_script()}, masternode{new_script()};
    const CTransactionRef pay{PayOutputs({{most, 99500 * COIN}, {rest, 500 * COIN}, {masternode, collateral}}, true)};
    const COutPoint most_coin{OutputOf(pay, most, 99500 * COIN)}, rest_coin{OutputOf(pay, rest, 500 * COIN)}, masternode_coin{OutputOf(pay, masternode, collateral)};

    CCoinJoinClientOptions::SetAmount(AUTOMATIC_COINJOIN_AMOUNT);
    LockAllBut({most_coin});
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 1000 * COIN);
    LockAllBut({most_coin, masternode_coin});
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 10000 * COIN);
    LockAllBut({most_coin, rest_coin});
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 10000 * COIN);
    BOOST_CHECK(wallet->GetMixingTarget().automatic);
    // A locked coin that the balance leaves out, as its address was used, is not taken off a second time.
    const auto use_address = [&](const COutPoint& coin, bool used) {
        LOCK(wallet->cs_wallet);
        WalletBatch batch{wallet->GetDatabase()};
        std::set<CTxDestination> destinations;
        wallet->SetSpentKeyState(batch, coin.hash, coin.n, used, destinations);
        wallet->MarkDirty();
    };
    wallet->SetWalletFlag(WALLET_FLAG_AVOID_REUSE);
    use_address(masternode_coin, true);
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 10000 * COIN);
    use_address(masternode_coin, false);
    wallet->UnsetWalletFlag(WALLET_FLAG_AVOID_REUSE);
    {
        // The progress of mixing has the same target, and while CoinJoin is off only that it is an automatic one.
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        CCoinJoinClientOptions::SetEnabled(true);
        const auto on{wallet->GetMixingProgress()};
        CCoinJoinClientOptions::SetEnabled(false);
        const auto off{wallet->GetMixingProgress()};
        CCoinJoinClientOptions::SetEnabled(enabled);
        BOOST_CHECK(on.m_automatic_target && on.m_target == 10000 * COIN);
        BOOST_CHECK(off.m_automatic_target && off.m_target == 0);
    }
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->LockCoinForMixing(rest_coin)));
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 10000 * COIN);
    // A payment from another wallet does not count before a block.
    const auto to_mempool = [&](const std::vector<COutPoint>& spent, CAmount amount) {
        CMutableTransaction tx;
        for (const COutPoint& outpoint : spent) tx.vin.emplace_back(outpoint);
        tx.vout.emplace_back(amount, new_script());
        const CTransactionRef added{MakeTransactionRef(tx)};
        wallet->transactionAddedToMempool(added, /*nAcceptTime=*/GetTime(), /*mempool_sequence=*/0);
        LOCK(wallet->cs_wallet);
        wallet->mapWallet.at(added->GetHash()).fInMempool = true; // the node does not have it
    };
    to_mempool({{uint256S("f0"), 0}}, 1000000 * COIN);
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 10000 * COIN);
    // A reward that matures later, of a known amount
    {
        CMutableTransaction reward;
        reward.vin.emplace_back(COutPoint(), CScript() << OP_1);
        reward.vout.emplace_back(900000 * COIN, new_script());
        LOCK2(wallet->cs_wallet, cs_main);
        const CBlockIndex* tip{m_node.chainman->ActiveChain().Tip()};
        wallet->AddToWallet(MakeTransactionRef(reward), CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 0));
        BOOST_REQUIRE(Assert(wallet->GetWalletTx(reward.GetHash()))->GetBlocksToMaturity() > 0);
    }
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 100000 * COIN);
    // The wallet's own coin is spent with one of another wallet: what comes back is not there before a block.
    to_mempool({rest_coin, {uint256S("f1"), 0}}, 1000000 * COIN);
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 10000 * COIN);
    // What the user sets holds for every wallet.
    CCoinJoinClientOptions::SetAmount(5000);
    BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, 5000 * COIN);
    BOOST_CHECK(!wallet->GetMixingTarget().automatic);
}

// A wallet whose attempts make coins of the large amounts, where the smallest stake is the main network's.
class LargeCoinsTestSetup : public CTransactionBuilderTestSetup
{
public:
    static constexpr CAmount THOUSAND{CoinJoin::LARGE_AMOUNTS[1]}, HUNDRED{CoinJoin::LARGE_AMOUNTS[2]};

    LargeCoinsTestSetup()
    {
        CCoinJoinClientOptions::SetEnabled(true);
        CCoinJoinClientOptions::SetMultiSessionEnabled(false);
        minRelayTxFee = CFeeRate(DEFAULT_MIN_RELAY_TX_FEE); // another test may have changed it
        m_stake_min = 10000 * COIN;
        BOOST_REQUIRE(m_node.mn_metaman->LoadCache(/*load_cache=*/false)); // a new queue's start asserts a loaded cache
    }
    ~LargeCoinsTestSetup()
    {
        CCoinJoinClientOptions::SetEnabled(m_enabled);
        CCoinJoinClientOptions::SetAmount(m_amount);
        CCoinJoinClientOptions::SetMultiSessionEnabled(m_multi_session);
        minRelayTxFee = m_min_relay_fee;
        m_stake_min = m_stake_min_before;
    }

    CScript NewScript() { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); }

    int StakeLostPercent() const { return m_clientman.GetStakeLostPercent(); }

    void UseSavedKeysOnly() { m_clientman.UseSavedKeysOnly(); }
    CCoinJoinClientManager& Client() { return m_clientman; }

    // The transactions that an attempt of a wallet makes, from U on or before; with what the coin toss says, if there is one
    std::vector<CTransactionRef> AttemptOf(CWallet& w, CCoinJoinClientSession& session, bool open, bool toss)
    {
        std::set<uint256> before;
        {
            LOCK(w.cs_wallet);
            for (const auto& [hash, _] : w.mapWallet) before.insert(hash);
        }
        DoAttemptForTest(session, *m_node.chainman, *m_node.connman, *m_node.mempool, open, [toss] { return toss; });
        std::vector<CTransactionRef> made;
        LOCK(w.cs_wallet);
        for (const auto& [hash, wtx] : w.mapWallet) {
            if (!before.count(hash)) made.push_back(wtx.tx);
        }
        return made;
    }
    std::vector<CTransactionRef> Attempt(bool open, bool mine = true, bool toss = false)
    {
        const std::vector<CTransactionRef> made{AttemptOf(*wallet, m_session, open, toss)};
        if (mine) {
            for (const CTransactionRef& tx : made) Confirm(tx);
        }
        return made;
    }

    // One coin that stakes, and no collateral: the large coins are made of it, with a collateral and a coin for the small ones, whatever the coin
    // toss says after that. The small ones are made of that coin, though there is more money at the address of a script, of which their maker
    // cannot make any. What is left of the staking coin stays.
    void MakeAllOfAStake(bool toss)
    {
        CCoinJoinClientOptions::SetAmount(2000);
        const CScript staking{NewScript()};
        const CScript redeem{GetScriptForRawPubKey(NewWalletKey().GetPubKey())}, of_a_script{GetScriptForDestination(ScriptHash(redeem))};
        BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->GetLegacyScriptPubKeyMan()->AddCScript(redeem)));
        const CTransactionRef pay{PayOutputs({{staking, 12200 * COIN}, {of_a_script, 2000 * COIN}}, true)};
        const COutPoint stake{OutputOf(pay, staking, 12200 * COIN)}, script_coin{OutputOf(pay, of_a_script, 2000 * COIN)};
        LockAllBut({stake, script_coin});
        std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
        BOOST_REQUIRE_EQUAL(made.size(), 1U);
        const CAmount for_small{CoinJoin::MoneyForSmallCoins(500 * COIN)};
        BOOST_REQUIRE(Spends(made[0], {stake}) && Count(made[0], HUNDRED) == 15 && Count(made[0], for_small) == 1 &&
                      Count(made[0], CoinJoin::GetMaxCollateralAmount()) == 1 && made[0]->vout.size() == 18);
        COutPoint rest, small_coin;
        for (uint32_t i{0}; i < made[0]->vout.size(); ++i) {
            if (made[0]->vout[i].scriptPubKey == staking) rest = COutPoint{made[0]->GetHash(), i};
            if (made[0]->vout[i].nValue == for_small) small_coin = COutPoint{made[0]->GetHash(), i};
        }
        BOOST_REQUIRE(!rest.IsNull() && made[0]->vout[rest.n].nValue >= 10000 * COIN);

        if (toss) BOOST_CHECK(Attempt(/*open=*/true, /*mine=*/true, /*toss=*/true).empty()); // there is no masternode to mix them at
        made = Attempt(/*open=*/true);
        BOOST_REQUIRE_EQUAL(made.size(), 1U);
        BOOST_CHECK(Spends(made[0], {small_coin}) && Count(made[0], CoinJoin::GetMaxCollateralAmount()) == 0 && SmallCoins(made[0]) >= 500 * COIN);
        BOOST_CHECK(Attempt(/*open=*/true).empty());
        BOOST_CHECK(!Spent(rest) && !Spent(script_coin));
    }

    // What the small coins have of the target, as the progress of mixing shows it
    CAmount SmallPart(bool open) const
    {
        auto& consensus{const_cast<Consensus::Params&>(Params().GetConsensus())};
        const int height{consensus.nV231ActivationHeight};
        const std::optional<int> mixing_height{consensus.nDfcnScaleMixingHeightOverride};
        consensus.nV231ActivationHeight = 1;
        consensus.nDfcnScaleMixingHeightOverride = open ? 1 : std::numeric_limits<int>::max();
        const CAmount part{wallet->GetMixingProgress().m_small_target};
        consensus.nV231ActivationHeight = height;
        consensus.nDfcnScaleMixingHeightOverride = mixing_height;
        return part;
    }

    static int Count(const CTransactionRef& tx, CAmount amount)
    {
        return std::count_if(tx->vout.begin(), tx->vout.end(), [&](const CTxOut& out) { return out.nValue == amount; });
    }
    static CAmount SmallCoins(const CTransactionRef& tx)
    {
        CAmount sum{0};
        for (const CTxOut& out : tx->vout) sum += CoinJoin::IsDenominatedAmount(out.nValue) ? out.nValue : 0;
        return sum;
    }
    static bool Spends(const CTransactionRef& tx, const std::set<COutPoint>& coins)
    {
        std::set<COutPoint> spent;
        for (const CTxIn& in : tx->vin) spent.insert(in.prevout);
        return spent == coins;
    }

protected:
    const std::unique_ptr<CCoinJoinClientQueueManager> m_queueman{std::make_unique<CCoinJoinClientQueueManager>(
        *m_node.cj_ctx->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync, /*is_masternode=*/false)};

private:
    const bool m_enabled{CCoinJoinClientOptions::IsEnabled()};
    const int m_amount{CCoinJoinClientOptions::GetAmount()};
    const bool m_multi_session{CCoinJoinClientOptions::IsMultiSessionEnabled()};
    const CFeeRate m_min_relay_fee{minRelayTxFee};
    CAmount& m_stake_min{const_cast<Consensus::Params&>(Params().GetConsensus()).stakeValueRange[0]};
    const CAmount m_stake_min_before{m_stake_min};
    CCoinJoinClientManager m_clientman{wallet, *m_node.cj_ctx->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                       *m_node.llmq_ctx->isman, m_queueman, /*is_masternode=*/false};
    CCoinJoinClientSession m_session{wallet, *m_node.cj_ctx->walletman, m_clientman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                     *m_node.llmq_ctx->isman, m_queueman, /*is_masternode=*/false};
};

// From U the wallet makes the coins of the large amounts itself: of money that does not stake first, then of as few staking coins as
// are enough, with an ordinary coin for the small amounts, whose maker then takes that one. Money of which no large coin can be made
// becomes small ones. Before U the maker of the small amounts has the whole goal, and it spends all coins of the address that has
// the most.
BOOST_FIXTURE_TEST_CASE(coinjoin_makes_large_coins, LargeCoinsTestSetup)
{
    BOOST_CHECK_LT(DEFAULT_COINJOIN_AMOUNT * COIN, CoinJoin::LARGE_COINS_TARGET); // nothing changes with the default goal
    CCoinJoinClientOptions::SetAmount(10000);
    const CScript staking{NewScript()}, other{NewScript()}, little{NewScript()}, masternode{NewScript()}, collateral{NewScript()};
    const CScript redeem{GetScriptForRawPubKey(NewWalletKey().GetPubKey())}, of_a_script{GetScriptForDestination(ScriptHash(redeem))};
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->GetLegacyScriptPubKeyMan()->AddCScript(redeem)));
    const CAmount masternode_amount{GetMnType(MnType::Regular).collat_amount};
    const CTransactionRef pay{PayOutputs({{staking, 20000 * COIN}, {staking, 21000 * COIN}, {staking, 22000 * COIN}, {other, 2000 * COIN}, {little, 60 * COIN},
                                          {of_a_script, 30000 * COIN}, {masternode, masternode_amount}, {collateral, CoinJoin::GetMaxCollateralAmount()}}, true)};
    const COutPoint stake_20{OutputOf(pay, staking, 20000 * COIN)}, stake_21{OutputOf(pay, staking, 21000 * COIN)}, stake_22{OutputOf(pay, staking, 22000 * COIN)},
        ordinary{OutputOf(pay, other, 2000 * COIN)}, little_coin{OutputOf(pay, little, 60 * COIN)}, masternode_coin{OutputOf(pay, masternode, masternode_amount)},
        script_coin{OutputOf(pay, of_a_script, 30000 * COIN)}, collateral_coin{OutputOf(pay, collateral, CoinJoin::GetMaxCollateralAmount())};
    LockAllBut({stake_20, stake_21, stake_22, ordinary, little_coin, masternode_coin, collateral_coin});
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/true), 10000 * COIN);

    // Eight of 1000.01 and fifteen of 100.001 are planned. The 2000 that do not stake make some of them.
    std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {ordinary}));
    BOOST_CHECK(Count(made[0], THOUSAND) == 1 && Count(made[0], HUNDRED) == 9 && made[0]->vout.size() == 11);

    // One of the staking coins makes the others, and the coin for the small amounts. What it holds more stays at its address and stakes.
    made = Attempt(/*open=*/true);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {stake_22}));
    const CAmount for_small{CoinJoin::MoneyForSmallCoins(500 * COIN)};
    BOOST_CHECK(Count(made[0], THOUSAND) == 7 && Count(made[0], HUNDRED) == 6 && Count(made[0], for_small) == 1 && made[0]->vout.size() == 15);
    COutPoint small_coin, stake_rest;
    for (uint32_t i{0}; i < made[0]->vout.size(); ++i) {
        if (made[0]->vout[i].nValue == for_small) small_coin = COutPoint{made[0]->GetHash(), i};
        if (made[0]->vout[i].scriptPubKey == staking && made[0]->vout[i].nValue >= 10000 * COIN) stake_rest = COutPoint{made[0]->GetHash(), i};
    }
    BOOST_REQUIRE(!small_coin.IsNull() && !stake_rest.IsNull());

    // The maker of the small amounts takes that coin, and no staking one.
    made = Attempt(/*open=*/true);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {small_coin}));
    BOOST_CHECK(SmallCoins(made[0]) >= 500 * COIN && SmallCoins(made[0]) <= 500 * COIN + CoinJoin::GetStandardDenominations().front());

    // Nothing is missing, and the progress has the large coins for 9500 of the target. Before U they do not count.
    const CAmount small_part{std::max(500 * COIN, SmallCoins(made[0]) - 1)};
    BOOST_CHECK(Attempt(/*open=*/true).empty());
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/true), small_part);
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/false), 10000 * COIN);
    BOOST_CHECK(!Spent(stake_20) && !Spent(stake_21) && !Spent(little_coin) && !Spent(masternode_coin) && !Spent(script_coin));

    // Those count that mixing takes or has mixed: no coin that the wallet only watches, and none that pays to a key itself.
    const auto count = [&](int64_t of_thousand) { return wallet->CountDfcnScaleCoins() == std::array<int64_t, 3>{0, of_thousand, 15}; };
    const CWalletTx::Confirmation in_a_block{WITH_LOCK(::cs_main, const CBlockIndex* tip{m_node.chainman->ActiveChain().Tip()};
                                                       return CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 1))};
    const auto pays = [&](const COutPoint& from, const CScript& to) {
        CMutableTransaction mtx;
        mtx.vin.emplace_back(from);
        mtx.vout.emplace_back(THOUSAND, to);
        return MakeTransactionRef(mtx);
    };
    BOOST_CHECK(count(8));
    const CScript watched{GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, 7))))};
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->ImportScriptPubKeys("", {watched}, /*have_solving_data=*/false, /*apply_label=*/false, /*timestamp=*/1)));
    BOOST_REQUIRE_EQUAL(WITH_LOCK(wallet->cs_wallet, return wallet->IsMine(CTxOut(THOUSAND, watched))), ISMINE_WATCH_ONLY);
    BOOST_REQUIRE(wallet->AddToWallet(pays(COutPoint{InsecureRand256(), 0}, watched), in_a_block));
    const CScript to_a_key{GetScriptForRawPubKey(NewWalletKey().GetPubKey())};
    BOOST_REQUIRE_EQUAL(WITH_LOCK(wallet->cs_wallet, return wallet->IsMine(CTxOut(THOUSAND, to_a_key))), ISMINE_SPENDABLE);
    BOOST_REQUIRE(wallet->AddToWallet(pays(COutPoint{InsecureRand256(), 0}, to_a_key), in_a_block));
    BOOST_CHECK(count(8));
    // Nor one that is spent, also by a transaction that was abandoned and got into a block after all
    const CTransactionRef received{pays(COutPoint{InsecureRand256(), 0}, NewScript())}, spend{pays(COutPoint{received->GetHash(), 0}, watched)};
    BOOST_REQUIRE(wallet->AddToWallet(received, in_a_block));
    BOOST_CHECK(count(9));
    BOOST_REQUIRE(wallet->AddToWallet(spend, {}));
    BOOST_CHECK(count(8));
    BOOST_REQUIRE(wallet->AbandonTransaction(spend->GetHash()));
    BOOST_CHECK(count(9));
    BOOST_REQUIRE(wallet->AddToWallet(spend, in_a_block));
    BOOST_CHECK(count(8));

    // A larger goal, and no address with enough for a large coin: small ones are made of what there is, as without large ones.
    CCoinJoinClientOptions::SetAmount(12000);
    LockAllBut({little_coin, collateral_coin});
    made = Attempt(/*open=*/true);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {little_coin}));
    BOOST_CHECK_GT(SmallCoins(made[0]), 59 * COIN);

    // None is made of money at the address of a script: the builder counts the fee for the change of a key's.
    CCoinJoinClientOptions::SetAmount(20000);
    LockAllBut({stake_21, script_coin, collateral_coin});
    made = Attempt(/*open=*/true);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {stake_21}));

    // Before U
    CCoinJoinClientOptions::SetAmount(10000);
    LockAllBut({stake_20, stake_rest, collateral_coin});
    made = Attempt(/*open=*/false);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {stake_20, stake_rest}));
    BOOST_CHECK(Count(made[0], THOUSAND) == 0 && Count(made[0], HUNDRED) == 0);
}

// Once the next backup was wanted early, the large coins, too, are only made with keys that are in the last one.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_take_saved_keys_only, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(2000);
    const CScript script{NewScript()};
    LockAllBut({OutputOf(PayOutputs({{script, 3000 * COIN}}, true), script, 3000 * COIN)});
    UseSavedKeysOnly();
    wallet->nKeysLeftSinceAutoBackup = COINJOIN_KEYS_THRESHOLD_WARNING + 10;
    for (const CTransactionRef& tx : Attempt(/*open=*/true)) BOOST_CHECK(Count(tx, HUNDRED) == 0 && SmallCoins(tx) == 0);
    wallet->nKeysLeftSinceAutoBackup = 1000;
    const std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK_EQUAL(Count(made[0], HUNDRED), 15);
}

// A wallet whose automatic target became smaller, as its balance did: the large coins that it has count toward that one, too, and it makes no
// small ones in place of them. Toward a target of that size which the user has set they do not count.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_count_for_a_smaller_automatic_target, LargeCoinsTestSetup)
{
    MakeAllOfAStake(/*toss=*/false);
    CCoinJoinClientOptions::SetAmount(AUTOMATIC_COINJOIN_AMOUNT);
    BOOST_REQUIRE_EQUAL(wallet->GetMixingTarget().target, 1000 * COIN);
    BOOST_CHECK(SmallPart(/*open=*/true) < 511 * COIN && SmallPart(/*open=*/false) == 1000 * COIN);
    BOOST_CHECK(Attempt(/*open=*/true).empty());
    CCoinJoinClientOptions::SetAmount(1000);
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/true), 1000 * COIN);
    const std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(SmallCoins(made[0]) > 480 * COIN);
}

// The target can become smaller also after the transaction that made the large coins and before the one that makes the small ones: then none are
// made. When it is the larger one again, they are.
BOOST_FIXTURE_TEST_CASE(coinjoin_automatic_target_smaller_before_the_small_coins, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(AUTOMATIC_COINJOIN_AMOUNT);
    const CScript staking{NewScript()};
    const CTransactionRef pay{PayOutputs({{staking, 101000 * COIN}}, true)};
    LockAllBut({OutputOf(pay, staking, 101000 * COIN)});
    BOOST_REQUIRE_EQUAL(wallet->GetMixingTarget().target, 10000 * COIN);
    std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    const CAmount for_small{CoinJoin::MoneyForSmallCoins(500 * COIN)};
    BOOST_REQUIRE(Count(made[0], THOUSAND) == 8 && Count(made[0], HUNDRED) == 15 && Count(made[0], for_small) == 1 && SmallCoins(made[0]) == 0);
    COutPoint rest, small_coin;
    for (uint32_t i{0}; i < made[0]->vout.size(); ++i) {
        if (made[0]->vout[i].scriptPubKey == staking) rest = COutPoint{made[0]->GetHash(), i};
        if (made[0]->vout[i].nValue == for_small) small_coin = COutPoint{made[0]->GetHash(), i};
    }
    BOOST_REQUIRE(!rest.IsNull());

    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->LockCoin(rest)));
    BOOST_REQUIRE_EQUAL(wallet->GetMixingTarget().target, 1000 * COIN);
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/true), 0);
    BOOST_CHECK(Attempt(/*open=*/true).empty());

    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->UnlockCoin(rest)));
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/true), 500 * COIN);
    made = Attempt(/*open=*/true);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {small_coin}) && SmallCoins(made[0]) >= 500 * COIN);
}

// A large coin that the user locked counts for an automatic target neither as money nor toward it: with it the wallet has nothing left to make,
// without it all of the target is made in small coins, as by a wallet that has no large coin.
BOOST_FIXTURE_TEST_CASE(coinjoin_automatic_target_without_a_locked_large_coin, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(AUTOMATIC_COINJOIN_AMOUNT);
    const CScript money{NewScript()}, large{NewScript()}, collateral{NewScript()};
    const CTransactionRef pay{PayOutputs({{money, 12000 * COIN}, {large, THOUSAND}, {collateral, CoinJoin::GetMaxCollateralAmount()}}, true)};
    const COutPoint large_coin{OutputOf(pay, large, THOUSAND)};
    LockAllBut({OutputOf(pay, money, 12000 * COIN), large_coin, OutputOf(pay, collateral, CoinJoin::GetMaxCollateralAmount())});
    BOOST_REQUIRE_EQUAL(wallet->GetMixingTarget().target, 1000 * COIN);
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/true), 0);

    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->LockCoin(large_coin)));
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/true), 1000 * COIN);
    const std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(SmallCoins(made[0]) > 480 * COIN);

    // It counts if it was fully mixed when the user locked it: by the rounds that were asked for when the target was read, whatever is set now. With
    // five rounds it is for two, whatever the random ones are, and not for sixteen.
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->UnlockCoin(large_coin)));
    COutPoint mixed{large_coin};
    for (int round{0}; round < 5; ++round) {
        // A mix that is made up, as the wallet counts the rounds of such a coin: beside another's
        const CScript to{NewScript()};
        CMutableTransaction mtx;
        mtx.vin.emplace_back(mixed, CScript() << std::vector<unsigned char>(71, SIGHASH_ALL | SIGHASH_ANYONECANPAY) << std::vector<unsigned char>(33, 2));
        mtx.vin.emplace_back(COutPoint{InsecureRand256(), 0});
        mtx.vout.emplace_back(THOUSAND, to);
        mtx.vout.emplace_back(THOUSAND, GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, 2)))));
        std::sort(mtx.vin.begin(), mtx.vin.end(), CompareInputBIP69());
        std::sort(mtx.vout.begin(), mtx.vout.end(), CompareOutputBIP69());
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        const CBlockIndex* block{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain()[m_node.chainman->ActiveChain().Height() - 10])};
        BOOST_REQUIRE(wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)));
        mixed = OutputOf(tx, to, THOUSAND);
    }
    BOOST_REQUIRE_EQUAL(WITH_LOCK(wallet->cs_wallet, return wallet->GetRealOutpointCoinJoinRounds(mixed)), 5);
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->LockCoin(mixed)));
    const auto counted = [&](bool automatic, int rounds) { return wallet->CountDfcnScaleCoins({1000 * COIN, automatic, rounds})[1]; };
    const int rounds_before{CCoinJoinClientOptions::GetRounds()};
    for (const int now : {2, 16}) {
        CCoinJoinClientOptions::SetRounds(now);
        BOOST_CHECK_EQUAL(wallet->GetMixingTarget().rounds, now);
        BOOST_CHECK(counted(true, 2) == 1 && counted(true, 16) == 0 && counted(false, 16) == 1);
    }
    CCoinJoinClientOptions::SetRounds(rounds_before);
}

// Fifty of the small coins stay, first of all those of addresses that have too few to go back, and a hundred or more of an address go or none. The order of the
// addresses, which is by their hashes, makes no difference.
BOOST_AUTO_TEST_CASE(coinjoin_chooses_coins_that_go_back)
{
    using Groups = std::vector<size_t>;
    const auto back = [](const Groups& groups) { return CoinJoin::ChooseReturned(groups, 50, 100); };
    BOOST_CHECK(back({100, 50}) == Groups({100, 0}) && back({50, 100}) == Groups({0, 100}));
    BOOST_CHECK(back({149, 1}) == Groups({100, 0}) && back({1, 149}) == Groups({0, 100}));
    BOOST_CHECK(back({150}) == Groups({100}) && back({149}) == Groups({0}) && back({}).empty());
    BOOST_CHECK(back({80, 80, 80}) == Groups({0, 0, 0}));
    BOOST_CHECK(back({110, 105, 5000}) == Groups({100, 100, 4965}));
    BOOST_CHECK(back({120, 101, 110}) == Groups({120, 0, 110})); // the three together can leave 31
    // The best of all choices, for up to four groups of up to seven coins, where three stay and four or more go
    for (size_t code{0}; code < 8 * 8 * 8 * 8; ++code) {
        const Groups groups{code % 8, code / 8 % 8, code / 64 % 8, code / 512};
        const size_t all{std::accumulate(groups.begin(), groups.end(), size_t{0})};
        size_t best{0};
        for (size_t choice{0}; choice < 5 * 5 * 5 * 5; ++choice) {
            size_t sum{0}, rest{choice};
            bool can{true};
            for (const size_t group : groups) {
                const size_t of_it{rest % 5 == 0 ? 0 : rest % 5 + 3};
                can &= of_it <= group;
                sum += of_it;
                rest /= 5;
            }
            if (can && all - std::min(all, sum) >= 3) best = std::max(best, sum);
        }
        const Groups chosen{CoinJoin::ChooseReturned(groups, 3, 4)};
        BOOST_REQUIRE_EQUAL(chosen.size(), groups.size());
        for (size_t i{0}; i < groups.size(); ++i) BOOST_REQUIRE(chosen[i] <= groups[i] && (chosen[i] == 0 || chosen[i] >= 4));
        BOOST_REQUIRE_EQUAL(std::accumulate(chosen.begin(), chosen.end(), size_t{0}), best);
    }
}

// Coins of 10.0001 that an older version made for a large target, and that nobody has mixed, go back to the addresses that their money came from: the
// transactions of the plan that the user was shown, or none. Larger coins are made of that money then. A coin that was mixed, or that the user locked or a
// payment was promised, stays, and so do fifty of them, and those of an address that has too few for larger ones.
BOOST_FIXTURE_TEST_CASE(coinjoin_unmixed_coins_go_back, LargeCoinsTestSetup)
{
    struct Open { // all eight amounts
        Consensus::Params& consensus{const_cast<Consensus::Params&>(Params().GetConsensus())};
        const int height{consensus.nV231ActivationHeight};
        const std::optional<int> mixing_height{consensus.nDfcnScaleMixingHeightOverride};
        void Set(bool open)
        {
            consensus.nV231ActivationHeight = 1;
            consensus.nDfcnScaleMixingHeightOverride = open ? 1 : std::numeric_limits<int>::max();
        }
        ~Open()
        {
            consensus.nV231ActivationHeight = height;
            consensus.nDfcnScaleMixingHeightOverride = mixing_height;
        }
    } network;
    network.Set(true);
    // As in a wallet that mixes: it is synced, has a backup, and waits for no block. The client's first round makes its session.
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());
    CBlockIndex tip;
    tip.nHeight = 100;
    Client().UpdatedBlockTip(&tip);
    wallet->nKeysLeftSinceAutoBackup = 1000;
    const auto count = [&] { return WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.size()); };
    const auto attempt = [&] {
        const size_t before{count()};
        Client().DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
        return count() - before;
    };

    const CAmount TEN{CoinJoin::GetStandardDenominations().front()};
    const CScript first{NewScript()}, second{NewScript()}, third{NewScript()};
    const std::vector<CScript> poor{NewScript(), NewScript(), NewScript()};
    std::vector<std::pair<CScript, CAmount>> money{{first, 7000 * COIN}, {first, 950 * COIN}, {second, 1700 * COIN}, {third, 1700 * COIN}};
    for (const CScript& address : poor) money.emplace_back(address, 900 * COIN);
    const CTransactionRef pay{PayOutputs(money, true)};
    std::map<COutPoint, CScript> from; // where the money of each coin came from
    std::set<COutPoint> free;
    const auto split = [&](const CScript& address, CAmount amount, int coins) {
        LockAllBut({OutputOf(pay, address, amount)});
        std::vector<std::pair<CScript, CAmount>> outputs;
        for (int i{0}; i < coins; ++i) outputs.emplace_back(NewScript(), TEN);
        const CTransactionRef made{PayOutputs(outputs, true)};
        std::vector<COutPoint> split;
        for (uint32_t i{0}; i < made->vout.size(); ++i) {
            if (made->vout[i].nValue != TEN) continue;
            split.emplace_back(made->GetHash(), i);
            from.emplace(split.back(), address);
            free.insert(split.back());
        }
        BOOST_REQUIRE_EQUAL(split.size(), static_cast<size_t>(coins));
        return split;
    };
    const auto offered = [&] { // by a wallet that sends what it makes; this one's transactions are only recorded
        wallet->SetBroadcastTransactions(true);
        const auto plan{Client().GetUnmixedCoins()};
        wallet->SetBroadcastTransactions(false);
        return plan;
    };
    const auto looks = [&] { return offered().coins; };

    CCoinJoinClientOptions::SetAmount(6000);
    for (const CScript& address : poor) split(address, 900 * COIN, 80);
    LockAllBut(free);
    BOOST_CHECK_EQUAL(looks(), 0U);
    free.clear();

    const std::vector<COutPoint> many{split(first, 7000 * COIN, 640)};
    split(second, 1700 * COIN, 160);
    const COutPoint locked{many[0]}, promised{many[1]}, mixed{MixOnce(many[2], TEN, NewScript())};
    free.erase(locked);
    free.erase(many[2]);
    free.insert(mixed);
    LockAllBut(free);
    WITH_LOCK(wallet->cs_wallet, wallet->PromiseCoin(promised, TEN));
    BOOST_REQUIRE_EQUAL(WITH_LOCK(wallet->cs_wallet, return wallet->GetRealOutpointCoinJoinRounds(mixed)), 1);

    // Not where the network has only the five small amounts, nor for a target that has no large coins, or no room for them beside the other small ones, nor
    // where used addresses are avoided, nor while mixing is on, or a session of it is not over.
    network.Set(false);
    BOOST_CHECK_EQUAL(looks(), 0U);
    network.Set(true);
    for (const int target : {1999, 3000}) {
        CCoinJoinClientOptions::SetAmount(target);
        BOOST_CHECK_EQUAL(looks(), 0U);
    }
    CCoinJoinClientOptions::SetAmount(6000);
    wallet->SetWalletFlag(WALLET_FLAG_AVOID_REUSE);
    BOOST_CHECK_EQUAL(looks(), 0U);
    wallet->UnsetWalletFlag(WALLET_FLAG_AVOID_REUSE);
    BOOST_REQUIRE(Client().StartMixing());
    BOOST_CHECK_EQUAL(looks(), 0U);
    LockAllBut({});
    BOOST_CHECK_EQUAL(attempt(), 0U); // with nothing to make a collateral of
    LockAllBut(free);
    Client().StopMixing();
    SetSessionStateForTest(Client(), POOL_STATE_QUEUE, /*session_id=*/7, /*masternode=*/nullptr);
    BOOST_CHECK_EQUAL(looks(), 0U);
    SetSessionStateForTest(Client(), POOL_STATE_IDLE, /*session_id=*/0, /*masternode=*/nullptr);

    BOOST_CHECK_EQUAL(Client().GetUnmixedCoins().coins, 0U); // nobody would send them
    const auto plan{offered()};
    BOOST_CHECK_EQUAL(plan.coins, 747U);
    BOOST_CHECK_EQUAL(plan.amount, 747 * TEN);
    BOOST_CHECK(plan.fee > 0 && plan.fee < COIN / 100);
    BOOST_REQUIRE_EQUAL(plan.transactions.size(), 3U); // the two addresses apart, and 500 at most in one, in equal parts
    for (const CTransactionRef& tx : plan.transactions) BOOST_CHECK(tx->vin.size() >= 100 && tx->vin.size() <= 320);

    // While the user is asked, a command starts the mixing, or the user locks a coin: nothing is sent then. More such coins come: they are not in the plan.
    split(first, 950 * COIN, 90);
    LockAllBut(free);
    bilingual_str error;
    const size_t before{count()};
    const auto refused = [&] {
        error = {};
        return !Client().ReturnUnmixedCoins(plan, error) && !error.empty() && count() == before;
    };
    BOOST_REQUIRE(Client().StartMixing());
    BOOST_CHECK(refused());
    Client().StopMixing();
    SetSessionStateForTest(Client(), POOL_STATE_QUEUE, /*session_id=*/7, /*masternode=*/nullptr);
    BOOST_CHECK(refused());
    SetSessionStateForTest(Client(), POOL_STATE_IDLE, /*session_id=*/0, /*masternode=*/nullptr);
    const COutPoint one{plan.transactions.front()->vin.back().prevout};
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(one));
    BOOST_CHECK(refused());
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockCoin(one));

    BOOST_CHECK(Client().ReturnUnmixedCoins(plan, error));
    BOOST_CHECK_EQUAL(count(), before + 3);
    const auto sent_of = [&](const CTransactionRef& planned) {
        LOCK(wallet->cs_wallet);
        for (const auto& [_, wtx] : wallet->mapWallet) {
            if (wtx.tx->vin.front().prevout == planned->vin.front().prevout) return wtx.tx;
        }
        return CTransactionRef{};
    };
    std::vector<CTransactionRef> returned;
    CAmount came_back{0};
    for (const CTransactionRef& planned : plan.transactions) {
        const CTransactionRef sent{sent_of(planned)};
        BOOST_REQUIRE(sent && sent->vout == planned->vout && sent->vout.size() == 1 && sent->vin.size() == planned->vin.size());
        for (size_t i{0}; i < sent->vin.size(); ++i) {
            BOOST_REQUIRE(sent->vin[i].prevout == planned->vin[i].prevout && !sent->vin[i].scriptSig.empty() && from.at(sent->vin[i].prevout) == sent->vout[0].scriptPubKey);
        }
        came_back += sent->vout[0].nValue;
        returned.push_back(sent);
    }
    BOOST_CHECK_EQUAL(came_back, plan.amount - plan.fee);
    BOOST_CHECK(!Spent(locked) && !Spent(promised) && !Spent(mixed));
    BOOST_CHECK_EQUAL(looks(), 0U);
    BOOST_CHECK(!Client().ReturnUnmixedCoins(plan, error)); // they are not there any more

    // The next attempt makes nothing before that money is in a block, but waits for an hour at most. Then it makes larger coins of it.
    std::set<COutPoint> back;
    for (const CTransactionRef& tx : returned) back.emplace(tx->GetHash(), 0);
    LockAllBut(back);
    BOOST_REQUIRE(Client().StartMixing());
    BOOST_CHECK(Client().WaitsForReturned());
    BOOST_CHECK_EQUAL(attempt(), 0U);
    const int64_t now{GetTime()};
    SetMockTime(now + 3600);
    BOOST_CHECK(!Client().WaitsForReturned());
    SetMockTime(now);
    for (const CTransactionRef& tx : returned) {
        BOOST_CHECK(Client().WaitsForReturned());
        Confirm(tx);
    }
    BOOST_CHECK(!Client().WaitsForReturned());
    tip.nHeight = 200;
    Client().UpdatedBlockTip(&tip);
    std::set<uint256> known;
    WITH_LOCK(wallet->cs_wallet, for (const auto& [hash, _] : wallet->mapWallet) known.insert(hash));
    BOOST_CHECK(attempt() > 0);
    Client().StopMixing();
    int64_t larger{0};
    WITH_LOCK(wallet->cs_wallet, for (const auto& [hash, wtx] : wallet->mapWallet) if (!known.count(hash)) larger += Count(wtx.tx, THOUSAND) + Count(wtx.tx, HUNDRED));
    BOOST_CHECK(larger > 0);

    // A transaction that the user has abandoned is not made a second time.
    CCoinJoinClientOptions::SetAmount(50000);
    const std::vector<COutPoint> others{split(third, 1700 * COIN, 160)};
    LockAllBut({others.begin(), others.end()});
    const auto again{offered()};
    BOOST_REQUIRE_EQUAL(again.transactions.size(), 1U);
    BOOST_REQUIRE(Client().ReturnUnmixedCoins(again, error));
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->AbandonTransaction(sent_of(again.transactions[0])->GetHash())));
    BOOST_CHECK(!Client().ReturnUnmixedCoins(again, error));
    BOOST_CHECK(error.original.find("already") != std::string::npos);
    SetMockTime(0);
}

// What the large coins leave of a smaller automatic target is made of money that does not stake, if there is enough of it at one address.
BOOST_FIXTURE_TEST_CASE(coinjoin_automatic_target_spares_the_stake, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(AUTOMATIC_COINJOIN_AMOUNT);
    const CScript staking{NewScript()}, ordinary{NewScript()}, first{NewScript()}, second{NewScript()}, collateral{NewScript()};
    const CTransactionRef pay{PayOutputs({{staking, 20000 * COIN}, {ordinary, 850 * COIN}, {first, HUNDRED}, {second, HUNDRED},
                                          {collateral, CoinJoin::GetMaxCollateralAmount()}}, true)};
    const COutPoint ordinary_coin{OutputOf(pay, ordinary, 850 * COIN)};
    LockAllBut({OutputOf(pay, staking, 20000 * COIN), ordinary_coin, OutputOf(pay, first, HUNDRED), OutputOf(pay, second, HUNDRED),
                OutputOf(pay, collateral, CoinJoin::GetMaxCollateralAmount())});
    BOOST_REQUIRE_EQUAL(wallet->GetMixingTarget().target, 1000 * COIN);
    BOOST_CHECK_EQUAL(SmallPart(/*open=*/true), 800 * COIN);
    const std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {ordinary_coin}));
}

BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_then_small_ones, LargeCoinsTestSetup) { MakeAllOfAStake(/*toss=*/false); }
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_then_an_attempt_to_mix_then_small_ones, LargeCoinsTestSetup) { MakeAllOfAStake(/*toss=*/true); }

// A coin that a transaction spends counts again when a block has another transaction that spends the other input of that one.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_count_after_a_conflict, LargeCoinsTestSetup)
{
    const auto count = [&] { return wallet->CountDfcnScaleCoins()[1]; };
    const int height{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Height())};
    const uint256 tip{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Tip()->GetBlockHash())};
    const auto tx = [](const std::vector<COutPoint>& from, const std::vector<std::pair<CAmount, CScript>>& to) {
        CMutableTransaction mtx;
        for (const COutPoint& coin : from) mtx.vin.emplace_back(coin);
        for (const auto& [amount, script] : to) mtx.vout.emplace_back(amount, script);
        return MakeTransactionRef(mtx);
    };
    const CScript foreign{GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, 7))))};
    // Its only output of the wallet: none is left in the wallet's set of unspent coins once that is spent.
    const CTransactionRef parent{tx({COutPoint{InsecureRand256(), 0}}, {{THOUSAND, NewScript()}})};
    const CTransactionRef other{tx({COutPoint{InsecureRand256(), 0}}, {{COIN, NewScript()}})};
    for (const CTransactionRef& received : {parent, other}) {
        BOOST_REQUIRE(wallet->AddToWallet(received, CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, height, tip, 1)));
    }
    BOOST_CHECK_EQUAL(count(), 1);
    BOOST_REQUIRE(wallet->AddToWallet(tx({COutPoint{parent->GetHash(), 0}, COutPoint{other->GetHash(), 0}}, {{THOUSAND, foreign}}), {}));
    BOOST_CHECK_EQUAL(count(), 0);
    CBlock block{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Tip()->GetBlockHeader())}; // one that the node knows
    block.vtx.push_back(tx({COutPoint{other->GetHash(), 0}}, {{COIN / 2, foreign}}));
    wallet->blockConnected(block, height);
    BOOST_CHECK_EQUAL(count(), 1);
}

// A payment that is in no block counts while it is in the mempool. The wallet's own transaction counts without that, too: what it spends is in it.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_count_while_they_can_come, LargeCoinsTestSetup)
{
    const auto count = [&] { return wallet->CountDfcnScaleCoins()[1]; };
    const auto drop = [&](const CTransactionRef& tx) {
        WITH_LOCK(m_node.mempool->cs, m_node.mempool->removeRecursive(*tx, MemPoolRemovalReason::EXPIRY));
        wallet->transactionRemovedFromMempool(tx, MemPoolRemovalReason::EXPIRY, /*mempool_sequence=*/0);
    };
    // From somebody else, whose address this wallet does not know, or only watches
    for (const bool watched : {false, true}) {
        CKey key;
        key.MakeNewKey(true);
        const CScript from{GetScriptForDestination(PKHash(key.GetPubKey()))};
        if (watched) {
            LOCK(wallet->cs_wallet);
            BOOST_REQUIRE(wallet->ImportScriptPubKeys("", {from}, /*have_solving_data=*/false, /*apply_label=*/false, /*timestamp=*/1));
        }
        const CTransactionRef funds{PayOutputs({{from, THOUSAND + COIN}}, true)};
        CMutableTransaction mtx;
        mtx.vin.emplace_back(OutputOf(funds, from, THOUSAND + COIN));
        mtx.vout.emplace_back(THOUSAND, NewScript());
        FillableSigningProvider keys;
        keys.AddKey(key);
        BOOST_REQUIRE(SignSignature(keys, *funds, mtx, 0, SIGHASH_ALL));
        const CTransactionRef coming{MakeTransactionRef(mtx)};
        BOOST_REQUIRE(WITH_LOCK(cs_main, return m_node.chainman->ProcessTransaction(coming).m_result_type) == MempoolAcceptResult::ResultType::VALID);
        wallet->transactionAddedToMempool(coming, /*nAcceptTime=*/GetTime(), /*mempool_sequence=*/0);
        BOOST_CHECK_EQUAL(count(), 1);
        drop(coming);
        BOOST_CHECK_EQUAL(count(), 0);
    }
    const CTransactionRef own{PayOutputs({{NewScript(), THOUSAND}}, /*confirm=*/false)};
    BOOST_CHECK_EQUAL(count(), 1);
    drop(own);
    BOOST_CHECK_EQUAL(count(), 1);
}

// The change of a transaction that makes large coins has no amount of a masternode's collateral, which does not stake: one coin less is made then.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_leave_no_masternode_amount, LargeCoinsTestSetup)
{
    const CAmount masternode_amount{GetMnType(MnType::Regular).collat_amount};
    const CScript collateral{NewScript()};
    const COutPoint collateral_coin{OutputOf(PayOutputs({{collateral, CoinJoin::GetMaxCollateralAmount()}}, true), collateral, CoinJoin::GetMaxCollateralAmount())};
    // Fifteen coins each time. The first time shows what the transaction takes, the second one has just so much more than the masternode's amount.
    CAmount taken{3100 * COIN}; // on this network 3000 more would be the other amount of a masternode
    size_t outputs{0};
    for (const int target : {2000, 3500}) {
        CCoinJoinClientOptions::SetAmount(target);
        WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
        const CScript staking{NewScript()};
        const CAmount money{masternode_amount + taken};
        const COutPoint coin{OutputOf(PayOutputs({{staking, money}}, true), staking, money)};
        LockAllBut({coin, collateral_coin});
        const std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
        BOOST_REQUIRE_EQUAL(made.size(), 1U);
        BOOST_CHECK(Spends(made[0], {coin}));
        const auto change{std::find_if(made[0]->vout.begin(), made[0]->vout.end(), [&](const CTxOut& out) { return out.scriptPubKey == staking; })};
        BOOST_REQUIRE(change != made[0]->vout.end());
        if (target == 2000) {
            BOOST_CHECK_EQUAL(Count(made[0], HUNDRED), 15);
            taken = money - change->nValue;
            outputs = made[0]->vout.size();
        } else {
            BOOST_CHECK_GT(change->nValue, masternode_amount);
            BOOST_CHECK_EQUAL(made[0]->vout.size(), outputs - 1);
        }
    }
}

// A wallet of descriptors can know a key in one form only. What pays to the hash of a key are the coins to mix, and the change of a coin that pays
// to the key itself. No large coins are made where the wallet would not know the ones or the other, or where its new addresses are a script's.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_stay_known_to_the_wallet, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(2000);
    const CBlockIndex* const block{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain()[m_node.chainman->ActiveChain().Height() - 10])};
    const auto large_coins = [&](const std::string& new_keys, const std::string& of_the_coin) {
        const auto w{std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "descriptors", CreateMockWalletDatabase())};
        w->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
        const auto import = [&](const std::string& text) {
            FlatSigningProvider provider;
            std::string error;
            std::unique_ptr<Descriptor> desc{Parse(text, provider, error)};
            BOOST_REQUIRE_MESSAGE(desc, error);
            const bool range{desc->IsRange()};
            WalletDescriptor w_desc(std::move(desc), /*creation_time=*/0, /*range_start=*/0, /*range_end=*/range ? 100 : 0, /*next_index=*/0);
            LOCK(w->cs_wallet);
            ScriptPubKeyMan* const manager{w->AddWalletDescriptor(w_desc, provider, "", /*internal=*/false)};
            BOOST_REQUIRE(manager);
            if (range) w->AddActiveScriptPubKeyMan(manager->GetID(), /*internal=*/false); // new keys come from there
        };
        CExtKey master;
        const std::vector<unsigned char> seed(32, 1);
        master.SetSeed(MakeByteSpan(seed));
        import(new_keys + "(" + EncodeExtKey(master) + "/*)" + (new_keys == "sh(pkh" ? ")" : ""));
        CKey key;
        key.MakeNewKey(/*fCompressed=*/true);
        import(of_the_coin + "(" + EncodeSecret(key) + ")");
        const CScript script{of_the_coin == "pk" ? GetScriptForRawPubKey(key.GetPubKey()) : GetScriptForDestination(PKHash(key.GetPubKey()))};
        CMutableTransaction mtx;
        mtx.vin.emplace_back(COutPoint{InsecureRand256(), 0});
        mtx.vout.emplace_back(3000 * COIN, script);
        mtx.vout.emplace_back(CoinJoin::GetMaxCollateralAmount(), script);
        {
            LOCK2(w->cs_wallet, ::cs_main);
            w->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        }
        BOOST_REQUIRE(w->AddToWallet(MakeTransactionRef(mtx), CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)));
        BOOST_REQUIRE_EQUAL(WITH_LOCK(w->cs_wallet, return w->IsMine(mtx.vout[0])), ISMINE_SPENDABLE);

        CCoinJoinClientManager manager{w, *m_node.cj_ctx->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                       *m_node.llmq_ctx->isman, m_queueman, /*is_masternode=*/false};
        CCoinJoinClientSession session{w, *m_node.cj_ctx->walletman, manager, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                       *m_node.llmq_ctx->isman, m_queueman, /*is_masternode=*/false};
        int coins{0};
        for (const CTransactionRef& tx : AttemptOf(*w, session, /*open=*/true, /*toss=*/false)) coins += Count(tx, HUNDRED);
        return coins;
    };
    BOOST_CHECK_EQUAL(large_coins("pkh", "pkh"), 15);
    BOOST_CHECK_EQUAL(large_coins("pkh", "pk"), 0); // the change
    BOOST_CHECK_EQUAL(large_coins("pk", "pkh"), 0); // the coins
    BOOST_CHECK_EQUAL(large_coins("sh(pkh", "pkh"), 0); // it would know them, but mixing does not take them
}

// A payment with change from mixed coins takes those that are alone at the address of a key. Another coin of the same amount can have no address at all,
// as that of a bare multisig in a wallet of descriptors: the mixed one is found beside it.
BOOST_FIXTURE_TEST_CASE(coinjoin_payment_with_change_beside_a_multisig, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1);
    const auto w{std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "descriptors", CreateMockWalletDatabase())};
    w->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    CKey first, second;
    first.MakeNewKey(/*fCompressed=*/true);
    second.MakeNewKey(/*fCompressed=*/true);
    const CScript multisig{GetScriptForMultisig(1, {first.GetPubKey(), second.GetPubKey()})};
    {
        FlatSigningProvider provider;
        std::string error;
        std::unique_ptr<Descriptor> desc{Parse("multi(1," + EncodeSecret(first) + "," + EncodeSecret(second) + ")", provider, error)};
        BOOST_REQUIRE_MESSAGE(desc, error);
        WalletDescriptor w_desc(std::move(desc), /*creation_time=*/0, /*range_start=*/0, /*range_end=*/0, /*next_index=*/0);
        LOCK2(w->cs_wallet, ::cs_main);
        w->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        w->SetupDescriptorScriptPubKeyMans(); // for the addresses of the mixes and of the change
        BOOST_REQUIRE(w->AddWalletDescriptor(w_desc, provider, "", /*internal=*/false));
        BOOST_REQUIRE_EQUAL(w->IsMine(CTxOut(COIN, multisig)), ISMINE_SPENDABLE);
    }
    const CBlockIndex* const block{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain()[m_node.chainman->ActiveChain().Height() - 10])};
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 5)}; // 100.001
    const auto receive = [&](CMutableTransaction& mtx, const CScript& to) {
        mtx.vin.emplace_back(COutPoint{InsecureRand256(), 0});
        mtx.vout.emplace_back(amount, to);
        std::sort(mtx.vin.begin(), mtx.vin.end(), CompareInputBIP69());
        std::sort(mtx.vout.begin(), mtx.vout.end(), CompareOutputBIP69());
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        BOOST_REQUIRE(w->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)));
        return OutputOf(tx, to, amount);
    };
    COutPoint mixed; // a coin, and mixes of it that are made up, as the wallet counts them
    for (int round{-1}; round < 1 + CCoinJoinClientOptions::GetRandomRounds(); ++round) {
        CMutableTransaction mtx;
        if (round >= 0) {
            mtx.vin.emplace_back(mixed, CScript() << std::vector<unsigned char>(71, SIGHASH_ALL | SIGHASH_ANYONECANPAY) << std::vector<unsigned char>(33, 2));
            mtx.vout.emplace_back(amount, GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, 2)))));
        }
        CTxDestination address;
        bilingual_str error;
        BOOST_REQUIRE(w->GetNewDestination("", address, error));
        mixed = receive(mtx, GetScriptForDestination(address));
    }
    BOOST_REQUIRE(w->IsFullyMixed(mixed));
    CMutableTransaction other;
    const COutPoint beside{receive(other, multisig)};
    BOOST_REQUIRE(!w->IsFullyMixed(beside));

    CCoinControl coin_control;
    coin_control.m_mixed_with_change = true;
    coin_control.m_feerate = CFeeRate(1000);
    CTransactionRef tx;
    CAmount fee{0};
    int change_pos{-1};
    bilingual_str error;
    FeeCalculation fee_calc;
    const std::vector<CRecipient> recipients{{GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, 1)))), 50 * COIN, false}};
    BOOST_REQUIRE_MESSAGE(w->CreateTransaction(recipients, tx, fee, change_pos, error, coin_control, fee_calc), error.original);
    BOOST_CHECK(tx->vin.size() == 1 && tx->vin.at(0).prevout == mixed && tx->vout.size() == 2);
    // Without it there is none to pay with.
    WITH_LOCK(w->cs_wallet, w->LockCoin(mixed));
    CTransactionRef none;
    BOOST_CHECK(!w->CreateTransaction(recipients, none, fee, change_pos, error, coin_control, fee_calc) && !none);
}

// An automatic target that large coins cover already takes nothing more: below the targets that they are made for, and above. The same
// target set by hand would take staking money for small coins.
BOOST_FIXTURE_TEST_CASE(coinjoin_stake_lost_percent_of_a_covered_target, LargeCoinsTestSetup)
{
    struct Open {
        Consensus::Params& consensus{const_cast<Consensus::Params&>(Params().GetConsensus())};
        const int height{consensus.nV231ActivationHeight};
        const std::optional<int> mixing_height{consensus.nDfcnScaleMixingHeightOverride};
        Open() { consensus.nV231ActivationHeight = 1; consensus.nDfcnScaleMixingHeightOverride = 1; }
        ~Open()
        {
            consensus.nV231ActivationHeight = height;
            consensus.nDfcnScaleMixingHeightOverride = mixing_height;
        }
    } open;
    const CScript stake{NewScript()}, ten_thousand{NewScript()};
    std::vector<std::pair<CScript, CAmount>> outputs{{stake, 10400 * COIN}, {ten_thousand, CoinJoin::LARGE_AMOUNTS[0]}};
    for (int i{0}; i < 8; ++i) outputs.emplace_back(NewScript(), 10000 * COIN);
    const CTransactionRef pay{PayOutputs(outputs, true)};
    const COutPoint stake_coin{OutputOf(pay, stake, 10400 * COIN)}, large_coin{OutputOf(pay, ten_thousand, CoinJoin::LARGE_AMOUNTS[0])};
    const auto check = [&](const std::set<COutPoint>& keep, int target, int by_hand) {
        LockAllBut(keep);
        CCoinJoinClientOptions::SetAmount(AUTOMATIC_COINJOIN_AMOUNT);
        BOOST_CHECK_EQUAL(wallet->GetMixingTarget().target, target * COIN);
        BOOST_CHECK_EQUAL(StakeLostPercent(), 0);
        CCoinJoinClientOptions::SetAmount(target);
        BOOST_CHECK_EQUAL(StakeLostPercent(), by_hand);
    };
    check({stake_coin, large_coin}, 1000, 100); // 10400 less 1000 cannot stake
    std::set<COutPoint> keep{stake_coin, large_coin};
    for (size_t i{2}; i < outputs.size(); ++i) keep.insert(OutputOf(pay, outputs[i].first, outputs[i].second));
    check(keep, 10000, 12); // 500 of small coins: all of the 10400, of the 90400 that stake
}

// What the Start button asks about. A coin that has just staked counts like one that can stake now, and one that the user has locked does
// not count.
BOOST_FIXTURE_TEST_CASE(coinjoin_stake_lost_percent, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(1000);
    const CScript mature{NewScript()}, ordinary{NewScript()};
    const CTransactionRef pay{PayOutputs({{mature, 10500 * COIN}, {ordinary, 5 * COIN}}, true)};
    const COutPoint mature_coin{OutputOf(pay, mature, 10500 * COIN)}, ordinary_coin{OutputOf(pay, ordinary, 5 * COIN)};
    LockAllBut({mature_coin, ordinary_coin});
    BOOST_CHECK_EQUAL(StakeLostPercent(), 100); // what is left of it is too little
    LockAllBut({ordinary_coin});
    BOOST_CHECK_EQUAL(StakeLostPercent(), 0); // nothing stakes

    const auto reward = [&](CAmount amount) {
        CMutableTransaction mtx;
        mtx.vin.resize(1);
        mtx.vin[0].scriptSig = CScript() << m_node.chainman->ActiveChain().Height() << OP_0;
        mtx.vout.emplace_back(amount, NewScript());
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        LOCK2(wallet->cs_wallet, cs_main);
        const CBlockIndex* tip{m_node.chainman->ActiveChain().Tip()};
        BOOST_REQUIRE(wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 0)));
        BOOST_REQUIRE_GT(wallet->GetWalletTx(tx->GetHash())->GetBlocksToMaturity(), 0);
    };
    reward(10400 * COIN);
    BOOST_CHECK_EQUAL(StakeLostPercent(), 100);
    LockAllBut({mature_coin, ordinary_coin});
    reward(94500 * COIN);
    BOOST_CHECK_EQUAL(StakeLostPercent(), 1); // the larger one makes them, and 1000 of 105000 is lost
}

// Ordinary money at the address of a coin that stakes: the maker of the small amounts would spend both. So the staking coin that makes
// the large coins makes one for the small amounts, too, and the ordinary money stays. The wallet's own money is taken before it is
// confirmed, as by that maker.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_spare_the_other_coins_of_an_address, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(10000);
    const CScript both{NewScript()}, collateral{NewScript()};
    const COutPoint collateral_coin{OutputOf(PayOutputs({{collateral, CoinJoin::GetMaxCollateralAmount()}}, true), collateral, CoinJoin::GetMaxCollateralAmount())};
    std::vector<std::pair<CScript, CAmount>> outputs{{both, 600 * COIN}, {both, 22000 * COIN}};
    for (int i{0}; i < 15; ++i) outputs.emplace_back(NewScript(), HUNDRED); // only coins of 1000.01 are missing, which the 600 cannot make
    const CTransactionRef pay{PayOutputs(outputs, /*confirm=*/false)};
    const COutPoint ordinary{OutputOf(pay, both, 600 * COIN)}, stake{OutputOf(pay, both, 22000 * COIN)};
    LockAllBut({ordinary, stake, collateral_coin});

    std::vector<CTransactionRef> made{Attempt(/*open=*/true, /*mine=*/false)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {stake}));
    const CAmount for_small{CoinJoin::MoneyForSmallCoins(500 * COIN)};
    BOOST_CHECK(Count(made[0], THOUSAND) == 8 && Count(made[0], for_small) == 1 && made[0]->vout.size() == 10);
    Confirm(pay);
    Confirm(made[0]);

    const CTransactionRef large{made[0]};
    made = Attempt(/*open=*/true);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(made[0]->vin.size() == 1 && made[0]->vin[0].prevout.hash == large->GetHash() && large->vout[made[0]->vin[0].prevout.n].nValue == for_small);
    BOOST_CHECK(!Spent(ordinary));
}

// The same where the ordinary money of that address makes all the large coins: it makes the coin for the small amounts, too, and the
// coin that stakes is spent by neither maker.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_of_ordinary_money_beside_a_stake, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(10000);
    const CScript both{NewScript()}, collateral{NewScript()};
    const CTransactionRef pay{PayOutputs({{both, 9000 * COIN}, {both, 2000 * COIN}, {both, 22000 * COIN}, {collateral, CoinJoin::GetMaxCollateralAmount()}}, true)};
    const COutPoint first{OutputOf(pay, both, 9000 * COIN)}, second{OutputOf(pay, both, 2000 * COIN)}, stake{OutputOf(pay, both, 22000 * COIN)};
    LockAllBut({first, second, stake, OutputOf(pay, collateral, CoinJoin::GetMaxCollateralAmount())});

    std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {first, second}));
    const CAmount for_small{CoinJoin::MoneyForSmallCoins(500 * COIN)};
    BOOST_CHECK(Count(made[0], THOUSAND) == 8 && Count(made[0], HUNDRED) == 15 && Count(made[0], for_small) == 1 && made[0]->vout.size() == 25);

    const CTransactionRef large{made[0]};
    made = Attempt(/*open=*/true);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(made[0]->vin.size() == 1 && made[0]->vin[0].prevout.hash == large->GetHash() && large->vout[made[0]->vin[0].prevout.n].nValue == for_small);
    BOOST_CHECK(!Spent(stake));
}

// A target that the coins of 100.001 do not divide leaves the small amounts more than 500. The coin for them is large enough for that,
// too, so the coin that stakes is split once.
BOOST_FIXTURE_TEST_CASE(coinjoin_large_coins_of_a_target_with_a_rest, LargeCoinsTestSetup)
{
    CCoinJoinClientOptions::SetAmount(2550);
    const CScript staking{NewScript()}, collateral{NewScript()};
    const CTransactionRef pay{PayOutputs({{staking, 22000 * COIN}, {collateral, CoinJoin::GetMaxCollateralAmount()}}, true)};
    const COutPoint stake{OutputOf(pay, staking, 22000 * COIN)};
    LockAllBut({stake, OutputOf(pay, collateral, CoinJoin::GetMaxCollateralAmount())});

    std::vector<CTransactionRef> made{Attempt(/*open=*/true)};
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(Spends(made[0], {stake}));
    const CAmount for_small{CoinJoin::MoneyForSmallCoins(550 * COIN)};
    BOOST_CHECK(Count(made[0], HUNDRED) == 20 && Count(made[0], for_small) == 1 && made[0]->vout.size() == 22);

    const CTransactionRef large{made[0]};
    made = Attempt(/*open=*/true);
    BOOST_REQUIRE_EQUAL(made.size(), 1U);
    BOOST_CHECK(made[0]->vin.size() == 1 && made[0]->vin[0].prevout.hash == large->GetHash() && large->vout[made[0]->vin[0].prevout.n].nValue == for_small);
    BOOST_CHECK(SmallCoins(made[0]) >= 550 * COIN);
    BOOST_CHECK(Attempt(/*open=*/true).empty());
}

// The CoinJoin salt is written and read under cs_wallet (QT-CJ4, review r6, R13). The wallet's balances, which the GUI
// polls, ask IsFullyMixed under that lock, and IsFullyMixed reads the salt for a coin at the rounds' threshold, while
// `coinjoinsalt` sets a new salt from an RPC thread. v23.0.0 wrote the salt without the lock.
BOOST_FIXTURE_TEST_CASE(coinjoin_salt_set_under_wallet_lock, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        ~RestoreOptions() { CCoinJoinClientOptions::SetEnabled(enabled); }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    const int target{CCoinJoinClientOptions::GetRounds()};
    BOOST_REQUIRE_GT(CCoinJoinClientOptions::GetRandomRounds(), 0);
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 5)}; // 100.001

    // An own DFCN-scale coin of exactly the target's rounds, the one coin of R13. The wallet counts a round by the
    // mix's shape (an own and a foreign input, the own one signed ALL|ANYONECANPAY, a new own and a foreign P2PKH
    // output, BIP69 order), so the mixes are given to it as confirmed, with made-up foreign inputs, and are not mined.
    const CBlockIndex* tip{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    const auto p2pkh = [](const CKey& key) { return GetScriptForDestination(PKHash(key.GetPubKey())); };
    uint8_t made_up{0};
    const auto foreign_input = [&] {
        uint256 hash;
        *hash.begin() = ++made_up;
        return COutPoint{hash, 0};
    };
    const auto confirmed = [&](const CMutableTransaction& mtx) {
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        BOOST_REQUIRE(wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 1)));
        return tx;
    };
    CMutableTransaction fund;
    fund.vin.emplace_back(foreign_input());
    fund.vout.emplace_back(amount, p2pkh(NewWalletKey()));
    COutPoint coin{confirmed(fund)->GetHash(), 0};
    for (int round = 0; round < target; ++round) {
        const CScript to{p2pkh(NewWalletKey())};
        CKey other;
        other.MakeNewKey(true);
        CMutableTransaction mtx;
        mtx.vin.emplace_back(coin);
        mtx.vin.emplace_back(foreign_input());
        mtx.vout.emplace_back(amount, to);
        mtx.vout.emplace_back(amount, p2pkh(other));
        std::sort(mtx.vin.begin(), mtx.vin.end(), CompareInputBIP69());
        std::sort(mtx.vout.begin(), mtx.vout.end(), CompareOutputBIP69());
        for (CTxIn& in : mtx.vin) {
            if (in.prevout == coin) {
                in.scriptSig = CScript() << std::vector<unsigned char>(71, static_cast<unsigned char>(SIGHASH_ALL | SIGHASH_ANYONECANPAY))
                                         << std::vector<unsigned char>(33, static_cast<unsigned char>(2));
            }
        }
        const CTransactionRef tx{confirmed(mtx)};
        coin = COutPoint{tx->GetHash(), tx->vout[0].scriptPubKey == to ? 0U : 1U};
    }
    BOOST_REQUIRE_EQUAL(wallet->GetRealOutpointCoinJoinRounds(coin), target);

    // At the threshold the salt decides: one salt says "fully mixed" and another "mix again", and the balance the GUI
    // reads follows the salt set last.
    const auto gui_wallet{interfaces::MakeWallet(wallet)};
    const auto dfcn_mixed = [&] { return gui_wallet->getBalances().dfcn_scale_anonymized_balance; };
    BOOST_REQUIRE(!wallet->GetCoinJoinSalt().IsNull());
    const bool first_answer{wallet->IsFullyMixed(coin)};
    BOOST_CHECK_EQUAL(dfcn_mixed(), first_answer ? amount : 0);
    uint256 other_salt;
    for (int i = 0; i < 64 && other_salt.IsNull(); ++i) {
        const uint256 candidate{GetRandHash()};
        BOOST_REQUIRE(wallet->SetCoinJoinSalt(candidate));
        if (wallet->IsFullyMixed(coin) != first_answer) other_salt = candidate;
    }
    BOOST_REQUIRE_MESSAGE(!other_salt.IsNull(), "a coin at the rounds' threshold is fully mixed by one salt and not by another");
    BOOST_CHECK(wallet->GetCoinJoinSalt() == other_salt);
    BOOST_CHECK_EQUAL(dfcn_mixed(), first_answer ? 0 : amount);

    // The write waits for the wallet's lock: while this thread holds it, a thread that sets a new salt does not finish,
    // and this thread still reads the salt it read before.
    const uint256 new_salt{GetRandHash()};
    std::promise<void> started;
    std::future<bool> set;
    {
        LOCK(wallet->cs_wallet);
        set = std::async(std::launch::async, [&] {
            started.set_value();
            return wallet->SetCoinJoinSalt(new_salt);
        });
        started.get_future().wait();
        BOOST_CHECK_MESSAGE(set.wait_for(std::chrono::milliseconds(500)) == std::future_status::timeout,
                            "a new salt is not written while another thread holds the wallet's lock");
        BOOST_CHECK(wallet->GetCoinJoinSalt() == other_salt);
    }
    BOOST_REQUIRE(set.wait_for(std::chrono::seconds(60)) == std::future_status::ready);
    BOOST_CHECK(set.get());
    BOOST_CHECK(wallet->GetCoinJoinSalt() == new_salt);

    // The two beside each other, as the GUI's poll and the RPC run (the case for ThreadSanitizer: a write outside the
    // lock is a data race here): every figure read is a whole one, of one salt or of another.
    std::atomic<bool> done{false};
    bool all_set{true};
    std::thread setter([&] {
        for (int i = 0; i < 100; ++i) all_set = wallet->SetCoinJoinSalt(GetRandHash()) && all_set;
        done = true;
    });
    int reads{0};
    bool whole{true};
    do {
        const CAmount figure{dfcn_mixed()};
        whole = whole && (figure == 0 || figure == amount);
        (void)gui_wallet->isFullyMixed(coin);
        ++reads;
    } while (!done);
    setter.join();
    BOOST_CHECK(all_set);
    BOOST_CHECK_MESSAGE(whole, "each balance read beside the salt changes is the whole coin or nothing");
    BOOST_CHECK_GT(reads, 0);
    BOOST_CHECK_EQUAL(dfcn_mixed(), wallet->IsFullyMixed(coin) ? amount : 0);
}

BOOST_FIXTURE_TEST_CASE(CTransactionBuilderTest, CTransactionBuilderTestSetup)
{
    // NOTE: Mock wallet version is FEATURE_BASE which means that it uses uncompressed pubkeys
    // (65 bytes instead of 33 bytes) and we use Low R signatures, so CTxIn size is 179 bytes.
    // Each output is 34 bytes, vin and vout compact sizes are 1 byte each.
    // Therefore base size (i.e. for a tx with 1 input, 0 outputs) is expected to be
    // 4(n32bitVersion) + 1(vin size) + 179(vin[0]) + 1(vout size) + 4(nLockTime) = 189 bytes.

    minRelayTxFee = CFeeRate(DEFAULT_MIN_RELAY_TX_FEE);
    // Tests with single outpoint tallyItem
    {
        CompactTallyItem tallyItem = GetTallyItem({4999});
        CTransactionBuilder txBuilder(*wallet, tallyItem);

        BOOST_CHECK_EQUAL(txBuilder.CountOutputs(), 0);
        BOOST_CHECK_EQUAL(txBuilder.GetAmountInitial(), tallyItem.nAmount);
        BOOST_CHECK_EQUAL(txBuilder.GetAmountLeft(), 4810);         // 4999 - 189

        BOOST_CHECK(txBuilder.CouldAddOutput(4776));                // 4810 - 34
        BOOST_CHECK(!txBuilder.CouldAddOutput(4777));

        BOOST_CHECK(txBuilder.CouldAddOutput(0));
        BOOST_CHECK(!txBuilder.CouldAddOutput(-1));

        BOOST_CHECK(txBuilder.CouldAddOutputs({1000, 1000, 2708})); // (4810 - 34 * 3) split in 3 outputs
        BOOST_CHECK(!txBuilder.CouldAddOutputs({1000, 1000, 2709}));

        BOOST_CHECK_EQUAL(txBuilder.AddOutput(4999), nullptr);
        BOOST_CHECK_EQUAL(txBuilder.AddOutput(-1), nullptr);

        CTransactionBuilderOutput* output = txBuilder.AddOutput();
        BOOST_CHECK(output->UpdateAmount(txBuilder.GetAmountLeft()));
        BOOST_CHECK(output->UpdateAmount(1));
        BOOST_CHECK(output->UpdateAmount(output->GetAmount() + txBuilder.GetAmountLeft()));
        BOOST_CHECK(!output->UpdateAmount(output->GetAmount() + 1));
        BOOST_CHECK(!output->UpdateAmount(0));
        BOOST_CHECK(!output->UpdateAmount(-1));
        BOOST_CHECK_EQUAL(txBuilder.CountOutputs(), 1);

        bilingual_str strResult;
        BOOST_CHECK(txBuilder.Commit(strResult));
        CWalletTx& wtx = AddTxToChain(uint256S(strResult.original));
        BOOST_CHECK_EQUAL(wtx.tx->vout.size(), txBuilder.CountOutputs()); // should have no change output
        BOOST_CHECK_EQUAL(wtx.tx->vout[0].nValue, output->GetAmount());
        BOOST_CHECK(wtx.tx->vout[0].scriptPubKey == output->GetScript());
    }
    // Tests with multiple outpoint tallyItem
    {
        CompactTallyItem tallyItem = GetTallyItem({10000, 20000, 30000, 40000, 50000});
        CTransactionBuilder txBuilder(*wallet, tallyItem);
        std::vector<CTransactionBuilderOutput*> vecOutputs;
        bilingual_str strResult;

        auto output = txBuilder.AddOutput(100);
        BOOST_CHECK(output != nullptr);
        BOOST_CHECK(!txBuilder.Commit(strResult));

        if (output != nullptr) {
            output->UpdateAmount(1000);
            vecOutputs.push_back(output);
        }
        while (vecOutputs.size() < 100) {
            output = txBuilder.AddOutput(1000 + vecOutputs.size());
            if (output == nullptr) {
                break;
            }
            vecOutputs.push_back(output);
        }
        BOOST_CHECK_EQUAL(vecOutputs.size(), 100);
        BOOST_CHECK_EQUAL(txBuilder.CountOutputs(), vecOutputs.size());
        BOOST_CHECK(txBuilder.Commit(strResult));
        CWalletTx& wtx = AddTxToChain(uint256S(strResult.original));
        BOOST_CHECK_EQUAL(wtx.tx->vout.size(), txBuilder.CountOutputs() + 1); // should have change output
        for (const auto& out : wtx.tx->vout) {
            auto it = std::find_if(vecOutputs.begin(), vecOutputs.end(), [&](CTransactionBuilderOutput* output) -> bool {
                return output->GetAmount() == out.nValue && output->GetScript() == out.scriptPubKey;
            });
            if (it != vecOutputs.end()) {
                vecOutputs.erase(it);
            } else {
                // change output
                BOOST_CHECK_EQUAL(txBuilder.GetAmountLeft() - 34, out.nValue);
            }
        }
        BOOST_CHECK(vecOutputs.size() == 0);
    }
}

// F402: a wallet joins a queue of others with one fully mixed coin, where it has none of that amount to mix. The limits: how often, how long, one at a
// time, and only in the node's only wallet.
BOOST_FIXTURE_TEST_CASE(coinjoin_helps_others_within_limits, CTransactionBuilderTestSetup)
{
    struct RestoreTime {
        ~RestoreTime() { SetMockTime(0); }
    } restore_time;
    const std::unique_ptr<CCoinJoinClientQueueManager> no_queue;
    CCoinJoinClientManager manager(wallet, *Assert(m_node.cj_ctx)->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                   *Assert(m_node.llmq_ctx)->isman, no_queue, /*is_masternode=*/false);
    int64_t now{GetTime()};
    const auto pass = [&now](std::chrono::seconds time) { SetMockTime(now += count_seconds(time)); };
    pass(0s);
    manager.SetAlone(true);
    BOOST_CHECK(!manager.MayHelp()); // it had no session for its own coins yet
    manager.OwnSessionBegins();      // the 48 hours begin
    BOOST_CHECK(manager.MayHelp());
    manager.HelpBegins(/*stops=*/0);
    BOOST_CHECK(!manager.MayHelp() && manager.IsHelping());
    manager.HelpEnds();
    BOOST_CHECK(!manager.IsHelping());
    for (size_t n{1}; n < CCoinJoinClientManager::MAX_HELPS_PER_DAY; ++n) {
        pass(1min);
        BOOST_CHECK(manager.MayHelp());
        manager.HelpBegins(/*stops=*/0);
        manager.HelpEnds();
    }
    BOOST_CHECK(!manager.MayHelp());
    // A day after the first one there is room for one more, and a minute later for the next
    pass(24h - 19min);
    BOOST_CHECK(manager.MayHelp());
    manager.HelpBegins(/*stops=*/0);
    manager.HelpEnds();
    BOOST_CHECK(!manager.MayHelp());
    pass(1min);
    BOOST_CHECK(manager.MayHelp());
    manager.SetAlone(false);
    BOOST_CHECK(!manager.MayHelp());
    manager.SetAlone(true);
    // Two days after the last session for coins of its own it is over, until the next one
    pass(24h - 2min);
    BOOST_CHECK(manager.MayHelp());
    pass(1min);
    BOOST_CHECK(!manager.MayHelp());
    manager.OwnSessionBegins();
    BOOST_CHECK(manager.MayHelp());
}

//! With masternode lists, from the first block after the hundred of which the setup knows the hash
struct MasternodeListTestSetup : public CTransactionBuilderTestSetup {
    MasternodeListTestSetup() : CTransactionBuilderTestSetup{[] { return CreateMockWalletDatabase(); }, {"-dip3params=101:500"}} {}
};

BOOST_FIXTURE_TEST_CASE(coinjoin_helps_others_with_a_mixed_coin, MasternodeListTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        const int amount{CCoinJoinClientOptions::GetAmount()};
        const bool multi_session{CCoinJoinClientOptions::IsMultiSessionEnabled()};
        const int sessions{CCoinJoinClientOptions::GetSessions()};
        const int backups{nWalletBackups};
        ~RestoreOptions()
        {
            SetMockTime(0);
            CCoinJoinClientOptions::SetSessions(sessions);
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
            CCoinJoinClientOptions::SetAmount(amount);
            CCoinJoinClientOptions::SetMultiSessionEnabled(multi_session);
            nWalletBackups = backups;
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1);
    CCoinJoinClientOptions::SetAmount(MIN_COINJOIN_AMOUNT); // 2 DFCN, which one fully mixed 10.0001 passes
    CCoinJoinClientOptions::SetMultiSessionEnabled(false);
    nWalletBackups = 10;
    wallet->nKeysLeftSinceAutoBackup = 1000;
    BOOST_REQUIRE(m_node.mn_metaman->LoadCache(/*load_cache=*/false)); // a new queue's start asserts a loaded cache

    const int TEN{1 << 0}, ONE{1 << 1};
    const CAmount ten{CoinJoin::DenominationToAmount(TEN)}, one{CoinJoin::DenominationToAmount(ONE)};
    const CAmount collateral_amount{CoinJoin::GetMaxCollateralAmount()};
    const auto new_script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const std::vector<std::pair<CScript, CAmount>> outputs{{new_script(), ten}, {new_script(), ten}, {new_script(), one}, {new_script(), collateral_amount}, {new_script(), collateral_amount}, {new_script(), collateral_amount}};
    const CTransactionRef pay{PayOutputs(outputs, true)};
    const auto output = [&](size_t i) { return OutputOf(pay, outputs.at(i).first, outputs.at(i).second); };
    const COutPoint raw_ten{output(1)}, raw_one{output(2)}, collateral{output(3)}, spare{output(4)}, third{output(5)};
    // One round is asked for and three random ones at most, by the salt and the outpoint. A coin with three stays fully mixed after the next one, with
    // whatever outpoint; with four it is fully mixed for sure.
    const int enough{CCoinJoinClientOptions::GetRounds() + CCoinJoinClientOptions::GetRandomRounds() - 1};
    COutPoint mixed{output(0)};
    const auto helpers = [&](const std::set<COutPoint>& free) {
        LockAllBut(free);
        std::map<int, COutPoint> coins;
        for (const auto& [denom, coin] : wallet->SelectCoinsToHelpWith(TEN | ONE, CCoinJoinClientOptions::GetRounds())) coins.emplace(denom, coin.prevout);
        return coins;
    };
    const std::map<int, COutPoint> none;
    for (int round{0}; round <= enough; ++round) {
        if (round < enough) BOOST_CHECK(helpers({mixed, collateral}) == none); // fully mixed or not
        mixed = MixOnce(mixed, ten, new_script());
    }
    BOOST_CHECK(wallet->IsFullyMixed(mixed)); // as it comes out of the round of a help
    const std::map<int, COutPoint> with_ten{{TEN, mixed}};
    BOOST_CHECK(helpers({mixed, raw_one, collateral}) == with_ten);
    BOOST_CHECK(helpers({mixed, raw_ten, collateral}) == none);
    LockAllBut({mixed, collateral});
    BOOST_CHECK(wallet->SelectCoinsToHelpWith(ONE, CCoinJoinClientOptions::GetRounds()).empty()); // only what is asked for
    BOOST_CHECK(wallet->SelectCoinsToHelpWith(TEN, 16).empty() && wallet->SelectCoinsToHelpWith(TEN, 1).size() == 1);
    // Where used addresses are avoided, a mix of the coin would take what else is at its address out of payments. And of another's coin at an address that the
    // wallet watches it would count the rounds, too.
    wallet->SetWalletFlag(WALLET_FLAG_AVOID_REUSE);
    BOOST_CHECK(helpers({mixed, collateral}) == none);
    wallet->UnsetWalletFlag(WALLET_FLAG_AVOID_REUSE);
    CKey watched_key;
    watched_key.MakeNewKey(true);
    const CScript watched{GetScriptForDestination(PKHash(watched_key.GetPubKey()))};
    const auto watch = [&](bool on) {
        LOCK(wallet->cs_wallet);
        auto* spkm{wallet->GetLegacyScriptPubKeyMan()};
        LOCK(spkm->cs_KeyStore);
        BOOST_REQUIRE(on ? spkm->AddWatchOnly(watched, /*nCreateTime=*/1) : spkm->RemoveWatchOnly(watched));
    };
    watch(true);
    BOOST_CHECK(helpers({mixed, collateral}) == none);
    watch(false);
    BOOST_CHECK(helpers({mixed, collateral}) == with_ten);

    // A list of two masternodes at the tip, read by a manager of the test's own (as in coinjoin_queue_tests). The queues are at the first one, which can be
    // connected.
    const auto peer{MakeTestPeer(/*id=*/0)};
    struct Connection {
        CConnman& connman;
        CNode& node;
        Connection(CConnman& connman_in, CNode& node_in) : connman(connman_in), node(node_in) { ConnmanTestMsg::AddNodeTo(connman, node); }
        ~Connection() { ConnmanTestMsg::RemoveNodeFrom(connman, node); }
    };
    const CBlockIndex* tip{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    const auto masternode = [&](int id, const uint256& hash, const CService& address) {
        CKey owner;
        owner.MakeNewKey(true);
        CBLSSecretKey operator_key;
        operator_key.MakeNewKey();
        auto state{std::make_shared<CDeterministicMNState>()};
        state->nRegisteredHeight = 1;
        state->nLastPaidHeight = tip->nHeight;
        state->addr = address;
        state->keyIDOwner = owner.GetPubKey().GetID();
        state->pubKeyOperator.Set(operator_key.GetPublicKey(), /*specificLegacyScheme=*/false);
        auto ret{std::make_shared<CDeterministicMN>(id)};
        ret->proTxHash = hash;
        ret->collateralOutpoint = COutPoint{hash, 0};
        ret->pdmnState = state;
        return ret;
    };
    const auto dmn{masternode(0, uint256::ONE, peer->addr)}, other{masternode(1, uint256::TWO, LookupNumeric("198.51.100.1", 9999))};
    CDeterministicMNList list{tip->GetBlockHash(), tip->nHeight, 2};
    list.AddMN(dmn);
    list.AddMN(other);
    {
        // Committed, as a block commits its list: a flush of the node, which the later times of this test can bring, asserts that no write is open.
        const auto db_tx{m_node.evodb->BeginTransaction()};
        m_node.evodb->Write(std::make_pair(CDeterministicMNManager::ListSnapshotDbKey(), tip->GetBlockHash()), list);
        db_tx->Commit();
    }
    CDeterministicMNManager dmnman{m_node.chainman->ActiveChainstate(), *m_node.evodb};
    dmnman.UpdatedBlockTip(tip);
    BOOST_REQUIRE(dmnman.GetListAtChainTip().GetValidMNByCollateral(dmn->collateralOutpoint));

    class Queues : public CCoinJoinClientQueueManager
    {
    public:
        using CCoinJoinClientQueueManager::CCoinJoinClientQueueManager;
        void Set(const std::vector<CCoinJoinQueue>& queues) EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue) { WITH_LOCK(cs_vecqueue, vecCoinJoinQueue = queues); }
        std::vector<bool> Tried() EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue)
        {
            LOCK(cs_vecqueue);
            std::vector<bool> tried;
            for (const auto& dsq : vecCoinJoinQueue) tried.push_back(dsq.fTried);
            return tried;
        }
    };
    Queues queues{*m_node.cj_ctx->walletman, dmnman, *m_node.mn_metaman, *m_node.mn_sync, /*is_masternode=*/false};
    std::unique_ptr<CCoinJoinClientQueueManager> queueman{&queues}; // released below: it only points at `queues`
    struct Release {
        std::unique_ptr<CCoinJoinClientQueueManager>& ptr;
        ~Release() { (void)ptr.release(); }
    } release_queueman{queueman};
    int64_t now{GetTime()};
    SetMockTime(now);
    const auto queue = [&](int denom, int64_t age = 0, bool ready = false) { return CCoinJoinQueue{denom, dmn->collateralOutpoint, dmn->proTxHash, now - age, ready}; };

    // Only queues that it can help with, that are still open and not older than ten seconds. Only one that it joins is marked, for other wallets.
    queues.Set({queue(ONE), queue(TEN, 11), queue(TEN, 0, true), queue(TEN | ONE), queue(TEN, 10), queue(TEN)});
    const auto open{queues.GetQueuesToHelp(TEN, 10)};
    BOOST_REQUIRE_EQUAL(open.size(), 2U);
    BOOST_CHECK(open.at(0).nTime == now - 10 && open.at(1).nTime == now);
    BOOST_CHECK(queues.TryQueue(open.at(0)) && !queues.TryQueue(open.at(0)));
    BOOST_CHECK((queues.Tried() == std::vector<bool>{false, false, false, false, true, false}));
    BOOST_CHECK_EQUAL(queues.GetQueuesToHelp(TEN, 10).size(), 1U);

    CCoinJoinClientManager clientman(wallet, *m_node.cj_ctx->walletman, dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                     *m_node.llmq_ctx->isman, queueman, /*is_masternode=*/false);
    CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, clientman, dmnman, *m_node.mn_metaman,
                                   *m_node.mn_sync, *m_node.llmq_ctx->isman, queueman, /*is_masternode=*/false);
    const auto attempt = [&] { return DoAttemptForTest(session, *m_node.chainman, *m_node.connman, *m_node.mempool, /*fDfcnOpen=*/false, [] { return false; }); };
    const auto held = [&](const COutPoint& coin) { return WITH_LOCK(wallet->cs_wallet, return wallet->IsLockedCoin(coin.hash, coin.n)); };
    const auto one_held = [&] { return held(collateral) != held(spare); };
    const auto unlock = [&](const COutPoint& coin) { WITH_LOCK(wallet->cs_wallet, wallet->UnlockCoin(coin)); };
    const auto sent = [&](const std::string& type) { // to the first masternode
        LOCK(peer->cs_vSend);
        return std::count_if(peer->vSendMsg.begin(), peer->vSendMsg.end(), [&](const auto& msg) { return msg.m_type == type; });
    };
    const auto ends = [&] {
        session.ResetPool();
        return session.GetState() == POOL_STATE_IDLE && !session.HelpsOthers();
    };

    // Two DFCN are the target: nothing of its own to mix. It joins the queue for 10.0001, and holds only the collateral until it asks the masternode.
    LockAllBut({mixed, collateral});
    queues.Set({queue(ONE), queue(TEN)});
    BOOST_REQUIRE(clientman.StartMixing());
    clientman.OwnSessionBegins();
    BOOST_CHECK(!attempt()); // not in a wallet beside others
    clientman.SetAlone(true);
    LockAllBut({mixed});
    BOOST_CHECK(!attempt() && (queues.Tried() == std::vector<bool>{false, false})); // nor without a collateral: nothing is made for this
    // Nor with the last collateral, or with fewer than 200 keys of the last backup left. It takes no key to find that out.
    LockAllBut({mixed, collateral});
    wallet->nKeysLeftSinceAutoBackup = 1000;
    BOOST_CHECK(!attempt() && !held(collateral));
    BOOST_CHECK_EQUAL(wallet->nKeysLeftSinceAutoBackup, 1000);
    LockAllBut({mixed, collateral, spare});
    wallet->nKeysLeftSinceAutoBackup = 199;
    BOOST_CHECK(!attempt() && !one_held() && (queues.Tried() == std::vector<bool>{false, false}));
    BOOST_CHECK_EQUAL(wallet->nKeysLeftSinceAutoBackup, 199);
    wallet->nKeysLeftSinceAutoBackup = 200;
    BOOST_CHECK(attempt() && session.HelpsOthers() && session.GetState() == POOL_STATE_QUEUE && session.nSessionDenom == TEN);
    wallet->nKeysLeftSinceAutoBackup = 1000;
    BOOST_CHECK((queues.Tried() == std::vector<bool>{false, true}));
    BOOST_CHECK(one_held() && !held(mixed) && !clientman.MayHelp());
    std::vector<CTxDSIn> selected;
    BOOST_CHECK(!SelectDenominateForTest(session, 100 * COIN, selected) && selected.empty());
    {
        // With the request it sets the coin aside. The entry is that coin, whatever the user changes until the queue is complete: how many rounds are asked
        // for, what the wallet watches, whether it avoids used addresses, or if it has a coin of that amount to mix by now. And no session for coins of its own
        // takes it meanwhile, though it would be one to mix again.
        const Connection connection{*m_node.connman, *peer};
        BOOST_CHECK(session.ProcessPendingDsaRequest(*m_node.connman) && !session.ProcessPendingDsaRequest(*m_node.connman));
        BOOST_CHECK(sent(NetMsgType::DSACCEPT) == 1 && held(mixed));
        const auto entry_is_mixed = [&] { return SelectDenominateForTest(session, 100 * COIN, selected) && selected.size() == 1 && selected.at(0).prevout == mixed; };
        BOOST_CHECK(entry_is_mixed());
        unlock(raw_ten);
        for (const int rounds : {16, 3, 2, 1}) {
            CCoinJoinClientOptions::SetRounds(rounds);
            BOOST_CHECK(entry_is_mixed());
            std::vector<CTxDSIn> own;
            BOOST_CHECK(wallet->SelectTxDSInsByDenomination(TEN, 100 * COIN, own) && own.size() == 1 && own.at(0).prevout == raw_ten);
        }
        wallet->SetWalletFlag(WALLET_FLAG_AVOID_REUSE);
        watch(true);
        BOOST_CHECK(entry_is_mixed());
        watch(false);
        wallet->UnsetWalletFlag(WALLET_FLAG_AVOID_REUSE);
        BOOST_CHECK(session.HelpsOthers());
        AcceptedByMasternodeForTest(session, 7);
        BOOST_CHECK(SubmitDenominateForTest(session, 0, *m_node.connman) && session.GetState() == POOL_STATE_ACCEPTING_ENTRIES);
        BOOST_CHECK(session.GetEntriesCount() == 1 && held(mixed) && !held(raw_ten));
        BOOST_REQUIRE_EQUAL(sent(NetMsgType::DSVIN), 1);
        CCoinJoinEntry entry;
        WITH_LOCK(peer->cs_vSend, CDataStream(peer->vSendMsg.back().data, SER_NETWORK, PROTOCOL_VERSION) >> entry);
        BOOST_CHECK(entry.vecTxDSIn.size() == 1 && entry.vecTxDSIn.at(0).prevout == mixed && entry.vecTxOut.size() == 1);
    }
    // Its success is no mix of the wallet's own coins. It frees what it held but the coin, which stays held until the wallet sees that it is spent.
    wallet->m_no_mix_since = now - 600;
    SignedMixIsDoneForTest(session, mixed);
    BOOST_CHECK_EQUAL(wallet->m_no_mix_since, now - 600);
    BOOST_CHECK(held(mixed) && !held(collateral) && !held(spare) && held(raw_one));
    BOOST_CHECK(session.GetState() == POOL_STATE_IDLE && !session.HelpsOthers() && clientman.MayHelp());

    // A request that was not sent when the user stops the mixing is dropped. So it is if the wallet itself has stopped it, as for a new key pool, or another
    // wallet was loaded, also if mixing is on again, or that one gone, by then, or if the wallet avoids used addresses or watches one now, or asks for more
    // rounds than the coin has, or if CoinJoin was turned off, or the masternode says that its queue is complete. While mixing is on, it waits for the
    // connection, and so does the coin.
    for (int n{0}; n < 8; ++n) {
        LockAllBut({mixed, collateral, spare});
        queues.Set({queue(TEN)});
        BOOST_CHECK(attempt() && session.HelpsOthers());
        BOOST_CHECK(!session.ProcessPendingDsaRequest(*m_node.connman) && session.GetState() == POOL_STATE_QUEUE && !held(mixed));
        if (n == 0) clientman.SetAlone(false);
        clientman.SetAlone(true);
        if (n == 1) wallet->StopMixing();
        if (n == 1) BOOST_REQUIRE(clientman.StartMixing());
        if (n == 2) wallet->SetWalletFlag(WALLET_FLAG_AVOID_REUSE);
        if (n == 3) CCoinJoinClientOptions::SetRounds(16);
        if (n == 4) watch(true);
        if (n == 5) CCoinJoinClientOptions::SetEnabled(false);
        if (n == 6) session.SetQueueReady();
        if (n == 7) clientman.StopMixing();
        const Connection connection{*m_node.connman, *peer};
        BOOST_CHECK(!session.ProcessPendingDsaRequest(*m_node.connman) && session.GetState() == POOL_STATE_IDLE);
        if (n == 2) wallet->UnsetWalletFlag(WALLET_FLAG_AVOID_REUSE);
        if (n == 3) CCoinJoinClientOptions::SetRounds(1);
        if (n == 4) watch(false);
        CCoinJoinClientOptions::SetEnabled(true);
        BOOST_CHECK(!held(collateral) && !held(spare) && !held(mixed) && !session.HelpsOthers() && clientman.MayHelp());
    }
    BOOST_CHECK_EQUAL(sent(NetMsgType::DSACCEPT), 1);

    // With a coin of its own to mix, a queue for that comes first, and then one of others before it starts a new one, with the one collateral that it holds by
    // then. A session for its own coins is no help, and from it on the wallet helps for two days again.
    CCoinJoinClientOptions::SetAmount(100);
    SetMockTime(now += count_seconds(47h));
    LockAllBut({mixed, raw_one, collateral, spare});
    queues.Set({queue(TEN), queue(ONE)});
    BOOST_CHECK(attempt() && !session.HelpsOthers() && session.nSessionDenom == ONE);
    BOOST_CHECK(ends());
    SetMockTime(now += count_seconds(2h));
    LockAllBut({mixed, raw_one, collateral, spare});
    queues.Set({queue(TEN)});
    BOOST_CHECK(attempt() && session.HelpsOthers() && session.nSessionDenom == TEN);
    BOOST_CHECK(ends());
    // Not one that is full by then
    LockAllBut({mixed, raw_one, collateral, spare});
    CCoinJoinQueue full{queue(TEN)};
    full.fFull = true;
    queues.Set({full});
    attempt();
    BOOST_CHECK((queues.Tried() == std::vector<bool>{true}) && !session.HelpsOthers());
    BOOST_CHECK(ends());
    // It does not hide the next one, which another masternode has open for the same amount
    LockAllBut({mixed, raw_one, collateral, spare});
    queues.Set({full, CCoinJoinQueue{TEN, other->collateralOutpoint, other->proTxHash, now, /*fReady=*/false}});
    CDeterministicMNCPtr helped;
    BOOST_CHECK(attempt() && session.HelpsOthers() && session.GetMixingMasternodeInfo(helped) && helped->proTxHash == other->proTxHash);
    BOOST_CHECK(ends());

    // By the client's own attempts, with one session: while that helps, and at the attempts that come meanwhile, there is still nothing to mix.
    using interfaces::CoinJoin::Activity;
    CCoinJoinClientOptions::SetAmount(MIN_COINJOIN_AMOUNT);
    CCoinJoinClientOptions::SetSessions(1);
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());
    clientman.UpdatedBlockTip(tip);
    LockAllBut({mixed, collateral, spare});
    queues.Set({queue(TEN)});
    BOOST_REQUIRE(clientman.StartMixing());
    for (int n{0}; n < 3; ++n) {
        clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
        clientman.UpdateActivity();
        BOOST_CHECK(clientman.IsHelping() && wallet->m_mixing_activity == Activity::TARGET_REACHED);
    }
    clientman.ResetPool();
    BOOST_CHECK(!clientman.IsHelping());

    // A help that gets no further is given up after a while, and its coin is free again, also when mixing was stopped or turned off meanwhile. As long as the
    // coin is set aside, the wallet says that it helps. A coin of its own that waits comes first.
    const auto maintain = [&](std::chrono::seconds time) {
        SetMockTime(now += count_seconds(time));
        clientman.DoMaintenance(*m_node.chainman, *m_node.connman, *m_node.mempool);
    };
    for (int n{0}; n < 3; ++n) {
        LockAllBut({mixed, collateral, spare});
        queues.Set({queue(TEN)});
        clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
        {
            const Connection connection{*m_node.connman, *peer};
            maintain(1s);
        }
        BOOST_CHECK(clientman.IsHelping() && held(mixed) && one_held());
        BOOST_CHECK(wallet->m_mixing_activity == Activity::HELPING);
        clientman.SetAttemptEnd(Activity::SEARCHING);
        clientman.UpdateActivity();
        BOOST_CHECK(wallet->m_mixing_activity == Activity::SEARCHING);
        clientman.SetAttemptEnd(Activity::TARGET_REACHED);
        if (n == 1) clientman.StopMixing();
        if (n == 2) CCoinJoinClientOptions::SetEnabled(false);
        maintain(39s);
        BOOST_CHECK(clientman.IsHelping() && held(mixed) && one_held());
        maintain(1s);
        BOOST_CHECK(!held(mixed) && !held(collateral) && !held(spare));
        clientman.UpdateActivity();
        BOOST_CHECK(wallet->m_mixing_activity == Activity::TARGET_REACHED);
        maintain(10s);
        BOOST_CHECK(!clientman.IsHelping());
        if (n == 1) BOOST_REQUIRE(clientman.StartMixing());
        CCoinJoinClientOptions::SetEnabled(true);
    }
    // A request that was not sent yet is dropped when CoinJoin is turned off, also if it is on again before the masternode is connected.
    LockAllBut({mixed, collateral, spare});
    queues.Set({queue(TEN)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(clientman.IsHelping() && one_held());
    CCoinJoinClientOptions::SetEnabled(false);
    maintain(1s);
    CCoinJoinClientOptions::SetEnabled(true);
    BOOST_CHECK(!clientman.IsHelping() && !held(collateral) && !held(spare));
    clientman.ResetPool();

    // With two sessions, and a coin to mix that is larger than what the target of 12 still needs: the first session helps others. The wallet makes no
    // transaction meanwhile, neither in the same pass nor in a later one, and it does not say that there is nothing to mix.
    COutPoint mixed_one{raw_one};
    for (int round{0}; round <= enough; ++round) mixed_one = MixOnce(mixed_one, one, new_script());
    CCoinJoinClientOptions::SetAmount(12); // `mixed` counts, too, although it is locked
    CCoinJoinClientOptions::SetSessions(2);
    LockAllBut({mixed_one, raw_ten, collateral, spare});
    const auto transactions = [&] { return WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.size()); };
    const size_t before{transactions()};
    queues.Set({});
    for (int n{0}; n < 5; ++n) {
        if (n == 2) {
            BOOST_CHECK(!clientman.IsHelping() && !held(collateral) && !held(spare));
            queues.Set({queue(ONE)});
        }
        clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
        clientman.UpdateActivity();
        BOOST_CHECK(clientman.IsHelping() == (n >= 2) && transactions() == before);
        BOOST_CHECK(wallet->m_mixing_activity == Activity::SEARCHING);
    }
    BOOST_CHECK(one_held() && !WITH_LOCK(wallet->cs_wallet, return wallet->IsSpent(mixed_one.hash, mixed_one.n)));
    clientman.ResetPool();
    BOOST_CHECK(!clientman.IsHelping());
    // For the target of 100 a session would start a queue for its own coin: not beside the one that helps, only without it.
    CCoinJoinClientOptions::SetAmount(100);
    for (const bool to_help : {true, false}) {
        LockAllBut({mixed_one, raw_ten, collateral, spare});
        queues.Set(to_help ? std::vector<CCoinJoinQueue>{queue(ONE)} : std::vector<CCoinJoinQueue>{});
        for (int n{0}; n < 2; ++n) clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool); // the second one adds a session
        BOOST_CHECK(clientman.IsHelping() == to_help && (held(collateral) || held(spare)));
        BOOST_CHECK(one_held() || !to_help);
        clientman.ResetPool();
    }
    CCoinJoinClientOptions::SetAmount(12);
    // With the last collateral there is no help here, either.
    LockAllBut({mixed_one, raw_ten, collateral});
    queues.Set({queue(ONE)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(!clientman.IsHelping() && !held(collateral) && transactions() == before);
    // While a session helps, a wallet whose keys are in no backup is still found, and stops.
    LockAllBut({mixed_one, raw_ten, collateral, spare});
    queues.Set({queue(ONE)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(clientman.IsHelping() && clientman.IsMixing());
    wallet->nKeysLeftSinceAutoBackup = 0;
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(!clientman.IsMixing());
    wallet->nKeysLeftSinceAutoBackup = 1000;
    clientman.ResetPool();
    BOOST_CHECK(!clientman.IsHelping());

    // Beside a session for coins of its own the wallet does not help with that amount, though the user asks for fewer rounds by then and the coin counts as
    // fully mixed: that session can still need it. With another amount it does.
    BOOST_REQUIRE(clientman.StartMixing());
    const auto denoms = [&](std::vector<int> bits) {
        std::string text;
        for (const int bit : bits) text += CoinJoin::DenominationToString(bit) + "; ";
        return text;
    };
    CCoinJoinClientOptions::SetAmount(100);
    CCoinJoinClientOptions::SetRounds(16);
    LockAllBut({mixed, mixed_one, collateral, spare, third});
    queues.Set({queue(TEN)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(!clientman.IsHelping() && clientman.GetSessionDenoms() == denoms({TEN}));
    CCoinJoinClientOptions::SetAmount(MIN_COINJOIN_AMOUNT);
    CCoinJoinClientOptions::SetRounds(1);
    const auto at_other = [&](int denom) { return CCoinJoinQueue{denom, other->collateralOutpoint, other->proTxHash, now, false}; };
    queues.Set({at_other(TEN)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(!clientman.IsHelping() && !held(mixed));
    queues.Set({at_other(TEN), at_other(ONE)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(clientman.IsHelping() && clientman.GetSessionDenoms() == denoms({TEN, ONE}));
    clientman.ResetPool();
    queues.Set({at_other(TEN)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(clientman.IsHelping() && clientman.GetSessionDenoms() == denoms({TEN})); // without that session
    clientman.ResetPool();

    // The time of a help goes on also while the node is not synced, but not that of a session for coins of the wallet's own beside it.
    CCoinJoinClientOptions::SetAmount(100);
    CCoinJoinClientOptions::SetRounds(16);
    LockAllBut({mixed, mixed_one, collateral, spare, third});
    queues.Set({queue(TEN)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    CCoinJoinClientOptions::SetAmount(MIN_COINJOIN_AMOUNT);
    CCoinJoinClientOptions::SetRounds(1);
    queues.Set({at_other(ONE)});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
    BOOST_CHECK(clientman.IsHelping() && clientman.GetSessionDenoms() == denoms({TEN, ONE}));
    m_node.mn_sync->Reset(/*fForce=*/true, /*fNotifyReset=*/false);
    BOOST_REQUIRE(!m_node.mn_sync->IsBlockchainSynced());
    maintain(40s);
    maintain(10s);
    BOOST_CHECK(!clientman.IsHelping() && clientman.GetSessionDenoms() == denoms({TEN, 0}));
    m_node.mn_sync->SwitchToNextAsset();
    maintain(1s);
    maintain(10s);
    BOOST_CHECK(clientman.GetSessionDenoms() == denoms({0, 0}));
    queues.Set({});
    clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool); // finds no session at work any more
    BOOST_CHECK_EQUAL(clientman.DenomsAtWork(), 0);
    clientman.ResetPool();

    // The coin can be gone when the queue is complete: the user has unlocked it, to pay with it, to lock it again or to spend it, a command has made a payment of
    // it, or has removed the transaction that made it, or the node does not take it any more. Then the entry is a coin that the wallet mixes itself, one of those
    // with the fewest rounds that no payment was made of, and the session is one for that. Without such a coin there is no entry.
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
    const CScript to_once{new_script()};
    const COutPoint once{MixOnce(OutputOf(PayOutputs({{to_once, ten}}, true), to_once, ten), ten, new_script())};
    mixed = MixOnce(mixed, ten, new_script());
    CCoinJoinClientOptions::SetRounds(2); // by which `once`, of one round, is to be mixed, and `mixed`, of five, is not
    const auto rounds = [&](const COutPoint& coin) { return WITH_LOCK(wallet->cs_wallet, return wallet->GetRealOutpointCoinJoinRounds(coin)); };
    CTransactionRef lost;
    CWalletTx::Confirmation where;
    for (int n{0}; n < 5; ++n) {
        LockAllBut({mixed, collateral, spare});
        SetMockTime(now += 60);
        queues.Set({queue(TEN)});
        clientman.OwnSessionBegins();
        BOOST_CHECK(attempt() && session.HelpsOthers());
        const Connection connection{*m_node.connman, *peer};
        BOOST_CHECK(session.ProcessPendingDsaRequest(*m_node.connman) && held(mixed));
        if (n == 0) {
            unlock(mixed);
            CCoinJoinClientOptions::SetRounds(16); // by which it would be a coin to mix, too
            BOOST_CHECK(!SelectDenominateForTest(session, 100 * COIN, selected) && !held(mixed) && session.HelpsOthers());
            CCoinJoinClientOptions::SetRounds(2);
            WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(mixed));
        } else {
            unlock(raw_ten);
            unlock(once);
        }
        const COutPoint gone{mixed};
        if (n == 1) mixed = MixOnce(gone, ten, new_script());
        if (n == 2) { // it names its input, which can be a locked one
            CMutableTransaction payment;
            payment.vin.emplace_back(gone);
            payment.vout.emplace_back(ten / 2, new_script());
            CAmount fee{0};
            int change_pos{-1};
            bilingual_str error;
            CCoinControl coin_control;
            coin_control.m_feerate = CFeeRate(1000);
            BOOST_REQUIRE_MESSAGE(wallet->FundTransaction(payment, fee, change_pos, error, /*lockUnspents=*/false, /*setSubtractFeeFromOutputs=*/{}, coin_control), error.original);
            BOOST_REQUIRE(held(gone));
        }
        if (n == 3) { // the wallet does not have it any more
            LOCK(wallet->cs_wallet);
            lost = wallet->mapWallet.at(gone.hash).tx;
            where = wallet->mapWallet.at(gone.hash).m_confirm;
            std::vector<uint256> hashes{gone.hash}, removed;
            BOOST_REQUIRE(wallet->ZapSelectTx(hashes, removed) == DBErrors::LOAD_OK && wallet->mapWallet.count(gone.hash) == 0);
            BOOST_REQUIRE(wallet->IsLockedCoin(gone.hash, gone.n));
        }
        if (n == 4) { // spent by a block that the wallet is told nothing of
            CMutableTransaction mtx;
            mtx.vin.emplace_back(gone);
            mtx.vout.emplace_back(ten - 1000, GetScriptForDestination(PKHash(watched_key.GetPubKey())));
            BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->SignTransaction(mtx)));
            CreateAndProcessBlock({mtx}, coinbaseKey);
            BOOST_REQUIRE(!WITH_LOCK(cs_main, return m_node.chainman->ActiveChainstate().CoinsTip().HaveCoin(gone)));
        }
        BOOST_REQUIRE_EQUAL(Spent(gone), n == 1);
        if (n == 4) {
            // A first try that gets no further than the choice: the next one takes no coin of a payment, either.
            WITH_LOCK(wallet->cs_wallet, wallet->PromiseCoins({CTxIn{raw_ten}}));
            BOOST_CHECK(SelectDenominateForTest(session, ten, selected) && selected.size() == 1 && selected.at(0).prevout == once);
            WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(once));
            BOOST_CHECK(!SelectDenominateForTest(session, ten, selected));
            unlock(once);
        }
        AcceptedByMasternodeForTest(session, 8);
        const bool entered{session.SubmitDenominate(*m_node.connman)};
        BOOST_CHECK(entered == (n > 0) && session.GetEntriesCount() == entered);
        BOOST_CHECK(session.HelpsOthers() == !entered && clientman.IsHelping() == !entered); // without one it ends as a help, by its time
        BOOST_CHECK(held(gone) == (n == 0)); // by the user
        if (entered) {
            BOOST_CHECK(held(raw_ten) == (n < 4) && held(once) == (n == 4));
            wallet->m_no_mix_since = now - 600;
            SignedMixIsDoneForTest(session, n < 4 ? raw_ten : once);
            BOOST_CHECK_EQUAL(wallet->m_no_mix_since, now); // a mix of the wallet's own coins
        }
        BOOST_CHECK(ends());
        if (n == 3) BOOST_REQUIRE(wallet->AddToWallet(lost, where)); // as importprunedfunds does
        if (n == 0 || n == 2 || n == 3) { // the one that was left for the user is not lent any more, and is as mixed as before
            BOOST_CHECK(helpers({mixed, collateral}) == none);
            BOOST_CHECK(WITH_LOCK(wallet->cs_wallet, return wallet->IsFullyMixed(gone)));
            mixed = MixOnce(gone, ten, new_script());
            BOOST_CHECK(rounds(gone) >= 5 && rounds(mixed) == rounds(gone) + 1);
        }
    }

    // The wallet does not help with a coin that a payment was made of which is not sent yet, by a command or by the user interface.
    CCoinJoinClientOptions::SetRounds(1);
    const auto ui{interfaces::MakeWallet(wallet)};
    for (const bool by_command : {true, false}) {
        const std::map<int, COutPoint> with_one{{ONE, mixed_one}};
        BOOST_CHECK(helpers({mixed_one, collateral}) == with_one);
        CCoinControl coin_control;
        coin_control.m_feerate = CFeeRate(1000);
        coin_control.Select(mixed_one);
        CAmount fee{0};
        int change_pos{-1};
        bilingual_str error;
        const CScript to{new_script()};
        if (by_command) {
            CMutableTransaction payment;
            payment.vout.emplace_back(COIN / 2, to);
            BOOST_REQUIRE_MESSAGE(wallet->FundTransaction(payment, fee, change_pos, error, /*lockUnspents=*/false, /*setSubtractFeeFromOutputs=*/{}, coin_control), error.original);
            BOOST_REQUIRE(payment.vin.size() == 1 && payment.vin.at(0).prevout == mixed_one);
        } else {
            const auto payment{ui->createTransaction({{to, COIN / 2, false}}, coin_control, /*sign=*/true, change_pos, fee, error)};
            BOOST_REQUIRE_MESSAGE(payment && payment->vin.size() == 1 && payment->vin.at(0).prevout == mixed_one, error.original);
        }
        BOOST_CHECK(!held(mixed_one) && helpers({mixed_one, collateral}) == none);
        mixed_one = MixOnce(mixed_one, one, new_script());
    }
    BOOST_CHECK((helpers({mixed_one, collateral}) == std::map<int, COutPoint>{{ONE, mixed_one}}));
    // Nor does it help while a coin of such a payment would do as a collateral. If that is spent otherwise the payment is void, but not for good: the wallet can
    // abandon the transaction that has spent it.
    const auto helps = [&] {
        LockAllBut({mixed_one, collateral, spare, third});
        queues.Set({queue(ONE)});
        clientman.OwnSessionBegins();
        const bool begun{attempt() && session.HelpsOthers()};
        return ends() && begun;
    };
    SetMockTime(now += count_seconds(25h)); // another day's helps
    BOOST_CHECK(helps());
    // Also a coin that the wallet only watches is promised: its key can come later.
    watch(true);
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
    const CTransactionRef watched_tx{PayOutputs({{watched, ten}}, true)};
    const COutPoint watched_coin{OutputOf(watched_tx, watched, ten)};
    WITH_LOCK(wallet->cs_wallet, wallet->PromiseCoins({CTxIn{watched_coin}}));
    BOOST_CHECK(WITH_LOCK(wallet->cs_wallet, return wallet->IsPromised(watched_coin)));
    watch(false);
    const CScript lone_script{new_script()};
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
    const COutPoint lone{OutputOf(PayOutputs({{lone_script, collateral_amount}}, true), lone_script, collateral_amount)};
    WITH_LOCK(wallet->cs_wallet, wallet->PromiseCoins({CTxIn{lone}}));
    BOOST_CHECK(!helps());
    { // what the wallet knows of such a coin does not go with the transaction that made it
        LOCK(wallet->cs_wallet);
        std::vector<uint256> lost{lone.hash}, removed;
        BOOST_REQUIRE(wallet->ZapSelectTx(lost, removed) == DBErrors::LOAD_OK && wallet->mapWallet.count(lone.hash) == 0);
    }
    BOOST_CHECK(!helps());
    const auto spend = [&](const COutPoint& coin) { // the wallet sends it to nobody
        CMutableTransaction mtx;
        mtx.vin.emplace_back(coin);
        mtx.vout.emplace_back(collateral_amount / 2, GetScriptForDestination(PKHash(watched_key.GetPubKey())));
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        BOOST_REQUIRE(wallet->AddToWallet(tx, {}));
        BOOST_REQUIRE(Spent(coin));
        return tx->GetHash();
    };
    spend(lone);
    BOOST_CHECK(helps());
    LockAllBut({mixed_one, collateral, spare, third});
    queues.Set({queue(ONE)});
    BOOST_CHECK(attempt() && session.HelpsOthers());
    WITH_LOCK(wallet->cs_wallet, wallet->PromiseCoins({CTxIn{third}}));
    {
        const Connection connection{*m_node.connman, *peer};
        BOOST_CHECK(!session.ProcessPendingDsaRequest(*m_node.connman) && session.GetState() == POOL_STATE_IDLE && !held(mixed_one));
    }
    BOOST_CHECK(!helps());
    const uint256 spends{spend(third)};
    WITH_LOCK(wallet->cs_wallet, wallet->PromiseCoins({CTxIn{raw_ten}})); // by another payment
    BOOST_CHECK(helps());
    // Nobody sets other rounds while a request is sent: the request waits for whoever does, and the other way round.
    LockAllBut({mixed_one, collateral, spare});
    queues.Set({queue(ONE)});
    BOOST_CHECK(attempt() && session.HelpsOthers());
    {
        const Connection connection{*m_node.connman, *peer};
        const auto asked{sent(NetMsgType::DSACCEPT)};
        auto same{CCoinJoinClientOptions::HoldTarget()};
        std::atomic<bool> done{false};
        std::thread sender([&] {
            while (!session.ProcessPendingDsaRequest(*m_node.connman)) UninterruptibleSleep(1ms); // again if the wallet's lock was taken by the look below
            done = true;
        });
        const auto sending = [&] { // the sender has the wallet's lock
            TRY_LOCK(wallet->cs_wallet, is_free);
            return !is_free;
        };
        for (int looks{0}; looks < 200 && !done; looks = sending() ? looks + 1 : 0) UninterruptibleSleep(1ms);
        BOOST_CHECK(!done && sent(NetMsgType::DSACCEPT) == asked);
        same.unlock();
        sender.join();
        BOOST_CHECK(done && sent(NetMsgType::DSACCEPT) == asked + 1 && held(mixed_one));
    }
    BOOST_CHECK(ends());
    // By a session of the client's own: the wallet says that it helps as long as that holds the coin by its own lock, also while the wallet is busy.
    CCoinJoinClientOptions::SetAmount(MIN_COINJOIN_AMOUNT);
    CCoinJoinClientOptions::SetSessions(1);
    clientman.ResetPool(); // it does not wait for a block after the mixes above
    const auto begins = [&] { // it waits for the connection
        LockAllBut({mixed_one, collateral, spare});
        queues.Set({queue(ONE)});
        clientman.OwnSessionBegins();
        clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
        return clientman.IsHelping();
    };
    const auto asks = [&] {
        const Connection connection{*m_node.connman, *peer};
        clientman.ProcessPendingDsaRequest(*m_node.connman);
        return held(mixed_one);
    };
    const auto says_that = [&](bool busy = false) {
        if (busy) {
            LOCK(wallet->cs_wallet);
            std::thread([&] { clientman.UpdateActivity(); }).join();
        } else {
            clientman.UpdateActivity();
        }
        const Activity activity{wallet->m_mixing_activity};
        BOOST_CHECK(activity == Activity::HELPING || activity == Activity::TARGET_REACHED);
        return activity == Activity::HELPING;
    };
    BOOST_REQUIRE(begins());
    BOOST_CHECK(!says_that());
    BOOST_REQUIRE(asks());
    BOOST_CHECK(says_that() && says_that(/*busy=*/true));
    // After one that ended between two looks the next one only waits for its connection.
    clientman.ResetPool();
    BOOST_REQUIRE(begins());
    BOOST_CHECK(!says_that(/*busy=*/true));
    // The user unlocks the coin, and locks it again.
    BOOST_REQUIRE(asks());
    BOOST_CHECK(says_that());
    unlock(mixed_one);
    BOOST_CHECK(!says_that());
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(mixed_one));
    BOOST_CHECK(!says_that());
    clientman.ResetPool();
    // The masternode refuses the entry: the session lets go of the coin, and does not hold it again when a final transaction comes all the same.
    BOOST_REQUIRE(begins() && asks());
    BOOST_CHECK(says_that());
    CDataStream message(SER_NETWORK, PROTOCOL_VERSION);
    message << CCoinJoinStatusUpdate(/*nSessionID=*/0, POOL_STATE_ACCEPTING_ENTRIES, /*nEntriesCount=*/0, STATUS_REJECTED, ERR_SESSION);
    clientman.ProcessMessage(*peer, m_node.chainman->ActiveChainstate(), *m_node.connman, *m_node.mempool, NetMsgType::DSSTATUSUPDATE, message);
    BOOST_CHECK(!held(mixed_one));
    SetSessionStateForTest(clientman, POOL_STATE_SIGNING, 8, dmn);
    BOOST_CHECK(!says_that(/*busy=*/true));
    BOOST_CHECK(!says_that());
    clientman.ResetPool();
    // The coin cannot be put in when the queue is complete, and there is no other one.
    BOOST_REQUIRE(begins() && asks());
    BOOST_CHECK(says_that());
    WITH_LOCK(wallet->cs_wallet, wallet->PromiseCoins({CTxIn{mixed_one}}));
    BOOST_CHECK(clientman.TrySubmitDenominate(peer->addr, *m_node.connman) && clientman.IsHelping() && !held(mixed_one));
    BOOST_CHECK(!says_that(/*busy=*/true)); // the session has let go of it itself
    BOOST_CHECK(!says_that());
    clientman.ResetPool();
    mixed_one = MixOnce(mixed_one, one, new_script());
    BOOST_CHECK(helps());
    BOOST_REQUIRE(wallet->AbandonTransaction(spends) && !Spent(third));
    BOOST_CHECK(!helps());
    {
        auto same{CCoinJoinClientOptions::HoldTarget()};
        std::atomic<bool> begun{false}, set{false};
        std::thread user([&] {
            begun = true;
            CCoinJoinClientOptions::SetRounds(5);
            set = true;
        });
        while (!begun) UninterruptibleSleep(1ms);
        UninterruptibleSleep(200ms);
        BOOST_CHECK(!set && CCoinJoinClientOptions::GetRounds() == 1);
        same.unlock();
        user.join();
        BOOST_CHECK_EQUAL(CCoinJoinClientOptions::GetRounds(), 5);
    }
}

// F402: a wallet does not stop mixing when its mixed coins make up the target, it goes on while it has a small coin to mix now. Nothing is made for
// that, nothing is started beside another session, and another wallet of the node goes first.
BOOST_FIXTURE_TEST_CASE(coinjoin_a_wallet_mixes_its_last_coins, CTransactionBuilderTestSetup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        const int amount{CCoinJoinClientOptions::GetAmount()};
        const bool multi_session{CCoinJoinClientOptions::IsMultiSessionEnabled()};
        const int backups{nWalletBackups};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
            CCoinJoinClientOptions::SetAmount(amount);
            CCoinJoinClientOptions::SetMultiSessionEnabled(multi_session);
            nWalletBackups = backups;
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1);
    CCoinJoinClientOptions::SetAmount(MIN_COINJOIN_AMOUNT); // 2 DFCN, which one fully mixed 10.0001 passes
    CCoinJoinClientOptions::SetMultiSessionEnabled(false);
    nWalletBackups = 10; // the count of the keys left is kept
    BOOST_REQUIRE(m_node.mn_metaman->LoadCache(/*load_cache=*/false)); // a new queue's start asserts a loaded cache

    const CAmount ten{CoinJoin::DenominationToAmount(1 << 0)}, one{CoinJoin::DenominationToAmount(1 << 1)};
    const CAmount large{CoinJoin::DenominationToAmount(1 << 5)};
    const CAmount collateral_amount{CoinJoin::GetMaxCollateralAmount()};
    const auto new_script = [&] { return GetScriptForDestination(PKHash(NewWalletKey().GetPubKey())); };
    const CScript ten_script{new_script()}, one_script{new_script()}, large_script{new_script()},
        collateral_script{new_script()}, ordinary_script{new_script()};
    CKey watched_key;
    watched_key.MakeNewKey(true);
    const CScript watched_script{GetScriptForDestination(PKHash(watched_key.GetPubKey()))};
    {
        LOCK(wallet->cs_wallet);
        auto* spkm{wallet->GetLegacyScriptPubKeyMan()};
        LOCK(spkm->cs_KeyStore);
        BOOST_REQUIRE(spkm->AddWatchOnly(watched_script, /*nCreateTime=*/1));
    }
    const CTransactionRef pay{PayOutputs({{ten_script, ten}, {one_script, one}, {large_script, large},
                                          {collateral_script, collateral_amount}, {ordinary_script, COIN / 100},
                                          {watched_script, collateral_amount}},
                                         true)};
    const COutPoint unmixed{OutputOf(pay, one_script, one)}, cand{OutputOf(pay, large_script, large)},
        collateral{OutputOf(pay, collateral_script, collateral_amount)}, ordinary{OutputOf(pay, ordinary_script, COIN / 100)},
        watched{OutputOf(pay, watched_script, collateral_amount)};
    // Four rounds: fully mixed whatever the salt says (one asked for and three random ones at most).
    COutPoint mixed{OutputOf(pay, ten_script, ten)};
    for (int round{0}; round < 1 + CCoinJoinClientOptions::GetRandomRounds(); ++round) {
        mixed = MixOnce(mixed, ten, new_script());
    }
    BOOST_REQUIRE(WITH_LOCK(wallet->cs_wallet, return wallet->IsFullyMixed(mixed)));

    // The session's queues are the test's: their masternodes are in no list, so a walk only marks what it takes.
    class Queues : public CCoinJoinClientQueueManager
    {
    public:
        using CCoinJoinClientQueueManager::CCoinJoinClientQueueManager;
        void Set(const std::vector<int>& denoms) EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue)
        {
            LOCK(cs_vecqueue);
            vecCoinJoinQueue.clear();
            for (const int nDenom : denoms) {
                vecCoinJoinQueue.emplace_back(nDenom, COutPoint{uint256::ONE, uint32_t(vecCoinJoinQueue.size())}, uint256{},
                                              GetAdjustedTime(), /*fReady=*/false);
            }
        }
        std::set<int> Tried() EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue)
        {
            LOCK(cs_vecqueue);
            std::set<int> tried;
            for (const auto& dsq : vecCoinJoinQueue) {
                if (dsq.fTried) tried.insert(dsq.nDenom);
            }
            return tried;
        }
    };
    Queues queues{*m_node.cj_ctx->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync, /*is_masternode=*/false};
    std::unique_ptr<CCoinJoinClientQueueManager> queueman{&queues}; // released below: it only points at `queues`
    struct Release {
        std::unique_ptr<CCoinJoinClientQueueManager>& ptr;
        ~Release() { (void)ptr.release(); }
    } release_queueman{queueman};
    CCoinJoinClientManager clientman(wallet, *m_node.cj_ctx->walletman, *m_node.dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                     *m_node.llmq_ctx->isman, queueman, /*is_masternode=*/false);
    CCoinJoinClientSession session(wallet, *m_node.cj_ctx->walletman, clientman, *m_node.dmnman, *m_node.mn_metaman,
                                   *m_node.mn_sync, *m_node.llmq_ctx->isman, queueman, /*is_masternode=*/false);
    CoinJoinLogLines log;
    const auto tx_count = [&] { return WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.size()); };
    const auto attempt = [&](bool open) {
        log.Logged(""); // forget the lines so far
        queues.Set({1 << 0, 1 << 1, 1 << 5});
        return DoAttemptForTest(session, *m_node.chainman, *m_node.connman, *m_node.mempool, open, [] { return false; });
    };
    const auto nothing_to_do = [&] {
        BOOST_CHECK(!attempt(false));
        return log.Logged("DoAutomaticDenominating -- Nothing to do") && queues.Tried().empty();
    };
    const size_t txes{tx_count()};
    clientman.SetAlone(true); // as the wallet manager says

    // The mixed 10.0001 passes the target. The 1.00001 is still to be mixed: the attempt goes on to the queues, and makes nothing
    // although there is ordinary money (there is a collateral input).
    LockAllBut({mixed, unmixed, collateral, ordinary});
    BOOST_CHECK(!attempt(false)); // no masternode to start a queue at
    BOOST_CHECK(!log.Logged("DoAutomaticDenominating -- Nothing to do"));
    const std::set<int> small_queues{1 << 0, 1 << 1};
    BOOST_CHECK(queues.Tried() == small_queues); // the walk of a wallet below the target
    BOOST_CHECK_EQUAL(session.GetStatus(/*fWaitForBlock=*/true).original, "No compatible Masternode found.");
    BOOST_CHECK_EQUAL(tx_count(), txes);

    // While another session of the wallet is at work, nothing is started for these. The first round of the client makes one session, each later one another.
    LockAllBut({mixed, unmixed, collateral, ordinary});
    BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    m_node.mn_sync->SwitchToNextAsset();
    BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());
    CBlockIndex tip;
    tip.nHeight = 100;
    clientman.UpdatedBlockTip(&tip); // else it waits for a block
    wallet->nKeysLeftSinceAutoBackup = 1000;
    BOOST_REQUIRE(clientman.StartMixing());
    const auto waits = [&] {
        log.Logged("");
        queues.Set({1 << 0, 1 << 1, 1 << 5});
        clientman.DoAutomaticDenominating(*m_node.chainman, *m_node.connman, *m_node.mempool);
        return log.Logged("another session is at work, waiting");
    };
    BOOST_CHECK(!waits() && queues.Tried() == small_queues);
    SetSessionStateForTest(clientman, POOL_STATE_QUEUE, /*session_id=*/7, /*masternode=*/nullptr);
    BOOST_CHECK(waits() && queues.Tried().empty());
    for (const PoolState ended : {POOL_STATE_ERROR, POOL_STATE_IDLE}) {
        SetSessionStateForTest(clientman, ended, /*session_id=*/0, /*masternode=*/nullptr);
        BOOST_CHECK(!waits() && queues.Tried() == small_queues);
    }
    clientman.StopMixing();

    // What a session held is free again at its end, also when CoinJoin was turned off in the meantime
    CCoinJoinClientOptions::SetEnabled(false);
    CompletedTransactionForTest(session, unmixed, collateral, ERR_SESSION, /*has_signed=*/false);
    CCoinJoinClientOptions::SetEnabled(true);
    BOOST_CHECK(!nothing_to_do() && queues.Tried() == small_queues);

    // A coin that cannot be mixed now is no work: one that the user locked
    LockAllBut({mixed, collateral, ordinary});
    BOOST_CHECK(nothing_to_do());

    // Where the DFCN-scale attempt has work, it runs where it did, and the small coin waits
    LockAllBut({mixed, unmixed, collateral, cand});
    BOOST_CHECK(!attempt(true));
    BOOST_CHECK(queues.Tried().count(1 << 5) == 1 && queues.Tried().count(1 << 1) == 0);

    // Nothing is made for it: without a collateral input the wallet stops, although there is ordinary money
    LockAllBut({mixed, unmixed, ordinary});
    BOOST_CHECK(nothing_to_do());
    BOOST_CHECK(tx_count() == txes && !Spent(ordinary) && !Spent(mixed) && !Spent(unmixed));

    // Another wallet of the node has the queues and masternodes that they share for itself. The wallet manager tells its clients.
    LockAllBut({mixed, unmixed, collateral, ordinary});
    clientman.SetAlone(false);
    BOOST_CHECK(nothing_to_do());
    clientman.SetAlone(true);
    BOOST_CHECK(!nothing_to_do() && queues.Tried() == small_queues);
    auto& walletman{*m_node.cj_ctx->walletman};
    const auto told_alone = [&] {
        bool alone{false};
        BOOST_REQUIRE(walletman.DoForClient(wallet->GetName(), [&](CCoinJoinClientManager& manager) { alone = manager.IsAlone(); }));
        return alone;
    };
    BOOST_CHECK(told_alone());
    {
        const auto other{std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "other", CreateDummyWalletDatabase())};
        BOOST_REQUIRE(AddWallet(other));
        BOOST_CHECK(!told_alone());
        BOOST_REQUIRE(RemoveWallet(other, std::nullopt));
    }
    BOOST_CHECK(told_alone());

    // A collateral of an address that is only watched cannot be signed for, and the change's key is not used up
    LockAllBut({mixed, unmixed, watched});
    wallet->nKeysLeftSinceAutoBackup = 1000;
    BOOST_CHECK(!attempt(false));
    BOOST_CHECK(log.Logged("create collateral error"));
    BOOST_CHECK_EQUAL(wallet->nKeysLeftSinceAutoBackup, 1000);

    // Nor by a collateral that is not valid by the rules of this node: its fee of 0.0001 is less than the relay fee here. The one that an attempt before had left is not used.
    LockAllBut({mixed, unmixed, collateral});
    {
        const CFeeRate min_relay_fee{minRelayTxFee};
        minRelayTxFee = CFeeRate(COIN / 1000);
        for (int n{0}; n < 2; ++n) BOOST_CHECK(!attempt(false) && log.Logged("create collateral error"));
        minRelayTxFee = min_relay_fee;
    }
    BOOST_CHECK_EQUAL(wallet->nKeysLeftSinceAutoBackup, 1000);

    // With more small coins than making them for the target gives, as after the user has set it lower, the mixing ends at
    // the target: a second 10.0001 makes 21.00021, more than 2 and 10.0001. It counts while it is locked, too.
    {
        LOCK(wallet->cs_wallet);
        wallet->UnlockAllCoins(); // the payment needs the ordinary coins
        for (const COutPoint& coin : {mixed, unmixed}) wallet->LockCoin(coin);
    }
    const CScript spare_script{new_script()};
    PayOutputs({{spare_script, ten}}, true);
    LockAllBut({mixed, unmixed, collateral});
    BOOST_CHECK(nothing_to_do());
}

BOOST_AUTO_TEST_SUITE_END()
