// Copyright (c) 2014-2025 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_COINJOIN_CLIENT_H
#define BITCOIN_COINJOIN_CLIENT_H

#include <coinjoin/util.h>
#include <coinjoin/coinjoin.h>
#include <interfaces/coinjoin.h>

#include <protocol.h>
#include <util/ranges.h>
#include <util/translation.h>

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

class CCoinJoinClientManager;
class CCoinJoinClientQueueManager;
class CConnman;
class CDeterministicMN;
class CDeterministicMNManager;
class ChainstateManager;
class CMasternodeMetaMan;
class CMasternodeSync;
class CNode;
class CoinJoinWalletManager;
class CTxMemPool;
class PeerManager;

class UniValue;

using CDeterministicMNCPtr = std::shared_ptr<const CDeterministicMN>;

namespace CoinJoin {
/** Whether an automatic attempt is the DFCN-scale attempt (CJ4-B2b3, design note § 2): from U (open), with work for a
 *  DFCN-scale bit, where v23.0.0's path would stop ("Nothing to do", "Not enough funds to mix"), and otherwise by a coin
 *  toss, which is made only then. */
bool ChooseDfcnScaleAttempt(bool open, bool has_work, bool old_would_stop, const std::function<bool()>& toss);
/** The DFCN-scale bits (5-7) that CWallet::GetDfcnScaleMixingWork's array has work for. */
int DfcnScaleWorkBits(const std::array<CAmount, 3>& work);
/** One of these bits at random; 0 when there is none. */
int RandomDfcnScaleWorkBit(const std::array<CAmount, 3>& work);
} // namespace CoinJoin

class CPendingDsaRequest
{
private:
    static constexpr int TIMEOUT = 15;

    CService addr;
    CCoinJoinAccept dsa;
    int64_t nTimeCreated{0};

public:
    CPendingDsaRequest() = default;

    CPendingDsaRequest(CService addr_, CCoinJoinAccept dsa_) :
        addr(std::move(addr_)),
        dsa(std::move(dsa_)),
        nTimeCreated(GetTime())
    {
    }

    [[nodiscard]] CService GetAddr() const { return addr; }
    [[nodiscard]] CCoinJoinAccept GetDSA() const { return dsa; }
    [[nodiscard]] bool IsExpired() const { return GetTime() - nTimeCreated > TIMEOUT; }

    friend bool operator==(const CPendingDsaRequest& a, const CPendingDsaRequest& b)
    {
        return a.addr == b.addr && a.dsa == b.dsa;
    }
    friend bool operator!=(const CPendingDsaRequest& a, const CPendingDsaRequest& b)
    {
        return !(a == b);
    }
    explicit operator bool() const
    {
        return *this != CPendingDsaRequest();
    }
};

class CoinJoinWalletManager {
public:
    using wallet_name_cjman_map = std::map<const std::string, std::unique_ptr<CCoinJoinClientManager>>;

public:
    CoinJoinWalletManager(ChainstateManager& chainman, CDeterministicMNManager& dmnman, CMasternodeMetaMan& mn_metaman,
                          const CTxMemPool& mempool, const CMasternodeSync& mn_sync, const llmq::CInstantSendManager& isman,
                          const std::unique_ptr<CCoinJoinClientQueueManager>& queueman, bool is_masternode) :
        m_chainman(chainman),
        m_dmnman(dmnman),
        m_mn_metaman(mn_metaman),
        m_mempool(mempool),
        m_mn_sync(mn_sync),
        m_isman{isman},
        m_queueman(queueman),
        m_is_masternode{is_masternode}
    {}

    ~CoinJoinWalletManager() {
        LOCK(cs_wallet_manager_map);
        for (auto& [wallet_name, cj_man] : m_wallet_manager_map) {
            cj_man.reset();
        }
    }

    void Add(const std::shared_ptr<CWallet>& wallet);
    void DoMaintenance(CConnman& connman);

    void Remove(const std::string& name);
    void Flush(const std::string& name);
    //! Sets the target unless a wallet mixes. Returns the name of that one then, and `name` if it does itself. All that start the mixing of a wallet have the
    //! same lock.
    std::optional<std::string> SetAmountUnlessMixing(const std::string& name, int amount) const EXCLUSIVE_LOCKS_REQUIRED(!cs_wallet_manager_map);

    //! Invoke func under the manager lock. The client must not escape func.
    //! Return false without calling func when the wallet has been removed.
    template <typename Callable>
    bool DoForClient(const std::string& name, Callable&& func) EXCLUSIVE_LOCKS_REQUIRED(!cs_wallet_manager_map)
    {
        LOCK(cs_wallet_manager_map);
        const auto it = m_wallet_manager_map.find(name);
        if (it == m_wallet_manager_map.end()) return false;
        func(*it->second);
        return true;
    }

    template <typename Callable>
    void ForEachCJClientMan(Callable&& func)
    {
        LOCK(cs_wallet_manager_map);
        for (auto&& [_, clientman] : m_wallet_manager_map) {
            func(clientman);
        }
    };

    template <typename Callable>
    bool ForAnyCJClientMan(Callable&& func)
    {
        LOCK(cs_wallet_manager_map);
        return ranges::any_of(m_wallet_manager_map, [&](auto& pair) { return func(pair.second); });
    };

private:
    ChainstateManager& m_chainman;
    CDeterministicMNManager& m_dmnman;
    CMasternodeMetaMan& m_mn_metaman;
    const CTxMemPool& m_mempool;
    const CMasternodeSync& m_mn_sync;
    const llmq::CInstantSendManager& m_isman;
    const std::unique_ptr<CCoinJoinClientQueueManager>& m_queueman;

    const bool m_is_masternode;

    mutable Mutex cs_wallet_manager_map;
    wallet_name_cjman_map m_wallet_manager_map GUARDED_BY(cs_wallet_manager_map);

    //! Tells each client whether it is the only one (CCoinJoinClientManager::SetAlone)
    void TellWhetherAlone() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet_manager_map);
};

class CCoinJoinClientSession : public CCoinJoinBaseSession
{
private:
    const std::shared_ptr<CWallet> m_wallet;
    CoinJoinWalletManager& m_walletman;
    CCoinJoinClientManager& m_clientman;
    CDeterministicMNManager& m_dmnman;
    CMasternodeMetaMan& m_mn_metaman;
    const CMasternodeSync& m_mn_sync;
    const llmq::CInstantSendManager& m_isman;
    const std::unique_ptr<CCoinJoinClientQueueManager>& m_queueman;

    // Track node type
    const bool m_is_masternode;

    std::vector<std::pair<COutPoint, uint64_t>> m_locked_coins; // the coins the session locked, with the ids of the locks

    /// Locks a coin for the session; false if it is locked already
    bool LockCoin(const COutPoint& outpoint) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);
    /// Whether the session still has its lock of this coin: nobody else locked or released it
    bool HoldsCoin(const COutPoint& outpoint) const EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);
    /// Whether this coin, which the session has set aside, can be an input of its entry now: it is still held and not spent, no payment was made of it, the
    /// wallet still has it, and the node takes it. The user can have unlocked it, a command have made a payment of it that names its inputs, or have
    /// removed the transaction that made it.
    bool CanPutIn(const COutPoint& outpoint) const EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);
    /// Whether the session still holds the coins of its collateral: nobody else locked, released or spent them
    bool HoldsCollateral() const EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);
    /// After a success: hands the locks of the inputs it signed over to the client manager, which keeps them (HoldSpentInputs)
    void HandOverSpentInputs() EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);

    bilingual_str strLastMessage;
    bilingual_str strAutoDenomResult;

    CDeterministicMNCPtr mixingMasternode;
    CMutableTransaction txMyCollateral; // client side collateral
    CPendingDsaRequest pendingDsaRequest;
    std::atomic<CAmount> m_session_budget{0}; // the budget the session joined or started its queue with

    std::atomic<bool> m_queue_ready{false}; // the masternode has said that its queue is complete
    bool m_helps_others GUARDED_BY(cs_coinjoin){false}; // see HelpsOthers
    bool m_began_as_help GUARDED_BY(cs_coinjoin){false}; // it did when it joined its queue, whatever it put in later
    int64_t m_help_until GUARDED_BY(cs_coinjoin){0}; // when it is too late to ask for that, as the queue can end
    std::optional<CTxDSIn> m_help_coin GUARDED_BY(cs_coinjoin); // what it puts in: set aside when the masternode was asked
    std::atomic<bool> m_help_held{false}; // whether the session has not let go of it yet, for HeldHelpCoin only

    // Test seams (wallet/test/coinjoin_tests.cpp): the ready step's selection and the whole ready step with a given
    // session budget, one dry PrepareDenominate over a range of round counts, the collateral maker and the creator.
    friend bool MakeCollateralAmountsForTest(CCoinJoinClientSession& session);
    friend bool CreateDenominatedForTest(CCoinJoinClientSession& session, CAmount nBalanceToDenominate);
    friend bool SelectDenominateForTest(CCoinJoinClientSession& session, CAmount nBudget,
                                        std::vector<CTxDSIn>& vecTxDSInRet);
    friend bool SubmitDenominateForTest(CCoinJoinClientSession& session, CAmount nBudget, CConnman& connman);
    friend bool PrepareDenominateForTest(CCoinJoinClientSession& session, int nMinRounds, int nMaxRounds,
                                         const std::vector<CTxDSIn>& vecTxDSIn,
                                         std::vector<std::pair<CTxDSIn, CTxOut>>& vecPSInOutPairsRet);
    // CJ4-B2b3: the automatic attempt below its height read, with the DFCN-scale gate and the coin toss given; the
    // DFCN-scale maker and queue start; the session's collateral transaction.
    friend bool DoAttemptForTest(CCoinJoinClientSession& session, ChainstateManager& chainman, CConnman& connman,
                                 const CTxMemPool& mempool, bool fDfcnOpen, const std::function<bool()>& toss);
    friend bool MakeCollateralAmountsOrdinaryForTest(CCoinJoinClientSession& session);
    friend bool StartNewDfcnScaleQueueForTest(CCoinJoinClientSession& session, const std::array<CAmount, 3>& work,
                                              CConnman& connman);
    friend void SetSessionStateForTest(CCoinJoinClientManager& clientman, PoolState state, int session_id, const CDeterministicMNCPtr& masternode);
    friend void AcceptedByMasternodeForTest(CCoinJoinClientSession& session, int session_id);
    friend void SignedMixIsDoneForTest(CCoinJoinClientSession& session, const COutPoint& input);
    friend uint256 CollateralTxHashForTest(const CCoinJoinClientSession& session);
    friend COutPoint CollateralCoinForTest(const CCoinJoinClientSession& session);
    // The end of a mix with the given input, signed or not, and another locked coin, the collateral's.
    friend void CompletedTransactionForTest(CCoinJoinClientSession& session, const COutPoint& input,
                                            const COutPoint& collateral, PoolMessage message, bool has_signed);

    CKeyHolderStorage keyHolderStorage; // storage for keys used in PrepareDenominate

    /// Coins of the large amounts that the target lacks, made in one transaction. If none are made, as none are missing or no
    /// address has enough for one, the small amounts get all of the target but what the large coins are.
    bool CreateLargeCoins(const CWallet::MixingTarget& mixing_target, CAmount& small_target, CAmount small_coins) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);

    /// Create denominations. With fSpareStakes, of money that does not stake first, if one address has enough of it.
    bool CreateDenominated(CAmount nBalanceToDenominate, bool fSpareStakes = false);
    bool CreateDenominated(CAmount nBalanceToDenominate, const CompactTallyItem& tallyItem, bool fCreateMixingCollaterals)
        EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);

    /// Split up large inputs or make fee sized inputs
    bool MakeCollateralAmounts();
    bool MakeCollateralAmounts(const CompactTallyItem& tallyItem, bool fTryDenominated)
        EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);
    /// The DFCN-scale attempt's collateral maker (CJ4-B2b3): the first pass only, over the groups without an old denomination
    bool MakeCollateralAmountsOrdinary();

    /// `takes`: a last check of the transaction, before its change uses up a key
    bool CreateCollateralTransaction(CMutableTransaction& txCollateral, std::string& strReason,
                                     const std::function<bool(const CTransaction&)>& takes)
        EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);

    /// The automatic attempt from its wallet checks on; fDfcnOpen: from U it may be the DFCN-scale attempt, where the old
    /// path goes on by the coin toss (CJ4-B2b3)
    bool DoAttempt(ChainstateManager& chainman, CConnman& connman, const CTxMemPool& mempool, bool fDryRun,
                   bool fDfcnOpen, const std::function<bool()>& toss) EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);
    /// The attempt's part under the wallet's lock: its result when it ends there; nullopt when the queue search follows,
    /// the DFCN-scale attempt's with dfcn_work set, otherwise the old one's with nBalanceNeedsAnonymized. nothing_to_mix is
    /// set where it ends for want of something to mix
    std::optional<bool> ChooseAndPrepareAttempt(ChainstateManager& chainman, const CTxMemPool& mempool, bool fDryRun,
                                                bool fDfcnOpen, const std::function<bool()>& toss,
                                                CAmount& nBalanceNeedsAnonymized,
                                                std::optional<std::array<CAmount, 3>>& dfcn_work, bool& nothing_to_mix)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);
    /// Both attempts' collateral step, v23.0.0's: the collateral inputs, the session's cleanup, the wait for unconfirmed
    /// old denominations, the collateral transaction; its result when the attempt ends there, nullopt when it goes on.
    /// past_target: for the last small coins, for which nothing is made, and no key is used up by a collateral that is not valid
    std::optional<bool> PrepareAttempt(ChainstateManager& chainman, const CTxMemPool& mempool,
                                       CAmount nBalanceDenominatedUnconf, bool fOrdinaryCollateralOnly,
                                       bool past_target = false)
        EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet, cs_coinjoin);

    /// of_others: the queues that it goes past because the wallet has no coin of their amount to mix
    bool JoinExistingQueue(CAmount nBalanceNeedsAnonymized, CConnman& connman, std::vector<CCoinJoinQueue>& of_others);
    /// Joins a queue of an amount that the wallet has only fully mixed coins of, one of these or another one that was not tried, so that others find
    /// a partner. `large`: the DFCN-scale amounts, too. `prepared`: the session has its collateral; if not, nothing is made for one
    bool HelpOthers(ChainstateManager& chainman, const CTxMemPool& mempool, CConnman& connman,
                    const std::vector<CCoinJoinQueue>& of_others, bool large, bool prepared) EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);
    bool StartNewQueue(CAmount nBalanceNeedsAnonymized, CConnman& connman);
    /// The DFCN-scale attempt's queues: a queue of a bit it has work for, or a new one for such a bit; the bit's work is
    /// the session's budget
    bool JoinExistingDfcnScaleQueue(const std::array<CAmount, 3>& work, CConnman& connman);
    bool StartNewDfcnScaleQueue(const std::array<CAmount, 3>& work, CConnman& connman);

    /// step 0: select denominated inputs and txouts
    bool SelectDenominate(std::string& strErrorRet, std::vector<CTxDSIn>& vecTxDSInRet) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);
    /// step 1: prepare denominated inputs and outputs
    bool PrepareDenominate(int nMinRounds, int nMaxRounds, std::string& strErrorRet, const std::vector<CTxDSIn>& vecTxDSIn,
                           std::vector<std::pair<CTxDSIn, CTxOut>>& vecPSInOutPairsRet, bool fDryRun = false)
        EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet);
    /// step 2: send denominated inputs and outputs prepared in step 1
    bool SendDenominate(const std::vector<std::pair<CTxDSIn, CTxOut> >& vecPSInOutPairsIn, CConnman& connman) EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);

    /// Process Masternode updates about the progress of mixing
    void ProcessPoolStateUpdate(CCoinJoinStatusUpdate psssup);
    // Set the 'state' value, with some logging and capturing when the state changed
    void SetState(PoolState nStateNew);

    void CompletedTransaction(PoolMessage nMessageID) EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);

    /// As a client, check and sign the final transaction
    bool SignFinalTransaction(CNode& peer, CChainState& active_chainstate, CConnman& connman, const CTxMemPool& mempool, const CTransaction& finalTransactionNew) EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);

    void RelayIn(const CCoinJoinEntry& entry, CConnman& connman) const;

    void SetNull() override EXCLUSIVE_LOCKS_REQUIRED(cs_coinjoin);

public:
    explicit CCoinJoinClientSession(const std::shared_ptr<CWallet>& wallet, CoinJoinWalletManager& walletman,
                                    CCoinJoinClientManager& clientman, CDeterministicMNManager& dmnman,
                                    CMasternodeMetaMan& mn_metaman, const CMasternodeSync& mn_sync,
                                    const llmq::CInstantSendManager& isman,
                                    const std::unique_ptr<CCoinJoinClientQueueManager>& queueman, bool is_masternode);

    void ProcessMessage(CNode& peer, CChainState& active_chainstate, CConnman& connman, const CTxMemPool& mempool, std::string_view msg_type, CDataStream& vRecv);

    void UnlockCoins();

    void ResetPool() EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);

    bilingual_str GetStatus(bool fWaitForBlock) const;

    bool GetMixingMasternodeInfo(CDeterministicMNCPtr& ret) const;

    /// Passively run mixing in the background according to the configuration in settings
    bool DoAutomaticDenominating(ChainstateManager& chainman, CConnman& connman, const CTxMemPool& mempool,
                                 bool fDryRun = false) EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);

    /// Whether the session has joined the mixing of others with a coin that is fully mixed already
    bool HelpsOthers() const EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin) { return WITH_LOCK(cs_coinjoin, return m_helps_others); }
    /// That coin, while it is set aside for the mix: from the request to the masternode on, unless the user has unlocked it or it could not be put in. A busy
    /// wallet cannot be asked: then it still is, if it was at the last look, which found `seen`.
    std::optional<COutPoint> HeldHelpCoin(const std::optional<COutPoint>& seen) const EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);

    /// As a client, submit part of a future mixing transaction to a Masternode to start the process
    bool SubmitDenominate(CConnman& connman);

    bool ProcessPendingDsaRequest(CConnman& connman);
    /// Ends the session if its masternode was not asked yet. False if it was.
    bool DropRequest() EXCLUSIVE_LOCKS_REQUIRED(!cs_coinjoin);

    bool CheckTimeout();

    /// Whether a masternode has accepted the session, and its queue still waits for others
    bool WaitsForOthers() const { return nState == POOL_STATE_QUEUE && nSessionID != 0 && !m_queue_ready; }
    void SetQueueReady() { m_queue_ready = true; }

    void GetJsonInfo(UniValue& obj) const;
};

/** Used to keep track of mixing queues
 */
class CCoinJoinClientQueueManager : public CCoinJoinBaseManager
{
private:
    CoinJoinWalletManager& m_walletman;
    CDeterministicMNManager& m_dmnman;
    CMasternodeMetaMan& m_mn_metaman;
    const CMasternodeSync& m_mn_sync;

    mutable Mutex cs_ProcessDSQueue;
    const bool m_is_masternode;

public:
    explicit CCoinJoinClientQueueManager(CoinJoinWalletManager& walletman, CDeterministicMNManager& dmnman,
                                         CMasternodeMetaMan& mn_metaman, const CMasternodeSync& mn_sync,
                                         bool is_masternode) :
        m_walletman(walletman),
        m_dmnman(dmnman),
        m_mn_metaman(mn_metaman),
        m_mn_sync(mn_sync),
        m_is_masternode{is_masternode} {};

    PeerMsgRet ProcessMessage(const CNode& peer, CConnman& connman, PeerManager& peerman, std::string_view msg_type,
                              CDataStream& vRecv) EXCLUSIVE_LOCKS_REQUIRED(!cs_vecqueue);
    PeerMsgRet ProcessDSQueue(const CNode& peer, CConnman& connman, PeerManager& peerman, CDataStream& vRecv);
    void DoMaintenance();
};

/** Used to keep track of current status of mixing pool
 */
class CCoinJoinClientManager
{
private:
    const std::shared_ptr<CWallet> m_wallet;
    CoinJoinWalletManager& m_walletman;
    CDeterministicMNManager& m_dmnman;
    CMasternodeMetaMan& m_mn_metaman;
    const CMasternodeSync& m_mn_sync;
    const llmq::CInstantSendManager& m_isman;
    const std::unique_ptr<CCoinJoinClientQueueManager>& m_queueman;

    // Track node type
    const bool m_is_masternode;

    // Keep track of the used Masternodes
    std::vector<COutPoint> vecMasternodesUsed;

    mutable Mutex cs_deqsessions;
    // TODO: or map<denom, CCoinJoinClientSession> ??
    std::deque<CCoinJoinClientSession> deqSessions GUARDED_BY(cs_deqsessions);

    int nCachedLastSuccessBlock{0};
    int nMinBlocksToWait{1}; // how many blocks to wait for after one successful mixing tx in non-multisession mode
    bilingual_str strAutoDenomResult;

    // Keep track of current block height
    int nCachedBlockHeight{0};

    // This wallet's own maintenance ticks, and the tick of its next automatic denomination: each wallet keeps its
    // own schedule (with a shared one each run went to whichever wallet's maintenance came to the tick)
    int m_tick{0};
    int m_do_auto_next_run{COINJOIN_AUTO_TIMEOUT_MIN};

    std::atomic<interfaces::CoinJoin::Activity> m_attempt_end{interfaces::CoinJoin::Activity::SEARCHING};
    std::atomic<bool> m_seen_locked{false}; // whether the wallet was locked when UpdateActivity last could look
    std::optional<COutPoint> m_seen_help GUARDED_BY(cs_deqsessions); // likewise, the coin that a session held to help others with
    std::atomic<bool> m_alone{false}; // see SetAlone
    std::atomic<bool> m_session_at_work{false}; // see IsSessionAtWork
    std::atomic<int> m_denoms_at_work{0}; // see DenomsAtWork

    //! The transactions that turned coins back since the wallet was loaded, and when the last one was made
    mutable Mutex m_returned_mutex;
    std::vector<uint256> m_returned GUARDED_BY(m_returned_mutex);
    std::chrono::seconds m_returned_at GUARDED_BY(m_returned_mutex){0};

    //! The help for others (MayHelp), since the wallet was loaded
    mutable Mutex m_help_mutex;
    bool m_helping GUARDED_BY(m_help_mutex){false};
    std::atomic<uint64_t> m_stops_at_help{0};
    std::atomic<bool> m_company_since_help{false};
    std::deque<std::chrono::seconds> m_helped_at GUARDED_BY(m_help_mutex); // the last day's
    std::optional<std::chrono::seconds> m_own_session_at GUARDED_BY(m_help_mutex); // the last session for coins of its own
    friend void SetSessionStateForTest(CCoinJoinClientManager& clientman, PoolState state, int session_id, const CDeterministicMNCPtr& masternode);

    bool WaitForAnotherBlock() const;

    //! An input of a mix that succeeded, still locked: the wallet has not seen the transaction that spends it.
    struct SpentInput {
        COutPoint outpoint;
        uint64_t lock_id; // the id of the session's lock (CWallet::LockCoinForMixing)
        int64_t check_at; // when to look whether the coin is still unspent
    };
    mutable Mutex m_spent_inputs_mutex;
    std::vector<SpentInput> m_spent_inputs GUARDED_BY(m_spent_inputs_mutex);

    //! Set once the next automatic backup was wanted early: from then on no transaction that makes denominations takes keys that are in no backup.
    std::atomic<bool> m_saved_keys_only{false};

    // Make sure we have enough keys since last backup
    bool CheckAutomaticBackup();

public:
    //! Whether a transaction that makes denominations may take so many keys now. It has to leave COINJOIN_KEYS_THRESHOLD_WARNING of the last backup
    //! once the next one was wanted early. Asked with the wallet's lock held until that transaction is made.
    bool HasSavedKeysFor(int outputs) const;
    void UseSavedKeysOnly() { m_saved_keys_only = true; }

    int nCachedNumBlocks{std::numeric_limits<int>::max()};    // used for the overview screen
    bool fCreateAutoBackups{true}; // builtin support for automatic backups

    CCoinJoinClientManager() = delete;
    CCoinJoinClientManager(CCoinJoinClientManager const&) = delete;
    CCoinJoinClientManager& operator=(CCoinJoinClientManager const&) = delete;

    explicit CCoinJoinClientManager(const std::shared_ptr<CWallet>& wallet, CoinJoinWalletManager& walletman,
                                    CDeterministicMNManager& dmnman, CMasternodeMetaMan& mn_metaman,
                                    const CMasternodeSync& mn_sync, const llmq::CInstantSendManager& isman,
                                    const std::unique_ptr<CCoinJoinClientQueueManager>& queueman, bool is_masternode) :
        m_wallet(wallet),
        m_walletman(walletman),
        m_dmnman(dmnman),
        m_mn_metaman(mn_metaman),
        m_mn_sync(mn_sync),
        m_isman{isman},
        m_queueman(queueman),
        m_is_masternode{is_masternode}
    {
    }

    void ProcessMessage(CNode& peer, CChainState& active_chainstate, CConnman& connman, const CTxMemPool& mempool, std::string_view msg_type, CDataStream& vRecv) EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);

    bool StartMixing();
    void StopMixing();
    bool IsMixing() const;
    //! About how much of the wallet's staking money the coins that its mixing target lacks take out of staking, in percent, rounded up
    int GetStakeLostPercent() const;
    //! Whether a session is not over yet, though mixing may be off: it can count on a coin that it has not locked
    bool HasSession() const EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);
    //! A plan for the coins of 10.0001 that were never mixed, beside the fifty that a target with larger coins has a use for. An older version made thousands
    //! for a large target. Few others mix that amount, and all of them count toward the target. They go back to the addresses that their money came from: no
    //! new key is used, and nothing is linked that the transactions which made them do not link. Only confirmed coins of which it is known that all their
    //! money came from one address of the wallet, none that is locked or promised to a payment, at least a hundred of an address, and only if the target
    //! has room for larger coins of that money then.
    interfaces::CoinJoin::UnmixedCoins GetUnmixedCoins() const EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);
    //! Signs and sends the transactions of such a plan as they are, and none with a coin that is not free any more
    bool ReturnUnmixedCoins(const interfaces::CoinJoin::UnmixedCoins& plan, bilingual_str& error) EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions, !m_returned_mutex);
    //! Whether that money still waits for a block, for an hour at most. Until then no coins are made of it: its transactions are so large that the mempool
    //! would refuse another one that spends more than one of them, and that one would be sent again only hours later.
    bool WaitsForReturned() const EXCLUSIVE_LOCKS_REQUIRED(!m_returned_mutex);
    void ResetPool() EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);

    //! Whether the node has no other wallet's client. The wallet manager says it, under the lock of its clients, which it also has during an attempt.
    void SetAlone(bool alone)
    {
        m_alone = alone;
        if (!alone) m_company_since_help = true;
    }
    bool IsAlone() const { return m_alone; }
    //! Whether another session of the wallet was at work when the attempt that runs now began. An attempt runs under the lock of all sessions.
    bool IsSessionAtWork() const { return m_session_at_work; }
    //! The amounts (bits) of those other sessions
    int DenomsAtWork() const { return m_denoms_at_work; }
    //! How often in 24 hours a wallet joins the mixing of others only to help, and for how long after the last session for its own coins
    static constexpr size_t MAX_HELPS_PER_DAY{20};
    static constexpr std::chrono::hours HELP_AFTER_OWN{48};
    //! Whether a session may do that now: within these limits, one at a time, after a session for coins of its own since the wallet was loaded, and only
    //! in the node's only wallet
    bool MayHelp() EXCLUSIVE_LOCKS_REQUIRED(!m_help_mutex);
    bool IsHelping() const EXCLUSIVE_LOCKS_REQUIRED(!m_help_mutex) { return WITH_LOCK(m_help_mutex, return m_helping); }
    //! Whether the help that has begun can still be asked for: CoinJoin is on, mixing was not stopped since, and no other wallet was loaded.
    bool HelpGoesOn() const;
    void HelpBegins(uint64_t stops) EXCLUSIVE_LOCKS_REQUIRED(!m_help_mutex); // `stops`: the wallet's MixingStops() before it was looked for one
    void HelpEnds() EXCLUSIVE_LOCKS_REQUIRED(!m_help_mutex);
    void OwnSessionBegins() EXCLUSIVE_LOCKS_REQUIRED(!m_help_mutex);
    //! What the last attempt of a session found: SEARCHING if it had something to do.
    void SetAttemptEnd(interfaces::CoinJoin::Activity end) { m_attempt_end = end; }
    //! Tell the wallet what its mixing does now. What a session does at a masternode comes before what the last attempt found.
    void UpdateActivity() EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);
    //! The masternode says that its queue is complete, so none of the sessions there waits for others any more.
    void QueueReady(const uint256& protx_hash) EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);

    bilingual_str GetStatuses() EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);
    std::string GetSessionDenoms() EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);

    bool GetMixingMasternodesInfo(std::vector<CDeterministicMNCPtr>& vecDmnsRet) const EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);

    /// Passively run mixing in the background according to the configuration in settings
    bool DoAutomaticDenominating(ChainstateManager& chainman, CConnman& connman, const CTxMemPool& mempool,
                                 bool fDryRun = false) EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions, !m_help_mutex, !m_returned_mutex);

    bool TrySubmitDenominate(const CService& mnAddr, CConnman& connman) EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);
    bool MarkAlreadyJoinedQueueAsTried(CCoinJoinQueue& dsq) const EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);

    /// Ends the sessions that wait too long: the one that helps others, or those for coins of the wallet's own
    void CheckTimeout(bool help) EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions, !m_help_mutex);

    void ProcessPendingDsaRequest(CConnman& connman) EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);

    void AddUsedMasternode(const COutPoint& outpointMn);
    CDeterministicMNCPtr GetRandomUsedMasternode();

    void UpdatedSuccessBlock();

    /// Keeps the locks of the inputs a successful mix spends. The wallet ends each when it adds the spending transaction.
    void HoldSpentInputs(const std::vector<std::pair<COutPoint, uint64_t>>& inputs) EXCLUSIVE_LOCKS_REQUIRED(!m_spent_inputs_mutex);
    /// After COINJOIN_SPENT_INPUTS_TIMEOUT, unlocks the held inputs that the node still takes as mixing inputs
    /// (Chain::findMixingInputs) or that the wallet knows as spent. The others are looked at again after the same time.
    void ReleaseUnspentInputs() EXCLUSIVE_LOCKS_REQUIRED(!m_spent_inputs_mutex);

    void UpdatedBlockTip(const CBlockIndex* pindex);

    void DoMaintenance(ChainstateManager& chainman, CConnman& connman, const CTxMemPool& mempool)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions, !m_spent_inputs_mutex, !m_help_mutex, !m_returned_mutex);

    void GetJsonInfo(UniValue& obj) const EXCLUSIVE_LOCKS_REQUIRED(!cs_deqsessions);
};

#endif // BITCOIN_COINJOIN_CLIENT_H
