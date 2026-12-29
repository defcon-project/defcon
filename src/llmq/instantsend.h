// Copyright (c) 2019-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_LLMQ_INSTANTSEND_H
#define BITCOIN_LLMQ_INSTANTSEND_H

#include <llmq/signing.h>

#include <consensus/consensus.h>
#include <consensus/params.h>
#include <net_types.h>
#include <primitives/transaction.h>
#include <threadinterrupt.h>
#include <txmempool.h>
#include <unordered_lru_cache.h>

#include <gsl/pointers.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <unordered_map>
#include <unordered_set>

class CBlockIndex;
class CChainState;
class CConnman;
class CDBWrapper;
class CMasternodeSync;
class CSporkManager;
class PeerManager;

namespace llmq
{
class CChainLocksHandler;
class CQuorumManager;
class CSigningManager;
class CSigSharesManager;

struct CInstantSendLock
{
    static constexpr uint8_t CURRENT_VERSION{1};
    // A valid transaction fits in a block and each serialized input needs at least 41 bytes.
    static constexpr size_t MAX_INPUTS{MaxBlockSize() / 41};

    uint8_t nVersion{CURRENT_VERSION};
    std::vector<COutPoint> inputs;
    uint256 txid;
    uint256 cycleHash;
    CBLSLazySignature sig;

    CInstantSendLock() = default;

    SERIALIZE_METHODS(CInstantSendLock, obj)
    {
        READWRITE(obj.nVersion);
        READWRITE(obj.inputs);
        READWRITE(obj.txid);
        READWRITE(obj.cycleHash);
        READWRITE(obj.sig);
    }

    uint256 GetRequestId() const;
    bool TriviallyValid() const;
};

using CInstantSendLockPtr = std::shared_ptr<CInstantSendLock>;

class CInstantSendDb
{
    friend struct InstantSendQueueTest;
private:
    mutable Mutex cs_db;

    static constexpr int CURRENT_VERSION{1};

    int best_confirmed_height GUARDED_BY(cs_db) {0};

    std::unique_ptr<CDBWrapper> db GUARDED_BY(cs_db) {nullptr};
    mutable unordered_lru_cache<uint256, CInstantSendLockPtr, StaticSaltedHasher, 10000> islockCache GUARDED_BY(cs_db);
    mutable unordered_lru_cache<uint256, uint256, StaticSaltedHasher, 10000> txidCache GUARDED_BY(cs_db);

    mutable unordered_lru_cache<COutPoint, uint256, SaltedOutpointHasher, 10000> outpointCache GUARDED_BY(cs_db);
    void WriteInstantSendLockMined(CDBBatch& batch, const uint256& hash, int nHeight) EXCLUSIVE_LOCKS_REQUIRED(cs_db);

    void RemoveInstantSendLockMined(CDBBatch& batch, const uint256& hash, int nHeight) EXCLUSIVE_LOCKS_REQUIRED(cs_db);

    /**
     * This method removes a InstantSend Lock from the database and is called when a tx with an IS lock is confirmed and Chainlocked
     * @param batch Object used to batch many calls together
     * @param hash The hash of the InstantSend Lock
     * @param islock The InstantSend Lock object itself
     * @param keep_cache Should we still keep corresponding entries in the cache or not
     */
    void RemoveInstantSendLock(CDBBatch& batch, const uint256& hash, CInstantSendLockPtr islock, bool keep_cache = true) EXCLUSIVE_LOCKS_REQUIRED(cs_db);
    /**
     * Marks an InstantSend Lock as archived.
     * @param batch Object used to batch many calls together
     * @param hash The hash of the InstantSend Lock
     * @param nHeight The height that the transaction was included at
     */
    void WriteInstantSendLockArchived(CDBBatch& batch, const uint256& hash, int nHeight) EXCLUSIVE_LOCKS_REQUIRED(cs_db);
    /**
     * Gets a vector of IS Lock hashes of the IS Locks which rely on or are children of the parent IS Lock
     * @param parent The hash of the parent IS Lock
     * @return Returns a vector of IS Lock hashes
     */
    std::vector<uint256> GetInstantSendLocksByParent(const uint256& parent) const EXCLUSIVE_LOCKS_REQUIRED(cs_db);

    /**
     * See GetInstantSendLockByHash
     */
    CInstantSendLockPtr GetInstantSendLockByHashInternal(const uint256& hash, bool use_cache = true) const EXCLUSIVE_LOCKS_REQUIRED(cs_db);

    /**
     * See GetInstantSendLockHashByTxid
     */
    uint256 GetInstantSendLockHashByTxidInternal(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(cs_db);


    void Upgrade(bool unitTests) EXCLUSIVE_LOCKS_REQUIRED(!cs_db);

public:
    explicit CInstantSendDb(bool unitTests, bool fWipe);
    ~CInstantSendDb();

    /**
     * This method is called when an InstantSend Lock is processed and adds the lock to the database
     * @param hash The hash of the InstantSend Lock
     * @param islock The InstantSend Lock object itself
     */
    void WriteNewInstantSendLock(const uint256& hash, const CInstantSendLock& islock) EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /**
     * This method updates a DB entry for an InstantSend Lock from being not included in a block to being included in a block
     * @param hash The hash of the InstantSend Lock
     * @param nHeight The height that the transaction was included at
     */
    void WriteInstantSendLockMined(const uint256& hash, int nHeight) EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /**
     * Archives and deletes all IS Locks which were mined into a block before nUntilHeight
     * @param nUntilHeight Removes all IS Locks confirmed up until nUntilHeight
     * @return returns an unordered_map of the hash of the IS Locks and a pointer object to the IS Locks for all IS Locks which were removed
     */
    std::unordered_map<uint256, CInstantSendLockPtr, StaticSaltedHasher> RemoveConfirmedInstantSendLocks(int nUntilHeight) EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /**
     * Removes IS Locks from the archive if the tx was confirmed 100 blocks before nUntilHeight
     * @param nUntilHeight the height from which to base the remove of archive IS Locks
     */
    void RemoveArchivedInstantSendLocks(int nUntilHeight) EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    void WriteBlockInstantSendLocks(const gsl::not_null<std::shared_ptr<const CBlock>>& pblock, gsl::not_null<const CBlockIndex*> pindexConnected) EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    void RemoveBlockInstantSendLocks(const gsl::not_null<std::shared_ptr<const CBlock>>& pblock, gsl::not_null<const CBlockIndex*> pindexDisconnected) EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    bool KnownInstantSendLock(const uint256& islockHash) const EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /** Whether a lock for the transaction is stored and not archived. The caches keep an archived lock's entries
     *  (RemoveConfirmedInstantSendLocks), so the lock's own record is looked for in the database. */
    bool HasActiveInstantSendLock(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /** For tests: called first by HasActiveInstantSendLock ("active"), as a database read; it may throw what a
     *  failing read throws */
    std::function<void(std::string_view read)> m_read_hook_for_test;
    /**
     * Gets the number of IS Locks which have not been confirmed by a block
     * @return size_t value of the number of IS Locks not confirmed by a block
     */
    size_t GetInstantSendLockCount() const EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /**
     * Gets a pointer to the IS Lock based on the hash
     * @param hash The hash of the IS Lock
     * @param use_cache Should we try using the cache first or not
     * @return A Pointer object to the IS Lock, returns nullptr if it doesn't exist
     */
    CInstantSendLockPtr GetInstantSendLockByHash(const uint256& hash, bool use_cache = true) const EXCLUSIVE_LOCKS_REQUIRED(!cs_db)
    {
        LOCK(cs_db);
        return GetInstantSendLockByHashInternal(hash, use_cache);
    };
    /**
     * Gets an IS Lock hash based on the txid the IS Lock is for
     * @param txid The txid which is being searched for
     * @return Returns the hash the IS Lock of the specified txid, returns uint256() if it doesn't exist
     */
    uint256 GetInstantSendLockHashByTxid(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(!cs_db)
    {
        LOCK(cs_db);
        return GetInstantSendLockHashByTxidInternal(txid);
    };
    /**
     * Gets an IS Lock pointer from the txid given
     * @param txid The txid for which the IS Lock Pointer is being returned
     * @return Returns the IS Lock Pointer associated with the txid, returns nullptr if it doesn't exist
     */
    CInstantSendLockPtr GetInstantSendLockByTxid(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /**
     * Gets an IS Lock pointer from an input given
     * @param outpoint Since all inputs are really just outpoints that are being spent
     * @return IS Lock Pointer associated with that input.
     */
    CInstantSendLockPtr GetInstantSendLockByInput(const COutPoint& outpoint) const EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /**
     * Called when a ChainLock invalidated a IS Lock, removes any chained/children IS Locks and the invalidated IS Lock
     * @param islockHash IS Lock hash which has been invalidated
     * @param txid Transaction id associated with the islockHash
     * @param nHeight height of the block which received a chainlock and invalidated the IS Lock
     * @return A vector of IS Lock hashes of all IS Locks removed
     */
    std::vector<uint256> RemoveChainedInstantSendLocks(const uint256& islockHash, const uint256& txid, int nHeight) EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
    /** The transactions of the locks stored on top of this transaction: of those that spend its outputs, of those that
     *  spend theirs, and so on (the locks RemoveChainedInstantSendLocks takes along). */
    std::vector<uint256> GetChainedLockedTxids(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(!cs_db);
};

/**
 * Verified locks whose transaction has not arrived: at most one per txid, at most `limit` in all. A lock older than
 * `max_age` is dropped by the sweep in Add, which runs when the queue is full or a minute after the last one, so an
 * old lock stays until a later Add sweeps it. A full queue refuses a new lock and never pushes out a live one: each
 * was acted on when it came in (relayed, the recovered sigs of its inputs dropped, block conflicts resolved). Not
 * thread safe: the owner locks it.
 */
class NoTxLockQueue
{
public:
    using Entry = std::pair<NodeId, CInstantSendLockPtr>;
    enum class AddResult { ADDED, HAVE_TXID, FULL };

    NoTxLockQueue(size_t limit, std::chrono::seconds max_age) : m_limit{limit}, m_max_age{max_age} {}

    //! Add a lock that is not in the queue (the caller checks Contains first).
    AddResult Add(const uint256& hash, const Entry& entry, std::chrono::seconds now);
    //! Remove and return the lock waiting for this transaction, if any.
    std::optional<std::pair<uint256, Entry>> TakeByTxid(const uint256& txid);
    //! The hash of the lock waiting for this transaction, or nullptr.
    const uint256* FindTxid(const uint256& txid) const;
    //! The lock with this hash, or nullptr.
    CInstantSendLockPtr Get(const uint256& hash) const;
    bool Contains(const uint256& hash) const { return m_locks.count(hash) != 0; }
    size_t Size() const { return m_locks.size(); }

private:
    struct Item {
        Entry entry;
        std::chrono::seconds added;
    };
    void Expire(std::chrono::seconds now);

    const size_t m_limit;
    const std::chrono::seconds m_max_age;
    std::chrono::seconds m_last_expire{0};
    std::unordered_map<uint256, Item, StaticSaltedHasher> m_locks;
    std::unordered_map<uint256, uint256, StaticSaltedHasher> m_hash_by_txid;
};

class CInstantSendManager : public CRecoveredSigsListener
{
    friend struct InstantSendQueueTest;
private:
    CInstantSendDb db;

    CChainLocksHandler& clhandler;
    CChainState& m_chainstate;
    CQuorumManager& qman;
    CSigningManager& sigman;
    CSigSharesManager& shareman;
    CSporkManager& spork_manager;
    CTxMemPool& mempool;
    const CMasternodeSync& m_mn_sync;

    //! Set at construction; only a unit test of the signing path changes it
    bool m_is_masternode;

    std::thread workThread;
    CThreadInterrupt workInterrupt;

    /** When a signing record (the request id of an input, a lock being created) was written last, and when its
     *  transaction was last seen leaving the mempool after that (zero: not seen). A record lives while its transaction
     *  is in the mempool, and for SIGNING_RECORD_GRACE after it was seen to leave (ExpireSigningRecords). The record of
     *  a lock being created also lives while the quorum the node asked to sign it is active: the signing manager takes
     *  the shares and the signatures of an active quorum only, so the signature of that lock finds its record whenever
     *  it comes, as it always did. Beyond that the records are a shortcut to the lock, not a condition of it: a lock
     *  whose signature comes where no record of it is left (a restart, another quorum's signature) is built once the
     *  node has the transaction (HandleLateLockRecoveredSig, TrySignInstantSendLock). */
    struct SigningTimes {
        std::chrono::seconds written{0};
        std::chrono::seconds left{0};
        bool operator==(const SigningTimes& other) const { return written == other.written && left == other.left; }
    };
    struct InputRequest {
        uint256 txid; //!< the transaction that wrote the record last: transactions that spend the same output share it
        SigningTimes times;
        bool operator==(const InputRequest& other) const { return txid == other.txid && times == other.times; }
    };
    struct CreatingLock {
        CInstantSendLock islock;
        SigningTimes times;
        //! The quorum the node asked to sign the lock, and its profile (TrySignInstantSendLock)
        Consensus::LLMQType llmq_type{Consensus::LLMQType::LLMQ_NONE};
        uint256 quorum_hash;
    };

    mutable Mutex cs_inputReqests;

    /**
     * Request ids of inputs that we signed. Used to determine if a recovered signature belongs to an
     * in-progress input lock.
     */
    std::unordered_map<uint256, InputRequest, StaticSaltedHasher> inputRequestIds GUARDED_BY(cs_inputReqests);

    mutable Mutex cs_creating;

    /**
     * These are the islocks that are currently in the middle of being created. Entries are created when we observed
     * recovered signatures for all inputs of a TX. At the same time, we initiate signing of our sigshare for the islock.
     * When the recovered sig for the islock later arrives, we can finish the islock and propagate it.
     */
    using CreatingLocks = std::unordered_map<uint256, CreatingLock, StaticSaltedHasher>;
    CreatingLocks creatingInstantSendLocks GUARDED_BY(cs_creating);
    // maps from txid to the request id of the in-progress islock of that transaction. A record leaves both maps
    // together (TakeCreatingLock): a transaction is named here exactly while its own lock is being created.
    std::unordered_map<uint256, uint256, StaticSaltedHasher> txToCreatingInstantSendLocks GUARDED_BY(cs_creating);

    //! How long a signing record stays after its transaction was seen leaving the mempool: ten times what a signing
    //! session takes to end without new shares. A session that new shares keep alive can take longer: the record of a
    //! lock being created does not go by this time alone, but once its quorum is no longer active either (see
    //! SigningTimes).
    static constexpr std::chrono::seconds SIGNING_RECORD_GRACE{10 * 60};
    //! How often the worker sweeps the signing records at most (ExpireSigningRecords)
    static constexpr std::chrono::seconds SIGNING_RECORD_SWEEP{60};
    //! When it last did. Only the worker thread uses it.
    std::chrono::seconds m_last_signing_sweep{0};

    // Bound both unverified locks and verified locks whose transaction has not arrived.
    static constexpr size_t MAX_PENDING_INSTANTSEND_LOCKS{1024};
    // A peer's unverified lock is admitted only while the queue's locks stay within this many bytes (PendingLockBytes):
    // one lock may carry as many inputs as fit in a block (CInstantSendLock::MAX_INPUTS, about 1.8 MB), so 1024 of them
    // could hold close to 2 GB. Verified locks, and a batch put back after a history read error, are queued past it, as
    // past the count.
    static constexpr size_t MAX_PENDING_INSTANTSEND_LOCKS_BYTES{16 * 1024 * 1024};
    // A lock in the no-tx queue older than this is dropped by the queue's next sweep (NoTxLockQueue::Add).
    static constexpr std::chrono::seconds NO_TX_ISLOCK_MAX_AGE{std::chrono::hours{1}};
    mutable Mutex cs_pendingLocks;
    // Incoming and not verified yet
    std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher> pendingInstantSendLocks GUARDED_BY(cs_pendingLocks);
    // The bytes of the locks in pendingInstantSendLocks, as PendingLockBytes counts them: AddPendingLock adds a lock's,
    // the worker's take subtracts them
    size_t m_pending_locks_bytes GUARDED_BY(cs_pendingLocks){0};
    //! The memory a queued lock holds, roughly: the lock and its inputs
    static size_t PendingLockBytes(const CInstantSendLock& islock);
    //! Queue a lock in pendingInstantSendLocks unless its hash is there already; whether it was queued
    bool AddPendingLock(const uint256& hash, std::pair<NodeId, CInstantSendLockPtr> entry) EXCLUSIVE_LOCKS_REQUIRED(cs_pendingLocks);
    // Tried to verify but there is no tx yet
    NoTxLockQueue pendingNoTxInstantSendLocks GUARDED_BY(cs_pendingLocks){MAX_PENDING_INSTANTSEND_LOCKS, NO_TX_ISLOCK_MAX_AGE};
    /** Verified locks on their way to being processed, by transaction, with the locks' hashes (MarkOnItsWay): one
     *  taken out of the no-tx queue (RequeueWaitingLock), one of the node's own (HandleNewInstantSendLockRecoveredSig),
     *  and one of a batch that has passed its checks. Only HoldsLock reads it: the
     *  transaction of a lock on its way is kept, also between its lookup and the lock being stored. A lock's mark
     *  goes once the lock is processed or refused for good, unless the lock is queued to be processed again by
     *  then: that run owns the mark (ForgetRequeued). */
    std::unordered_map<uint256, std::unordered_set<uint256, StaticSaltedHasher>, StaticSaltedHasher> m_requeued_txids GUARDED_BY(cs_pendingLocks);

    // TXs which are neither IS locked nor ChainLocked. We use this to determine for which TXs we need to retry IS locking
    // of child TXs
    struct NonLockedTxInfo {
        const CBlockIndex* pindexMined;
        CTransactionRef tx;
        std::unordered_set<uint256, StaticSaltedHasher> children;
    };

    mutable Mutex cs_nonLocked;
    std::unordered_map<uint256, NonLockedTxInfo, StaticSaltedHasher> nonLockedTxs GUARDED_BY(cs_nonLocked);
    std::unordered_map<COutPoint, uint256, SaltedOutpointHasher> nonLockedTxsByOutpoints GUARDED_BY(cs_nonLocked);

    mutable Mutex cs_pendingRetry;
    std::unordered_set<uint256, StaticSaltedHasher> pendingRetryTxs GUARDED_BY(cs_pendingRetry);

    /** Whether the rules of Consensus::Params::nInstantSendLockedMempoolHeight are in force (KeepsLockedTxs): from
     *  the first tip at that height minus one that the node names (SetTipHeight), and from the start where the
     *  height is zero. It is not taken back while the node runs. It changes under the mempool's lock only: what is
     *  decided under that lock is decided on one side of the change. */
    std::atomic<bool> m_keeps_locked_txs{false};
    void InitKeepsLockedTxs();

    //! How often the worker reviews the mempool's pins when nothing asks for it earlier (ReviewMempoolPins)
    static constexpr std::chrono::seconds PIN_REVIEW_INTERVAL{10 * 60};
    //! When it last did, and whether InstantSend was on then. Only the worker thread uses them.
    std::chrono::seconds m_last_pin_review{0};
    bool m_pin_review_saw_enabled{false};
    //! Set by a decision about keeping an entry that found InstantSend switched off (HoldsLock); the worker's look
    //! takes it (ReviewMempoolPins)
    mutable std::atomic<bool> m_decided_while_off{false};

    //! How many left-out transactions the worker offers again at most in one of its rounds (ReofferLeftOutTxs)
    static constexpr size_t MAX_REOFFER_BATCH{100};
    //! Set by a decision that stopped for a reason of the whole node: InstantSend or its mempool signing switched off,
    //! or the chain not synced (ProcessTx, IsLocked); the worker takes it after a batch, and marks the batch again
    mutable std::atomic<bool> m_reoffer_saw_off{false};

    /** For tests: called once a lock's transaction was looked up, before the lock is stored or queued */
    std::function<void()> m_after_lookup_hook_for_test;
    /** For tests: called with the transaction the peers are about to be asked for */
    std::function<void(const uint256&)> m_ask_peers_hook_for_test;
    /** For tests: called as the notice of an ordinary transaction's removal is taken up, before anything is decided */
    std::function<void()> m_removal_hook_for_test;
    /** For tests: called with a transaction LeavesOutForMempool left out */
    std::function<void(const uint256&)> m_left_out_hook_for_test;
    /** For tests: called with each transaction the worker offers again, before ProcessTx */
    std::function<void(const uint256&)> m_reoffer_hook_for_test;
    /** For tests: called once the sweep of the signing records has asked the mempool, before it acts on the answer */
    std::function<void()> m_sweep_hook_for_test;
    /** For tests, which have no quorums: answers in place of IsQuorumActive whether a quorum is active (SigningQuorumActive) */
    std::function<bool(Consensus::LLMQType, const uint256&)> m_quorum_active_hook_for_test;

public:
    /** What ProcessInstantSendLock did with a lock */
    enum class LockStep {
        STORED,  //!< its transaction is known: the lock is in the database
        WAITING, //!< its transaction is not known: the lock waits for it
        DROPPED, //!< not kept: it is known already, superseded, conflicting, or the queue had no room
    };
    struct LockOutcome {
        LockStep step;
        std::optional<uint256> asked_tx; //!< the transaction the peers were asked for, if any
    };

    explicit CInstantSendManager(CChainLocksHandler& _clhandler, CChainState& chainstate, CQuorumManager& _qman,
                                 CSigningManager& _sigman, CSigSharesManager& _shareman, CSporkManager& sporkman,
                                 CTxMemPool& _mempool, const CMasternodeSync& mn_sync, bool is_masternode,
                                 bool unitTests, bool fWipe) :
        db(unitTests, fWipe),
        clhandler(_clhandler),
        m_chainstate(chainstate),
        qman(_qman),
        sigman(_sigman),
        shareman(_shareman),
        spork_manager(sporkman),
        mempool(_mempool),
        m_mn_sync(mn_sync),
        m_is_masternode{is_masternode}
    {
        workInterrupt.reset();
        InitKeepsLockedTxs();
    }
    ~CInstantSendManager() = default;

    void Start(PeerManager& peerman);
    void Stop();
    void InterruptWorkerThread() { workInterrupt(); };

private:
    /** The profile InstantSend signs and verifies with at the current tip
     *  (llmq::GetInstantSendLLMQType). LLMQ_NONE means InstantSend is not
     *  configured on this network. */
    Consensus::LLMQType GetLLMQType() const;

    void ProcessTx(const CTransaction& tx, bool fRetroactive, const Consensus::Params& params)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_pendingLocks);
    /** Whether ProcessTx leaves the transaction out for what the transactions the mempool pins for locks take up there
     *  (instantsendusage): once the rules are in force, this node starts no signing of a lock for an ordinary
     *  transaction in its mempool while signing is paused, nor while it pays less than the feerate asked (with its fee
     *  delta); the quorum may still lock it without this node. One that is not in the mempool is never left out.
     *  Leaving one out creates no signing state; a masternode marks it in the mempool, under the same hold of its
     *  lock, and the worker offers it again once signing is not paused and it pays the feerate asked then, which may
     *  have fallen (ReofferLeftOutTxs). A retry that waits for it stays, and asks again. `whole`: the caller goes the
     *  whole way of ProcessTx (the shares for the inputs too), so a transaction it lets through is marked no longer. */
    [[nodiscard]] bool LeavesOutForMempool(const CTransaction& tx, bool whole) const;
    /** Offer again the transactions LeavesOutForMempool left out that pay the feerate asked now and are still in the
     *  mempool, at most MAX_REOFFER_BATCH of them. Whether there are any is read from the mempool as it is: no signal
     *  is kept. The worker runs this once a round; it returns how many it offered. */
    size_t ReofferLeftOutTxs() EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_pendingLocks);

    /** The feerate an ordinary transaction in the mempool has to pay for this node to sign a lock for it, or nullopt
     *  while signing is paused (IsLockSigningPaused) */
    [[nodiscard]] std::optional<CFeeRate> GetLockFeeFloor() const;
    bool CheckCanLock(const CTransaction& tx, bool printDebug, const Consensus::Params& params) const;
    bool CheckCanLock(const COutPoint& outpoint, bool printDebug, const uint256& txHash,
                      const Consensus::Params& params) const;

    void HandleNewInputLockRecoveredSig(const CRecoveredSig& recoveredSig, const uint256& txid)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_pendingLocks);
    void HandleNewInstantSendLockRecoveredSig(const CRecoveredSig& recoveredSig)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_pendingLocks);
    /** A recovered signature that no signing record names, on a masternode: the signature of the lock of a transaction
     *  without a lock that the node has (in the mempool, in a block, or still tracked) builds that lock, queued. As
     *  where the node signs, a transaction outside a block gets it only while mempool signing is on. */
    void HandleLateLockRecoveredSig(const CRecoveredSig& recoveredSig) EXCLUSIVE_LOCKS_REQUIRED(!cs_nonLocked, !cs_pendingLocks);
    /** If the recovered signature is that of the transaction's lock (of the request id of its inputs, for its txid):
     *  build the lock, with the cycle of the quorum that signed, and queue it (QueueOwnLock). */
    void QueueLockOfRecoveredSig(const CTransaction& tx, const CRecoveredSig& recoveredSig) EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    /** Queue a lock the node put together from a recovered signature its signing manager has verified, to be processed
     *  and announced; nothing is done for one that is queued or stored already. */
    void QueueOwnLock(const CInstantSendLockPtr& islock) EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);

    bool TrySignInputLocks(const CTransaction& tx, bool allowResigning, Consensus::LLMQType llmqType)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_inputReqests);
    void TrySignInstantSendLock(const CTransaction& tx) EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_pendingLocks);
    /** Record a lock this node gives its share for (creatingInstantSendLocks), written now, with the quorum it asks to
     *  sign it; returns false, and writes the record's time anew if it is of the same transaction, where one with this
     *  request id is there already (that record keeps the quorum its lock names). */
    bool RecordCreatingLock(const uint256& id, CInstantSendLock&& islock, Consensus::LLMQType llmq_type, const uint256& quorum_hash)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating);
    /** Whether the signing manager still takes shares and signatures of this quorum (IsQuorumActive) */
    [[nodiscard]] bool SigningQuorumActive(Consensus::LLMQType llmq_type, const uint256& quorum_hash) const;
    /** Take a lock being created out of both maps. The index entry that goes with it is that of the record's own
     *  transaction: a lock of another transaction that spends the same outputs has the same request id. */
    CInstantSendLock TakeCreatingLock(CreatingLocks::iterator it) EXCLUSIVE_LOCKS_REQUIRED(cs_creating);
    /** A transaction without a lock left the mempool: its signing records (the request ids of its inputs that it wrote
     *  last, the lock being created for it) count their grace from now. Nothing is erased here. */
    void SigningRecordsLeft(const CTransaction& tx) EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests);
    /** The worker's sweep of the signing records, at most every SIGNING_RECORD_SWEEP, on a masternode: a record whose
     *  transaction is in the mempool is written anew, and so is the record of a lock whose quorum is active; any other
     *  starts its grace, if it has not; one whose grace has passed goes. A record is looked at once its grace could
     *  have passed: SIGNING_RECORD_GRACE after it was seen to leave, or after it was written. Returns whether it looked
     *  at the records. */
    bool ExpireSigningRecords() EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests);

    PeerMsgRet ProcessMessageInstantSendLock(const CNode& pfrom, PeerManager& peerman, const CInstantSendLockPtr& islock);
    bool ProcessPendingInstantSendLocks(PeerManager& peerman)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);
    /** Verifies and processes a batch taken from the queue; false if the quorum profile of the tip has no
     *  parameters (the batch is dropped, as it always was) */
    bool ProcessPendingInstantSendLocksBatch(PeerManager& peerman, std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher>& pend)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);

    std::unordered_set<uint256, StaticSaltedHasher> ProcessPendingInstantSendLocks(
        const Consensus::LLMQParams& llmq_params, PeerManager& peerman, int signOffset,
        const std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher>& pend, bool ban)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);
    /** Run `work` on a batch taken from the queue; on a local history read error (CoinbaseChainlockReadError) put
     *  what `pend` still holds back into the queue, then pass the error on. */
    void RequeueOnHistoryReadError(
        std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher>& pend,
        const std::function<void()>& work) EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    //! The worker's pause after a local history read error, before it retries the batch.
    static constexpr std::chrono::seconds HISTORY_READ_RETRY_DELAY{5};
    /** Take in a verified lock: store it if its transaction is known, else let it wait for the transaction. */
    LockOutcome ProcessInstantSendLock(NodeId from, PeerManager& peerman, const uint256& hash, const CInstantSendLockPtr& islock)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);
    /** Store a verified lock whose transaction is in the mempool or in a block and, once the rules are in force, pin
     *  an ordinary transaction that is in the mempool: under one hold of the mempool's lock. */
    void StoreLockForTx(const uint256& hash, const CInstantSendLock& islock, const CTransaction& tx, const CBlockIndex* pindexMined);
    /** The block of the active chain an unspent output of the transaction was created in, or nullptr: none of its
     *  outputs is unspent there. */
    [[nodiscard]] const CBlockIndex* FindUnspentInChain(const CTransaction& tx) const EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    /** The block of the active chain the transaction index has the transaction in, for one the coins no longer show
     *  (every output spent). With nullptr, whether that answer is final: the index had read every block up to the tip.
     *  A node without the index has nothing more to ask (a masternode has one). */
    [[nodiscard]] std::pair<const CBlockIndex*, bool> FindIndexedInChain(const uint256& txid) const LOCKS_EXCLUDED(::cs_main);
    /** Whether the mempool holds a transaction that a stored lock builds on this one, directly or further down: such a
     *  transaction can only be there while this one is in the mempool or in the active chain. */
    [[nodiscard]] bool HasLockedDescendantInMempool(const uint256& txid) const;
    /** Queue the lock that waits for this transaction, to be checked again and stored; returns it, if there is one.
     *  The lock leaves the no-tx queue with that, as it always did, and is marked as on its way (m_requeued_txids). */
    std::optional<std::pair<uint256, NoTxLockQueue::Entry>> RequeueWaitingLock(const uint256& txid) EXCLUSIVE_LOCKS_REQUIRED(cs_pendingLocks);
    /** Mark a verified lock as on its way (m_requeued_txids). */
    void MarkOnItsWay(const uint256& txid, const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(cs_pendingLocks);
    /** The lock with this hash is on its way no more (m_requeued_txids): it was processed, or refused for good. A lock
     *  queued to be processed again meanwhile keeps its mark: the run that takes it next owns the mark. */
    void ForgetRequeued(const uint256& txid, const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    void ForgetRequeuedLocked(const uint256& txid, const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(cs_pendingLocks);
    /** The tracked transaction with this txid (NonLockedTxInfo::tx), if the tracking has it */
    [[nodiscard]] CTransactionRef TrackedTx(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(!cs_nonLocked);
    /** Whether the tracking has the transaction as one seen in a block of the active chain */
    [[nodiscard]] bool TrackedInChain(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(!cs_nonLocked);
    void AskPeersForTx(PeerManager& peerman, const uint256& txid);
    /** An ordinary transaction with a lock: stored, waiting for it, or on its way between the two */
    [[nodiscard]] bool HoldsLock(const CTransaction& tx) const EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    /** The worker's look at the mempool's pins, once the rules are in force: entries that became ones a lock keeps
     *  are pinned (the mempool names them; all are looked at when InstantSend has been switched on again), and every
     *  PIN_REVIEW_INTERVAL the pins that have lost their reason are dropped. */
    void ReviewMempoolPins() EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);

    void AddNonLockedTx(const CTransactionRef& tx, const CBlockIndex* pindexMined)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_nonLocked, !cs_pendingLocks);
    /** Stop tracking a transaction that is not locked. With keepMined, one that is mined stays tracked:
     *  a later conflicting lock has to find its block. */
    void RemoveNonLockedTx(const uint256& txid, bool retryChildren, bool keepMined = false)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_nonLocked, !cs_pendingRetry);
    void RemoveConflictedTx(const CTransaction& tx)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_inputReqests, !cs_nonLocked, !cs_pendingRetry);
    void TruncateRecoveredSigsForInputs(const CInstantSendLock& islock)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_inputReqests);

    /** Remove the mempool's transactions that spend an input of the lock otherwise, and ask the peers for the locked
     *  one if any was removed; returns whether it asked. */
    bool RemoveMempoolConflictsForLock(PeerManager& peerman, const uint256& hash, const CInstantSendLock& islock)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_inputReqests, !cs_nonLocked, !cs_pendingRetry);
    /** A block is connected first, and its notice comes later, from another thread (BlockConnected): what the block holds is not known here before.
     *  Called once a lock is stored or waits, and before the look for the blocks that conflict with it (ResolveBlockConflicts): lets the notices of the
     *  blocks that are connected by now come first. A block that is connected later is checked against the stored lock then. */
    void WaitForNotices();
    std::atomic<const CBlockIndex*> m_notified_tip{nullptr}; //!< the block that the notices have got to; none before the first one
    const CBlockIndex* m_waited_in_vain{nullptr};            //!< the worker's only: a tip whose notices did not come in time
    std::chrono::milliseconds m_notice_wait{5000};           //!< how long it waits at most; other values are for the tests
    /** Returns whether the lock is refused for good: a transaction it conflicts with is in a ChainLocked block. */
    [[nodiscard]] bool ResolveBlockConflicts(const uint256& islockHash, const CInstantSendLock& islock)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);
    /** The worker's retry of the transactions that waited for the lock of a parent. Only one the node has is offered
     *  again: one in its mempool, or in a block of the active chain (the tracking learns that block, if it did not
     *  know it: from the coins, or from the transaction index where blocks have spent every output). The retry of one
     *  that is in neither ends; while the index has not read up to the tip, it waits for the next round. */
    void ProcessPendingRetryLockTxs()
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);

    void WorkThreadMain(PeerManager& peerman)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);

    void HandleFullyConfirmedBlock(const CBlockIndex* pindex)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_inputReqests, !cs_nonLocked, !cs_pendingRetry);

public:
    bool IsLocked(const uint256& txHash) const;
    bool IsWaitingForTx(const uint256& txHash) const EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    /** Whether the rules of Consensus::Params::nInstantSendLockedMempoolHeight are in force: the tip has been at that
     *  height minus one, or above, since the node started. Until then the node treats locked transactions, their
     *  locks and the transactions it locks as it did before these rules. */
    bool KeepsLockedTxs() const;
    /** The node names the active chain's tip as each block is connected (ConnectTip), in the initial block download
     *  too, and once the chain is loaded, before the mempool is (init). With the first tip that puts the rules in
     *  force, the locked transactions the mempool already holds are pinned. */
    void SetTipHeight(int height) EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    /** Whether a lock keeps this transaction in the mempool: the rules are in force, and it is an ordinary
     *  transaction with a lock (HoldsLock). The mempool adds its own conditions (CTxMemPool::HoldsInstantSendLock). */
    bool KeepsInMempool(const CTransaction& tx) const EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    /** Whether this node has seen an InstantSend quorum commit to an ordinary transaction: a lock for it
     *  (HoldsLock), or a recovered signature that locks one of its inputs to it. */
    bool HasInstantSendEvidence(const CTransaction& tx) const EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    CInstantSendLockPtr GetConflictingLock(const CTransaction& tx) const;

    [[nodiscard]] MessageProcessingResult HandleNewRecoveredSig(const CRecoveredSig& recoveredSig) override
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks);

    PeerMsgRet ProcessMessage(const CNode& pfrom, PeerManager& peerman, std::string_view msg_type, CDataStream& vRecv);

    void TransactionAddedToMempool(PeerManager& peerman, const CTransactionRef& tx)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);
    /** A transaction left the mempool other than in a block (reason says why), or one a peer sent was not accepted
     *  (no reason). */
    void TransactionRemovedFromMempool(const CTransactionRef& tx, std::optional<MemPoolRemovalReason> reason = std::nullopt)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingRetry);
    void BlockConnected(const std::shared_ptr<const CBlock>& pblock, const CBlockIndex* pindex)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_creating, !cs_inputReqests, !cs_nonLocked, !cs_pendingLocks, !cs_pendingRetry);
    void BlockDisconnected(const std::shared_ptr<const CBlock>& pblock, const CBlockIndex* pindexDisconnected);

    bool AlreadyHave(const CInv& inv) const EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    bool GetInstantSendLockByHash(const uint256& hash, CInstantSendLock& ret) const
        EXCLUSIVE_LOCKS_REQUIRED(!cs_pendingLocks);
    CInstantSendLockPtr GetInstantSendLockByTxid(const uint256& txid) const;

    void NotifyChainLock(const CBlockIndex* pindexChainLock)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_inputReqests, !cs_nonLocked, !cs_pendingRetry);
    void UpdatedBlockTip(const CBlockIndex* pindexNew)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_inputReqests, !cs_nonLocked, !cs_pendingRetry);

    void RemoveConflictingLock(const uint256& islockHash, const CInstantSendLock& islock);

    size_t GetInstantSendLockCount() const;

    bool IsInstantSendEnabled() const;
    /**
     * If true, MN should sign all transactions, if false, MN should not sign
     * transactions in mempool, but should sign txes included in a block. This
     * allows ChainLocks to continue even while this spork is disabled.
     */
    bool IsInstantSendMempoolSigningEnabled() const;
    bool RejectConflictingBlocks() const;
};
} // namespace llmq

#endif // BITCOIN_LLMQ_INSTANTSEND_H
