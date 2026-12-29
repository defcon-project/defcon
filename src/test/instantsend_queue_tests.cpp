// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <arith_uint256.h>
#include <bls/bls.h>
#include <chainparams.h>
#include <coins.h>
#include <dbwrapper.h>
#include <evo/cbtx.h>
#include <index/txindex.h>
#include <key_io.h>
#include <llmq/chainlocks.h>
#include <llmq/context.h>
#include <llmq/instantsend.h>
#include <llmq/signing.h>
#include <masternode/sync.h>
#include <net.h>
#include <net_processing.h>
#include <netfulfilledman.h>
#include <policy/policy.h>
#include <policy/settings.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/standard.h>
#include <shutdown.h>
#include <spork.h>
#include <test/util/index.h>
#include <test/util/llmq_chainlocks.h>
#include <test/util/net.h>
#include <test/util/setup_common.h>
#include <txmempool.h>
#include <util/system.h>
#include <util/time.h>
#include <util/translation.h>
#include <validation.h>
#include <validationinterface.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/test/unit_test.hpp>

namespace llmq {
// Access the post-BLS verification seam without constructing a signing quorum.
struct InstantSendQueueTest {
    static CInstantSendLockPtr MakeLock(uint64_t id)
    {
        auto lock = std::make_shared<CInstantSendLock>();
        lock->txid = ArithToUint256(arith_uint256{id});
        lock->inputs.emplace_back(lock->txid, 0);
        lock->cycleHash = Params().GenesisBlock().GetHash();
        return lock;
    }

    //! A lock with as many inputs as a lock may carry (MAX_INPUTS), each its own
    static CInstantSendLockPtr MakeLargestLock(uint64_t id)
    {
        auto lock = MakeLock(id);
        lock->inputs.clear();
        for (uint32_t n{0}; n < CInstantSendLock::MAX_INPUTS; ++n) {
            lock->inputs.emplace_back(lock->txid, n);
        }
        return lock;
    }

    static void Seed(CInstantSendManager& manager, bool no_tx, size_t count)
    {
        LOCK(manager.cs_pendingLocks);
        for (size_t i = 0; i < count; ++i) {
            auto lock = MakeLock(i + 1);
            if (no_tx) {
                BOOST_REQUIRE(manager.pendingNoTxInstantSendLocks.Add(lock->txid, std::make_pair(NodeId{1}, lock),
                                                                      GetTime<std::chrono::seconds>()) ==
                              NoTxLockQueue::AddResult::ADDED);
            } else {
                manager.AddPendingLock(lock->txid, std::make_pair(NodeId{1}, lock));
            }
        }
    }

    static void Retry(CInstantSendManager& manager, const CTransactionRef& tx)
    {
        manager.AddNonLockedTx(tx, nullptr);
    }

    static bool HasPending(const CInstantSendManager& manager, const uint256& hash)
    {
        LOCK(manager.cs_pendingLocks);
        return manager.pendingInstantSendLocks.count(hash) != 0;
    }

    static size_t Size(const CInstantSendManager& manager, bool no_tx)
    {
        LOCK(manager.cs_pendingLocks);
        return no_tx ? manager.pendingNoTxInstantSendLocks.Size() : manager.pendingInstantSendLocks.size();
    }

    static PeerMsgRet Receive(CInstantSendManager& manager, const CNode& peer, PeerManager& peerman,
                              const CInstantSendLockPtr& lock)
    {
        return manager.ProcessMessageInstantSendLock(peer, peerman, lock);
    }

    static uint256 RecoverOwn(CInstantSendManager& manager, const CInstantSendLockPtr& lock)
    {
        const auto id = lock->GetRequestId();
        BOOST_REQUIRE(manager.RecordCreatingLock(id, CInstantSendLock{*lock}, manager.GetLLMQType(), lock->cycleHash));
        const CRecoveredSig recovered{manager.GetLLMQType(), lock->cycleHash, id, lock->txid, lock->sig};
        manager.HandleNewInstantSendLockRecoveredSig(recovered);
        {
            LOCK(manager.cs_creating);
            BOOST_CHECK_EQUAL(manager.creatingInstantSendLocks.count(id), 0U);
            BOOST_CHECK_EQUAL(manager.txToCreatingInstantSendLocks.count(lock->txid), 0U);
        }
        return SerializeHash(*lock);
    }

    static void SeedDuplicate(CInstantSendManager& manager, const CTransactionRef& tx)
    {
        auto lock = MakeLock(2001);
        lock->txid = tx->GetHash();
        const auto hash = SerializeHash(*lock);
        LOCK(manager.cs_pendingLocks);
        manager.AddPendingLock(hash, std::make_pair(NodeId{1}, lock));
        manager.pendingNoTxInstantSendLocks.Add(hash, std::make_pair(NodeId{1}, lock), GetTime<std::chrono::seconds>());
    }

    static void Verified(CInstantSendManager& manager, PeerManager& peerman, const CInstantSendLockPtr& lock)
    {
        manager.ProcessInstantSendLock(NodeId{1}, peerman, SerializeHash(*lock), lock);
    }

    static bool IsNonLocked(const CInstantSendManager& manager, const uint256& txid)
    {
        LOCK(manager.cs_nonLocked);
        return manager.nonLockedTxs.count(txid) != 0;
    }

    static bool HasNoTx(const CInstantSendManager& manager, const uint256& hash)
    {
        LOCK(manager.cs_pendingLocks);
        return manager.pendingNoTxInstantSendLocks.Contains(hash);
    }

    using Batch = std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher>;

    //! Take the whole received queue as one batch, as the worker takes up to 32 locks.
    static Batch Take(CInstantSendManager& manager)
    {
        LOCK(manager.cs_pendingLocks);
        Batch pend;
        pend.swap(manager.pendingInstantSendLocks);
        manager.m_pending_locks_bytes = 0;
        return pend;
    }

    //! The bytes the received queue counts, the count of one lock, and the limits
    static size_t Bytes(const CInstantSendManager& manager) { return WITH_LOCK(manager.cs_pendingLocks, return manager.m_pending_locks_bytes); }
    static size_t LockBytes(const CInstantSendLock& lock) { return CInstantSendManager::PendingLockBytes(lock); }
    static constexpr size_t MaxBytes() { return CInstantSendManager::MAX_PENDING_INSTANTSEND_LOCKS_BYTES; }
    static constexpr size_t MaxLocks() { return CInstantSendManager::MAX_PENDING_INSTANTSEND_LOCKS; }

    static void RunBatch(CInstantSendManager& manager, Batch& pend, const std::function<void()>& work)
    {
        manager.RequeueOnHistoryReadError(pend, work);
    }

    //! Run locks from one source through the batch verification (the current active set, no penalty), as the worker does.
    //! `first`, if given, receives the hash of the lock the batch visits first.
    static std::unordered_set<uint256, StaticSaltedHasher> VerifyBatch(CInstantSendManager& manager, PeerManager& peerman,
                                                                       const std::vector<CInstantSendLockPtr>& locks,
                                                                       uint256* first = nullptr, int sign_offset = 0,
                                                                       bool ban = false)
    {
        std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher> pend;
        for (const auto& lock : locks) {
            pend.emplace(SerializeHash(*lock), std::make_pair(NodeId{1}, lock));
        }
        if (first != nullptr) *first = pend.begin()->first;
        const auto llmq_params = Params().GetLLMQ(manager.GetLLMQType());
        BOOST_REQUIRE(llmq_params);
        return manager.ProcessPendingInstantSendLocks(*llmq_params, peerman, sign_offset, pend, ban);
    }

    //! The DKG interval of the InstantSend profile: the second pass's signOffset.
    static int DkgInterval(const CInstantSendManager& manager)
    {
        const auto llmq_params = Params().GetLLMQ(manager.GetLLMQType());
        BOOST_REQUIRE(llmq_params);
        return llmq_params->dkgInterval;
    }

    //! Queue a lock from peer 1 in the received queue, as ProcessMessageInstantSendLock does.
    static void Queue(CInstantSendManager& manager, const CInstantSendLockPtr& lock)
    {
        LOCK(manager.cs_pendingLocks);
        manager.AddPendingLock(SerializeHash(*lock), std::make_pair(NodeId{1}, lock));
    }

    //! One step of the worker: take a batch from the received queue and verify and process it.
    static bool WorkerStep(CInstantSendManager& manager, PeerManager& peerman)
    {
        return manager.ProcessPendingInstantSendLocks(peerman);
    }

    //! Store a recovered sig for the lock's request id and txid. The signing manager stores only verified ones
    //! (ProcessRecoveredSig is called after verification); here it is written directly.
    static void CoverWithRecoveredSig(const CInstantSendManager& manager, CSigningManager& sigman, PeerManager& peerman,
                                      const CInstantSendLockPtr& lock)
    {
        const auto llmq_type = manager.GetLLMQType();
        sigman.ProcessRecoveredSig(std::make_shared<const CRecoveredSig>(llmq_type, lock->cycleHash, lock->GetRequestId(),
                                                                         lock->txid, lock->sig),
                                   peerman);
        BOOST_REQUIRE(sigman.HasRecoveredSig(llmq_type, lock->GetRequestId(), lock->txid));
    }

    static void Store(CInstantSendManager& manager, const CInstantSendLock& islock)
    {
        manager.db.WriteNewInstantSendLock(::SerializeHash(islock), islock);
    }

    //! Take in a lock past the quorum check, as Verified() does, and say what became of it.
    static CInstantSendManager::LockOutcome Process(CInstantSendManager& manager, PeerManager& peerman, const CInstantSendLockPtr& lock)
    {
        return manager.ProcessInstantSendLock(NodeId{1}, peerman, SerializeHash(*lock), lock);
    }

    //! A lock that waits for its transaction is given up, as the queue's sweep gives up an old one.
    static void DropWaiting(CInstantSendManager& manager, const uint256& hash)
    {
        LOCK(manager.cs_pendingLocks);
        const auto lock{manager.pendingNoTxInstantSendLocks.Get(hash)};
        BOOST_REQUIRE(lock != nullptr);
        BOOST_REQUIRE(manager.pendingNoTxInstantSendLocks.TakeByTxid(lock->txid));
    }

    //! Whether a lock for the transaction has left the no-tx queue for its checks and is not processed yet.
    static bool OnItsWay(const CInstantSendManager& manager, const uint256& txid)
    {
        LOCK(manager.cs_pendingLocks);
        return manager.m_requeued_txids.count(txid) != 0;
    }

    //! The locks confirmed up to this height are archived, as a ChainLock at it archives them; how many there were.
    static size_t ConfirmUpTo(CInstantSendManager& manager, int height) { return manager.db.RemoveConfirmedInstantSendLocks(height).size(); }

    static void SetAfterLookupHook(CInstantSendManager& manager, std::function<void()> hook) { manager.m_after_lookup_hook_for_test = std::move(hook); }
    static void SetAskPeersHook(CInstantSendManager& manager, std::function<void(const uint256&)> hook) { manager.m_ask_peers_hook_for_test = std::move(hook); }

    static void Track(CInstantSendManager& manager, const CTransactionRef& tx, const CBlockIndex* pindex) { manager.AddNonLockedTx(tx, pindex); }
    static void Untrack(CInstantSendManager& manager, const uint256& txid, bool keep_mined) { manager.RemoveNonLockedTx(txid, false, keep_mined); }
    //! The transaction the tracking holds under this txid, if it has one (a child that came first leaves none)
    static CTransactionRef Tracked(const CInstantSendManager& manager, const uint256& txid) { return manager.TrackedTx(txid); }
    //! Whether the tracking has the transaction as one seen in a block
    static bool IsMined(const CInstantSendManager& manager, const uint256& txid)
    {
        LOCK(manager.cs_nonLocked);
        const auto it = manager.nonLockedTxs.find(txid);
        return it != manager.nonLockedTxs.end() && it->second.pindexMined != nullptr;
    }
    static void AddPendingRetry(CInstantSendManager& manager, const uint256& txid) { WITH_LOCK(manager.cs_pendingRetry, manager.pendingRetryTxs.insert(txid)); }
    static bool PendingRetry(const CInstantSendManager& manager, const uint256& txid)
    {
        return WITH_LOCK(manager.cs_pendingRetry, return manager.pendingRetryTxs.count(txid) > 0);
    }

    static std::optional<uint256> OutpointOwner(const CInstantSendManager& manager, const COutPoint& outpoint)
    {
        LOCK(manager.cs_nonLocked);
        const auto it = manager.nonLockedTxsByOutpoints.find(outpoint);
        if (it == manager.nonLockedTxsByOutpoints.end()) return std::nullopt;
        return it->second;
    }

    static size_t Children(const CInstantSendManager& manager, const uint256& txid)
    {
        LOCK(manager.cs_nonLocked);
        const auto it = manager.nonLockedTxs.find(txid);
        return it == manager.nonLockedTxs.end() ? 0 : it->second.children.size();
    }

    //! A recovered signature that locks an input to a transaction, written as CoverWithRecoveredSig() writes one.
    static void CoverInput(const CInstantSendManager& manager, CSigningManager& sigman, PeerManager& peerman,
                           const COutPoint& outpoint, const uint256& txid)
    {
        const auto llmq_type = manager.GetLLMQType();
        const uint256 id{::SerializeHash(std::make_pair(std::string_view{"inlock"}, outpoint))};
        sigman.ProcessRecoveredSig(std::make_shared<const CRecoveredSig>(llmq_type, Params().GenesisBlock().GetHash(), id, txid,
                                                                         CBLSLazySignature{}),
                                   peerman);
        BOOST_REQUIRE(sigman.HasRecoveredSig(llmq_type, id, txid));
    }

    //! What ProcessTx decides for a transaction before it signs: whether it leaves it out for the mempool's sake.
    static bool LeavesOut(CInstantSendManager& manager, const CTransaction& tx) { return manager.LeavesOutForMempool(tx, /*whole=*/true); }
    //! The same question where a signature for one of its inputs asks it (HandleNewInputLockRecoveredSig)
    static bool LeavesOutForInputSig(CInstantSendManager& manager, const CTransaction& tx) { return manager.LeavesOutForMempool(tx, /*whole=*/false); }
    //! The worker's look at the mempool's pins, as it makes it in each of its rounds.
    static void ReviewPins(CInstantSendManager& manager) { manager.ReviewMempoolPins(); }

    static void SetReadHook(CInstantSendManager& manager, std::function<void(std::string_view)> hook) { manager.db.m_read_hook_for_test = std::move(hook); }
    //! A stored lock goes as a block or a ChainLock that conflicts with it takes it.
    static void RemoveLock(CInstantSendManager& manager, const CInstantSendLock& islock) { manager.RemoveConflictingLock(::SerializeHash(islock), islock); }
    static CInstantSendLockPtr StoredLock(const CInstantSendManager& manager, const uint256& hash) { return manager.db.GetInstantSendLockByHash(hash, /*use_cache=*/false); }
    //! The lock is confirmed: archived, as RemoveConfirmedInstantSendLocks archives it (its caches stay).
    static void Archive(CInstantSendManager& manager, const uint256& hash, int height)
    {
        manager.db.WriteInstantSendLockMined(hash, height);
        manager.db.RemoveConfirmedInstantSendLocks(height);
    }
    //! A transaction arrived for a lock that waits: the lock is queued for its checks (AddNonLockedTx does this).
    static void Requeue(CInstantSendManager& manager, const uint256& txid) { WITH_LOCK(manager.cs_pendingLocks, manager.RequeueWaitingLock(txid)); }
    static void ProcessTx(CInstantSendManager& manager, const CTransaction& tx, bool retroactive)
    {
        manager.ProcessTx(tx, retroactive, Params().GetConsensus());
    }
    static void SetMasternode(CInstantSendManager& manager, bool on) { manager.m_is_masternode = on; }
    static void SetRemovalHook(CInstantSendManager& manager, std::function<void()> hook) { manager.m_removal_hook_for_test = std::move(hook); }
    static void SetLeftOutHook(CInstantSendManager& manager, std::function<void(const uint256&)> hook) { manager.m_left_out_hook_for_test = std::move(hook); }
    static void SetReofferHook(CInstantSendManager& manager, std::function<void(const uint256&)> hook) { manager.m_reoffer_hook_for_test = std::move(hook); }
    //! One re-offer step of the worker (ReofferLeftOutTxs): how many transactions it offered again
    static size_t Reoffer(CInstantSendManager& manager) { return manager.ReofferLeftOutTxs(); }
    static constexpr size_t MaxReofferBatch() { return CInstantSendManager::MAX_REOFFER_BATCH; }
    //! How long the worker waits for the notices of the connected blocks (WaitForNotices)
    static void SetNoticeWait(CInstantSendManager& manager, std::chrono::milliseconds wait) { manager.m_notice_wait = wait; }
    //! One retry step of the worker (ProcessPendingRetryLockTxs)
    static void RetryPending(CInstantSendManager& manager) { manager.ProcessPendingRetryLockTxs(); }
    //! Whether the lock manager has recorded the request id of an input, as it does when it takes part in the signing
    //! (TrySignInputLocks)
    static bool InputRequested(const CInstantSendManager& manager, const COutPoint& outpoint)
    {
        LOCK(manager.cs_inputReqests);
        return manager.inputRequestIds.count(::SerializeHash(std::make_pair(std::string_view{"inlock"}, outpoint))) != 0;
    }
    //! A recovered signature that locks an input to a transaction, as the signing manager hands it to the lock manager
    //! once it has verified and stored it (CRecoveredSigsListener)
    static void HearInputSig(CInstantSendManager& manager, const COutPoint& outpoint, const uint256& txid)
    {
        const uint256 id{::SerializeHash(std::make_pair(std::string_view{"inlock"}, outpoint))};
        (void)manager.HandleNewRecoveredSig(CRecoveredSig{manager.GetLLMQType(), Params().GenesisBlock().GetHash(), id, txid, CBLSLazySignature{}});
    }
    //! The signing record of an input's request id: when it was written last, and when its transaction was seen leaving
    //! the mempool (0: not seen), in seconds; nullopt if there is none. With the transaction that wrote it last.
    static std::optional<std::pair<int64_t, int64_t>> InputRecord(const CInstantSendManager& manager, const COutPoint& outpoint,
                                                                  uint256* txid = nullptr)
    {
        LOCK(manager.cs_inputReqests);
        const auto it{manager.inputRequestIds.find(::SerializeHash(std::make_pair(std::string_view{"inlock"}, outpoint)))};
        if (it == manager.inputRequestIds.end()) return std::nullopt;
        if (txid != nullptr) *txid = it->second.txid;
        return std::make_pair(it->second.times.written.count(), it->second.times.left.count());
    }
    //! A lock being created for the transaction, written as TrySignInstantSendLock writes it once every input is
    //! signed (there is no quorum to sign with in these tests: the quorum asked is the one the lock names, which is
    //! not active unless SetQuorumActiveHook says so); whether it was new
    static bool RecordCreating(CInstantSendManager& manager, const CInstantSendLockPtr& lock)
    {
        return manager.RecordCreatingLock(lock->GetRequestId(), CInstantSendLock{*lock}, manager.GetLLMQType(), lock->cycleHash);
    }
    //! The quorum RecordCreating names for the lock, with its profile
    static std::pair<Consensus::LLMQType, uint256> QuorumOf(const CInstantSendManager& manager, const CInstantSendLockPtr& lock)
    {
        return {manager.GetLLMQType(), lock->cycleHash};
    }
    //! Which quorums count as active for the sweep of the signing records, in place of the quorum manager's answer
    static void SetQuorumActiveHook(CInstantSendManager& manager, std::function<bool(Consensus::LLMQType, const uint256&)> hook)
    {
        manager.m_quorum_active_hook_for_test = std::move(hook);
    }
    //! The block of the active chain an unspent output of the transaction is in, as the coins show it
    static const CBlockIndex* UnspentInChain(const CInstantSendManager& manager, const CTransaction& tx)
    {
        return WITH_LOCK(::cs_main, return manager.FindUnspentInChain(tx));
    }
    //! The record of the lock being created for the transaction, as for InputRecord; it is in both maps or in neither
    static std::optional<std::pair<int64_t, int64_t>> CreatingRecord(const CInstantSendManager& manager, const uint256& txid)
    {
        LOCK(manager.cs_creating);
        const auto by_txid{manager.txToCreatingInstantSendLocks.find(txid)};
        const auto it{by_txid == manager.txToCreatingInstantSendLocks.end() ? manager.creatingInstantSendLocks.end() :
                                                                              manager.creatingInstantSendLocks.find(by_txid->second)};
        const bool any_of_it{std::any_of(manager.creatingInstantSendLocks.begin(), manager.creatingInstantSendLocks.end(),
                                         [&](const auto& entry) { return entry.second.islock.txid == txid; })};
        BOOST_CHECK_EQUAL(any_of_it, it != manager.creatingInstantSendLocks.end());
        BOOST_CHECK_EQUAL(by_txid != manager.txToCreatingInstantSendLocks.end(), it != manager.creatingInstantSendLocks.end());
        if (it == manager.creatingInstantSendLocks.end()) return std::nullopt;
        BOOST_CHECK(it->second.islock.txid == txid);
        return std::make_pair(it->second.times.written.count(), it->second.times.left.count());
    }
    //! Whether the index of the locks being created names the transaction
    static bool CreatingIndexed(const CInstantSendManager& manager, const uint256& txid)
    {
        return WITH_LOCK(manager.cs_creating, return manager.txToCreatingInstantSendLocks.count(txid) != 0);
    }
    //! Signing records written at `written`, of transactions that are not in the mempool: `inputs` request ids of
    //! inputs and `locks` locks being created; how many of each there are after
    static std::pair<size_t, size_t> FillRecords(CInstantSendManager& manager, size_t inputs, size_t locks, int64_t written)
    {
        const CInstantSendManager::SigningTimes times{std::chrono::seconds{written}, std::chrono::seconds{0}};
        {
            LOCK(manager.cs_inputReqests);
            for (size_t i{0}; i < inputs; ++i) {
                const uint256 n{ArithToUint256(arith_uint256{i + 1})};
                manager.inputRequestIds.emplace(n, CInstantSendManager::InputRequest{n, times});
            }
        }
        {
            LOCK(manager.cs_creating);
            for (size_t i{0}; i < locks; ++i) {
                const auto lock{MakeLock(inputs + i + 1)};
                const auto id{lock->GetRequestId()};
                if (manager.creatingInstantSendLocks.try_emplace(id, CInstantSendManager::CreatingLock{*lock, times}).second) {
                    manager.txToCreatingInstantSendLocks.emplace(lock->txid, id);
                }
            }
        }
        return RecordCounts(manager);
    }
    static std::pair<size_t, size_t> RecordCounts(const CInstantSendManager& manager)
    {
        const size_t inputs{WITH_LOCK(manager.cs_inputReqests, return manager.inputRequestIds.size())};
        LOCK(manager.cs_creating);
        BOOST_CHECK_EQUAL(manager.creatingInstantSendLocks.size(), manager.txToCreatingInstantSendLocks.size());
        return {inputs, manager.creatingInstantSendLocks.size()};
    }
    //! The recovered signature of a lock reaches the lock manager, as the signing manager hands it on
    static void HearLockSig(CInstantSendManager& manager, const CInstantSendLockPtr& lock)
    {
        (void)manager.HandleNewRecoveredSig(CRecoveredSig{manager.GetLLMQType(), lock->cycleHash, lock->GetRequestId(), lock->txid, lock->sig});
    }
    //! The signing manager keeps this node's vote for an input, as it does once the node gave its share for it
    static void Vote(const CInstantSendManager& manager, CSigningManager& sigman, const COutPoint& outpoint, const uint256& txid)
    {
        const uint256 id{::SerializeHash(std::make_pair(std::string_view{"inlock"}, outpoint))};
        sigman.db.WriteVoteForId(manager.GetLLMQType(), id, txid);
        uint256 voted;
        BOOST_REQUIRE(sigman.GetVoteForId(manager.GetLLMQType(), id, voted));
        BOOST_REQUIRE(voted == txid);
    }
    //! One sweep of the signing records, as the worker makes it each round; whether it looked at them
    static bool Sweep(CInstantSendManager& manager) { return manager.ExpireSigningRecords(); }
    static constexpr int64_t Grace() { return CInstantSendManager::SIGNING_RECORD_GRACE.count(); }
    static constexpr int64_t SweepInterval() { return CInstantSendManager::SIGNING_RECORD_SWEEP.count(); }
    static void SetSweepHook(CInstantSendManager& manager, std::function<void()> hook) { manager.m_sweep_hook_for_test = std::move(hook); }
    //! A transaction that conflicts with a lock leaves the lock manager's records (RemoveConflictedTx)
    static void RemoveConflicted(CInstantSendManager& manager, const CTransaction& tx) { manager.RemoveConflictedTx(tx); }
    //! The index record that names the lock of a transaction, written so that it cannot be decoded. The txid cache has
    //! no entry for a transaction that was never looked up.
    static void CorruptTxidIndex(CInstantSendManager& manager, const uint256& txid)
    {
        LOCK(manager.db.cs_db);
        BOOST_REQUIRE(manager.db.db->Write(std::make_tuple(std::string_view{"is_tx"}, txid), uint8_t{1}));
    }
};
void StoreInstantSendLockForTest(CInstantSendManager& manager, const CInstantSendLock& islock);
// For the CoinJoin relay tests (coinjoin_dstx_relay_tests.cpp): a lock the node holds, as if it had been verified.
void StoreInstantSendLockForTest(CInstantSendManager& manager, const CInstantSendLock& islock)
{
    InstantSendQueueTest::Store(manager, islock);
}
} // namespace llmq

namespace {
//! The GETDATA messages a peer has been sent for an inv (as governance_request_tests counts them)
size_t CountGetData(CNode& peer, const CInv& expected)
{
    LOCK(peer.cs_vSend);
    size_t count{0};
    for (const auto& msg : peer.vSendMsg) {
        if (msg.m_type != NetMsgType::GETDATA) continue;
        CDataStream stream{msg.data, SER_NETWORK, PROTOCOL_VERSION};
        std::vector<CInv> invs;
        stream >> invs;
        count += std::count_if(invs.begin(), invs.end(), [&](const CInv& inv) {
            return inv.type == expected.type && inv.hash == expected.hash;
        });
    }
    return count;
}

//! Without the least chain work mainnet asks for, the genesis block is enough of a chain to leave the initial block
//! download, once the clock is near its time
struct NoMinimumWorkSetup : public TestingSetup {
    NoMinimumWorkSetup() : TestingSetup{CBaseChainParams::MAIN, {"-minimumchainwork=0"}} {}
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(instantsend_queue_tests, TestingSetup)

BOOST_AUTO_TEST_CASE(received_queue_exact_and_over_limit)
{
    auto& manager = *m_node.llmq_ctx->isman;
    llmq::InstantSendQueueTest::Seed(manager, false, 1023);
    CNode peer{1, nullptr, CAddress{CService{}, NODE_NONE}, 0, 0, CAddress{}, std::string{},
               ConnectionType::INBOUND, false};
    BOOST_CHECK(llmq::InstantSendQueueTest::Receive(manager, peer, *m_node.peerman,
                                                   llmq::InstantSendQueueTest::MakeLock(2001)));
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, false), 1024U);
    BOOST_CHECK(llmq::InstantSendQueueTest::Receive(manager, peer, *m_node.peerman,
                                                   llmq::InstantSendQueueTest::MakeLock(2002)));
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, false), 1024U);
}

BOOST_AUTO_TEST_CASE(verified_no_tx_queue_exact_and_over_limit)
{
    auto& manager = *m_node.llmq_ctx->isman;
    llmq::InstantSendQueueTest::Seed(manager, true, 1023);
    llmq::InstantSendQueueTest::Verified(manager, *m_node.peerman, llmq::InstantSendQueueTest::MakeLock(2001));
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, true), 1024U);
    llmq::InstantSendQueueTest::Verified(manager, *m_node.peerman, llmq::InstantSendQueueTest::MakeLock(2002));
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, true), 1024U);
}

// A lock the full no-tx queue drops is kept nowhere, so nothing may act on it as if the node held it.
// The transaction here was mined without a lock: it is in the non-locked set but not in the mempool,
// so its lock takes the no-tx path. Acting on the dropped lock removed it from that set (and relayed
// the lock, dropped its inputs' recovered sigs and resolved block conflicts as if it were known).
BOOST_AUTO_TEST_CASE(dropped_no_tx_lock_has_no_side_effects)
{
    auto& manager = *m_node.llmq_ctx->isman;
    llmq::InstantSendQueueTest::Seed(manager, true, 1024);
    CMutableTransaction mutable_tx;
    mutable_tx.vin.emplace_back(COutPoint{uint256::ONE, 1});
    mutable_tx.vout.emplace_back(1, CScript{});
    const auto tx = MakeTransactionRef(mutable_tx);
    llmq::InstantSendQueueTest::Retry(manager, tx);
    BOOST_REQUIRE(llmq::InstantSendQueueTest::IsNonLocked(manager, tx->GetHash()));

    auto lock = llmq::InstantSendQueueTest::MakeLock(2001);
    lock->txid = tx->GetHash();
    const auto hash = SerializeHash(*lock);
    llmq::InstantSendQueueTest::Verified(manager, *m_node.peerman, lock);

    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, true), 1024U);
    BOOST_CHECK(!llmq::InstantSendQueueTest::HasNoTx(manager, hash));
    BOOST_CHECK(llmq::InstantSendQueueTest::IsNonLocked(manager, tx->GetHash()));
    // Not known, so a later announcement can bring it again.
    BOOST_CHECK(!manager.AlreadyHave(CInv(MSG_ISDLOCK, hash)));
}

BOOST_AUTO_TEST_CASE(verified_lock_moves_to_full_received_queue)
{
    auto& manager = *m_node.llmq_ctx->isman;
    llmq::InstantSendQueueTest::Seed(manager, false, 1024);
    CMutableTransaction mutable_tx;
    mutable_tx.vin.emplace_back(COutPoint{uint256::ONE, 0});
    mutable_tx.vout.emplace_back(1, CScript{});
    const auto tx = MakeTransactionRef(mutable_tx);
    auto lock = llmq::InstantSendQueueTest::MakeLock(2001);
    lock->txid = tx->GetHash();
    llmq::InstantSendQueueTest::Verified(manager, *m_node.peerman, lock);
    BOOST_REQUIRE_EQUAL(llmq::InstantSendQueueTest::Size(manager, true), 1U);
    llmq::InstantSendQueueTest::Retry(manager, tx);
    // Queued past the limit: nothing is pushed out to make room (a pushed-out entry could be verified too).
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, false), 1025U);
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, true), 0U);
    BOOST_CHECK(llmq::InstantSendQueueTest::HasPending(manager, SerializeHash(*lock)));
}

// A recovered signature has already been verified. Retain the node's own lock even when peer-supplied pending
// verifications fill the queue, and let no later verified lock push it out: before, each one made room by dropping
// an arbitrary entry, which could be the lock queued just before it, kept nowhere else.
BOOST_AUTO_TEST_CASE(verified_locks_are_kept_at_capacity)
{
    auto& manager = *m_node.llmq_ctx->isman;
    llmq::InstantSendQueueTest::Seed(manager, false, 1024);
    const size_t before{llmq::InstantSendQueueTest::Bytes(manager)};
    const auto own_lock = llmq::InstantSendQueueTest::MakeLock(2001);
    const auto own = llmq::InstantSendQueueTest::RecoverOwn(manager, own_lock);
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, false), 1025U);
    BOOST_CHECK(llmq::InstantSendQueueTest::HasPending(manager, own));
    // counted once (the queue is past its count limit here, not past its byte limit)
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Bytes(manager), before + llmq::InstantSendQueueTest::LockBytes(*own_lock));

    // A second verified lock: one leaving the no-tx queue when its transaction arrives.
    CMutableTransaction mutable_tx;
    mutable_tx.vin.emplace_back(COutPoint{uint256::ONE, 2});
    mutable_tx.vout.emplace_back(1, CScript{});
    const auto tx = MakeTransactionRef(mutable_tx);
    auto moved = llmq::InstantSendQueueTest::MakeLock(2002);
    moved->txid = tx->GetHash();
    llmq::InstantSendQueueTest::Verified(manager, *m_node.peerman, moved);
    llmq::InstantSendQueueTest::Retry(manager, tx);
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, false), 1026U);
    BOOST_CHECK(llmq::InstantSendQueueTest::HasPending(manager, own));
    BOOST_CHECK(llmq::InstantSendQueueTest::HasPending(manager, SerializeHash(*moved)));
}

// Re-encountering a lock already in both maps must not evict a different
// pending verification when the no-tx entry moves back for processing.
BOOST_AUTO_TEST_CASE(duplicate_verified_lock_preserves_full_received_queue)
{
    auto& manager = *m_node.llmq_ctx->isman;
    CMutableTransaction mutable_tx;
    mutable_tx.vin.emplace_back(COutPoint{uint256::ONE, 0});
    mutable_tx.vout.emplace_back(1, CScript{});
    const auto tx = MakeTransactionRef(mutable_tx);
    llmq::InstantSendQueueTest::SeedDuplicate(manager, tx);
    llmq::InstantSendQueueTest::Seed(manager, false, 1023);
    llmq::InstantSendQueueTest::Retry(manager, tx);
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, false), 1024U);
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, true), 0U);
    // the lock back from the no-tx queue is in the received queue already, and is not counted again
    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Bytes(manager),
                      1024U * llmq::InstantSendQueueTest::LockBytes(*llmq::InstantSendQueueTest::MakeLock(1)));
}

// A lock the batch never hands to the verifier must not be processed. Their transactions are unknown here, so a
// processed lock would wait in the no-tx queue.
BOOST_AUTO_TEST_CASE(unverified_locks_are_not_processed)
{
    auto& manager = *m_node.llmq_ctx->isman;
    const bool legacy{bls::bls_legacy_scheme.load()};

    // An unreadable signature: the default object is invalid, as all-zero bytes off the wire are.
    const auto unreadable = llmq::InstantSendQueueTest::MakeLock(3001);
    BOOST_REQUIRE(!unreadable->sig.Get().IsValid());
    const auto unreadable_hash = SerializeHash(*unreadable);
    BOOST_CHECK(llmq::InstantSendQueueTest::VerifyBatch(manager, *m_node.peerman, {unreadable}).empty());
    BOOST_CHECK(!llmq::InstantSendQueueTest::HasNoTx(manager, unreadable_hash));
    BOOST_CHECK(!llmq::InstantSendQueueTest::HasPending(manager, unreadable_hash));

    // A readable signature naming a cycle block this node does not have.
    CBLSSecretKey sk;
    sk.MakeNewKey();
    const auto unknown_cycle = llmq::InstantSendQueueTest::MakeLock(3002);
    unknown_cycle->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
    unknown_cycle->cycleHash = uint256::ONE;
    BOOST_REQUIRE(unknown_cycle->sig.Get().IsValid());
    const auto unknown_cycle_hash = SerializeHash(*unknown_cycle);
    BOOST_CHECK(llmq::InstantSendQueueTest::VerifyBatch(manager, *m_node.peerman, {unknown_cycle}).empty());
    BOOST_CHECK(!llmq::InstantSendQueueTest::HasNoTx(manager, unknown_cycle_hash));
    BOOST_CHECK(!llmq::InstantSendQueueTest::HasPending(manager, unknown_cycle_hash));

    // Both kinds from one source in one batch: neither is processed, whichever comes first.
    const auto pair_unreadable = llmq::InstantSendQueueTest::MakeLock(3003);
    const auto pair_unknown_cycle = llmq::InstantSendQueueTest::MakeLock(3004);
    pair_unknown_cycle->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
    pair_unknown_cycle->cycleHash = uint256::ONE;
    BOOST_CHECK(llmq::InstantSendQueueTest::VerifyBatch(manager, *m_node.peerman, {pair_unreadable, pair_unknown_cycle}).empty());
    BOOST_CHECK(!llmq::InstantSendQueueTest::HasNoTx(manager, SerializeHash(*pair_unreadable)));
    BOOST_CHECK(!llmq::InstantSendQueueTest::HasNoTx(manager, SerializeHash(*pair_unknown_cycle)));

    BOOST_CHECK_EQUAL(llmq::InstantSendQueueTest::Size(manager, true), 0U);
}

// A lock whose request id and txid an already verified recovered sig covers is processed without a second check.
// A masternode's own lock takes this path through the same batch, so dropping it here would lose that lock.
BOOST_AUTO_TEST_CASE(covered_lock_is_still_processed)
{
    auto& manager = *m_node.llmq_ctx->isman;
    const bool legacy{bls::bls_legacy_scheme.load()};
    CBLSSecretKey sk;
    sk.MakeNewKey();
    const auto lock = llmq::InstantSendQueueTest::MakeLock(3005);
    lock->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
    llmq::InstantSendQueueTest::CoverWithRecoveredSig(manager, *m_node.llmq_ctx->sigman, *m_node.peerman, lock);
    BOOST_CHECK(llmq::InstantSendQueueTest::VerifyBatch(manager, *m_node.peerman, {lock}).empty());
    BOOST_CHECK(llmq::InstantSendQueueTest::HasNoTx(manager, SerializeHash(*lock)));
}

// A lock verified before comes back from the no-tx queue under the peer it came from, so it can share a batch with an
// unreadable lock from that peer. It must still be processed, in either order; the unreadable one must not. With no
// quorum here, a covering recovered sig stands in for the earlier verification. The batch is a hash map, so the order
// it is visited in is not the order of insertion; both insertion orders are tried, on fresh pairs, until the batch
// has been seen visiting each kind first.
BOOST_AUTO_TEST_CASE(checked_lock_survives_bad_lock_from_same_source)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    const bool legacy{bls::bls_legacy_scheme.load()};
    CBLSSecretKey sk;
    sk.MakeNewKey();
    bool seen_good_first{false};
    bool seen_bad_first{false};
    for (uint64_t i = 0; i < 64 && !(seen_good_first && seen_bad_first); ++i) {
        const auto good = InstantSendQueueTest::MakeLock(4000 + 2 * i);
        good->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
        InstantSendQueueTest::CoverWithRecoveredSig(manager, *m_node.llmq_ctx->sigman, *m_node.peerman, good);
        const auto bad = InstantSendQueueTest::MakeLock(4001 + 2 * i);
        const std::vector<llmq::CInstantSendLockPtr> locks = (i % 2 == 0) ? std::vector{good, bad} : std::vector{bad, good};
        uint256 first;
        BOOST_CHECK(InstantSendQueueTest::VerifyBatch(manager, *m_node.peerman, locks, &first).empty());
        (first == SerializeHash(*good) ? seen_good_first : seen_bad_first) = true;
        BOOST_CHECK(InstantSendQueueTest::HasNoTx(manager, SerializeHash(*good)));
        BOOST_CHECK(!InstantSendQueueTest::HasNoTx(manager, SerializeHash(*bad)));
    }
    BOOST_CHECK(seen_good_first);
    BOOST_CHECK(seen_bad_first);
}

// The worker's own step takes the batch from the received queue and processes only the checked lock of it.
BOOST_AUTO_TEST_CASE(worker_step_processes_only_checked_locks)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    const bool legacy{bls::bls_legacy_scheme.load()};
    CBLSSecretKey sk;
    sk.MakeNewKey();
    const auto good = InstantSendQueueTest::MakeLock(5001);
    good->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
    InstantSendQueueTest::CoverWithRecoveredSig(manager, *m_node.llmq_ctx->sigman, *m_node.peerman, good);
    const auto unreadable = InstantSendQueueTest::MakeLock(5002);
    const auto unknown_cycle = InstantSendQueueTest::MakeLock(5003);
    unknown_cycle->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
    unknown_cycle->cycleHash = uint256::ONE;
    for (const auto& lock : {good, unreadable, unknown_cycle}) {
        InstantSendQueueTest::Queue(manager, lock);
    }
    BOOST_REQUIRE_EQUAL(InstantSendQueueTest::Size(manager, false), 3U);

    BOOST_CHECK(!InstantSendQueueTest::WorkerStep(manager, *m_node.peerman));
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), 0U);
    BOOST_CHECK(InstantSendQueueTest::HasNoTx(manager, SerializeHash(*good)));
    BOOST_CHECK(!InstantSendQueueTest::HasNoTx(manager, SerializeHash(*unreadable)));
    BOOST_CHECK(!InstantSendQueueTest::HasNoTx(manager, SerializeHash(*unknown_cycle)));
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, true), 1U);
}

// A local history read error while a batch is verified must not lose the batch: what is left of it goes back to
// the queue for the next run, and the error still reaches the worker.
BOOST_AUTO_TEST_CASE(batch_returns_to_queue_on_history_read_error)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    InstantSendQueueTest::Seed(manager, false, 3);

    // The error before anything is handled: the whole batch goes back.
    auto pend = InstantSendQueueTest::Take(manager);
    BOOST_REQUIRE_EQUAL(pend.size(), 3U);
    BOOST_REQUIRE_EQUAL(InstantSendQueueTest::Size(manager, false), 0U);
    BOOST_CHECK_THROW(InstantSendQueueTest::RunBatch(manager, pend, [] { throw CoinbaseChainlockReadError("test"); }),
                      CoinbaseChainlockReadError);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), 3U);

    // The error on the older quorum set, after the batch shrank to the locks left for it: only those go back.
    pend = InstantSendQueueTest::Take(manager);
    BOOST_REQUIRE_EQUAL(pend.size(), 3U);
    const auto handled = pend.begin()->first;
    BOOST_CHECK_THROW(InstantSendQueueTest::RunBatch(manager, pend, [&] {
                          pend.erase(handled);
                          throw CoinbaseChainlockReadError("test");
                      }),
                      CoinbaseChainlockReadError);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), 2U);
    BOOST_CHECK(!InstantSendQueueTest::HasPending(manager, handled));

    // The next run takes them; without an error nothing goes back.
    pend = InstantSendQueueTest::Take(manager);
    BOOST_CHECK_EQUAL(pend.size(), 2U);
    InstantSendQueueTest::RunBatch(manager, pend, [] {});
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), 0U);
}

// A lock with no quorum to verify against (here: the genesis cycle, with no quorum on this chain) is dropped alone.
// Before, the batch returned at it and lost every lock of the batch, the checked ones too, whichever came first.
BOOST_AUTO_TEST_CASE(batch_survives_lock_without_quorum)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    const bool legacy{bls::bls_legacy_scheme.load()};
    CBLSSecretKey sk;
    sk.MakeNewKey();
    bool seen_good_first{false};
    bool seen_bad_first{false};
    for (uint64_t i = 0; i < 64 && !(seen_good_first && seen_bad_first); ++i) {
        const auto good = InstantSendQueueTest::MakeLock(6000 + 2 * i);
        good->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
        InstantSendQueueTest::CoverWithRecoveredSig(manager, *m_node.llmq_ctx->sigman, *m_node.peerman, good);
        const auto no_quorum = InstantSendQueueTest::MakeLock(6001 + 2 * i);
        no_quorum->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
        const std::vector<llmq::CInstantSendLockPtr> locks = (i % 2 == 0) ? std::vector{good, no_quorum} : std::vector{no_quorum, good};
        uint256 first;
        BOOST_CHECK(InstantSendQueueTest::VerifyBatch(manager, *m_node.peerman, locks, &first).empty());
        (first == SerializeHash(*good) ? seen_good_first : seen_bad_first) = true;
        BOOST_CHECK(InstantSendQueueTest::HasNoTx(manager, SerializeHash(*good)));
        BOOST_CHECK(!InstantSendQueueTest::HasNoTx(manager, SerializeHash(*no_quorum)));
    }
    BOOST_CHECK(seen_good_first);
    BOOST_CHECK(seen_bad_first);
}

// Neither pass scores the source of a lock with no quorum, the one that scores (ban) included: the second pass selects
// with another signOffset and can miss a quorum the first one found. An unreadable lock on the same pass is scored, so
// the score is seen to move.
BOOST_AUTO_TEST_CASE(missing_quorum_is_not_scored)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    const bool legacy{bls::bls_legacy_scheme.load()};
    const int dkg_interval{InstantSendQueueTest::DkgInterval(manager)};
    CNode peer{1, nullptr, CAddress{CService{}, NODE_NONE}, 0, 0, CAddress{}, std::string{},
               ConnectionType::INBOUND, false};
    m_node.peerman->InitializeNode(peer, NODE_NETWORK);
    const auto score = [&] {
        CNodeStateStats stats;
        BOOST_REQUIRE(m_node.peerman->GetNodeStateStats(peer.GetId(), stats));
        return stats.m_misbehavior_score;
    };
    CBLSSecretKey sk;
    sk.MakeNewKey();
    const auto no_quorum = InstantSendQueueTest::MakeLock(6101);
    no_quorum->sig.Set(sk.Sign(uint256::ONE, legacy), legacy);
    for (const int sign_offset : {0, dkg_interval}) {
        BOOST_CHECK(InstantSendQueueTest::VerifyBatch(manager, *m_node.peerman, {no_quorum}, nullptr, sign_offset, /*ban=*/true).empty());
        BOOST_CHECK_EQUAL(score(), 0);
    }
    BOOST_CHECK(!InstantSendQueueTest::HasNoTx(manager, SerializeHash(*no_quorum)));
    BOOST_CHECK(InstantSendQueueTest::VerifyBatch(manager, *m_node.peerman, {InstantSendQueueTest::MakeLock(6102)}, nullptr,
                                                  dkg_interval, /*ban=*/true).empty());
    BOOST_CHECK_EQUAL(score(), 20);
    m_node.peerman->FinalizeNode(peer);
}

// One lock may carry as many inputs as fit in a block (MAX_INPUTS, about 1.8 MB), so 1024 of them could hold close to
// 2 GB: the received queue takes peers' locks only up to MAX_PENDING_INSTANTSEND_LOCKS_BYTES as well. A lock that does
// not fit is dropped without a penalty, and a smaller one still fits. A batch put back after a history read error, and a
// lock back from the no-tx queue, count again; the locks the worker takes no longer count.
BOOST_AUTO_TEST_CASE(received_queue_is_bounded_in_bytes)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    CNode peer{1, nullptr, CAddress{CService{}, NODE_NONE}, 0, 0, CAddress{}, std::string{},
               ConnectionType::INBOUND, false};
    const auto largest = [](uint64_t id) { return InstantSendQueueTest::MakeLargestLock(id); };
    // The limit and the count, checked apart from the code's own formula: 16 MiB, and each input as one outpoint
    BOOST_CHECK_EQUAL(InstantSendQueueTest::MaxBytes(), 16U * 1024 * 1024);
    const size_t each{InstantSendQueueTest::LockBytes(*largest(7000))};
    BOOST_CHECK_EQUAL(each - InstantSendQueueTest::LockBytes(*InstantSendQueueTest::MakeLock(7000)),
                      (llmq::CInstantSendLock::MAX_INPUTS - 1) * size_t{36});
    const size_t fit{InstantSendQueueTest::MaxBytes() / each};
    BOOST_REQUIRE(fit > 0 && fit < InstantSendQueueTest::MaxLocks());
    for (size_t i{0}; i < fit; ++i) {
        BOOST_CHECK(InstantSendQueueTest::Receive(manager, peer, *m_node.peerman, largest(7001 + i)));
    }
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), fit);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Bytes(manager), fit * each);

    // One more does not fit: dropped, without a penalty; a lock of one input still fits in what is left.
    const auto over = largest(7001 + fit);
    BOOST_CHECK(InstantSendQueueTest::Receive(manager, peer, *m_node.peerman, over));
    BOOST_CHECK(!InstantSendQueueTest::HasPending(manager, SerializeHash(*over)));
    const auto small = InstantSendQueueTest::MakeLock(7900);
    BOOST_CHECK(InstantSendQueueTest::Receive(manager, peer, *m_node.peerman, small));
    BOOST_CHECK(InstantSendQueueTest::HasPending(manager, SerializeHash(*small)));
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), fit + 1);
    const size_t full{fit * each + InstantSendQueueTest::LockBytes(*small)};
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Bytes(manager), full);

    // A batch put back after a history read error counts again.
    auto pend = InstantSendQueueTest::Take(manager);
    BOOST_REQUIRE_EQUAL(InstantSendQueueTest::Bytes(manager), 0U);
    BOOST_CHECK_THROW(InstantSendQueueTest::RunBatch(manager, pend, [] { throw CoinbaseChainlockReadError("test"); }),
                      CoinbaseChainlockReadError);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), fit + 1);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Bytes(manager), full);

    // The locks the worker takes no longer count: the largest lock fits again.
    while (InstantSendQueueTest::WorkerStep(manager, *m_node.peerman)) {}
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), 0U);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Bytes(manager), 0U);
    BOOST_CHECK(InstantSendQueueTest::Receive(manager, peer, *m_node.peerman, over));
    BOOST_CHECK(InstantSendQueueTest::HasPending(manager, SerializeHash(*over)));

    // A verified lock back from the no-tx queue counts.
    InstantSendQueueTest::Seed(manager, true, 1);
    const auto waiting = InstantSendQueueTest::MakeLock(1);
    InstantSendQueueTest::Requeue(manager, waiting->txid);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), 2U);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Bytes(manager), each + InstantSendQueueTest::LockBytes(*waiting));
}

// A lock the full queue drops is not marked as received for every peer: the next peer that announces it is asked for
// it once the queue has room and the interval after the first request has passed. Before, the request was erased for
// every peer before the queue was looked at, and with that mark no later announcement led to a GETDATA.
BOOST_FIXTURE_TEST_CASE(lock_dropped_by_full_queue_is_requested_again, NoMinimumWorkSetup)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    // Announcements are followed only out of the initial block download: the clock is set shortly after the tip.
    const auto now = std::chrono::seconds{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Tip()->GetBlockTime())} + 60s;
    SetMockTime(now);
    BOOST_REQUIRE(!m_node.chainman->ActiveChainstate().IsInitialBlockDownload());
    LOCK(NetEventsInterface::g_msgproc_mutex);
    CNode filler{1, nullptr, CAddress{CService{}, NODE_NONE}, 0, 0, CAddress{}, std::string{},
                 ConnectionType::INBOUND, false};
    auto sender{MakeTestPeer(41)};
    auto next{MakeTestPeer(42)};
    m_node.peerman->InitializeNode(*sender, NODE_NETWORK);
    m_node.peerman->InitializeNode(*next, NODE_NETWORK);
    const size_t fit{InstantSendQueueTest::MaxBytes() / InstantSendQueueTest::LockBytes(*InstantSendQueueTest::MakeLargestLock(9000))};
    for (size_t i{0}; i < fit; ++i) {
        BOOST_CHECK(InstantSendQueueTest::Receive(manager, filler, *m_node.peerman, InstantSendQueueTest::MakeLargestLock(9001 + i)));
    }
    BOOST_REQUIRE_EQUAL(InstantSendQueueTest::Size(manager, false), fit);

    const auto lock = InstantSendQueueTest::MakeLargestLock(9001 + fit);
    const CInv inv{MSG_ISDLOCK, SerializeHash(*lock)};
    AnnounceInv(*m_node.peerman, *sender, inv);
    m_node.peerman->SendMessages(sender.get());
    BOOST_REQUIRE_EQUAL(CountGetData(*sender, inv), 1U);
    BOOST_CHECK(InstantSendQueueTest::Receive(manager, *sender, *m_node.peerman, lock));
    BOOST_REQUIRE(!InstantSendQueueTest::HasPending(manager, inv.hash));
    // The sender has answered: nothing of its request is left to consume.
    const bool request_left{WITH_LOCK(::cs_main, return m_node.peerman->ConsumeObjectRequest(sender->GetId(), inv))};
    BOOST_CHECK(!request_left);

    // The queue has room again; another peer announces the lock and is asked for it, 10 s after the first request.
    (void)InstantSendQueueTest::Take(manager);
    AnnounceInv(*m_node.peerman, *next, inv);
    m_node.peerman->SendMessages(next.get());
    BOOST_CHECK_EQUAL(CountGetData(*next, inv), 0U);
    SetMockTime(now + 11s);
    m_node.peerman->SendMessages(next.get());
    BOOST_CHECK_EQUAL(CountGetData(*next, inv), 1U);

    m_node.peerman->FinalizeNode(*sender);
    m_node.peerman->FinalizeNode(*next);
}

// A lock with more inputs than any transaction can have is invalid, but an honest v23.0.0 node can relay one it could
// not read: it is dropped without a penalty (before: 100 points), and not queued.
BOOST_AUTO_TEST_CASE(oversized_lock_is_dropped_without_penalty)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    CNode peer{1, nullptr, CAddress{CService{}, NODE_NONE}, 0, 0, CAddress{}, std::string{},
               ConnectionType::INBOUND, false};
    auto lock = InstantSendQueueTest::MakeLock(6201);
    lock->inputs.resize(llmq::CInstantSendLock::MAX_INPUTS + 1, lock->inputs.front());
    BOOST_CHECK(InstantSendQueueTest::Receive(manager, peer, *m_node.peerman, lock));
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, false), 0U);
}

// Variants of one lock for one transaction (other bytes, so another hash; a covering recovered sig passes each without
// a check of its own signature) take one place in the no-tx queue, not one each: they cannot fill it.
BOOST_AUTO_TEST_CASE(no_tx_queue_keeps_one_lock_per_txid)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    const auto first = InstantSendQueueTest::MakeLock(6301);
    auto variant = std::make_shared<llmq::CInstantSendLock>(*first);
    variant->cycleHash = uint256::ONE;
    BOOST_REQUIRE(SerializeHash(*first) != SerializeHash(*variant));
    InstantSendQueueTest::Verified(manager, *m_node.peerman, first);
    InstantSendQueueTest::Verified(manager, *m_node.peerman, variant);
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, true), 1U);
    BOOST_CHECK(InstantSendQueueTest::HasNoTx(manager, SerializeHash(*first)));
    BOOST_CHECK(!InstantSendQueueTest::HasNoTx(manager, SerializeHash(*variant)));
    // Kept nowhere, so a later announcement can bring it again.
    BOOST_CHECK(!manager.AlreadyHave(CInv(MSG_ISDLOCK, SerializeHash(*variant))));
}

// A lock whose transaction never comes makes room after an hour: the sweep of a later Add drops it, so the queue
// cannot stay full for good. While it is full a new lock is refused and no live one is pushed out.
BOOST_AUTO_TEST_CASE(no_tx_queue_expires_after_an_hour)
{
    using llmq::InstantSendQueueTest;
    auto& manager = *m_node.llmq_ctx->isman;
    const int64_t start{GetTime<std::chrono::seconds>().count()};
    SetMockTime(start);
    InstantSendQueueTest::Seed(manager, true, 1024);
    const auto early = InstantSendQueueTest::MakeLock(6401);
    SetMockTime(start + 60 * 60 - 1);
    InstantSendQueueTest::Verified(manager, *m_node.peerman, early);
    BOOST_CHECK(!InstantSendQueueTest::HasNoTx(manager, SerializeHash(*early)));
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, true), 1024U);
    const auto late = InstantSendQueueTest::MakeLock(6402);
    SetMockTime(start + 60 * 60);
    InstantSendQueueTest::Verified(manager, *m_node.peerman, late);
    BOOST_CHECK(InstantSendQueueTest::HasNoTx(manager, SerializeHash(*late)));
    BOOST_CHECK_EQUAL(InstantSendQueueTest::Size(manager, true), 1U);
    SetMockTime(0);
}

// The queue type alone, small: one lock per txid, a full queue refuses, an expired lock makes room.
BOOST_AUTO_TEST_CASE(no_tx_lock_queue_bounds)
{
    using llmq::NoTxLockQueue;
    using namespace std::chrono_literals;
    NoTxLockQueue queue{2, 10s};
    const auto entry = [](uint64_t id) { return std::make_pair(NodeId{1}, llmq::InstantSendQueueTest::MakeLock(id)); };
    const auto hash = [](const NoTxLockQueue::Entry& e) { return SerializeHash(*e.second); };
    const auto a = entry(1);
    const auto b = entry(2);
    const auto c = entry(3);
    BOOST_CHECK(queue.Add(hash(a), a, 0s) == NoTxLockQueue::AddResult::ADDED);
    BOOST_CHECK(queue.Add(hash(b), b, 1s) == NoTxLockQueue::AddResult::ADDED);
    BOOST_CHECK(queue.Add(hash(c), c, 2s) == NoTxLockQueue::AddResult::FULL);
    auto a2 = entry(1);
    a2.second->cycleHash = uint256::ONE;
    BOOST_REQUIRE(hash(a2) != hash(a));
    BOOST_CHECK(queue.Add(hash(a2), a2, 2s) == NoTxLockQueue::AddResult::HAVE_TXID);
    BOOST_CHECK_EQUAL(queue.Size(), 2U);
    BOOST_REQUIRE(queue.FindTxid(a.second->txid) != nullptr);
    BOOST_CHECK(*queue.FindTxid(a.second->txid) == hash(a));
    const auto taken = queue.TakeByTxid(a.second->txid);
    BOOST_REQUIRE(taken);
    BOOST_CHECK(taken->first == hash(a));
    BOOST_CHECK(!queue.TakeByTxid(a.second->txid));
    BOOST_CHECK(queue.FindTxid(a.second->txid) == nullptr);
    BOOST_CHECK(queue.Add(hash(c), c, 3s) == NoTxLockQueue::AddResult::ADDED);
    BOOST_CHECK(queue.Get(hash(c)) == c.second);
    // b (added at 1s) expires at 11s, c (added at 3s) at 13s.
    BOOST_CHECK(queue.Add(hash(a), a, 11s) == NoTxLockQueue::AddResult::ADDED);
    BOOST_CHECK(!queue.Contains(hash(b)));
    BOOST_CHECK(queue.FindTxid(b.second->txid) == nullptr);
    BOOST_CHECK(queue.Contains(hash(c)));
    BOOST_CHECK_EQUAL(queue.Size(), 2U);
}

BOOST_AUTO_TEST_SUITE_END()

// Locked transactions and the mempool. A chain with coins to spend and InstantSend switched on; the locks are real
// ones in the manager's queue and database, put there past the quorum check (InstantSendQueueTest::Process). The
// notifications the node would deliver are called directly, but for the removals from the mempool: those the mempool
// queues itself, with the reason it gives them, and DeliverRemovals() hands them to the lock manager as
// CDSNotificationInterface does (which is not registered here).
struct LockedMempoolSetup : TestChain100Setup {
    struct RemovalRecorder final : CValidationInterface {
        Mutex mutex;
        std::vector<std::pair<CTransactionRef, MemPoolRemovalReason>> removed GUARDED_BY(mutex);

    protected:
        void TransactionRemovedFromMempool(const CTransactionRef& tx, MemPoolRemovalReason reason, uint64_t) override
        {
            LOCK(mutex);
            removed.emplace_back(tx, reason);
        }
    };

    using Fixture = llmq::InstantSendQueueTest;
    using LockStep = llmq::CInstantSendManager::LockStep;

    llmq::CInstantSendManager& manager{*m_node.llmq_ctx->isman};
    PeerManager& peerman{*m_node.peerman};
    CTxMemPool& pool{*m_node.mempool};
    const CScript pay_to{GetScriptForRawPubKey(coinbaseKey.GetPubKey())};
    size_t next_coinbase{0};
    int64_t mock_time{GetTime<std::chrono::seconds>().count()};
    CKey spork_key;
    CBLSSecretKey bls_key;
    RemovalRecorder recorder;
    Mutex left_out_mutex;
    //! The transactions the lock manager has left out for the mempool's sake, in their order
    std::vector<uint256> left_out GUARDED_BY(left_out_mutex);
    //! The transactions the worker has offered again (ReofferLeftOutTxs), in their order
    std::vector<uint256> reoffered GUARDED_BY(left_out_mutex);
    //! Called with each transaction the worker offers again, before its decision
    std::function<void(const uint256&)> on_reoffer;

    explicit LockedMempoolSetup(const std::vector<const char*>& extra_args = {}) : TestChain100Setup{extra_args}
    {
        // More mature coinbases to spend: one for each transaction of a test
        mineBlocks(30);
        // Mining moves the clock a second on with each block: the fixture's clock starts where that left it, so that
        // it never runs behind a time the mempool has already seen
        mock_time = GetTime<std::chrono::seconds>().count();
        bls_key.MakeNewKey();
        spork_key.MakeNewKey(false);
        auto& sporkman{*m_node.sporkman};
        BOOST_REQUIRE(sporkman.SetSporkAddress(EncodeDestination(PKHash(spork_key.GetPubKey()))));
        BOOST_REQUIRE(sporkman.SetMinSporkKeys(1));
        BOOST_REQUIRE(sporkman.SetPrivKey(EncodeSecret(spork_key)));
        SetMockTime(mock_time);
        SetInstantSend(true);
        // Last, once nothing above can fail: a constructor that fails does not run the destructor that unregisters
        RegisterValidationInterface(&recorder);
        Fixture::SetLeftOutHook(manager, [this](const uint256& txid) { WITH_LOCK(left_out_mutex, left_out.push_back(txid)); });
        Fixture::SetReofferHook(manager, [this](const uint256& txid) {
            WITH_LOCK(left_out_mutex, reoffered.push_back(txid));
            if (on_reoffer) on_reoffer(txid);
        });
    }
    ~LockedMempoolSetup()
    {
        // No notification that is still queued may reach the recorder once it is gone
        UnregisterValidationInterface(&recorder);
        SyncWithValidationInterfaceQueue();
        Fixture::SetAfterLookupHook(manager, {});
        Fixture::SetAskPeersHook(manager, {});
        Fixture::SetReadHook(manager, {});
        Fixture::SetRemovalHook(manager, {});
        Fixture::SetLeftOutHook(manager, {});
        Fixture::SetReofferHook(manager, {});
        Fixture::SetSweepHook(manager, {});
        Fixture::SetQuorumActiveHook(manager, {});
        SetMockTime(0);
    }

    //! The lock manager hears of the removals the mempool has made since the last call, in their order.
    void DeliverRemovals()
    {
        SyncWithValidationInterfaceQueue();
        decltype(recorder.removed) removed;
        WITH_LOCK(recorder.mutex, removed.swap(recorder.removed));
        for (const auto& [tx, reason] : removed) {
            manager.TransactionRemovedFromMempool(tx, reason);
        }
    }

    std::vector<uint256> LeftOut() { return WITH_LOCK(left_out_mutex, return left_out); }
    std::vector<uint256> Reoffered() { return WITH_LOCK(left_out_mutex, return reoffered); }

    //! Whether no thread holds the mempool's lock: another thread can take it (this one may hold it, recursively).
    bool MempoolLockFree()
    {
        bool free{false};
        std::thread{[&] {
            TRY_LOCK(pool.cs, lock);
            free = static_cast<bool>(lock);
        }}.join();
        return free;
    }

    //! Whether the mempool keeps the transaction marked as one the lock manager left out (MarkLockLeftOut).
    bool Marked(const CTransactionRef& tx)
    {
        LOCK(pool.cs);
        const auto it{pool.mapTx.find(tx->GetHash())};
        return it != pool.mapTx.end() && it->GetLockLeftOutLevel() >= 0;
    }

    //! The feerate asked for a lock at its highest, 1024 times the minimum, for as long as it lives (the steps scaled
    //! down to nothing: a transaction of these tests pays far less); the steps of a node after.
    struct FeeHigh {
        CTxMemPool& m_pool;
        explicit FeeHigh(CTxMemPool& pool) : m_pool{pool} { m_pool.SetLockFeeSteps(0, 0); }
        ~FeeHigh() { m_pool.SetLockFeeSteps(MEMPOOL_LOCK_FEE_START_BYTES, MEMPOOL_LOCK_FEE_STEP_BYTES); }
        FeeHigh(const FeeHigh&) = delete;
        FeeHigh& operator=(const FeeHigh&) = delete;
    };

    void SetInstantSend(bool on)
    {
        // Zero switches a spork on, a time far ahead switches it off. A later signing time replaces the value.
        Advance(1);
        BOOST_REQUIRE(m_node.sporkman->UpdateSpork(peerman, SPORK_2_INSTANTSEND_ENABLED, on ? 0 : 4070908800LL));
        BOOST_REQUIRE_EQUAL(manager.IsInstantSendEnabled(), on);
    }

    //! InstantSend stays on; its signing for the mempool goes off (a value other than zero that has passed) or on.
    void SetMempoolSigning(bool on)
    {
        Advance(1);
        BOOST_REQUIRE(m_node.sporkman->UpdateSpork(peerman, SPORK_2_INSTANTSEND_ENABLED, on ? 0 : 1));
        BOOST_REQUIRE(manager.IsInstantSendEnabled());
        BOOST_REQUIRE_EQUAL(manager.IsInstantSendMempoolSigningEnabled(), on);
    }

    void Advance(int64_t seconds)
    {
        mock_time += seconds;
        SetMockTime(mock_time);
    }

    //! The clock moves on, then the worker sweeps the signing records: it has to look at them (a sweep was due)
    void SweepAfter(int64_t seconds)
    {
        Advance(seconds);
        BOOST_CHECK(Fixture::Sweep(manager));
    }

    //! The node counts as synced from here on: it acts on the notices of transactions and blocks, and with block
    //! filtering on it would refuse a block that conflicts with a lock (the filtering is off in these tests).
    void SyncNode()
    {
        BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
        m_node.mn_sync->SwitchToNextAsset();
        BOOST_REQUIRE(m_node.mn_sync->IsBlockchainSynced());
    }

    //! A transaction spending the next unspent coinbase, to `outputs` equal outputs; not submitted.
    CTransactionRef MakeTx(CAmount fee = 10000, int outputs = 1)
    {
        const auto& coinbase{m_coinbase_txns.at(next_coinbase)};
        return Spend(coinbase, 0, static_cast<int>(++next_coinbase), fee, outputs);
    }
    //! A transaction spending an output of an unconfirmed `parent`.
    CTransactionRef MakeChild(const CTransactionRef& parent, int vout = 0, CAmount fee = 10000) { return Spend(parent, vout, 0, fee, 1); }
    //! A transaction spending the next two unspent coinbases to one output; not submitted.
    CTransactionRef MakeTwoInputTx(CAmount fee = 10000)
    {
        CMutableTransaction mtx;
        FillableSigningProvider keystore;
        keystore.AddKey(coinbaseKey);
        std::map<COutPoint, Coin> coins;
        CAmount value{0};
        for (int i = 0; i < 2; ++i) {
            const auto& coinbase{m_coinbase_txns.at(next_coinbase)};
            const int height{static_cast<int>(++next_coinbase)};
            const COutPoint prevout{coinbase->GetHash(), 0};
            mtx.vin.emplace_back(prevout);
            CCoinsView view;
            CCoinsViewCache cache(&view);
            AddCoins(cache, *coinbase, height);
            Coin coin;
            BOOST_REQUIRE(cache.GetCoin(prevout, coin));
            coins.emplace(prevout, coin);
            value += coinbase->vout[0].nValue;
        }
        mtx.vout.emplace_back(value - fee, pay_to);
        std::map<int, bilingual_str> errors;
        BOOST_REQUIRE(SignTransaction(mtx, &keystore, coins, SIGHASH_ALL, errors));
        return MakeTransactionRef(mtx);
    }

    CTransactionRef Spend(const CTransactionRef& from, int vout, int height, CAmount fee, int outputs)
    {
        CMutableTransaction mtx;
        const COutPoint prevout{from->GetHash(), static_cast<uint32_t>(vout)};
        mtx.vin.emplace_back(prevout);
        for (int i = 0; i < outputs; ++i) {
            mtx.vout.emplace_back((from->vout.at(vout).nValue - fee) / outputs, pay_to);
        }
        FillableSigningProvider keystore;
        keystore.AddKey(coinbaseKey);
        CCoinsView view;
        CCoinsViewCache cache(&view);
        AddCoins(cache, *from, height);
        Coin coin;
        BOOST_REQUIRE(cache.GetCoin(prevout, coin));
        std::map<COutPoint, Coin> coins{{prevout, coin}};
        std::map<int, bilingual_str> errors;
        BOOST_REQUIRE(SignTransaction(mtx, &keystore, coins, SIGHASH_ALL, errors));
        return MakeTransactionRef(mtx);
    }

    MempoolAcceptResult Submit(const CTransactionRef& tx) { return WITH_LOCK(cs_main, return m_node.chainman->ProcessTransaction(tx)); }
    bool Accepts(const CTransactionRef& tx) { return Submit(tx).m_result_type == MempoolAcceptResult::ResultType::VALID; }
    std::string RejectReason(const CTransactionRef& tx)
    {
        const auto result{Submit(tx)};
        BOOST_REQUIRE(result.m_result_type == MempoolAcceptResult::ResultType::INVALID);
        return result.m_state.GetRejectReason();
    }

    //! A lock for the transaction with a signature that can be read. Nothing covers it: it is taken in past the batch
    //! check only (Fixture::Process).
    llmq::CInstantSendLockPtr BareLockFor(const CTransactionRef& tx)
    {
        auto lock = std::make_shared<llmq::CInstantSendLock>();
        lock->txid = tx->GetHash();
        for (const auto& in : tx->vin) lock->inputs.push_back(in.prevout);
        lock->cycleHash = Params().GenesisBlock().GetHash();
        const bool legacy{bls::bls_legacy_scheme.load()};
        lock->sig.Set(bls_key.Sign(uint256::ONE, legacy), legacy);
        return lock;
    }

    //! The same lock with a recovered signature that covers it: the batch check passes it without a quorum, as it
    //! passes a lock verified before. A recovered signature covers a set of inputs for one transaction: of two
    //! transactions that spend the same coin, only one can have such a lock.
    llmq::CInstantSendLockPtr LockFor(const CTransactionRef& tx)
    {
        const auto lock{BareLockFor(tx)};
        Fixture::CoverWithRecoveredSig(manager, *m_node.llmq_ctx->sigman, peerman, lock);
        return lock;
    }

    //! The lock stored for a transaction that is in the mempool.
    llmq::CInstantSendLockPtr AcceptLocked(const CTransactionRef& tx, bool covered = true)
    {
        BOOST_REQUIRE(Accepts(tx));
        const auto lock{covered ? LockFor(tx) : BareLockFor(tx)};
        BOOST_REQUIRE(Fixture::Process(manager, peerman, lock).step == LockStep::STORED);
        BOOST_REQUIRE(manager.IsLocked(tx->GetHash()));
        return lock;
    }

    //! Raise the mempool's own minimum feerate, as a full mempool does: a transaction paying a high fee is evicted.
    void RaiseMempoolMinFee()
    {
        const auto tx{MakeTx(/*fee=*/COIN)};
        BOOST_REQUIRE(Accepts(tx));
        Trim(0);
        BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    }

    //! The pause for as long as it lives: with a mempool of no size, any instantsendusage (a locked transaction pinned
    //! there) is more than half of it. However the case ends, the setting goes back to what it was before (a value
    //! forced there, or none, and then the command line's or the default counts again), so that neither the pause nor
    //! a failed check reaches the cases after it. The transactions that the disconnected blocks of these cases bring
    //! back to the mempool have no lock and are not pinned, and a mempool of no size would trim them away: a block is
    //! disconnected without the pause.
    struct PauseOn {
        std::optional<util::SettingsValue> m_forced_before;
        PauseOn()
        {
            gArgs.LockSettings([&](util::Settings& settings) {
                const auto it{settings.forced_settings.find("maxmempool")};
                if (it != settings.forced_settings.end()) m_forced_before = it->second;
            });
            gArgs.ForceSetArg("-maxmempool", "0");
        }
        ~PauseOn()
        {
            gArgs.LockSettings([&](util::Settings& settings) {
                if (m_forced_before) {
                    settings.forced_settings["maxmempool"] = *m_forced_before;
                } else {
                    settings.forced_settings.erase("maxmempool");
                }
            });
        }
        PauseOn(const PauseOn&) = delete;
        PauseOn& operator=(const PauseOn&) = delete;
    };

    //! A transaction index behind the tip. A masternode runs with the index (init), which follows the blocks on a
    //! thread of its own: for a while after a block it does not have the block's transactions yet, and has those of
    //! the blocks before. This one reads the chain up to the tip of the moment it is made and stops there: it hears of
    //! no later block. Swap() puts it in place of the fixture's own index, which waits aside and comes back, synced,
    //! however the case ends.
    class IndexBehind
    {
        std::unique_ptr<TxIndex> m_index{std::make_unique<TxIndex>(1 << 20, /*f_memory=*/true)};
        bool m_swapped{false};

    public:
        explicit IndexBehind(CChainState& chainstate)
        {
            BOOST_REQUIRE(m_index->Start(chainstate));
            IndexWaitSynced(*m_index);
            m_index->Interrupt();
            m_index->Stop();
        }
        void Swap()
        {
            std::swap(g_txindex, m_index);
            m_swapped = !m_swapped;
        }
        ~IndexBehind()
        {
            if (m_swapped) Swap();
            IndexWaitSynced(*g_txindex);
        }
        IndexBehind(const IndexBehind&) = delete;
        IndexBehind& operator=(const IndexBehind&) = delete;
    };

    uint64_t PinnedUsage() { return WITH_LOCK(pool.cs, return pool.GetPinnedUsage()); }
    void Trim(size_t limit)
    {
        LOCK2(cs_main, pool.cs);
        pool.TrimToSize(limit);
    }
    //! Make room, after the time in which TrimToSize() reviews the pins at most once has passed.
    void TrimWithReview(size_t limit)
    {
        Advance(11);
        Trim(limit);
    }
    //! Remove a transaction as the paths of the mempool other than TrimToSize() and Expire() do.
    void Remove(const CTransactionRef& tx, MemPoolRemovalReason reason)
    {
        WITH_LOCK(pool.cs, pool.removeRecursive(*tx, reason));
        DeliverRemovals();
    }
    //! Two transactions that spend the next unspent coinbase: the second pays more.
    std::pair<CTransactionRef, CTransactionRef> MakeConflictingPair()
    {
        const auto& coinbase{m_coinbase_txns.at(next_coinbase)};
        const int height{static_cast<int>(++next_coinbase)};
        auto first{Spend(coinbase, 0, height, 10000, 1)};
        auto second{Spend(coinbase, 0, height, 20000, 1)};
        BOOST_REQUIRE(first->vin[0].prevout == second->vin[0].prevout);
        BOOST_REQUIRE(first->GetHash() != second->GetHash());
        return {std::move(first), std::move(second)};
    }
};

// A plain suite whose cases name their fixture: a file holds one fixture suite, the one named after it
// (test/lint/lint-tests.py).
BOOST_AUTO_TEST_SUITE(instantsend_mempool_tests)

// The lock comes first: the transaction enters below the fee floor of a full mempool and is kept there, also while
// its lock is on its way from the queue of those that wait to the database.
BOOST_FIXTURE_TEST_CASE(lock_first_then_transaction, LockedMempoolSetup)
{
    RaiseMempoolMinFee();
    const auto tx{MakeTx()};
    // The control: without a lock the fee floor keeps the transaction out
    BOOST_CHECK_EQUAL(RejectReason(tx), "mempool min fee not met");

    uint256 asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked = txid; });
    const auto lock{LockFor(tx)};
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    BOOST_CHECK(outcome.step == LockStep::WAITING);
    BOOST_CHECK(outcome.asked_tx == tx->GetHash());
    BOOST_CHECK(asked == tx->GetHash());

    BOOST_REQUIRE(Accepts(tx));
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));

    // The transaction's arrival puts the lock up for its checks: it leaves the queue of those that wait, as it always
    // did, and until it is stored the review of the pins still finds a lock for the transaction
    Fixture::Requeue(manager, tx->GetHash());
    BOOST_CHECK(!Fixture::HasNoTx(manager, SerializeHash(*lock)));
    BOOST_CHECK(Fixture::HasPending(manager, SerializeHash(*lock)));
    BOOST_CHECK(Fixture::OnItsWay(manager, tx->GetHash()));
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    Fixture::WorkerStep(manager, peerman);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(!Fixture::OnItsWay(manager, tx->GetHash()));
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    BOOST_CHECK_GT(PinnedUsage(), 0U);
}

// The transaction comes first: it is pinned when its lock is stored. The control is a transaction without a lock.
BOOST_FIXTURE_TEST_CASE(transaction_first_then_lock, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    const auto unlocked{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    BOOST_REQUIRE(Accepts(unlocked));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);

    const auto outcome{Fixture::Process(manager, peerman, LockFor(tx))};
    BOOST_CHECK(outcome.step == LockStep::STORED);
    BOOST_CHECK(!outcome.asked_tx);
    BOOST_CHECK_GT(PinnedUsage(), 0U);

    TrimWithReview(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    BOOST_CHECK(!pool.exists(unlocked->GetHash()));
    // ... and an expiry time in the future takes neither it nor the lock
    BOOST_CHECK_EQUAL(WITH_LOCK(pool.cs, return pool.Expire(GetTime<std::chrono::seconds>() + std::chrono::seconds{1})), 0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
}

// The transaction enters the mempool after the lock looked for it and before the lock is queued to wait: the second
// look, under the mempool's lock, finds it, and the lock is stored instead of waiting for a transaction that is there.
BOOST_FIXTURE_TEST_CASE(transaction_arrives_while_the_lock_is_processed, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    const auto lock{LockFor(tx)};
    Fixture::SetAfterLookupHook(manager, [&] { BOOST_REQUIRE(Accepts(tx)); });
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    BOOST_CHECK(outcome.step == LockStep::STORED);
    BOOST_CHECK(!Fixture::HasNoTx(manager, SerializeHash(*lock)));
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    BOOST_CHECK_GT(PinnedUsage(), 0U);
}

// A full no-tx queue drops the lock of a transaction that is not there, and none of one that is.
BOOST_FIXTURE_TEST_CASE(full_queue_drops_only_a_lock_without_its_transaction, LockedMempoolSetup)
{
    Fixture::Seed(manager, true, 1024);
    const auto absent{MakeTx()};
    BOOST_CHECK(Fixture::Process(manager, peerman, LockFor(absent)).step == LockStep::DROPPED);
    BOOST_REQUIRE(Accepts(absent));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);

    const auto present{MakeTx()};
    BOOST_REQUIRE(Accepts(present));
    BOOST_CHECK(Fixture::Process(manager, peerman, LockFor(present)).step == LockStep::STORED);
    BOOST_CHECK_EQUAL(Fixture::Size(manager, true), 1024U);
}

// The transaction leaves the mempool between the lock finding it and the lock being stored: the lock is not stored
// without it. It waits, the peers are asked for the transaction, and the removal that is heard of later finds no lock
// to take. The transaction comes back below the fee floor and is kept, and its lock is stored then. On the base the
// lock was stored without the transaction, and went when the removal was heard of.
BOOST_FIXTURE_TEST_CASE(transaction_leaves_before_its_lock_is_stored, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    std::vector<uint256> asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked.push_back(txid); });
    // The mempool fills up once the lock has found the transaction: it has no lock yet, and goes
    Fixture::SetAfterLookupHook(manager, [&] { RaiseMempoolMinFee(); });
    const auto lock{LockFor(tx)};
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_CHECK(outcome.step == LockStep::WAITING);
    BOOST_CHECK(outcome.asked_tx == tx->GetHash());
    BOOST_REQUIRE_EQUAL(asked.size(), 1U);
    BOOST_CHECK(asked.front() == tx->GetHash());
    BOOST_CHECK(!manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(Fixture::HasNoTx(manager, SerializeHash(*lock)));
    BOOST_CHECK(!pool.exists(tx->GetHash()));
    DeliverRemovals();
    BOOST_CHECK(Fixture::HasNoTx(manager, SerializeHash(*lock)));

    // A transaction paying as little does not get in now; this one has its lock
    BOOST_CHECK_EQUAL(RejectReason(MakeTx()), "mempool min fee not met");
    BOOST_REQUIRE(Accepts(tx));
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    // Its arrival puts the lock up for its checks, and the worker stores it
    Fixture::Requeue(manager, tx->GetHash());
    Fixture::WorkerStep(manager, peerman);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
}

// The transaction is mined after the lock looked it up and before the lock is stored: the lock is stored with the
// height of the block, as if the lookup had found the transaction there, and the peers are not asked for it.
BOOST_FIXTURE_TEST_CASE(transaction_mined_meanwhile_is_stored_with_its_block, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    std::vector<uint256> asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked.push_back(txid); });
    Fixture::SetAfterLookupHook(manager, [&] { CreateAndProcessBlock({CMutableTransaction{*tx}}, pay_to); });
    const auto lock{LockFor(tx)};
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    BOOST_CHECK(outcome.step == LockStep::STORED);
    BOOST_CHECK(!outcome.asked_tx);
    BOOST_CHECK(asked.empty());
    BOOST_CHECK(!Fixture::HasNoTx(manager, SerializeHash(*lock)));
    BOOST_REQUIRE(Fixture::StoredLock(manager, SerializeHash(*lock)) != nullptr);

    // Recorded at the height of its block, not below it: the confirmation of that height archives the lock
    const int height{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height())};
    BOOST_CHECK_EQUAL(Fixture::ConfirmUpTo(manager, height - 1), 0U);
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*lock)) != nullptr);
    BOOST_CHECK_EQUAL(Fixture::ConfirmUpTo(manager, height), 1U);
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*lock)) == nullptr);
}

// A special transaction that leaves the mempool between its lock finding it and the lock being stored is handled as it
// always was: the lock is stored for the transaction that was found, and the peers are not asked for it.
BOOST_FIXTURE_TEST_CASE(special_transaction_that_left_is_handled_as_before, LockedMempoolSetup)
{
    CMutableTransaction mtx{*MakeTx()};
    mtx.nVersion = 3;
    mtx.nType = TRANSACTION_ASSET_LOCK;
    mtx.vExtraPayload = {0x01};
    const auto special{MakeTransactionRef(mtx)};
    BOOST_REQUIRE(special->HasExtraPayloadField());
    // Put there directly: what makes one valid is of no interest here
    TestMemPoolEntryHelper entry;
    {
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(special));
    }
    std::vector<uint256> asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked.push_back(txid); });
    Fixture::SetAfterLookupHook(manager, [&] { WITH_LOCK(pool.cs, pool.removeRecursive(*special, MemPoolRemovalReason::SIZELIMIT)); });
    const auto lock{LockFor(special)};
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_REQUIRE(!pool.exists(special->GetHash()));
    BOOST_CHECK(outcome.step == LockStep::STORED);
    BOOST_CHECK(!outcome.asked_tx);
    BOOST_CHECK(asked.empty());
    BOOST_CHECK(manager.IsLocked(special->GetHash()));
    // ... and the removal takes the lock when it is heard of
    DeliverRemovals();
    BOOST_CHECK(!manager.IsLocked(special->GetHash()));
}

// The transaction leaves the mempool before its lock is stored, and another spender of its input takes its place: the
// lock waits and the peers are asked for the locked transaction, once. When it comes it takes the other one's place,
// as the transaction of a waiting lock always did.
BOOST_FIXTURE_TEST_CASE(replaced_transaction_comes_back_for_its_waiting_lock, LockedMempoolSetup)
{
    const auto [tx, rival]{MakeConflictingPair()};
    BOOST_REQUIRE(Accepts(tx));
    std::vector<uint256> asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked.push_back(txid); });
    Fixture::SetAfterLookupHook(manager, [&] {
        WITH_LOCK(pool.cs, pool.removeRecursive(*tx, MemPoolRemovalReason::REORG));
        BOOST_REQUIRE(Accepts(rival));
    });
    const auto outcome{Fixture::Process(manager, peerman, LockFor(tx))};
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_CHECK(outcome.step == LockStep::WAITING);
    BOOST_CHECK(outcome.asked_tx == tx->GetHash());
    BOOST_REQUIRE_EQUAL(asked.size(), 1U);
    BOOST_CHECK(asked.front() == tx->GetHash());
    BOOST_CHECK(pool.exists(rival->GetHash()));

    BOOST_CHECK(Accepts(tx));
    BOOST_CHECK(!pool.exists(rival->GetHash()));
    BOOST_CHECK_GT(PinnedUsage(), 0U);
}

// Once the rules are in force a lock goes only with a removal of its transaction from the mempool, and only while the
// transaction is gone. The notification of a removal can come late: a transaction that is back in the mempool by then
// keeps its lock. Nor does a transaction that is not taken from a peer lose its lock: nothing was removed. A removal
// that leaves the transaction out of the mempool takes the lock, as it always did, whatever its reason. On the base
// the lock went in every case.
BOOST_FIXTURE_TEST_CASE(removal_takes_the_lock_of_a_transaction_that_is_gone, LockedMempoolSetup)
{
    // Removed for a conflict and taken in again before the removal is heard of; it has got its lock since
    const auto later{MakeTx()};
    BOOST_REQUIRE(Accepts(later));
    WITH_LOCK(pool.cs, pool.removeRecursive(*later, MemPoolRemovalReason::CONFLICT));
    BOOST_REQUIRE(Accepts(later));
    BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(later)).step == LockStep::STORED);
    DeliverRemovals();
    BOOST_CHECK(manager.IsLocked(later->GetHash()));
    BOOST_CHECK(pool.exists(later->GetHash()));
    // For the end of this case, once it has grown old
    const auto old_tx{MakeTx()};
    AcceptLocked(old_tx);

    const auto tx{MakeTx()};
    const auto lock{AcceptLocked(tx)};

    // Removed with each reason, and gone when the removal is heard of: the lock goes
    for (const auto reason : {MemPoolRemovalReason::REORG, MemPoolRemovalReason::CONFLICT, MemPoolRemovalReason::SIZELIMIT,
                              MemPoolRemovalReason::EXPIRY}) {
        if (!pool.exists(tx->GetHash())) BOOST_REQUIRE(Accepts(tx));
        Remove(tx, reason);
        BOOST_CHECK(!manager.IsLocked(tx->GetHash()));
        Fixture::Store(manager, *lock);
        BOOST_REQUIRE(manager.IsLocked(tx->GetHash()));
    }
    // Not taken from a peer: nothing was removed, and the lock stays, though the transaction is not in the mempool
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    manager.TransactionRemovedFromMempool(tx);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));

    // A locked transaction that has stayed unmined past the expiry time is no longer kept: room is made of it, and its
    // lock, which was there before, goes with it
    BOOST_REQUIRE(pool.exists(old_tx->GetHash()));
    BOOST_REQUIRE(manager.IsLocked(old_tx->GetHash()));
    Advance(std::chrono::seconds{std::chrono::hours{DEFAULT_MEMPOOL_EXPIRY}}.count());
    TrimWithReview(0);
    BOOST_REQUIRE(!pool.exists(old_tx->GetHash()));
    DeliverRemovals();
    BOOST_CHECK(!manager.IsLocked(old_tx->GetHash()));

    // A special transaction keeps the behaviour it had: its lock goes also when it is not taken from a peer
    CMutableTransaction special;
    special.nVersion = 3;
    special.nType = TRANSACTION_PROVIDER_REGISTER;
    special.vin.emplace_back(COutPoint{uint256::ONE, 7});
    special.vout.emplace_back(1, CScript{});
    const auto special_tx{MakeTransactionRef(special)};
    BOOST_REQUIRE(special_tx->HasExtraPayloadField());
    llmq::CInstantSendLock special_lock;
    special_lock.txid = special_tx->GetHash();
    special_lock.inputs.push_back(special_tx->vin[0].prevout);
    Fixture::Store(manager, special_lock);
    BOOST_REQUIRE(manager.IsLocked(special_tx->GetHash()));
    manager.TransactionRemovedFromMempool(special_tx);
    BOOST_CHECK(!manager.IsLocked(special_tx->GetHash()));
}

// An old transaction without a lock does not expire while a younger, locked child of it is kept: removing the parent
// takes the child along. The control is an unlocked pair of the same ages. On the base the locked child went too.
BOOST_FIXTURE_TEST_CASE(expiry_leaves_the_parent_of_a_locked_child, LockedMempoolSetup)
{
    const auto parent{MakeTx()};
    const auto old{MakeTx()};
    BOOST_REQUIRE(Accepts(parent));
    BOOST_REQUIRE(Accepts(old));
    Advance(100);
    const auto child{MakeChild(parent)};
    const auto old_child{MakeChild(old)};
    AcceptLocked(child);
    BOOST_REQUIRE(Accepts(old_child));

    // An expiry time between the two ages: the parents are past it, the children are not
    BOOST_CHECK_EQUAL(WITH_LOCK(pool.cs, return pool.Expire(std::chrono::seconds{mock_time - 50})), 2);
    BOOST_CHECK(pool.exists(parent->GetHash()));
    BOOST_CHECK(pool.exists(child->GetHash()));
    BOOST_CHECK(!pool.exists(old->GetHash()));
    BOOST_CHECK(!pool.exists(old_child->GetHash()));
}

// A reorganisation can bring a special transaction back from a block under a locked, pinned child. The pin goes when
// the mempool links the two again, and nothing is kept on top of the special transaction.
BOOST_FIXTURE_TEST_CASE(pin_goes_when_a_special_parent_comes_back, LockedMempoolSetup)
{
    CMutableTransaction mtx{*MakeTx()};
    mtx.nVersion = 3;
    mtx.nType = TRANSACTION_ASSET_LOCK;
    mtx.vExtraPayload = {0x01};
    const auto special{MakeTransactionRef(mtx)};
    const auto child{MakeChild(special)};
    TestMemPoolEntryHelper entry;
    // The child alone, as while its parent is in a block. Both are put there directly: what makes them valid is of
    // no interest here.
    {
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(child));
    }
    BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(child)).step == LockStep::STORED);
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);

    // The block is disconnected: its transaction is back, and the mempool links it to what spends it
    {
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(special));
        pool.UpdateTransactionsFromBlock({special->GetHash()}, 1'000'000, 1000);
    }
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
    Trim(0);
    BOOST_CHECK(!pool.exists(child->GetHash()));
    BOOST_CHECK(!pool.exists(special->GetHash()));

    // The same when what comes back is an ordinary transaction that is built on a special one in the mempool
    CMutableTransaction mtx2{*MakeTx()};
    mtx2.nVersion = 3;
    mtx2.nType = TRANSACTION_ASSET_LOCK;
    mtx2.vExtraPayload = {0x01};
    const auto special2{MakeTransactionRef(mtx2)};
    const auto middle{MakeChild(special2)};
    const auto grandchild{MakeChild(middle)};
    {
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(special2));
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(grandchild));
    }
    BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(grandchild)).step == LockStep::STORED);
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    {
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(middle));
        pool.UpdateTransactionsFromBlock({middle->GetHash()}, 1'000'000, 1000);
    }
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
}

// What stands for a lock lifts the fee floor of a full mempool, and nothing else: the minimum relay fee still applies,
// and a recovered signature that locks the input to another transaction is no evidence.
BOOST_FIXTURE_TEST_CASE(evidence_lifts_the_fee_floor_only, LockedMempoolSetup)
{
    RaiseMempoolMinFee();
    // A lock that waits for a transaction paying no fee
    const auto free_tx{MakeTx(/*fee=*/0)};
    BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(free_tx)).step == LockStep::WAITING);
    BOOST_CHECK_EQUAL(RejectReason(free_tx), "min relay fee not met");

    // An input lock for another transaction
    const auto tx{MakeTx()};
    Fixture::CoverInput(manager, *m_node.llmq_ctx->sigman, peerman, tx->vin[0].prevout, ArithToUint256(arith_uint256{424242}));
    BOOST_CHECK_EQUAL(RejectReason(tx), "mempool min fee not met");
    // ... and one for this transaction: no lock exists yet, so it is let in but not pinned
    const auto tx2{MakeTx()};
    Fixture::CoverInput(manager, *m_node.llmq_ctx->sigman, peerman, tx2->vin[0].prevout, tx2->GetHash());
    BOOST_REQUIRE(Accepts(tx2));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
}

// A pin goes when its reason does: the review that runs when only pinned entries are left above the limit, and the
// one the lock manager's worker makes from time to time, ask the lock manager again. An unverified lock for the same
// transaction keeps nothing.
BOOST_FIXTURE_TEST_CASE(pin_goes_with_its_reason, LockedMempoolSetup)
{
    // A waiting lock that is dropped without being stored
    const auto tx{MakeTx()};
    const auto lock{LockFor(tx)};
    BOOST_REQUIRE(Fixture::Process(manager, peerman, lock).step == LockStep::WAITING);
    BOOST_REQUIRE(Accepts(tx));
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    Fixture::DropWaiting(manager, SerializeHash(*lock));
    auto unverified{std::make_shared<llmq::CInstantSendLock>(*lock)};
    unverified->cycleHash = uint256::ONE;
    Fixture::Queue(manager, unverified);
    // ... is found by the worker's review, without the mempool having to be full
    Advance(10 * 60 + 1);
    Fixture::ReviewPins(manager);
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    Trim(0);
    BOOST_CHECK(!pool.exists(tx->GetHash()));

    // A stored lock that is taken away while its transaction stays, as a block that fails after its check of the
    // locks leaves it. The eviction above raised the mempool's minimum feerate: this one pays more.
    const auto tx2{MakeTx(/*fee=*/100000)};
    const auto lock2{AcceptLocked(tx2)};
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    manager.RemoveConflictingLock(SerializeHash(*lock2), *lock2);
    TrimWithReview(0);
    BOOST_CHECK(!pool.exists(tx2->GetHash()));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
}

// A transaction is kept for a locked descendant for as long as one is left.
BOOST_FIXTURE_TEST_CASE(ancestor_is_kept_while_a_locked_child_is_left, LockedMempoolSetup)
{
    const auto parent{MakeTx(/*fee=*/10000, /*outputs=*/2)};
    BOOST_REQUIRE(Accepts(parent));
    const auto child1{MakeChild(parent, 0)};
    const auto child2{MakeChild(parent, 1)};
    AcceptLocked(child1);
    AcceptLocked(child2);

    TrimWithReview(0);
    BOOST_CHECK(pool.exists(parent->GetHash()));
    BOOST_CHECK(pool.exists(child1->GetHash()));
    BOOST_CHECK(pool.exists(child2->GetHash()));

    Remove(child1, MemPoolRemovalReason::REORG);
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(parent->GetHash()));
    BOOST_CHECK(pool.exists(child2->GetHash()));

    Remove(child2, MemPoolRemovalReason::REORG);
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    TrimWithReview(0);
    BOOST_CHECK(!pool.exists(parent->GetHash()));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
}

// Nothing is kept on top of a special transaction: not the special transaction for its own lock, and not a locked
// ordinary transaction that spends its output.
BOOST_FIXTURE_TEST_CASE(nothing_is_kept_on_top_of_a_special_transaction, LockedMempoolSetup)
{
    // A special transaction in the mempool, of a type the mempool keeps no index for. It is put there directly: what
    // makes one valid is of no interest here.
    CMutableTransaction mtx{*MakeTx()};
    mtx.nVersion = 3;
    mtx.nType = TRANSACTION_ASSET_LOCK;
    mtx.vExtraPayload = {0x01};
    const auto special{MakeTransactionRef(mtx)};
    BOOST_REQUIRE(special->HasExtraPayloadField());
    TestMemPoolEntryHelper entry;
    {
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(special));
    }
    BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(special)).step == LockStep::STORED);
    BOOST_REQUIRE(manager.IsLocked(special->GetHash()));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);

    const auto child{MakeChild(special)};
    AcceptLocked(child);
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
    Trim(0);
    BOOST_CHECK(!pool.exists(child->GetHash()));
    BOOST_CHECK(!pool.exists(special->GetHash()));

    // The control: on top of an ordinary transaction the same child is kept, and its parent with it. Both pay more
    // than the minimum feerate the eviction above left behind.
    const auto parent{MakeTx(/*fee=*/100000)};
    BOOST_REQUIRE(Accepts(parent));
    const auto kept{MakeChild(parent, 0, /*fee=*/100000)};
    AcceptLocked(kept);
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    Trim(0);
    BOOST_CHECK(pool.exists(kept->GetHash()));
    BOOST_CHECK(pool.exists(parent->GetHash()));
}

// A lock stored while InstantSend was off keeps the transaction once it is on again, without any new event; and a
// locked transaction that stays unmined past the expiry time can make room again, as before.
BOOST_FIXTURE_TEST_CASE(lock_seen_again_and_lock_grown_old, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    const auto lock{LockFor(tx)};
    SetInstantSend(false);
    Fixture::Store(manager, *lock);
    BOOST_REQUIRE(Accepts(tx));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
    SetInstantSend(true);
    BOOST_REQUIRE(manager.IsLocked(tx->GetHash()));
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    BOOST_CHECK_GT(PinnedUsage(), 0U);

    // ... until it has been there for longer than the expiry time
    Advance(std::chrono::seconds{std::chrono::hours{DEFAULT_MEMPOOL_EXPIRY}}.count());
    TrimWithReview(0);
    BOOST_CHECK(!pool.exists(tx->GetHash()));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
}

// An unlocked transaction is no longer tracked once it leaves the mempool, unless it is mined; and removing one
// transaction does not take another's place in the index of spent outpoints. On the base it stayed tracked.
BOOST_FIXTURE_TEST_CASE(tracking_ends_with_the_mempool, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    Fixture::Track(manager, tx, nullptr);
    BOOST_REQUIRE(Fixture::IsNonLocked(manager, tx->GetHash()));
    manager.TransactionRemovedFromMempool(tx, MemPoolRemovalReason::EXPIRY);
    BOOST_CHECK(!Fixture::IsNonLocked(manager, tx->GetHash()));

    // A mined one stays, for a later conflicting lock to find its block
    const CBlockIndex* tip{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    const auto mined{MakeTx()};
    Fixture::Track(manager, mined, tip);
    manager.TransactionRemovedFromMempool(mined);
    BOOST_CHECK(Fixture::IsNonLocked(manager, mined->GetHash()));
    BOOST_CHECK(Fixture::IsMined(manager, mined->GetHash()));
    Fixture::Untrack(manager, mined->GetHash(), /*keep_mined=*/true);
    BOOST_CHECK(Fixture::IsNonLocked(manager, mined->GetHash()));

    // Another spender of the mined transaction's input leaves the index entry with its owner
    const auto rival{Spend(m_coinbase_txns.at(next_coinbase - 1), 0, static_cast<int>(next_coinbase), 20000, 1)};
    BOOST_REQUIRE(rival->vin[0].prevout == mined->vin[0].prevout);
    Fixture::Track(manager, rival, nullptr);
    BOOST_CHECK(Fixture::OutpointOwner(manager, mined->vin[0].prevout) == mined->GetHash());
    Fixture::Untrack(manager, rival->GetHash(), /*keep_mined=*/false);
    BOOST_CHECK(Fixture::OutpointOwner(manager, mined->vin[0].prevout) == mined->GetHash());

    // A child tracked before its parent leaves an entry for the parent, which the parent fills when it arrives
    const auto parent{MakeTx()};
    const auto child{MakeChild(parent)};
    Fixture::Track(manager, child, nullptr);
    BOOST_CHECK(Fixture::Tracked(manager, parent->GetHash()) == nullptr);
    Fixture::Track(manager, parent, nullptr);
    BOOST_CHECK_EQUAL(Fixture::Children(manager, parent->GetHash()), 1U);
    BOOST_CHECK(Fixture::Tracked(manager, parent->GetHash()) == parent);
}

// A locked transaction on top of a special one is not kept. Once the special parent is mined it is: the mempool names
// it, and the lock manager's worker pins it, without the mempool having to be full.
BOOST_FIXTURE_TEST_CASE(locked_child_is_pinned_once_its_special_parent_is_mined, LockedMempoolSetup)
{
    CMutableTransaction mtx{*MakeTx()};
    mtx.nVersion = 3;
    mtx.nType = TRANSACTION_ASSET_LOCK;
    mtx.vExtraPayload = {0x01};
    const auto special{MakeTransactionRef(mtx)};
    TestMemPoolEntryHelper entry;
    {
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(special));
    }
    const auto child{MakeChild(special)};
    AcceptLocked(child);
    // The control: while the parent is there a look of the worker pins nothing
    Fixture::ReviewPins(manager);
    BOOST_REQUIRE_EQUAL(PinnedUsage(), 0U);

    WITH_LOCK(pool.cs, pool.removeForBlock({special}, 1));
    BOOST_REQUIRE(pool.exists(child->GetHash()));
    Fixture::ReviewPins(manager);
    BOOST_CHECK_GT(PinnedUsage(), 0U);
}

// While InstantSend is switched off no entry is kept for a lock, and the worker's review drops the pins. Switched on
// again, the worker's next look pins every entry that holds a lock, without the mempool having to be full.
BOOST_FIXTURE_TEST_CASE(pins_come_back_when_instantsend_is_switched_on_again, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    AcceptLocked(tx);
    Fixture::ReviewPins(manager);
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);

    SetInstantSend(false);
    Advance(10 * 60 + 1);
    Fixture::ReviewPins(manager);
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);

    // No review is due again: the switch alone makes the worker look
    SetInstantSend(true);
    Fixture::ReviewPins(manager);
    BOOST_CHECK_GT(PinnedUsage(), 0U);
}

// A lock that conflicts with a transaction in a ChainLocked block is refused for good: it is held nowhere, its
// transaction is not asked for, and it does not count as stored or waiting.
BOOST_FIXTURE_TEST_CASE(chainlocked_conflict_refuses_a_lock_for_good, LockedMempoolSetup)
{
    const auto [locked, mined]{MakeConflictingPair()};
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*mined}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    // Tracked as the unlocked transaction of a block, as a synced node tracks it, and its block ChainLocked
    Fixture::Track(manager, mined, index);
    llmq::ChainLocksTestAccess::LockAt(*m_node.llmq_ctx->clhandler, index);
    BOOST_REQUIRE(m_node.llmq_ctx->clhandler->HasChainLock(index->nHeight, index->GetBlockHash()));

    std::vector<uint256> asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked.push_back(txid); });
    const auto lock{LockFor(locked)};
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    BOOST_CHECK(outcome.step == LockStep::DROPPED);
    BOOST_CHECK(!outcome.asked_tx);
    BOOST_CHECK(asked.empty());
    BOOST_CHECK(!Fixture::HasNoTx(manager, SerializeHash(*lock)));
    BOOST_CHECK(!manager.IsWaitingForTx(locked->GetHash()));
    BOOST_CHECK(!manager.IsLocked(locked->GetHash()));
}

// A lock comes just after a block with another spend of its input, and before the notice of that block: nothing is known of the conflict then, and the block was
// connected before there was a lock to refuse it. The worker lets the notices come first, and the block goes, as if the lock had come after them. One that an RPC
// has invalidated meanwhile stays so. If the notices do not come in time, the lock goes on without them, and the locks after it do not wait again.
BOOST_FIXTURE_TEST_CASE(lock_that_comes_before_the_notice_of_a_block, LockedMempoolSetup)
{
    SyncNode();
    const auto tip = [&] { return WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip()); };
    const auto notice = [&](std::function<void()> of) { CallFunctionInValidationInterfaceQueue(std::move(of)); };
    const auto process = [&](const auto& lock) { return std::async(std::launch::async, [this, lock] { return Fixture::Process(manager, peerman, lock).step; }); };
    using namespace std::chrono_literals;
    enum class Case { CONFLICT, INVALIDATED, TOO_LATE };
    for (const Case what : {Case::CONFLICT, Case::INVALIDATED, Case::TOO_LATE}) {
        const auto [locked, mined]{MakeConflictingPair()};
        // Made first: a new signature waits for the notices, too
        const auto lock{LockFor(locked)}, next_lock{LockFor(MakeTx())};
        const auto before{std::make_shared<const CBlock>(CreateAndProcessBlock({}, pay_to))};
        notice([&, index = tip()] { manager.BlockConnected(before, index); });
        SyncWithValidationInterfaceQueue();

        // The queue of the notices is held up before the block is connected
        std::promise<void> let_go;
        notice([held = let_go.get_future().share()] { held.wait(); });
        const auto block{std::make_shared<const CBlock>(CreateAndProcessBlock({CMutableTransaction{*mined}}, pay_to))};
        CBlockIndex* const index{tip()};
        BOOST_REQUIRE(index->GetBlockHash() == block->GetHash());
        notice([&] { manager.BlockConnected(block, index); });
        if (what == Case::INVALIDATED) {
            BlockValidationState state;
            BOOST_REQUIRE(m_node.chainman->ActiveChainstate().InvalidateBlock(state, index));
            BOOST_REQUIRE(tip() == index->pprev && pool.exists(mined->GetHash()));
            notice([&, transaction = mined] {
                manager.BlockDisconnected(block, index);
                manager.TransactionAddedToMempool(peerman, transaction);
            });
        }

        Fixture::SetNoticeWait(manager, what == Case::TOO_LATE ? 50ms : 60s);
        auto step{process(lock)};
        if (what == Case::CONFLICT) {
            BOOST_CHECK(step.wait_for(200ms) == std::future_status::timeout);
            BOOST_CHECK(tip() == index);
            let_go.set_value();
        } else {
            // No longer than it may; and not at all where the block is gone again, as the notices have got to the tip
            BOOST_CHECK(step.wait_for(30s) == std::future_status::ready);
        }
        BOOST_CHECK(step.get() == LockStep::WAITING);
        BOOST_CHECK(tip() == (what == Case::TOO_LATE ? index : index->pprev));
        BOOST_CHECK_EQUAL(WITH_LOCK(cs_main, return index->IsValid()), what != Case::INVALIDATED); // the locked transaction is not known: the block can come back
        if (what == Case::TOO_LATE) {
            Fixture::SetNoticeWait(manager, 60s);
            auto next{process(next_lock)};
            BOOST_CHECK(next.wait_for(30s) == std::future_status::ready);
        }
        if (what != Case::CONFLICT) let_go.set_value();
        SyncWithValidationInterfaceQueue();
        BOOST_CHECK(tip() == (what == Case::TOO_LATE ? index : index->pprev)); // the notices that come after it change nothing
    }
}

// The test's pause puts -maxmempool back as it found it: a value forced before stays, and where none was forced none is
// left behind, so that the command line's value (or the default) counts again in the cases after it.
BOOST_FIXTURE_TEST_CASE(pause_puts_the_mempool_limit_back, LockedMempoolSetup)
{
    const auto forced = [] {
        std::optional<util::SettingsValue> value;
        gArgs.LockSettings([&](util::Settings& settings) {
            const auto it{settings.forced_settings.find("maxmempool")};
            if (it != settings.forced_settings.end()) value = it->second;
        });
        return value;
    };
    const auto put_back = [](const std::optional<util::SettingsValue>& value) {
        gArgs.LockSettings([&](util::Settings& settings) {
            if (value) {
                settings.forced_settings["maxmempool"] = *value;
            } else {
                settings.forced_settings.erase("maxmempool");
            }
        });
    };
    const auto before{forced()};

    put_back(std::nullopt);
    {
        const PauseOn pause;
        BOOST_CHECK_EQUAL(gArgs.GetArg("-maxmempool", DEFAULT_MAX_MEMPOOL_SIZE), 0);
    }
    BOOST_CHECK(!forced());

    gArgs.ForceSetArg("-maxmempool", "7");
    {
        const PauseOn pause;
        BOOST_CHECK_EQUAL(gArgs.GetArg("-maxmempool", DEFAULT_MAX_MEMPOOL_SIZE), 0);
    }
    const int64_t limit_after{gArgs.GetArg("-maxmempool", DEFAULT_MAX_MEMPOOL_SIZE)};
    const auto after{forced()};
    put_back(before);
    BOOST_CHECK_EQUAL(limit_after, 7);
    BOOST_REQUIRE(after);
    BOOST_CHECK_EQUAL(after->get_str(), "7");
}

// Only a transaction in the mempool is left out: during the pause (here), as while one pays less than the
// feerate asked. Not one of a block, also where the node has not tracked its block (the notice of the block may have
// passed while InstantSend was off) and where blocks have spent all of its outputs since; not one the node finds in no
// mempool and no block either. A later step (a retry, a signature for one of its inputs) may meet such a transaction:
// it is signed as it always was. The control: back in the mempool once its block is disconnected, it is left out.
BOOST_FIXTURE_TEST_CASE(only_a_transaction_in_the_mempool_is_left_out, LockedMempoolSetup)
{
    // Mined, its only output spent in the next block
    const auto spent{MakeTx()};
    CreateAndProcessBlock({CMutableTransaction{*spent}}, pay_to);
    CreateAndProcessBlock({CMutableTransaction{*MakeChild(spent)}}, pay_to);
    // Mined, in the tip
    const auto mined{MakeTx()};
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*mined}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    // In no mempool and no block
    const auto stranger{MakeTx()};
    for (const auto& tx : {spent, mined}) {
        BOOST_REQUIRE(!pool.exists(tx->GetHash()));
        BOOST_REQUIRE(!Fixture::IsMined(manager, tx->GetHash()));
    }

    AcceptLocked(MakeTx());
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    {
        const PauseOn pause;
        for (const auto& tx : {spent, mined, stranger}) {
            BOOST_CHECK(!Fixture::LeavesOut(manager, *tx));
        }
        BOOST_CHECK(LeftOut().empty());
    }

    BlockValidationState state;
    BOOST_REQUIRE(m_node.chainman->ActiveChainstate().InvalidateBlock(state, index));
    BOOST_REQUIRE(pool.exists(mined->GetHash()));
    const PauseOn pause;
    BOOST_CHECK(Fixture::LeavesOut(manager, *mined));
    BOOST_CHECK(LeftOut() == std::vector<uint256>{mined->GetHash()});
}

// A transaction that waits to be retried (the lock of its parent put it there) keeps waiting when it is left out. Mined
// while InstantSend is off, its block is not looked at (BlockConnected) and no removal is notified for it: the retry is
// what reaches it once InstantSend is on again, as it always did. The control: before the retry, the node has not
// taken part.
BOOST_FIXTURE_TEST_CASE(left_out_transaction_keeps_its_retry, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    Fixture::Track(manager, tx, nullptr);
    Fixture::AddPendingRetry(manager, tx->GetHash());
    AcceptLocked(MakeTx());
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    {
        // Left out on the path a masternode signs on
        const PauseOn pause;
        SyncNode();
        Fixture::SetMasternode(manager, true);
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
        Fixture::SetMasternode(manager, false);
    }
    BOOST_REQUIRE(LeftOut() == std::vector<uint256>{tx->GetHash()});
    BOOST_CHECK(Fixture::PendingRetry(manager, tx->GetHash()));

    SetInstantSend(false);
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*tx}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    manager.BlockConnected(std::make_shared<const CBlock>(block), index);
    BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(!Fixture::IsMined(manager, tx->GetHash()));
    SetInstantSend(true);
    Fixture::RetryPending(manager);
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    // The retry found it in a block the tracking did not know: it knows the block now, and lets the transaction go
    // with it once the block is confirmed
    BOOST_CHECK(Fixture::PendingRetry(manager, tx->GetHash()));
    BOOST_CHECK(Fixture::IsMined(manager, tx->GetHash()));
}

// The same retry while the transaction index has not reached the block yet: the coins of the tip show the transaction
// by its unspent outputs, and the retry reaches it without the index.
BOOST_FIXTURE_TEST_CASE(retry_finds_a_mined_transaction_by_its_coins_while_the_index_is_behind, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::Track(manager, tx, nullptr);
    Fixture::AddPendingRetry(manager, tx->GetHash());
    // Up to the block before the transaction's: it has the parent, which the lock's input check looks up there
    IndexBehind behind{m_node.chainman->ActiveChainstate()};

    SetInstantSend(false);
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*tx}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    BOOST_REQUIRE(Fixture::UnspentInChain(manager, *tx) == index);
    Fixture::SetMasternode(manager, true);
    manager.BlockConnected(std::make_shared<const CBlock>(block), index);
    BOOST_REQUIRE(!Fixture::IsMined(manager, tx->GetHash()));
    SetInstantSend(true);
    behind.Swap();
    uint256 indexed_in;
    CTransactionRef indexed;
    BOOST_REQUIRE(!g_txindex->FindTx(tx->GetHash(), indexed_in, indexed));
    BOOST_REQUIRE(g_txindex->FindTx(tx->vin[0].prevout.hash, indexed_in, indexed));
    Fixture::RetryPending(manager);
    behind.Swap();
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(Fixture::PendingRetry(manager, tx->GetHash()));
    BOOST_CHECK(Fixture::IsMined(manager, tx->GetHash()));
}

// During the pause the node does not leave out the transaction of a block, which is not in its mempool. The
// notification of a block can arrive after the block was disconnected again: its transaction, back in the mempool by
// then, is left out. What counts is whether the transaction is in the mempool.
BOOST_FIXTURE_TEST_CASE(pause_leaves_out_the_transaction_of_a_disconnected_block, LockedMempoolSetup)
{
    AcceptLocked(MakeTx());
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    const auto tx{MakeTx()};
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*tx}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());

    {
        const PauseOn pause;
        BOOST_CHECK(!Fixture::LeavesOut(manager, *tx));
        BOOST_CHECK(LeftOut().empty());
    }

    BlockValidationState state;
    BOOST_REQUIRE(m_node.chainman->ActiveChainstate().InvalidateBlock(state, index));
    BOOST_REQUIRE(WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip()) == index->pprev);
    BOOST_REQUIRE(pool.exists(tx->GetHash()));
    // The late notification of the block, on the path a masternode signs on: the transaction is left out there
    SyncNode();
    const PauseOn pause;
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/true);
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(LeftOut() == std::vector<uint256>{tx->GetHash()});
}

// The minimum relay fee is asked of a transaction a lock waits for too, alone and in a package, also at a feerate
// whose product with the size does not fit an amount. The product used to wrap around there, to a fee any
// transaction pays.
BOOST_FIXTURE_TEST_CASE(relay_fee_beyond_an_amount_is_still_asked_of_a_locked_transaction, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(tx)).step == LockStep::WAITING);
    // The smallest feerate whose product with this size is past 2^64: taken modulo 2^64, the product is less than
    // the size, and the fee it stands for is the smallest there is
    const uint64_t size{tx->GetTotalSize()};
    const CFeeRate relay_fee{::minRelayTxFee};
    // The global feerate goes back to its value however the case ends; the two paths are checked one apart from the
    // other, a failure of the first does not stop the second
    struct RestoreRelayFee {
        CFeeRate fee;
        ~RestoreRelayFee() { ::minRelayTxFee = fee; }
    } restore{relay_fee};
    ::minRelayTxFee = CFeeRate{static_cast<CAmount>(std::numeric_limits<uint64_t>::max() / size + 1)};

    const auto alone{Submit(tx)};
    BOOST_CHECK(alone.m_result_type == MempoolAcceptResult::ResultType::INVALID);
    BOOST_CHECK_EQUAL(alone.m_state.GetRejectReason(), "min relay fee not met");
    const auto package{WITH_LOCK(cs_main, return ProcessNewPackage(m_node.chainman->ActiveChainstate(), pool, {tx}, /*test_accept=*/true))};
    const auto in_package{package.m_tx_results.find(tx->GetHash())};
    BOOST_REQUIRE(in_package != package.m_tx_results.end());
    BOOST_CHECK(in_package->second.m_result_type == MempoolAcceptResult::ResultType::INVALID);
    BOOST_CHECK_EQUAL(in_package->second.m_state.GetRejectReason(), "min relay fee not met");

    // The control: at the usual minimum the same transaction is taken
    ::minRelayTxFee = relay_fee;
    BOOST_CHECK(Accepts(tx));
}

// A block connected after a lock looked its transaction up and before the lock is stored, which spends an input of
// the lock otherwise, takes the transaction out of the mempool. It is in no block either: the lock is not stored
// without it, and waits like the lock of a transaction that is not known.
BOOST_FIXTURE_TEST_CASE(lock_waits_when_a_block_took_its_transaction_as_a_conflict, LockedMempoolSetup)
{
    const auto [locked, mined]{MakeConflictingPair()};
    BOOST_REQUIRE(Accepts(locked));
    Fixture::SetAfterLookupHook(manager, [&] { CreateAndProcessBlock({CMutableTransaction{*mined}}, pay_to); });
    const auto lock{LockFor(locked)};
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_REQUIRE(!pool.exists(locked->GetHash()));
    BOOST_CHECK(outcome.step == LockStep::WAITING);
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*lock)) == nullptr);
    DeliverRemovals();
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*lock)) == nullptr);
    BOOST_CHECK(!manager.IsLocked(locked->GetHash()));
}

// A block that spends an input of a locked transaction otherwise takes the transaction out of the mempool as a
// conflict, though it is kept there for its lock, and the lock goes with that removal, as it always did. (A node that
// is not synced does not refuse such a block.) The lock of a transaction the block has nothing to do with stays.
BOOST_FIXTURE_TEST_CASE(block_takes_a_kept_transaction_it_conflicts_with_and_its_lock, LockedMempoolSetup)
{
    BOOST_REQUIRE(!m_node.mn_sync->IsBlockchainSynced());
    const auto [locked, mined]{MakeConflictingPair()};
    AcceptLocked(locked);
    const auto bystander{MakeTx()};
    AcceptLocked(bystander);
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    const uint64_t pinned_before{PinnedUsage()};

    CreateAndProcessBlock({CMutableTransaction{*mined}}, pay_to);
    BOOST_CHECK(!pool.exists(locked->GetHash()));
    BOOST_CHECK(pool.exists(bystander->GetHash()));
    BOOST_CHECK_LT(PinnedUsage(), pinned_before);
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    DeliverRemovals();
    BOOST_CHECK(!manager.IsLocked(locked->GetHash()));
    BOOST_CHECK(manager.IsLocked(bystander->GetHash()));
}

// The mark of a lock that left the queue of those that wait goes with the lock, as it is processed: a batch that ends
// in a history read error leaves no mark for the lock it had finished, and keeps the mark of the lock it puts back.
BOOST_FIXTURE_TEST_CASE(mark_of_a_finished_lock_goes_with_it, LockedMempoolSetup)
{
    const auto tx1{MakeTx()};
    const auto tx2{MakeTx()};
    const auto lock1{LockFor(tx1)};
    const auto lock2{LockFor(tx2)};
    BOOST_REQUIRE(Fixture::Process(manager, peerman, lock1).step == LockStep::WAITING);
    BOOST_REQUIRE(Fixture::Process(manager, peerman, lock2).step == LockStep::WAITING);
    BOOST_REQUIRE(Accepts(tx1));
    BOOST_REQUIRE(Accepts(tx2));
    Fixture::Requeue(manager, tx1->GetHash());
    Fixture::Requeue(manager, tx2->GetHash());
    BOOST_REQUIRE(Fixture::OnItsWay(manager, tx1->GetHash()));
    BOOST_REQUIRE(Fixture::OnItsWay(manager, tx2->GetHash()));

    // The history read fails as the batch's second lock is taken in
    int looked_up{0};
    Fixture::SetAfterLookupHook(manager, [&] {
        if (++looked_up == 2) throw CoinbaseChainlockReadError("test");
    });
    BOOST_CHECK_THROW(Fixture::WorkerStep(manager, peerman), CoinbaseChainlockReadError);
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_REQUIRE_EQUAL(looked_up, 2);
    BOOST_REQUIRE(manager.IsLocked(tx1->GetHash()) != manager.IsLocked(tx2->GetHash()));
    const bool first_done{manager.IsLocked(tx1->GetHash())};
    const auto& done{first_done ? tx1 : tx2};
    const auto& put_back{first_done ? tx2 : tx1};
    const auto& put_back_lock{first_done ? lock2 : lock1};
    BOOST_CHECK(!Fixture::OnItsWay(manager, done->GetHash()));
    BOOST_CHECK(Fixture::OnItsWay(manager, put_back->GetHash()));
    BOOST_CHECK(Fixture::HasPending(manager, SerializeHash(*put_back_lock)));
    // The transaction of the lock that was put back is still kept for it
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(put_back->GetHash()));

    // The next round takes the batch again: nothing is left on its way
    Fixture::WorkerStep(manager, peerman);
    BOOST_CHECK(manager.IsLocked(put_back->GetHash()));
    BOOST_CHECK(!Fixture::OnItsWay(manager, put_back->GetHash()));
}

// InstantSend switched off and on again between two of the worker's looks: an entry decided about meanwhile is looked
// at again, and pinned for its lock.
BOOST_FIXTURE_TEST_CASE(switched_off_and_on_between_two_looks, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    Fixture::ReviewPins(manager); // this look sees InstantSend on
    // The lock is stored, and the transaction arrives while InstantSend is off
    Fixture::Store(manager, *LockFor(tx));
    BOOST_REQUIRE(manager.IsLocked(tx->GetHash()));
    SetInstantSend(false);
    BOOST_REQUIRE(Accepts(tx));
    BOOST_REQUIRE_EQUAL(PinnedUsage(), 0U);
    SetInstantSend(true);
    Fixture::ReviewPins(manager); // and so does the next one
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    Trim(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
}

// A lock that was confirmed and archived keeps nothing, though its caches still say that the transaction is locked:
// the transaction, back in the mempool after a deep reorganisation, goes when room is made.
BOOST_FIXTURE_TEST_CASE(archived_lock_keeps_nothing, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    const auto lock{LockFor(tx)};
    Fixture::Store(manager, *lock);
    const int height{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height())};
    Fixture::Archive(manager, SerializeHash(*lock), height);
    BOOST_REQUIRE(manager.IsLocked(tx->GetHash()));
    BOOST_REQUIRE(Fixture::StoredLock(manager, SerializeHash(*lock)) == nullptr);
    BOOST_REQUIRE(Accepts(tx));
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);
    Trim(0);
    BOOST_CHECK(!pool.exists(tx->GetHash()));
}

// A lock that cannot be read while a transaction is accepted or room is made does not reach either of them: the node
// is asked to stop, what it was doing completes, and meanwhile the answer is the one that removes nothing.
BOOST_FIXTURE_TEST_CASE(unreadable_lock_stops_the_node_in_order, LockedMempoolSetup)
{
    // The node's way of asking itself to stop, as the daemon sets it up
    BOOST_REQUIRE(InitShutdownState());
    const auto tx{MakeTx()};
    Fixture::SetReadHook(manager, [](std::string_view read) { if (read == "active") throw dbwrapper_error("unreadable for the test"); });
    BOOST_CHECK_NO_THROW(BOOST_CHECK(Accepts(tx)));
    BOOST_CHECK_NO_THROW(Trim(0));
    Fixture::SetReadHook(manager, {});
    BOOST_CHECK(ShutdownRequested());
    BOOST_CHECK(pool.exists(tx->GetHash()));
    AbortShutdown();
}

// A record of the lock index that is there and cannot be decoded is a storage error, not a missing lock: the node is
// asked to stop, and meanwhile the answer is the one that removes nothing. (The read of the r5 code took it for a
// missing record: no stop, and room made took the transaction.)
BOOST_FIXTURE_TEST_CASE(undecodable_lock_index_stops_the_node_in_order, LockedMempoolSetup)
{
    BOOST_REQUIRE(InitShutdownState());
    const auto tx{MakeTx()};
    Fixture::CorruptTxidIndex(manager, tx->GetHash());
    BOOST_CHECK_NO_THROW(BOOST_CHECK(Accepts(tx)));
    BOOST_CHECK(ShutdownRequested());
    AbortShutdown();
    BOOST_CHECK_NO_THROW(Trim(0));
    BOOST_CHECK(ShutdownRequested());
    BOOST_CHECK(pool.exists(tx->GetHash()));
    AbortShutdown();
}

// The lock waits for its transaction, and the transaction arrives while the lock is still being processed, after it
// was queued to wait: the arrival takes the lock out of that queue to be processed again, and marks it as on its way.
// The run that is ending leaves that mark: the transaction is kept until the next run stores the lock. (In the r5 code
// the ending run took the new mark, and room made meanwhile took the transaction.)
BOOST_FIXTURE_TEST_CASE(lock_queued_again_while_it_is_processed_keeps_its_mark, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    const auto lock{LockFor(tx)};
    const uint256 hash{SerializeHash(*lock)};
    // The peers are asked once the lock waits: the transaction arrives then, and its arrival takes the lock out of the
    // queue (TransactionAddedToMempool, AddNonLockedTx)
    int asked{0};
    Fixture::SetAskPeersHook(manager, [&](const uint256&) {
        ++asked;
        BOOST_REQUIRE(Accepts(tx));
        Fixture::Requeue(manager, tx->GetHash());
    });
    Fixture::Queue(manager, lock);
    Fixture::WorkerStep(manager, peerman);
    Fixture::SetAskPeersHook(manager, {});
    BOOST_REQUIRE_EQUAL(asked, 1);
    BOOST_REQUIRE(Fixture::HasPending(manager, hash));
    BOOST_CHECK(Fixture::OnItsWay(manager, tx->GetHash()));
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    // The next run stores it, and its mark goes then
    Fixture::WorkerStep(manager, peerman);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(!Fixture::OnItsWay(manager, tx->GetHash()));
}

// The node's own lock is on its way from the moment it is queued: room made before it is processed does not take its
// transaction. (In the r5 code nothing kept the transaction until the lock was stored.)
BOOST_FIXTURE_TEST_CASE(own_lock_keeps_its_transaction_until_it_is_processed, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    const auto lock{LockFor(tx)};
    Fixture::RecoverOwn(manager, lock);
    BOOST_CHECK(Fixture::OnItsWay(manager, tx->GetHash()));
    Trim(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    Fixture::WorkerStep(manager, peerman);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(!Fixture::OnItsWay(manager, tx->GetHash()));
}

// A peer's copy of the lock is in the queue already when the node recovers the signature itself: the hash is verified
// from then on, so the transaction is kept until the queued copy is processed. (In the r6 code the node's own recovery
// returned without marking it: room made before the worker's next batch took the transaction.)
BOOST_FIXTURE_TEST_CASE(own_lock_marks_the_copy_a_peer_sent_first, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    const auto lock{LockFor(tx)};
    Fixture::Queue(manager, lock);
    BOOST_REQUIRE(!Fixture::OnItsWay(manager, tx->GetHash()));
    Fixture::RecoverOwn(manager, lock);
    BOOST_CHECK(Fixture::OnItsWay(manager, tx->GetHash()));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 1U);
    Trim(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    Fixture::WorkerStep(manager, peerman);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(!Fixture::OnItsWay(manager, tx->GetHash()));
}

// A lock of a batch that has passed its checks keeps its transaction until it is stored: room made after the lookup
// found the transaction does not take it, and the lock is stored, though the queue of those that wait is full. (In the
// r5 code the transaction went, and the full queue dropped the lock.)
BOOST_FIXTURE_TEST_CASE(checked_lock_keeps_its_transaction_until_it_is_stored, LockedMempoolSetup)
{
    Fixture::Seed(manager, true, 1024);
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    BOOST_REQUIRE_EQUAL(PinnedUsage(), 0U);
    const auto lock{LockFor(tx)};
    Fixture::Queue(manager, lock);
    Fixture::SetAfterLookupHook(manager, [&] { RaiseMempoolMinFee(); });
    Fixture::WorkerStep(manager, peerman);
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_CHECK(pool.exists(tx->GetHash()));
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(!Fixture::OnItsWay(manager, tx->GetHash()));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, true), 1024U);
}

// The notice of a removal comes late: the transaction has been mined meanwhile, and a child of it in the mempool has
// been locked since. The notice takes neither its lock nor the child's. (In the r5 code it took both: the child's lock
// went with the parent's, RemoveChainedInstantSendLocks.) The control: the same notice for a transaction that is gone
// takes its lock (removal_takes_the_lock_of_a_transaction_that_is_gone).
BOOST_FIXTURE_TEST_CASE(late_removal_of_a_mined_parent_keeps_the_child_lock, LockedMempoolSetup)
{
    const auto parent{MakeTx(/*fee=*/10000, /*outputs=*/2)};
    const auto parent_lock{AcceptLocked(parent)};
    // Removed (here for a reorganisation), and mined before the removal is heard of
    WITH_LOCK(pool.cs, pool.removeRecursive(*parent, MemPoolRemovalReason::REORG));
    CreateAndProcessBlock({CMutableTransaction{*parent}}, pay_to);
    BOOST_REQUIRE(!pool.exists(parent->GetHash()));
    const auto child{MakeChild(parent)};
    const auto child_lock{AcceptLocked(child)};
    DeliverRemovals();
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*parent_lock)) != nullptr);
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*child_lock)) != nullptr);
    BOOST_CHECK(manager.IsLocked(child->GetHash()));
}

// The notice of a removal comes late for a transaction that was mined meanwhile, with nothing built on it: an output of
// it that is unspent in the active chain shows where it is, and the notice leaves its lock.
BOOST_FIXTURE_TEST_CASE(late_removal_of_a_mined_transaction_keeps_its_lock, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    const auto lock{AcceptLocked(tx)};
    WITH_LOCK(pool.cs, pool.removeRecursive(*tx, MemPoolRemovalReason::REORG));
    CreateAndProcessBlock({CMutableTransaction{*tx}}, pay_to);
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    DeliverRemovals();
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*lock)) != nullptr);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
}

// The notice of a removal comes late, and blocks have spent every output of the transaction by then: the chain's coins
// no longer show that it was mined. A transaction in the mempool that a stored lock builds on it does: the notice takes
// no lock. (In the r6 code the lock of the grandchild in the mempool went with the parent's.)
BOOST_FIXTURE_TEST_CASE(late_removal_of_a_spent_parent_keeps_the_locks_built_on_it, LockedMempoolSetup)
{
    const auto parent{MakeTx()};
    const auto parent_lock{AcceptLocked(parent)};
    // Removed (here for a reorganisation), and mined before the removal is heard of; a child that is mined too spends
    // its only output
    WITH_LOCK(pool.cs, pool.removeRecursive(*parent, MemPoolRemovalReason::REORG));
    CreateAndProcessBlock({CMutableTransaction{*parent}}, pay_to);
    const auto child{MakeChild(parent)};
    const auto child_lock{AcceptLocked(child)};
    CreateAndProcessBlock({CMutableTransaction{*child}}, pay_to);
    BOOST_REQUIRE(!pool.exists(parent->GetHash()));
    BOOST_REQUIRE(!pool.exists(child->GetHash()));
    const auto grandchild{MakeChild(child)};
    const auto grandchild_lock{AcceptLocked(grandchild)};
    DeliverRemovals();
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*parent_lock)) != nullptr);
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*child_lock)) != nullptr);
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*grandchild_lock)) != nullptr);
    BOOST_CHECK(manager.IsLocked(grandchild->GetHash()));
}

// A transaction that is gone takes the locks built on it along, as it always did: also the lock of a child that is not
// in the mempool and is not heard of on its own (its lock is stored without it, as after a restart that does not load
// the mempool). The child's lock is gone with the parent's notice. (In the r7 code it stayed, and held the child's
// other inputs for good.)
BOOST_FIXTURE_TEST_CASE(removal_takes_the_lock_of_an_absent_child_with_its_parent, LockedMempoolSetup)
{
    const auto parent{MakeTx()};
    const auto parent_lock{AcceptLocked(parent)};
    const auto child{MakeChild(parent)};
    const auto child_lock{LockFor(child)};
    Fixture::Store(manager, *child_lock);
    BOOST_REQUIRE(!pool.exists(child->GetHash()));
    BOOST_REQUIRE(Fixture::StoredLock(manager, SerializeHash(*child_lock)) != nullptr);
    Remove(parent, MemPoolRemovalReason::REORG);
    BOOST_CHECK(!pool.exists(parent->GetHash()));
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*parent_lock)) == nullptr);
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*child_lock)) == nullptr);
}

// The lookup does not find the transaction. It is mined after that and before the lock is queued to wait, and the
// block's notice comes in between (the tracking has the transaction as mined; no lock waits for it yet): the lock is
// stored with the height of the block, and the peers are not asked for it. (In the r5 code the lock waited for a
// transaction that was mined, and the peers were asked for it.)
BOOST_FIXTURE_TEST_CASE(transaction_mined_before_its_lock_waits_is_stored_with_its_block, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    std::vector<uint256> asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked.push_back(txid); });
    Fixture::SetAfterLookupHook(manager, [&] {
        CreateAndProcessBlock({CMutableTransaction{*tx}}, pay_to);
        const CBlockIndex* tip{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
        // The block's notice (BlockConnected): the transaction is tracked as mined
        Fixture::Track(manager, tx, tip);
    });
    const auto lock{LockFor(tx)};
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_CHECK(outcome.step == LockStep::STORED);
    BOOST_CHECK(!outcome.asked_tx);
    BOOST_CHECK(asked.empty());
    BOOST_CHECK(!Fixture::HasNoTx(manager, SerializeHash(*lock)));
    BOOST_REQUIRE(Fixture::StoredLock(manager, SerializeHash(*lock)) != nullptr);
    // Recorded at the height of its block: the confirmation of that height archives the lock
    const int height{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height())};
    BOOST_CHECK_EQUAL(Fixture::ConfirmUpTo(manager, height - 1), 0U);
    BOOST_CHECK_EQUAL(Fixture::ConfirmUpTo(manager, height), 1U);
}

// A special transaction that enters the mempool after its lock looked for it and found nothing is handled as it always
// was: what the lookup found decides, so a full queue of those that wait drops the lock. (In the r5 code the second
// look found it and stored the lock, which the base never did.) The control: an ordinary transaction is stored then
// (transaction_arrives_while_the_lock_is_processed).
BOOST_FIXTURE_TEST_CASE(special_transaction_that_arrived_meanwhile_is_handled_as_before, LockedMempoolSetup)
{
    Fixture::Seed(manager, true, 1024);
    CMutableTransaction mtx{*MakeTx()};
    mtx.nVersion = 3;
    mtx.nType = TRANSACTION_ASSET_LOCK;
    mtx.vExtraPayload = {0x01};
    const auto special{MakeTransactionRef(mtx)};
    BOOST_REQUIRE(special->HasExtraPayloadField());
    TestMemPoolEntryHelper entry;
    // Put there directly: what makes one valid is of no interest here
    Fixture::SetAfterLookupHook(manager, [&] {
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(special));
    });
    const auto lock{LockFor(special)};
    const auto outcome{Fixture::Process(manager, peerman, lock)};
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_REQUIRE(pool.exists(special->GetHash()));
    BOOST_CHECK(outcome.step == LockStep::DROPPED);
    BOOST_CHECK(!manager.IsLocked(special->GetHash()));
}

// A masternode holds back its share for the mempool's sake (here the pause: instantsendusage is more than half of its
// mempool's limit) and records nothing of the signing: not the request id of an input, also once the quorum has locked
// the input without it. The lock that the quorum signs without it reaches it from its peers, as it reaches every node:
// locks are announced to masternode peers too (net_processing). When the node signs later it starts as with a
// transaction it sees for the first time: the request id of the input shows that it got to its own share (there is no
// quorum in this test).
BOOST_FIXTURE_TEST_CASE(masternode_that_holds_back_its_share_records_nothing, LockedMempoolSetup)
{
    AcceptLocked(MakeTx());
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    {
        // The pause is on
        const PauseOn pause;
        SyncNode();
        Fixture::SetMasternode(manager, true);
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
        BOOST_CHECK(LeftOut() == std::vector<uint256>{tx->GetHash()});
        BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
        // The quorum locks the input without this node: the signature is stored and told, and nothing is recorded or
        // built
        Fixture::CoverInput(manager, *m_node.llmq_ctx->sigman, peerman, tx->vin[0].prevout, tx->GetHash());
        Fixture::HearInputSig(manager, tx->vin[0].prevout, tx->GetHash());
        BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
        BOOST_CHECK_EQUAL(Fixture::Size(manager, false), 0U);
    }

    // The pause is over: the node takes part, with the input's signature there already
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
}

// A signature for an input brings the node's share for the lock only where the node would sign the transaction now: the
// request id of an input is that of every transaction that spends it, and signing may have paused, or the feerate
// asked risen, since the node gave its share for the input. Here the node took part, then the pause began: the input's
// signature finds the transaction left out (the test's hook on what is left out shows that the question was asked, and
// its answer). The control: without the pause nothing is left out.
BOOST_FIXTURE_TEST_CASE(input_signature_asks_whether_the_node_signs_the_transaction_now, LockedMempoolSetup)
{
    AcceptLocked(MakeTx());
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_REQUIRE(Fixture::InputRequested(manager, tx->vin[0].prevout));
    Fixture::CoverInput(manager, *m_node.llmq_ctx->sigman, peerman, tx->vin[0].prevout, tx->GetHash());
    Fixture::HearInputSig(manager, tx->vin[0].prevout, tx->GetHash());
    BOOST_CHECK(LeftOut().empty());

    {
        const PauseOn pause;
        Fixture::HearInputSig(manager, tx->vin[0].prevout, tx->GetHash());
    }
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(LeftOut() == std::vector<uint256>{tx->GetHash()});
}

// The gate marks what it leaves out in the mempool: on a masternode only, and only a transaction that is there; where a
// signature for an input asks too. It takes the mark off when it lets the transaction through on the whole way
// (ProcessTx), and the worker then has nothing to offer; a signature for an input that it lets through leaves the mark.
BOOST_FIXTURE_TEST_CASE(gate_marks_what_it_leaves_out, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    const auto stranger{MakeTx()};
    SyncNode();
    {
        const FeeHigh high{pool};
        BOOST_CHECK(Fixture::LeavesOut(manager, *tx));
        BOOST_CHECK(!Marked(tx));
        Fixture::SetMasternode(manager, true);
        BOOST_CHECK(Fixture::LeavesOut(manager, *tx));
        BOOST_CHECK(Marked(tx));
        BOOST_CHECK(!Fixture::LeavesOut(manager, *stranger));
        BOOST_CHECK(!pool.exists(stranger->GetHash()));
        // Where a signature for an input asks, it marks too
        WITH_LOCK(pool.cs, pool.UnmarkLockLeftOut(tx->GetHash()));
        BOOST_CHECK(!Marked(tx));
        BOOST_CHECK(Fixture::LeavesOutForInputSig(manager, *tx));
        BOOST_CHECK(Marked(tx));
    }
    BOOST_CHECK(LeftOut() == (std::vector<uint256>{tx->GetHash(), tx->GetHash(), tx->GetHash()}));
    BOOST_CHECK(!Fixture::LeavesOutForInputSig(manager, *tx));
    BOOST_CHECK(Marked(tx));
    BOOST_CHECK(!Fixture::LeavesOut(manager, *tx));
    BOOST_CHECK(!Marked(tx));
    BOOST_CHECK(!pool.HasLockLeftOut());
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    Fixture::SetMasternode(manager, false);
}

// Once the feerate asked falls to what a left-out transaction pays (signing is not paused here), the worker offers it
// again, with no block: the gate asks again and lets it through, and the node takes part (it asks for the signature
// of the input). Nothing is offered while the feerate asked stays where it was, and nothing twice.
BOOST_FIXTURE_TEST_CASE(left_out_transaction_is_offered_again_once_the_feerate_falls, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
        BOOST_REQUIRE(LeftOut() == std::vector<uint256>{tx->GetHash()});
        BOOST_CHECK(Marked(tx));
        BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
        BOOST_CHECK(Marked(tx));
        BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
    }
    // The hold of the mempool's lock the batch was taken under is let go before the transaction is offered (the gate
    // takes the lock again for its own decision)
    on_reoffer = [&](const uint256&) { BOOST_CHECK(MempoolLockFree()); };
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    on_reoffer = nullptr;
    BOOST_CHECK(Reoffered() == std::vector<uint256>{tx->GetHash()});
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(!Marked(tx));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK_EQUAL(LeftOut().size(), 1U);
}

// A signature for one input lets the transaction through where the node has not asked for the signature of its other
// input: the mark stays, and the worker offers the transaction the whole way, which asks for it.
BOOST_FIXTURE_TEST_CASE(input_signature_leaves_the_mark_for_the_other_inputs, LockedMempoolSetup)
{
    const auto tx{MakeTwoInputTx()};
    BOOST_REQUIRE(Accepts(tx));
    // Another spender of the first input, not in the mempool: the node asks for that input's signature for it. The
    // quorum's signature for an input is handed to the input handler only under a request id the node asked for
    // (HandleNewRecoveredSig), and the request id of an input is that of every transaction that spends it.
    CMutableTransaction other;
    other.vin.emplace_back(tx->vin[0].prevout);
    other.vout.emplace_back(COIN, pay_to);
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, CTransaction{other}, /*retroactive=*/false);
    BOOST_REQUIRE(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_REQUIRE(!Fixture::InputRequested(manager, tx->vin[1].prevout));
    {
        const FeeHigh high{pool};
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
        BOOST_REQUIRE(Marked(tx));
        // The quorum signs the first input for this transaction without this node: the signature asks the gate, which
        // leaves the transaction out again (the hook shows the question was asked)
        Fixture::CoverInput(manager, *m_node.llmq_ctx->sigman, peerman, tx->vin[0].prevout, tx->GetHash());
        Fixture::HearInputSig(manager, tx->vin[0].prevout, tx->GetHash());
    }
    BOOST_REQUIRE(LeftOut() == (std::vector<uint256>{tx->GetHash(), tx->GetHash()}));
    // The feerate asked fell: the signature asks again and is let through; the node has not asked for the signature
    // of the second input yet, and the mark stays
    Fixture::HearInputSig(manager, tx->vin[0].prevout, tx->GetHash());
    BOOST_CHECK_EQUAL(LeftOut().size(), 2U);
    BOOST_CHECK(Marked(tx));
    BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[1].prevout));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[1].prevout));
    BOOST_CHECK(!Marked(tx));
    Fixture::SetMasternode(manager, false);
}

// An error in the middle of a batch marks again what was not offered yet; the whole batch where a decision of it had
// stopped for a reason of the whole node before the error.
BOOST_FIXTURE_TEST_CASE(error_in_the_batch_marks_it_again, LockedMempoolSetup)
{
    const auto one{MakeTx()};
    const auto two{MakeTx()};
    for (const auto& tx : {one, two}) BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        for (const auto& tx : {one, two}) Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    }
    for (const auto& tx : {one, two}) BOOST_REQUIRE(Marked(tx));
    size_t calls{0};
    on_reoffer = [&](const uint256&) {
        if (++calls == 1) {
            SetInstantSend(false);
        } else {
            throw std::runtime_error{"test"};
        }
    };
    BOOST_CHECK_THROW(Fixture::Reoffer(manager), std::runtime_error);
    on_reoffer = nullptr;
    BOOST_CHECK(Marked(one));
    BOOST_CHECK(Marked(two));

    // Without the switch: the first is offered and goes through, the second is marked again
    SetInstantSend(true);
    calls = 0;
    on_reoffer = [&](const uint256&) {
        if (++calls == 2) throw std::runtime_error{"test"};
    };
    BOOST_CHECK_THROW(Fixture::Reoffer(manager), std::runtime_error);
    on_reoffer = nullptr;
    BOOST_CHECK_EQUAL(int{Marked(one)} + int{Marked(two)}, 1);
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(!pool.HasLockLeftOut());
    Fixture::SetMasternode(manager, false);
}

// The same once the pause ends, for a transaction that pays the feerate asked then; during the pause nothing is
// offered.
BOOST_FIXTURE_TEST_CASE(left_out_transaction_is_offered_again_once_the_pause_ends, LockedMempoolSetup)
{
    AcceptLocked(MakeTx());
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const PauseOn pause;
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
        BOOST_REQUIRE(LeftOut() == std::vector<uint256>{tx->GetHash()});
        BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
        BOOST_CHECK(Marked(tx));
    }
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(!Marked(tx));
    Fixture::SetMasternode(manager, false);
}

// While the node does not sign locks for its mempool (the chain not synced, InstantSend off, or its signing for the
// mempool off) the marks stay and nothing is taken; once it signs again the transaction is offered.
BOOST_FIXTURE_TEST_CASE(marks_wait_while_the_node_does_not_sign, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    Fixture::SetMasternode(manager, true);
    {
        // Not synced yet: the gate asked directly, as a signature for an input asks it
        const FeeHigh high{pool};
        BOOST_REQUIRE(Fixture::LeavesOut(manager, *tx));
    }
    BOOST_REQUIRE(Marked(tx));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    BOOST_CHECK(Marked(tx));
    SyncNode();
    SetInstantSend(false);
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    BOOST_CHECK(Marked(tx));
    SetInstantSend(true);
    SetMempoolSigning(false);
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    BOOST_CHECK(Marked(tx));
    BOOST_CHECK(Reoffered().empty());
    SetMempoolSigning(true);
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(!Marked(tx));
    Fixture::SetMasternode(manager, false);
}

// A decision of the batch that stops for a reason of the whole node marks the batch again, to be offered once the node
// signs again: InstantSend switched off as the batch runs; or a parent asked for while it is off (IsLocked answers that
// it is not locked), here with InstantSend on again before the decision, which then goes on.
BOOST_FIXTURE_TEST_CASE(switch_during_the_batch_marks_it_again, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    }
    BOOST_REQUIRE(Marked(tx));

    on_reoffer = [&](const uint256&) { SetInstantSend(false); };
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    on_reoffer = nullptr;
    BOOST_CHECK(Marked(tx));
    BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    SetInstantSend(true);

    on_reoffer = [&](const uint256&) {
        SetInstantSend(false);
        BOOST_CHECK(!manager.IsLocked(tx->vin[0].prevout.hash));
        SetInstantSend(true);
    };
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    on_reoffer = nullptr;
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(Marked(tx));
    // Offered once more, the gate lets it through and the mark goes
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(!Marked(tx));
    BOOST_CHECK_EQUAL(Reoffered().size(), 3U);
    Fixture::SetMasternode(manager, false);
}

// The same where the node's signing for the mempool goes off as the batch runs, or its chain is no longer synced: the
// batch is marked again, and offered once the node signs again.
BOOST_FIXTURE_TEST_CASE(signing_or_sync_lost_during_the_batch_marks_it_again, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    }
    BOOST_REQUIRE(Marked(tx));

    on_reoffer = [&](const uint256&) { SetMempoolSigning(false); };
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    on_reoffer = nullptr;
    BOOST_CHECK(Marked(tx));
    BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    SetMempoolSigning(true);

    on_reoffer = [&](const uint256&) { m_node.mn_sync->Reset(/*fForce=*/true, /*fNotifyReset=*/false); };
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    on_reoffer = nullptr;
    BOOST_CHECK(Marked(tx));
    BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    SyncNode();

    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(!Marked(tx));
    Fixture::SetMasternode(manager, false);
}

// A transaction the quorum locks without this node is not offered again: storing its lock takes the mark, and one taken
// for the batch and locked before its turn is passed over there.
BOOST_FIXTURE_TEST_CASE(locked_transaction_is_not_offered_again, LockedMempoolSetup)
{
    const auto first{MakeTx()};
    const auto second{MakeTx()};
    const auto third{MakeTx()};
    for (const auto& tx : {first, second, third}) BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        for (const auto& tx : {first, second, third}) Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    }
    for (const auto& tx : {first, second, third}) BOOST_REQUIRE(Marked(tx));
    BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(first)).step == LockStep::STORED);
    BOOST_CHECK(!Marked(first));

    // The two others make the batch; the one offered first has the other locked before its turn
    std::optional<CTransactionRef> locked;
    on_reoffer = [&](const uint256& txid) {
        if (locked) return;
        locked = txid == second->GetHash() ? third : second;
        BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(*locked)).step == LockStep::STORED);
    };
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    on_reoffer = nullptr;
    BOOST_REQUIRE(locked);
    const auto& offered{*locked == second ? third : second};
    BOOST_CHECK(Reoffered() == std::vector<uint256>{offered->GetHash()});
    BOOST_CHECK(Fixture::InputRequested(manager, offered->vin[0].prevout));
    BOOST_CHECK(!Fixture::InputRequested(manager, (*locked)->vin[0].prevout));
    BOOST_CHECK(!pool.HasLockLeftOut());
    Fixture::SetMasternode(manager, false);
}

// A late notice of a removal leaves the mark of the transaction that came back since alone: the mark lives in the
// mempool, the removal took it as the transaction left, and the notice does not touch it. Back, the transaction is
// marked by the gate again, and offered once the feerate asked falls.
BOOST_FIXTURE_TEST_CASE(late_removal_notice_leaves_the_mark, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
        BOOST_REQUIRE(Marked(tx));
        // Removed, its notice not delivered yet
        WITH_LOCK(pool.cs, pool.removeRecursive(*tx, MemPoolRemovalReason::EXPIRY));
        BOOST_CHECK(!pool.HasLockLeftOut());
        BOOST_REQUIRE(Accepts(tx));
        BOOST_CHECK(!Marked(tx));
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
        BOOST_REQUIRE(Marked(tx));
        DeliverRemovals();
        BOOST_CHECK(Marked(tx));
    }
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    Fixture::SetMasternode(manager, false);
}

// A transaction a block takes from the mempool after the batch was taken is not offered: the worker looks again right
// before it asks. Signed then, it would be the transaction of no mempool, signed as it always was.
BOOST_FIXTURE_TEST_CASE(transaction_a_block_took_after_the_batch_is_not_offered, LockedMempoolSetup)
{
    const auto one{MakeTx()};
    const auto two{MakeTx()};
    for (const auto& tx : {one, two}) BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        for (const auto& tx : {one, two}) Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    }
    for (const auto& tx : {one, two}) BOOST_REQUIRE(Marked(tx));
    std::optional<CTransactionRef> mined;
    on_reoffer = [&](const uint256& txid) {
        if (mined) return;
        mined = txid == one->GetHash() ? two : one;
        CreateAndProcessBlock({CMutableTransaction{**mined}}, pay_to);
        BOOST_REQUIRE(!pool.exists((*mined)->GetHash()));
    };
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    on_reoffer = nullptr;
    BOOST_REQUIRE(mined);
    BOOST_CHECK_EQUAL(Reoffered().size(), 1U);
    BOOST_CHECK(!Fixture::InputRequested(manager, (*mined)->vin[0].prevout));
    BOOST_CHECK(!pool.HasLockLeftOut());
    Fixture::SetMasternode(manager, false);
}

// The re-offer does not go round in circles: a transaction stopped for its own reason (here a parent in the mempool
// without a lock: CheckCanLock) is taken once and not marked again; one the gate leaves out again (the feerate asked rose
// as the batch ran) waits for the next fall.
BOOST_FIXTURE_TEST_CASE(reoffer_does_not_go_round, LockedMempoolSetup)
{
    const auto parent{MakeTx()};
    BOOST_REQUIRE(Accepts(parent));
    const auto child{MakeChild(parent)};
    BOOST_REQUIRE(Accepts(child));
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        // CheckCanLock comes before the gate in ProcessTx: the gate is asked for the child directly, as a signature for
        // one of its inputs asks it
        const FeeHigh high{pool};
        BOOST_REQUIRE(Fixture::LeavesOut(manager, *child));
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    }
    BOOST_REQUIRE(Marked(child));
    BOOST_REQUIRE(Marked(tx));
    std::optional<FeeHigh> high;
    on_reoffer = [&](const uint256& txid) {
        if (txid == tx->GetHash()) high.emplace(pool);
    };
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 2U);
    on_reoffer = nullptr;
    BOOST_REQUIRE(high);
    BOOST_CHECK(!Marked(child));
    BOOST_CHECK(Marked(tx));
    BOOST_CHECK(!Fixture::InputRequested(manager, child->vin[0].prevout));
    BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    high.reset();
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    BOOST_CHECK_EQUAL(Reoffered().size(), 3U);
    Fixture::SetMasternode(manager, false);
}

// One call of the re-offer (the worker makes one a round) offers one batch at most: what is left waits for the next.
BOOST_FIXTURE_TEST_CASE(round_offers_one_batch, LockedMempoolSetup)
{
    const size_t batch{Fixture::MaxReofferBatch()};
    const auto parent{MakeTx(/*fee=*/10000, /*outputs=*/static_cast<int>(batch) + 1)};
    CreateAndProcessBlock({CMutableTransaction{*parent}}, pay_to);
    std::vector<CTransactionRef> children;
    for (size_t i = 0; i <= batch; ++i) {
        children.push_back(MakeChild(parent, static_cast<int>(i)));
        BOOST_REQUIRE(Accepts(children.back()));
    }
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        for (const auto& child : children) BOOST_REQUIRE(Fixture::LeavesOut(manager, *child));
    }
    SyncNode();
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), batch);
    BOOST_CHECK(pool.HasLockLeftOut());
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(!pool.HasLockLeftOut());
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    Fixture::SetMasternode(manager, false);
}

// The re-offer leaves a retry that waits for the transaction (the lock of a parent put it there) where it is, as the
// gate does.
BOOST_FIXTURE_TEST_CASE(reoffer_keeps_the_retry, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    Fixture::Track(manager, tx, nullptr);
    Fixture::AddPendingRetry(manager, tx->GetHash());
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    }
    BOOST_REQUIRE(Marked(tx));
    BOOST_CHECK(Fixture::PendingRetry(manager, tx->GetHash()));
    BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 1U);
    BOOST_CHECK(Fixture::PendingRetry(manager, tx->GetHash()));
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    Fixture::SetMasternode(manager, false);
}

// The signing records of a masternode (the request ids of the inputs it signed, the locks it gives its share for) live
// while their transaction is in the mempool, and for a grace after it was seen leaving; then the worker's sweep takes
// them. Here: a record lives on, however long its transaction stays, and the recovered signature of the input still
// reaches the lock (the gate is asked for the transaction: the test's hook on what is left out shows it).
BOOST_FIXTURE_TEST_CASE(signing_record_lives_while_its_transaction_is_in_the_mempool, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_REQUIRE(Fixture::InputRecord(manager, tx->vin[0].prevout));
    BOOST_REQUIRE(Fixture::RecordCreating(manager, BareLockFor(tx)));
    for (int64_t passed{0}; passed < 3 * Fixture::Grace(); passed += Fixture::SweepInterval()) {
        SweepAfter(Fixture::SweepInterval());
    }
    // Written anew by the sweep, each time its grace could have passed
    const auto input{Fixture::InputRecord(manager, tx->vin[0].prevout)};
    BOOST_REQUIRE(input);
    BOOST_CHECK_GE(input->first, mock_time - Fixture::Grace());
    BOOST_CHECK_EQUAL(input->second, 0);
    const auto creating{Fixture::CreatingRecord(manager, tx->GetHash())};
    BOOST_REQUIRE(creating);
    BOOST_CHECK_GE(creating->first, mock_time - Fixture::Grace());
    Fixture::CoverInput(manager, *m_node.llmq_ctx->sigman, peerman, tx->vin[0].prevout, tx->GetHash());
    {
        const FeeHigh high{pool};
        Fixture::HearInputSig(manager, tx->vin[0].prevout, tx->GetHash());
    }
    BOOST_CHECK(LeftOut() == std::vector<uint256>{tx->GetHash()});
    Fixture::SetMasternode(manager, false);
}

// The grace runs from the removal: a transaction in the mempool for longer than a grace leaves, and its records stay for
// a whole grace after that, then the sweep takes them. The notice of a transaction a peer sent that was not accepted
// says nothing of the mempool: it starts no grace.
BOOST_FIXTURE_TEST_CASE(signing_record_counts_its_grace_from_the_removal, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_REQUIRE(Fixture::RecordCreating(manager, BareLockFor(tx)));
    // In the mempool for longer than a grace: the sweep wrote the records anew at the grace, and they are almost a
    // grace old again
    SweepAfter(Fixture::Grace());
    Advance(Fixture::Grace() - 1);
    const auto before{Fixture::InputRecord(manager, tx->vin[0].prevout)};
    BOOST_REQUIRE(before);
    BOOST_CHECK_EQUAL(before->first, mock_time - (Fixture::Grace() - 1));
    manager.TransactionRemovedFromMempool(tx);
    BOOST_CHECK_EQUAL(Fixture::InputRecord(manager, tx->vin[0].prevout).value().second, 0);
    Remove(tx, MemPoolRemovalReason::EXPIRY);
    const int64_t removed{mock_time};
    const auto input{Fixture::InputRecord(manager, tx->vin[0].prevout)};
    const auto creating{Fixture::CreatingRecord(manager, tx->GetHash())};
    BOOST_REQUIRE(input && creating);
    BOOST_CHECK_EQUAL(input->second, removed);
    BOOST_CHECK_EQUAL(creating->second, removed);
    SweepAfter(Fixture::SweepInterval());
    SweepAfter(Fixture::Grace() - 2 * Fixture::SweepInterval());
    BOOST_CHECK(Fixture::InputRecord(manager, tx->vin[0].prevout));
    BOOST_CHECK(Fixture::CreatingRecord(manager, tx->GetHash()));
    SweepAfter(Fixture::SweepInterval());
    BOOST_CHECK_EQUAL(mock_time, removed + Fixture::Grace());
    BOOST_CHECK(!Fixture::InputRecord(manager, tx->vin[0].prevout));
    BOOST_CHECK(!Fixture::CreatingRecord(manager, tx->GetHash()));
    Fixture::SetMasternode(manager, false);
}

// A transaction mined without a lock leaves no record behind: a block takes it from the mempool with no notice of a
// removal, so the sweep finds it gone once the record's grace could have passed, and takes the record a grace later.
BOOST_FIXTURE_TEST_CASE(signing_record_of_a_transaction_mined_without_a_lock_goes, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_REQUIRE(Fixture::InputRecord(manager, tx->vin[0].prevout));
    CreateAndProcessBlock({CMutableTransaction{*tx}}, pay_to);
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    DeliverRemovals();
    BOOST_CHECK_EQUAL(Fixture::InputRecord(manager, tx->vin[0].prevout).value().second, 0);
    // The fixture's clock does not run behind the one the block left
    mock_time = std::max(mock_time, GetTime<std::chrono::seconds>().count());
    SweepAfter(Fixture::Grace());
    const int64_t found{mock_time};
    BOOST_CHECK_EQUAL(Fixture::InputRecord(manager, tx->vin[0].prevout).value().second, found);
    SweepAfter(Fixture::Grace() - Fixture::SweepInterval());
    BOOST_CHECK(Fixture::InputRecord(manager, tx->vin[0].prevout));
    SweepAfter(Fixture::SweepInterval());
    BOOST_CHECK(!Fixture::InputRecord(manager, tx->vin[0].prevout));
    Fixture::SetMasternode(manager, false);
}

// The node gave its share for the lock, then the transaction left the mempool: the lock's recovered signature, made of
// the shares given before, comes within the grace. The record is there, so the node builds the lock and queues it, to
// be processed and announced as every lock of its own.
BOOST_FIXTURE_TEST_CASE(lock_recovered_within_the_grace_is_built, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    const auto lock{BareLockFor(tx)};
    BOOST_REQUIRE(Fixture::RecordCreating(manager, lock));
    Remove(tx, MemPoolRemovalReason::EXPIRY);
    SweepAfter(Fixture::SweepInterval());
    SweepAfter(Fixture::Grace() - 2 * Fixture::SweepInterval());
    BOOST_REQUIRE(Fixture::CreatingRecord(manager, tx->GetHash()));
    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK(!Fixture::CreatingRecord(manager, tx->GetHash()));
    BOOST_CHECK(Fixture::HasPending(manager, ::SerializeHash(*lock)));
    Fixture::SetMasternode(manager, false);
}

// The node voted on every input of a transaction that then left the mempool, and its record expired. Back, the
// transaction is offered again: the votes stay, so the node does not vote again, but it writes the record anew, and the
// recovered signature of the input reaches the lock.
BOOST_FIXTURE_TEST_CASE(transaction_back_after_its_records_expired_reaches_the_lock, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    // The vote its share brought (there is no quorum to sign with in these tests)
    Fixture::Vote(manager, *m_node.llmq_ctx->sigman, tx->vin[0].prevout, tx->GetHash());
    Remove(tx, MemPoolRemovalReason::EXPIRY);
    SweepAfter(Fixture::Grace());
    BOOST_REQUIRE(!Fixture::InputRecord(manager, tx->vin[0].prevout));
    BOOST_REQUIRE(Accepts(tx));
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_CHECK(Fixture::InputRecord(manager, tx->vin[0].prevout));
    Fixture::CoverInput(manager, *m_node.llmq_ctx->sigman, peerman, tx->vin[0].prevout, tx->GetHash());
    {
        const FeeHigh high{pool};
        Fixture::HearInputSig(manager, tx->vin[0].prevout, tx->GetHash());
    }
    BOOST_CHECK(LeftOut() == std::vector<uint256>{tx->GetHash()});
    Fixture::SetMasternode(manager, false);
}

// The sweep acts only on a record that has not changed since it picked it: one written anew between its question to
// the mempool and its act (here a block's retroactive signing writes the input's record, and the lock is recorded
// again) stays as written.
BOOST_FIXTURE_TEST_CASE(sweep_leaves_a_record_written_meanwhile, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    const auto lock{BareLockFor(tx)};
    BOOST_REQUIRE(Fixture::RecordCreating(manager, lock));
    Remove(tx, MemPoolRemovalReason::EXPIRY);
    Advance(Fixture::Grace());
    bool asked{false};
    Fixture::SetSweepHook(manager, [&] {
        asked = true;
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/true);
        BOOST_CHECK(!Fixture::RecordCreating(manager, lock));
    });
    BOOST_CHECK(Fixture::Sweep(manager));
    Fixture::SetSweepHook(manager, {});
    BOOST_REQUIRE(asked);
    const auto input{Fixture::InputRecord(manager, tx->vin[0].prevout)};
    const auto creating{Fixture::CreatingRecord(manager, tx->GetHash())};
    BOOST_REQUIRE(input && creating);
    BOOST_CHECK_EQUAL(input->first, mock_time);
    BOOST_CHECK_EQUAL(input->second, 0);
    BOOST_CHECK_EQUAL(creating->first, mock_time);
    BOOST_CHECK_EQUAL(creating->second, 0);
    Fixture::SetMasternode(manager, false);
}

// The sweep runs on a masternode with records to look at, at most once every SIGNING_RECORD_SWEEP.
BOOST_FIXTURE_TEST_CASE(sweep_runs_at_most_once_a_minute, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    BOOST_CHECK(!Fixture::Sweep(manager));
    Fixture::SetMasternode(manager, true);
    BOOST_CHECK(!Fixture::Sweep(manager));
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_REQUIRE(Fixture::InputRecord(manager, tx->vin[0].prevout));
    BOOST_CHECK(Fixture::Sweep(manager));
    Advance(Fixture::SweepInterval() - 1);
    BOOST_CHECK(!Fixture::Sweep(manager));
    Advance(1);
    BOOST_CHECK(Fixture::Sweep(manager));
    Advance(Fixture::SweepInterval());
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(!Fixture::Sweep(manager));
}

// A record written after its transaction left (the retry that waits for a parent's lock runs on the worker, after the
// removal): nobody sees its transaction leave. The sweep finds it gone once the record's grace could have passed, and
// takes it a grace later: not before two graces after it was written.
BOOST_FIXTURE_TEST_CASE(record_written_after_the_removal_waits_two_graces, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Remove(tx, MemPoolRemovalReason::EXPIRY);
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    const auto written{Fixture::InputRecord(manager, tx->vin[0].prevout)};
    BOOST_REQUIRE(written);
    BOOST_CHECK_EQUAL(written->second, 0);
    SweepAfter(Fixture::Grace() - Fixture::SweepInterval());
    BOOST_CHECK_EQUAL(Fixture::InputRecord(manager, tx->vin[0].prevout).value().second, 0);
    SweepAfter(Fixture::SweepInterval());
    const auto found{Fixture::InputRecord(manager, tx->vin[0].prevout)};
    BOOST_REQUIRE(found);
    BOOST_CHECK_EQUAL(found->second, written->first + Fixture::Grace());
    SweepAfter(Fixture::Grace() - Fixture::SweepInterval());
    BOOST_CHECK(Fixture::InputRecord(manager, tx->vin[0].prevout));
    SweepAfter(Fixture::SweepInterval());
    BOOST_CHECK_EQUAL(mock_time, written->first + 2 * Fixture::Grace());
    BOOST_CHECK(!Fixture::InputRecord(manager, tx->vin[0].prevout));
    Fixture::SetMasternode(manager, false);
}

// The records of a transaction that conflicts with a lock go with it (RemoveConflictedTx): the request id of an input is
// made from the output it spends, as where it is written.
BOOST_FIXTURE_TEST_CASE(conflict_takes_the_input_records, LockedMempoolSetup)
{
    const auto pair{MakeConflictingPair()};
    const auto& tx{pair.first};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_REQUIRE(Fixture::InputRecord(manager, tx->vin[0].prevout));
    Fixture::RemoveConflicted(manager, *tx);
    BOOST_CHECK(!Fixture::InputRecord(manager, tx->vin[0].prevout));
    Fixture::SetMasternode(manager, false);
}

// The request id of a lock is made of the outputs spent: transactions that spend the same outputs share it. The lock of
// another such transaction takes the lock this node was creating, with the index entry of that record's own
// transaction: the transaction is named no longer as one whose lock is being created, and its removal from the mempool
// finds no record to act on.
BOOST_FIXTURE_TEST_CASE(lock_of_another_spender_takes_the_creating_record_whole, LockedMempoolSetup)
{
    const auto pair{MakeConflictingPair()};
    const auto& mine{pair.first};
    const auto& other{pair.second};
    BOOST_REQUIRE(Accepts(mine));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    const auto creating{BareLockFor(mine)};
    BOOST_REQUIRE(Fixture::RecordCreating(manager, creating));
    BOOST_REQUIRE(Fixture::CreatingIndexed(manager, mine->GetHash()));
    const auto lock{LockFor(other)};
    BOOST_REQUIRE(lock->GetRequestId() == creating->GetRequestId());
    Fixture::Verified(manager, peerman, lock);
    BOOST_CHECK(!Fixture::CreatingIndexed(manager, mine->GetHash()));
    BOOST_CHECK(!Fixture::CreatingIndexed(manager, other->GetHash()));
    BOOST_CHECK(!Fixture::CreatingRecord(manager, mine->GetHash()));
    BOOST_CHECK(Fixture::RecordCounts(manager).second == 0U);
    manager.TransactionRemovedFromMempool(mine, MemPoolRemovalReason::CONFLICT);
    BOOST_CHECK(!Fixture::CreatingRecord(manager, mine->GetHash()));
    Fixture::SetMasternode(manager, false);
}

// The record of a lock being created lives while the quorum asked to sign it is active, however long ago its
// transaction left the mempool (the record of its input goes by its grace, as before). The signing manager takes the
// signature of an active quorum whenever it comes: the record builds the lock from it as it always did, with no
// transaction at hand. The lock waits for its transaction, and the peers are asked for it.
BOOST_FIXTURE_TEST_CASE(lock_record_lives_while_its_quorum_is_active, LockedMempoolSetup)
{
    auto& sigman{*m_node.llmq_ctx->sigman};
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_REQUIRE(Fixture::InputRecord(manager, tx->vin[0].prevout));
    const auto lock{BareLockFor(tx)};
    const uint256 hash{::SerializeHash(*lock)};
    const auto named{Fixture::QuorumOf(manager, lock)};
    std::vector<std::pair<Consensus::LLMQType, uint256>> asked;
    Fixture::SetQuorumActiveHook(manager, [&](Consensus::LLMQType type, const uint256& quorum) {
        asked.emplace_back(type, quorum);
        return true;
    });
    BOOST_REQUIRE(Fixture::RecordCreating(manager, lock));
    Remove(tx, MemPoolRemovalReason::SIZELIMIT);
    BOOST_REQUIRE(Fixture::Tracked(manager, tx->GetHash()) == nullptr);
    for (int i{0}; i < 6; ++i) {
        SweepAfter(Fixture::Grace());
        BOOST_REQUIRE(Fixture::CreatingRecord(manager, tx->GetHash()));
    }
    // What the sweeps asked about: the quorum of the record, once in each
    BOOST_CHECK_EQUAL(asked.size(), 6U);
    BOOST_CHECK(std::all_of(asked.begin(), asked.end(), [&](const auto& quorum) { return quorum == named; }));
    BOOST_CHECK(!Fixture::InputRecord(manager, tx->vin[0].prevout));

    Fixture::CoverWithRecoveredSig(manager, sigman, peerman, lock);
    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK(Fixture::HasPending(manager, hash));
    BOOST_CHECK(!Fixture::CreatingRecord(manager, tx->GetHash()));
    uint256 asked_for;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked_for = txid; });
    Fixture::WorkerStep(manager, peerman);
    Fixture::SetAskPeersHook(manager, {});
    BOOST_CHECK(Fixture::HasNoTx(manager, hash));
    BOOST_CHECK(asked_for == tx->GetHash());
    Fixture::SetMasternode(manager, false);
}

// Once its quorum is no longer active, no signature of the record's lock can come. The record, written anew while the
// quorum was active, starts its grace at the next sweep it is due in, and goes when that has passed: not before.
BOOST_FIXTURE_TEST_CASE(lock_record_goes_once_its_quorum_is_not_active, LockedMempoolSetup)
{
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    const auto lock{BareLockFor(tx)};
    bool active{true};
    Fixture::SetQuorumActiveHook(manager, [&](Consensus::LLMQType, const uint256& quorum) { return active && quorum == lock->cycleHash; });
    BOOST_REQUIRE(Fixture::RecordCreating(manager, lock));
    Remove(tx, MemPoolRemovalReason::SIZELIMIT);
    SweepAfter(Fixture::Grace());
    BOOST_REQUIRE(Fixture::CreatingRecord(manager, tx->GetHash()));
    BOOST_CHECK_EQUAL(Fixture::CreatingRecord(manager, tx->GetHash()).value().first, mock_time);
    BOOST_CHECK_EQUAL(Fixture::CreatingRecord(manager, tx->GetHash()).value().second, 0);

    active = false;
    SweepAfter(Fixture::Grace());
    BOOST_REQUIRE(Fixture::CreatingRecord(manager, tx->GetHash()));
    BOOST_CHECK_EQUAL(Fixture::CreatingRecord(manager, tx->GetHash()).value().second, mock_time);
    SweepAfter(Fixture::Grace() - Fixture::SweepInterval());
    BOOST_CHECK(Fixture::CreatingRecord(manager, tx->GetHash()));
    SweepAfter(Fixture::SweepInterval());
    BOOST_CHECK(!Fixture::CreatingRecord(manager, tx->GetHash()));
    BOOST_CHECK(Fixture::RecordCounts(manager).second == 0U);
    Fixture::SetMasternode(manager, false);
}

// Beyond that a signing record is a shortcut to the lock, not a condition of it. Here the record of a lock went after
// its transaction left the mempool and the quorum it named was no longer active, and a signature for the same outputs
// comes all the same (a later quorum's): the node has neither the record nor the transaction, so it has nothing to
// build the lock of. Once the transaction is back and offered again, the lock is built from the stored signature,
// queued as every lock of the node's own, and taken in.
BOOST_FIXTURE_TEST_CASE(lock_signed_after_its_record_expired_is_built_once_the_transaction_is_back, LockedMempoolSetup)
{
    auto& sigman{*m_node.llmq_ctx->sigman};
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    const auto lock{BareLockFor(tx)};
    const uint256 hash{::SerializeHash(*lock)};
    BOOST_REQUIRE(Fixture::RecordCreating(manager, lock));
    Remove(tx, MemPoolRemovalReason::SIZELIMIT);
    SweepAfter(Fixture::Grace());
    BOOST_REQUIRE(!Fixture::CreatingRecord(manager, tx->GetHash()));
    BOOST_REQUIRE(!Fixture::InputRecord(manager, tx->vin[0].prevout));

    Fixture::CoverInput(manager, sigman, peerman, tx->vin[0].prevout, tx->GetHash());
    Fixture::CoverWithRecoveredSig(manager, sigman, peerman, lock);
    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK(!Fixture::HasPending(manager, hash));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 0U);

    BOOST_REQUIRE(Accepts(tx));
    Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
    BOOST_CHECK(Fixture::HasPending(manager, hash));
    // No record is written for a lock that is signed already
    BOOST_CHECK(!Fixture::CreatingRecord(manager, tx->GetHash()));
    Fixture::WorkerStep(manager, peerman);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(Fixture::StoredLock(manager, hash) != nullptr);
    Fixture::SetMasternode(manager, false);
}

// The signature of a lock that no record names builds the lock of a transaction the node has, on a masternode: here of
// one in its mempool whose lock it never recorded (a restart leaves no record either). The signature of an input builds
// nothing, a signature heard again finds the lock stored, and a node that is no masternode acts on neither, as before.
BOOST_FIXTURE_TEST_CASE(lock_signature_without_a_record_builds_the_lock_of_a_transaction_at_hand, LockedMempoolSetup)
{
    auto& sigman{*m_node.llmq_ctx->sigman};
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    const auto lock{LockFor(tx)};
    const uint256 hash{::SerializeHash(*lock)};
    BOOST_REQUIRE(!Fixture::CreatingRecord(manager, tx->GetHash()));
    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 0U);

    Fixture::SetMasternode(manager, true);
    Fixture::CoverInput(manager, sigman, peerman, tx->vin[0].prevout, tx->GetHash());
    Fixture::HearInputSig(manager, tx->vin[0].prevout, tx->GetHash());
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 0U);
    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK(Fixture::HasPending(manager, hash));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 1U);
    Fixture::WorkerStep(manager, peerman);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(Fixture::StoredLock(manager, hash) != nullptr);
    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 0U);
    Fixture::SetMasternode(manager, false);
}

// Without a record the node builds a lock only where it would sign by itself (ProcessTx). While the signing of mempool
// transactions is off, the signature of a lock builds no lock of a transaction that is in the mempool only, and builds
// that of a transaction the tracking has in a block of the chain. With the signing on again, the same signature builds
// the lock of the mempool transaction too.
BOOST_FIXTURE_TEST_CASE(lock_signature_without_a_record_follows_the_mempool_signing_switch, LockedMempoolSetup)
{
    const auto mined{MakeTx()};
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*mined}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    // The fixture's clock does not run behind the one the block left
    mock_time = std::max(mock_time, GetTime<std::chrono::seconds>().count());
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    // Tracked as a synced node tracks them: one as the unlocked transaction of a block, one as that of the mempool
    Fixture::Track(manager, mined, index);
    Fixture::Track(manager, tx, nullptr);
    const auto lock{LockFor(tx)};
    const auto mined_lock{LockFor(mined)};
    Fixture::SetMasternode(manager, true);

    SetMempoolSigning(false);
    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK(!Fixture::HasPending(manager, ::SerializeHash(*lock)));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 0U);
    Fixture::HearLockSig(manager, mined_lock);
    BOOST_CHECK(Fixture::HasPending(manager, ::SerializeHash(*mined_lock)));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 1U);

    SetMempoolSigning(true);
    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK(Fixture::HasPending(manager, ::SerializeHash(*lock)));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 2U);
    Fixture::SetMasternode(manager, false);
}

// The same signature for the transaction of a block while the transaction index has not reached that block yet: the
// node finds the transaction only in its tracking, and the tracking's block in the chain lets the lock be built with
// the signing of mempool transactions off.
BOOST_FIXTURE_TEST_CASE(lock_signature_builds_the_lock_of_a_tracked_block_transaction_while_the_index_is_behind, LockedMempoolSetup)
{
    const auto mined{MakeTx()};
    IndexBehind behind{m_node.chainman->ActiveChainstate()};
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*mined}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    // The fixture's clock does not run behind the one the block left
    mock_time = std::max(mock_time, GetTime<std::chrono::seconds>().count());
    SyncNode();
    Fixture::Track(manager, mined, index);
    const auto mined_lock{LockFor(mined)};
    Fixture::SetMasternode(manager, true);
    SetMempoolSigning(false);
    behind.Swap();
    uint256 indexed_in;
    CTransactionRef indexed;
    BOOST_REQUIRE(!g_txindex->FindTx(mined->GetHash(), indexed_in, indexed));
    Fixture::HearLockSig(manager, mined_lock);
    behind.Swap();
    BOOST_CHECK(Fixture::HasPending(manager, ::SerializeHash(*mined_lock)));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, /*no_tx=*/false), 1U);
    Fixture::SetMasternode(manager, false);
}

// What a sweep costs with many records. None of their transactions is in the mempool, so the first sweep looks at every
// record, asks the mempool for each and starts its grace, and the second erases each; the third finds a new set with
// nothing due, and only walks it. The times are printed for the round's log, not judged.
BOOST_FIXTURE_TEST_CASE(sweep_of_many_records_is_timed, LockedMempoolSetup)
{
    constexpr size_t INPUTS{300000};
    constexpr size_t LOCKS{50000};
    SyncNode();
    Fixture::SetMasternode(manager, true);
    const auto filled{Fixture::FillRecords(manager, INPUTS, LOCKS, mock_time)};
    BOOST_REQUIRE(filled == std::make_pair(INPUTS, LOCKS));
    const auto timed_sweep = [&](int64_t after) {
        Advance(after);
        const auto start{std::chrono::steady_clock::now()};
        BOOST_REQUIRE(Fixture::Sweep(manager));
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    };
    const auto grace_started{timed_sweep(Fixture::Grace())};
    BOOST_CHECK(Fixture::RecordCounts(manager) == filled);
    const auto erased{timed_sweep(Fixture::Grace())};
    BOOST_CHECK(Fixture::RecordCounts(manager) == std::make_pair(size_t{0}, size_t{0}));
    BOOST_REQUIRE(Fixture::FillRecords(manager, INPUTS, LOCKS, mock_time) == filled);
    const auto walked{timed_sweep(Fixture::SweepInterval())};
    BOOST_CHECK(Fixture::RecordCounts(manager) == filled);
    BOOST_TEST_MESSAGE(strprintf("SWEEP_COST inputs=%u locks=%u grace_started_ms=%d erased_ms=%d walked_ms=%d", INPUTS, LOCKS,
                                 grace_started, erased, walked));
    Fixture::SetMasternode(manager, false);
}

BOOST_AUTO_TEST_SUITE_END()

// The same chain, with the height from which locked transactions are kept still ahead. The suite above runs with
// regtest's default, 0: the rules are in force from the start.
struct LateLockedMempoolSetup : LockedMempoolSetup {
    static constexpr int KEEP_HEIGHT{140};

    LateLockedMempoolSetup() : LockedMempoolSetup(std::vector<const char*>{"-testactivationheight=islockkeep@140"}) {}

    int TipHeight() { return WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height()); }
    //! The node names its tip to the lock manager as each block is connected (ConnectTip) and at startup (init).
    //! Naming it again changes nothing.
    void NameTip() { manager.SetTipHeight(TipHeight()); }
    void MineTo(int height)
    {
        BOOST_REQUIRE_GT(height, TipHeight());
        mineBlocks(height - TipHeight());
        BOOST_REQUIRE_EQUAL(TipHeight(), height);
        // Mining moves the clock on
        mock_time = GetTime<std::chrono::seconds>().count();
        SetMockTime(mock_time);
        NameTip();
    }
};

// A plain suite whose cases name their fixture: a file holds one fixture suite, the one named after it
// (test/lint/lint-tests.py).
BOOST_AUTO_TEST_SUITE(instantsend_mempool_height_tests)

// Before the height the node acts as it did before these rules: a locked transaction is evicted like any other and
// its lock goes with it, as does the lock of a transaction that is not taken from a peer; and a lock lets no
// transaction in below the fee floor. With the tip one block below the height the rules hold: the same steps keep the
// transaction and its lock. They stay in force when the tip falls back.
BOOST_FIXTURE_TEST_CASE(nothing_is_kept_before_the_height, LateLockedMempoolSetup)
{
    BOOST_REQUIRE_EQUAL(Params().GetConsensus().nInstantSendLockedMempoolHeight, KEEP_HEIGHT);
    BOOST_REQUIRE_LT(TipHeight(), KEEP_HEIGHT - 2);
    // Until the node names a tip there is none to count from
    BOOST_CHECK(!manager.KeepsLockedTxs());
    NameTip();
    BOOST_CHECK(!manager.KeepsLockedTxs());

    const auto early{MakeTx()};
    AcceptLocked(early);
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);

    // Not taken from a peer: the lock goes
    const auto refused{MakeTx()};
    AcceptLocked(refused);
    manager.TransactionRemovedFromMempool(refused);
    BOOST_CHECK(!manager.IsLocked(refused->GetHash()));

    // The mempool fills up: the locked transaction goes, and its lock with it
    RaiseMempoolMinFee();
    BOOST_CHECK(!pool.exists(early->GetHash()));
    DeliverRemovals();
    BOOST_CHECK(!manager.IsLocked(early->GetHash()));

    const auto tx{MakeTx()};
    const auto lock{LockFor(tx)};
    BOOST_REQUIRE(Fixture::Process(manager, peerman, lock).step == LockStep::WAITING);
    BOOST_CHECK_EQUAL(RejectReason(tx), "mempool min fee not met");

    // Two blocks below the height nothing has changed ...
    MineTo(KEEP_HEIGHT - 2);
    BOOST_CHECK(!manager.KeepsLockedTxs());
    BOOST_CHECK_EQUAL(RejectReason(tx), "mempool min fee not met");

    // ... and one block below it the next block is the first under the rules
    MineTo(KEEP_HEIGHT - 1);
    BOOST_CHECK(manager.KeepsLockedTxs());
    BOOST_REQUIRE(Fixture::HasNoTx(manager, SerializeHash(*lock)));
    BOOST_REQUIRE(Accepts(tx));
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));

    Fixture::Requeue(manager, tx->GetHash());
    Fixture::WorkerStep(manager, peerman);
    BOOST_REQUIRE(manager.IsLocked(tx->GetHash()));
    // Not taken from a peer: the lock stays now
    manager.TransactionRemovedFromMempool(tx);
    BOOST_CHECK(manager.IsLocked(tx->GetHash()));

    // The rules are not taken back when the tip falls below the height again
    manager.SetTipHeight(KEEP_HEIGHT - 5);
    BOOST_CHECK(manager.KeepsLockedTxs());
}

// Before the height the node asks nothing of a transaction in its mempool (it pins nothing there then either), and it
// never asks a special transaction: not during the pause, and not where the transaction pays nothing once its fee delta
// counts, which the feerate asked in this test (at least the minimum relay fee, which is positive here) does not let
// through. The control: an ordinary transaction like the first one is left out in both ways once the rules hold.
BOOST_FIXTURE_TEST_CASE(nothing_is_asked_before_the_height_nor_of_a_special_transaction, LateLockedMempoolSetup)
{
    const auto pay_nothing = [&](const CTransaction& tx) {
        const CAmount fee{WITH_LOCK(pool.cs, return pool.info(tx.GetHash()).fee)};
        BOOST_REQUIRE_GT(fee, 0);
        pool.PrioritiseTransaction(tx.GetHash(), -fee);
    };
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    const auto early{MakeTx()};
    BOOST_REQUIRE(Accepts(early));
    {
        const PauseOn pause;
        BOOST_CHECK(!Fixture::LeavesOut(manager, *early));
    }
    pay_nothing(*early);
    BOOST_CHECK(!Fixture::LeavesOut(manager, *early));

    MineTo(KEEP_HEIGHT - 1);
    BOOST_REQUIRE(manager.KeepsLockedTxs());
    AcceptLocked(MakeTx());
    BOOST_REQUIRE_GT(PinnedUsage(), 0U);
    CMutableTransaction mtx{*MakeTx()};
    mtx.nVersion = 3;
    mtx.nType = TRANSACTION_ASSET_LOCK;
    mtx.vExtraPayload = {0x01};
    const auto special{MakeTransactionRef(mtx)};
    BOOST_REQUIRE(special->HasExtraPayloadField());
    {
        // Put there directly: what makes one valid is of no interest here
        TestMemPoolEntryHelper entry;
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(special));
    }
    const auto ordinary{MakeTx()};
    BOOST_REQUIRE(Accepts(ordinary));

    {
        const PauseOn pause;
        BOOST_CHECK(!Fixture::LeavesOut(manager, *special));
        BOOST_CHECK(LeftOut().empty());
        BOOST_CHECK(Fixture::LeavesOut(manager, *ordinary));
        BOOST_CHECK(LeftOut() == std::vector<uint256>{ordinary->GetHash()});
    }

    pay_nothing(*special);
    pay_nothing(*ordinary);
    BOOST_CHECK(!Fixture::LeavesOut(manager, *special));
    BOOST_CHECK(Fixture::LeavesOut(manager, *ordinary));
    BOOST_CHECK(LeftOut() == (std::vector<uint256>{ordinary->GetHash(), ordinary->GetHash()}));
}

// Before the height a masternode leaves nothing out, so it marks nothing and the worker has nothing to offer again; a
// special transaction is never marked. The control: an ordinary transaction is marked once the rules hold.
BOOST_FIXTURE_TEST_CASE(nothing_is_marked_before_the_height_nor_for_a_special_transaction, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    const auto early{MakeTx()};
    BOOST_REQUIRE(Accepts(early));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        BOOST_CHECK(!Fixture::LeavesOut(manager, *early));
        Fixture::ProcessTx(manager, *early, /*retroactive=*/false);
        BOOST_CHECK(!Marked(early));
        BOOST_CHECK(!pool.HasLockLeftOut());
        BOOST_CHECK_EQUAL(Fixture::Reoffer(manager), 0U);
    }
    Fixture::SetMasternode(manager, false);

    MineTo(KEEP_HEIGHT - 1);
    BOOST_REQUIRE(manager.KeepsLockedTxs());
    CMutableTransaction mtx{*MakeTx()};
    mtx.nVersion = 3;
    mtx.nType = TRANSACTION_ASSET_LOCK;
    mtx.vExtraPayload = {0x01};
    const auto special{MakeTransactionRef(mtx)};
    BOOST_REQUIRE(special->HasExtraPayloadField());
    {
        // Put there directly: what makes one valid is of no interest here
        TestMemPoolEntryHelper entry;
        LOCK2(cs_main, pool.cs);
        pool.addUnchecked(entry.Fee(10000).Time(mock_time).FromTx(special));
    }
    const auto ordinary{MakeTx()};
    BOOST_REQUIRE(Accepts(ordinary));
    Fixture::SetMasternode(manager, true);
    {
        const FeeHigh high{pool};
        BOOST_CHECK(!Fixture::LeavesOut(manager, *special));
        BOOST_CHECK(!Marked(special));
        BOOST_CHECK(Fixture::LeavesOut(manager, *ordinary));
        BOOST_CHECK(Marked(ordinary));
    }
    Fixture::SetMasternode(manager, false);
}

// The node names its tip to the lock manager right after it connects a block, not in the same step. Until it does the
// node acts as it did before the height: room is made of locked transactions too, and such a removal takes the lock
// even when the manager hears of it only once the tip is named. With the tip named, the locked transactions the
// mempool holds already are pinned at once.
BOOST_FIXTURE_TEST_CASE(rules_start_when_the_tip_is_named, LateLockedMempoolSetup)
{
    MineTo(KEEP_HEIGHT - 2);
    BOOST_CHECK(!manager.KeepsLockedTxs());

    const auto evicted{MakeTx()};
    AcceptLocked(evicted);
    Trim(0);
    BOOST_REQUIRE(!pool.exists(evicted->GetHash()));
    // The eviction raised the mempool's minimum feerate: this one pays more
    const auto held{MakeTx(/*fee=*/100000)};
    AcceptLocked(held);
    BOOST_CHECK_EQUAL(PinnedUsage(), 0U);

    // The block one below the height is connected: the rules start with it, before any listener is told of the tip
    mineBlocks(1);
    BOOST_REQUIRE_EQUAL(TipHeight(), KEEP_HEIGHT - 1);
    mock_time = GetTime<std::chrono::seconds>().count();
    SetMockTime(mock_time);
    BOOST_CHECK(manager.KeepsLockedTxs());
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    TrimWithReview(0);
    BOOST_CHECK(pool.exists(held->GetHash()));

    // The removal the mempool made before the tip was named, heard of after it
    DeliverRemovals();
    BOOST_CHECK(!manager.IsLocked(evicted->GetHash()));
    BOOST_CHECK(manager.IsLocked(held->GetHash()));
}

// Before the height a transaction that arrives while its lock is processed is not looked for a second time: the lock
// goes to the queue of those that wait, and a full queue drops it, as it always did. From the height on the second
// look finds the transaction, and the lock is stored.
BOOST_FIXTURE_TEST_CASE(full_queue_drops_a_lock_before_the_height_as_before, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    Fixture::Seed(manager, true, 1024);
    const auto tx{MakeTx()};
    const auto lock{LockFor(tx)};
    Fixture::SetAfterLookupHook(manager, [&] { BOOST_REQUIRE(Accepts(tx)); });
    BOOST_CHECK(Fixture::Process(manager, peerman, lock).step == LockStep::DROPPED);
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_CHECK(pool.exists(tx->GetHash()));
    BOOST_CHECK(!manager.IsLocked(tx->GetHash()));
    BOOST_CHECK(!Fixture::HasNoTx(manager, SerializeHash(*lock)));

    // The control: the same steps once the rules are in force
    MineTo(KEEP_HEIGHT - 1);
    BOOST_REQUIRE(manager.KeepsLockedTxs());
    const auto tx2{MakeTx()};
    const auto lock2{LockFor(tx2)};
    Fixture::SetAfterLookupHook(manager, [&] { BOOST_REQUIRE(Accepts(tx2)); });
    BOOST_CHECK(Fixture::Process(manager, peerman, lock2).step == LockStep::STORED);
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_CHECK(manager.IsLocked(tx2->GetHash()));
    BOOST_CHECK_EQUAL(Fixture::Size(manager, true), 1024U);
}

// When the arrival of its transaction is announced, a waiting lock removes whatever spends its inputs in the mempool
// now, also a transaction that holds a stored lock, and that lock goes with the transaction: before the height and
// from it on, as it always was. The notice can come late: the transaction it names may have left the mempool since.
BOOST_FIXTURE_TEST_CASE(late_notice_of_arrival_removes_the_other_spender_as_before, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    SyncNode();

    for (const bool keeps : {false, true}) {
        if (keeps) MineTo(KEEP_HEIGHT - 1);
        BOOST_REQUIRE_EQUAL(manager.KeepsLockedTxs(), keeps);
        const auto [late, current]{MakeConflictingPair()};

        const auto waiting{LockFor(late)};
        BOOST_REQUIRE(Fixture::Process(manager, peerman, waiting).step == LockStep::WAITING);
        // The recovered signature of these inputs covers the waiting lock: the other one is taken in without one
        AcceptLocked(current, /*covered=*/false);

        manager.TransactionAddedToMempool(peerman, late);
        BOOST_CHECK(Fixture::HasPending(manager, SerializeHash(*waiting)));
        BOOST_CHECK(!pool.exists(current->GetHash()));
        DeliverRemovals();
        BOOST_CHECK(!manager.IsLocked(current->GetHash()));
    }
}

// A waiting lock leaves the queue of those that wait when it is queued for its checks, and frees its place there, and
// an old waiting lock is swept whether its transaction is in the mempool or not: before the height and from it on, as
// it always was. Only the mempool differs: from the height on it keeps the transaction a lock waits for.
BOOST_FIXTURE_TEST_CASE(waiting_lock_is_queued_and_swept_as_before, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());

    for (const bool keeps : {false, true}) {
        if (keeps) MineTo(KEEP_HEIGHT - 1);
        BOOST_REQUIRE_EQUAL(manager.KeepsLockedTxs(), keeps);
        const auto tx{MakeTx()};
        const auto lock{LockFor(tx)};
        BOOST_REQUIRE(Fixture::Process(manager, peerman, lock).step == LockStep::WAITING);
        const size_t waiting{Fixture::Size(manager, true)};
        const uint64_t pinned{PinnedUsage()};
        BOOST_REQUIRE(Accepts(tx));
        BOOST_CHECK_EQUAL(PinnedUsage() > pinned, keeps);
        // Queued for its checks, as the notice of its transaction's arrival queues it
        Fixture::Retry(manager, tx);
        BOOST_CHECK(Fixture::HasPending(manager, SerializeHash(*lock)));
        BOOST_CHECK_EQUAL(Fixture::Size(manager, true), waiting - 1);
        BOOST_CHECK(!manager.IsWaitingForTx(tx->GetHash()));

        // An old lock whose transaction is in the mempool: the next lock's sweep takes it
        const auto old_tx{MakeTx()};
        const auto old_lock{LockFor(old_tx)};
        BOOST_REQUIRE(Fixture::Process(manager, peerman, old_lock).step == LockStep::WAITING);
        BOOST_REQUIRE(Accepts(old_tx));
        Advance(60 * 60 + 1);
        BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(MakeTx())).step == LockStep::WAITING);
        BOOST_CHECK(!Fixture::HasNoTx(manager, SerializeHash(*old_lock)));
    }
}

// Before the height a transaction evicted between its lock's look for it and the lock being stored loses the lock when
// the removal is heard of, and the peers are not asked for it, as it always was. From the height on the lock waits for
// the transaction and the peers are asked for it (transaction_leaves_before_its_lock_is_stored).
BOOST_FIXTURE_TEST_CASE(eviction_before_its_lock_is_stored_takes_the_lock_before_the_height, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    std::vector<uint256> asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked.push_back(txid); });
    Fixture::SetAfterLookupHook(manager, [&] { Trim(0); });
    const auto outcome{Fixture::Process(manager, peerman, LockFor(tx))};
    Fixture::SetAfterLookupHook(manager, {});
    BOOST_CHECK(outcome.step == LockStep::STORED);
    BOOST_CHECK(!outcome.asked_tx);
    BOOST_CHECK(asked.empty());
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    BOOST_REQUIRE(manager.IsLocked(tx->GetHash()));
    DeliverRemovals();
    BOOST_CHECK(!manager.IsLocked(tx->GetHash()));
}

// Before the height a removal takes the lock of its transaction whenever it is heard of, as it always did: a lock
// stored after a conflict's removal goes when the removal is delivered, though the transaction is back in the mempool.
// From the height on such a removal takes nothing (removal_takes_the_lock_of_a_transaction_that_is_gone).
BOOST_FIXTURE_TEST_CASE(old_removal_takes_a_lock_stored_later_before_the_height, LateLockedMempoolSetup)
{
    MineTo(KEEP_HEIGHT - 2);
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    WITH_LOCK(pool.cs, pool.removeRecursive(*tx, MemPoolRemovalReason::CONFLICT));
    SyncWithValidationInterfaceQueue();
    decltype(recorder.removed) removed;
    WITH_LOCK(recorder.mutex, removed.swap(recorder.removed));
    BOOST_REQUIRE(Accepts(tx));
    const auto lock{LockFor(tx)};
    BOOST_REQUIRE(Fixture::Process(manager, peerman, lock).step == LockStep::STORED);
    BOOST_REQUIRE(pool.exists(tx->GetHash()));
    for (const auto& [removed_tx, reason] : removed) manager.TransactionRemovedFromMempool(removed_tx, reason);
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*lock)) == nullptr);
}

// The notice of a removal is sent before the height and taken up as the rules start: which rules apply is decided
// where the notice is acted on, under the mempool's lock, together with whether the transaction is there. It came back
// meanwhile, with its lock, and keeps it, as the rules say. (In the r5 code the rules were looked at before the
// mempool's lock was taken, and such a notice took the lock of a transaction that was back.) The control: the same
// notice before the height takes the lock (old_removal_takes_a_lock_stored_later_before_the_height).
BOOST_FIXTURE_TEST_CASE(removal_taken_up_as_the_rules_start_is_decided_under_them, LateLockedMempoolSetup)
{
    MineTo(KEEP_HEIGHT - 2);
    const auto tx{MakeTx()};
    const auto lock{AcceptLocked(tx)};
    WITH_LOCK(pool.cs, pool.removeRecursive(*tx, MemPoolRemovalReason::CONFLICT));
    SyncWithValidationInterfaceQueue();
    decltype(recorder.removed) removed;
    WITH_LOCK(recorder.mutex, removed.swap(recorder.removed));
    BOOST_REQUIRE_EQUAL(removed.size(), 1U);
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    // While the notice is taken up the rules start, and the transaction comes back
    bool started{false};
    Fixture::SetRemovalHook(manager, [&] {
        if (started) return;
        started = true;
        mineBlocks(1);
        BOOST_REQUIRE(manager.KeepsLockedTxs());
        BOOST_REQUIRE(Accepts(tx));
    });
    manager.TransactionRemovedFromMempool(removed.front().first, removed.front().second);
    BOOST_REQUIRE(started);
    BOOST_CHECK(pool.exists(tx->GetHash()));
    BOOST_CHECK(Fixture::StoredLock(manager, SerializeHash(*lock)) != nullptr);
    BOOST_CHECK_GT(PinnedUsage(), 0U);
}

// A verified lock taken out of the no-tx queue before the height, whose transaction is in the mempool, keeps that
// transaction should the rules start before the lock is processed.
BOOST_FIXTURE_TEST_CASE(requeued_lock_keeps_its_transaction_as_the_rules_start, LateLockedMempoolSetup)
{
    MineTo(KEEP_HEIGHT - 2);
    const auto tx{MakeTx()};
    const auto lock{LockFor(tx)};
    BOOST_REQUIRE(Fixture::Process(manager, peerman, lock).step == LockStep::WAITING);
    BOOST_REQUIRE(Accepts(tx));
    // The transaction arrived: the lock leaves the no-tx queue for its checks, as it always did
    Fixture::Requeue(manager, tx->GetHash());
    BOOST_REQUIRE(!manager.IsWaitingForTx(tx->GetHash()));
    mineBlocks(1);
    BOOST_REQUIRE(manager.KeepsLockedTxs());
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    Trim(0);
    BOOST_CHECK(pool.exists(tx->GetHash()));
}

// Before the height the entry a child leaves for its parent stays empty when the parent arrives, as it always did:
// a later lock's search for conflicting blocks finds what it found before. From the height on it is filled in.
BOOST_FIXTURE_TEST_CASE(parent_tracking_stays_empty_before_the_height, LateLockedMempoolSetup)
{
    MineTo(KEEP_HEIGHT - 2);
    const auto parent{MakeTx()};
    const auto child{MakeChild(parent)};
    Fixture::Track(manager, child, nullptr);
    Fixture::Track(manager, parent, nullptr);
    BOOST_CHECK(!Fixture::OutpointOwner(manager, parent->vin[0].prevout));

    MineTo(KEEP_HEIGHT - 1);
    const auto later_parent{MakeTx()};
    const auto later_child{MakeChild(later_parent)};
    Fixture::Track(manager, later_child, nullptr);
    Fixture::Track(manager, later_parent, nullptr);
    const auto owner{Fixture::OutpointOwner(manager, later_parent->vin[0].prevout)};
    BOOST_CHECK(owner && *owner == later_parent->GetHash());
}

// Before the height an unlocked transaction stays tracked when it leaves the mempool or is not taken from a peer, and
// removing a tracked transaction takes the index entry of the outpoint it spends even when the entry names another
// spender, as it always was: a later lock's search for conflicting blocks finds what it found before. From the height
// on the tracking ends with the mempool, and the entry stays with the transaction it names
// (tracking_ends_with_the_mempool).
BOOST_FIXTURE_TEST_CASE(tracking_is_as_before_until_the_height, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());

    for (const bool keeps : {false, true}) {
        if (keeps) MineTo(KEEP_HEIGHT - 1);
        BOOST_REQUIRE_EQUAL(manager.KeepsLockedTxs(), keeps);
        const auto removed{MakeTx()};
        Fixture::Track(manager, removed, nullptr);
        manager.TransactionRemovedFromMempool(removed, MemPoolRemovalReason::EXPIRY);
        BOOST_CHECK_EQUAL(Fixture::IsNonLocked(manager, removed->GetHash()), !keeps);
        const auto refused{MakeTx()};
        Fixture::Track(manager, refused, nullptr);
        manager.TransactionRemovedFromMempool(refused);
        BOOST_CHECK_EQUAL(Fixture::IsNonLocked(manager, refused->GetHash()), !keeps);

        // Two tracked spenders of one coin: the index names the first
        const auto [named, other]{MakeConflictingPair()};
        Fixture::Track(manager, named, nullptr);
        Fixture::Track(manager, other, nullptr);
        BOOST_REQUIRE(Fixture::OutpointOwner(manager, named->vin[0].prevout) == named->GetHash());
        Fixture::Untrack(manager, other->GetHash(), /*keep_mined=*/false);
        BOOST_CHECK_EQUAL(Fixture::OutpointOwner(manager, named->vin[0].prevout).has_value(), keeps);
    }
}

// A lock that cannot be read as the rules start stops neither them nor the block they start with: the entry is pinned,
// and the node is asked to stop.
BOOST_FIXTURE_TEST_CASE(unreadable_lock_as_the_rules_start_stops_the_node_in_order, LateLockedMempoolSetup)
{
    // The node's way of asking itself to stop, as the daemon sets it up
    BOOST_REQUIRE(InitShutdownState());
    MineTo(KEEP_HEIGHT - 2);
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    Fixture::SetReadHook(manager, [](std::string_view read) { if (read == "active") throw dbwrapper_error("unreadable for the test"); });
    BOOST_CHECK_NO_THROW(mineBlocks(1));
    Fixture::SetReadHook(manager, {});
    BOOST_CHECK(manager.KeepsLockedTxs());
    BOOST_CHECK_GT(PinnedUsage(), 0U);
    BOOST_CHECK(ShutdownRequested());
    AbortShutdown();
}

// Before the height a transaction that left the mempool without a lock stays tracked, and the lock of a parent puts it
// on retry. Offered again in every round of the worker, it would write its signing records anew each time, and they
// would never expire: its retry ends instead, nothing is written, and its records go with their grace. One that is in
// the mempool is retried as before.
BOOST_FIXTURE_TEST_CASE(retry_ends_for_a_transaction_that_left_the_mempool, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    const auto gone{MakeTx()};
    const auto here{MakeTx()};
    BOOST_REQUIRE(Accepts(gone));
    BOOST_REQUIRE(Accepts(here));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    for (const auto& tx : {gone, here}) {
        Fixture::Track(manager, tx, nullptr);
        Fixture::ProcessTx(manager, *tx, /*retroactive=*/false);
        BOOST_REQUIRE(Fixture::InputRecord(manager, tx->vin[0].prevout));
    }
    Remove(gone, MemPoolRemovalReason::SIZELIMIT);
    BOOST_REQUIRE(Fixture::Tracked(manager, gone->GetHash()) != nullptr);
    const auto left{Fixture::InputRecord(manager, gone->vin[0].prevout)};
    BOOST_REQUIRE(left);
    BOOST_REQUIRE_EQUAL(left->second, mock_time);
    Fixture::AddPendingRetry(manager, gone->GetHash());
    Fixture::AddPendingRetry(manager, here->GetHash());

    Advance(1);
    Fixture::RetryPending(manager);
    BOOST_CHECK(!Fixture::PendingRetry(manager, gone->GetHash()));
    BOOST_CHECK(Fixture::PendingRetry(manager, here->GetHash()));
    BOOST_CHECK(Fixture::InputRecord(manager, gone->vin[0].prevout) == left);
    BOOST_CHECK_EQUAL(Fixture::InputRecord(manager, here->vin[0].prevout).value().first, mock_time);

    SweepAfter(Fixture::Grace() - 1);
    Fixture::RetryPending(manager);
    BOOST_CHECK(!Fixture::InputRecord(manager, gone->vin[0].prevout));
    BOOST_CHECK(Fixture::InputRecord(manager, here->vin[0].prevout));
    Fixture::SetMasternode(manager, false);
}

// A child that waits for the lock of its parent is mined while InstantSend is off: its block is not looked at, so the
// tracking does not know the block. Every output of it is spent by a block (its own block, here), so the coins no
// longer show it either: the transaction index does. When the parent's lock comes, it puts the child on retry, and the
// retry reaches it as it always did: the node takes part in the child's lock, and the tracking learns the block.
BOOST_FIXTURE_TEST_CASE(retry_reaches_a_mined_transaction_whose_outputs_are_spent, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    const auto parent{MakeTx()};
    const auto child{MakeChild(parent)};
    const auto spender{MakeChild(child)};
    BOOST_REQUIRE(Accepts(parent));
    BOOST_REQUIRE(Accepts(child));
    SyncNode();
    Fixture::Track(manager, parent, nullptr);
    Fixture::Track(manager, child, nullptr);
    BOOST_REQUIRE_EQUAL(Fixture::Children(manager, parent->GetHash()), 1U);

    SetInstantSend(false);
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*parent}, CMutableTransaction{*child}, CMutableTransaction{*spender}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    BOOST_REQUIRE_EQUAL(block.vtx.size(), 4U);
    BOOST_REQUIRE(!pool.exists(child->GetHash()));
    BOOST_REQUIRE(Fixture::UnspentInChain(manager, *child) == nullptr);
    // The node hears of the removals and of the block, as it does: neither tells the tracking where the child is
    DeliverRemovals();
    manager.BlockConnected(std::make_shared<const CBlock>(block), index);
    BOOST_REQUIRE(Fixture::Tracked(manager, child->GetHash()) != nullptr);
    BOOST_REQUIRE(!Fixture::IsMined(manager, child->GetHash()));

    SetInstantSend(true);
    Fixture::SetMasternode(manager, true);
    IndexWaitSynced(*g_txindex);
    BOOST_REQUIRE(Fixture::Process(manager, peerman, LockFor(parent)).step == LockStep::STORED);
    BOOST_REQUIRE(Fixture::PendingRetry(manager, child->GetHash()));
    BOOST_REQUIRE(!Fixture::InputRequested(manager, child->vin[0].prevout));
    Fixture::RetryPending(manager);
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(Fixture::InputRequested(manager, child->vin[0].prevout));
    BOOST_CHECK(Fixture::PendingRetry(manager, child->GetHash()));
    BOOST_CHECK(Fixture::IsMined(manager, child->GetHash()));
}

// The transaction index hears of a block after the block is connected. Until it has read up to the tip, that it does
// not have a transaction is no answer: the retry of one the coins do not show is neither given up nor offered, and
// goes on once the index has the block. One with an unspent output does not wait for the index: the coins show it.
BOOST_FIXTURE_TEST_CASE(retry_waits_until_the_transaction_index_has_the_tip, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    const auto tx{MakeTx()};
    const auto spender{MakeChild(tx)};
    const auto seen{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    BOOST_REQUIRE(Accepts(seen));
    SyncNode();
    for (const auto& waiting : {tx, seen}) {
        Fixture::Track(manager, waiting, nullptr);
        Fixture::AddPendingRetry(manager, waiting->GetHash());
    }
    IndexWaitSynced(*g_txindex);

    // The notices of the block wait behind this one: the index does not hear of the block until it is let go (it is,
    // however the case ends)
    std::promise<void> holding;
    std::promise<void> let_go;
    struct LetGo {
        std::promise<void>& promise;
        bool done{false};
        void Now()
        {
            if (!done) promise.set_value();
            done = true;
        }
        ~LetGo() { Now(); }
    } release{let_go};
    CallFunctionInValidationInterfaceQueue([&holding, wait = let_go.get_future().share()] {
        holding.set_value();
        wait.wait();
    });
    holding.get_future().wait();
    SetInstantSend(false);
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*tx}, CMutableTransaction{*spender}, CMutableTransaction{*seen}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    BOOST_REQUIRE_EQUAL(block.vtx.size(), 4U);
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    BOOST_REQUIRE(Fixture::UnspentInChain(manager, *tx) == nullptr);
    BOOST_REQUIRE(Fixture::UnspentInChain(manager, *seen) == index);
    manager.BlockConnected(std::make_shared<const CBlock>(block), index);
    SetInstantSend(true);
    Fixture::SetMasternode(manager, true);
    Fixture::RetryPending(manager);
    BOOST_CHECK(Fixture::InputRequested(manager, seen->vin[0].prevout));
    BOOST_CHECK(Fixture::IsMined(manager, seen->GetHash()));
    BOOST_CHECK(Fixture::PendingRetry(manager, tx->GetHash()));
    BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(!Fixture::IsMined(manager, tx->GetHash()));

    release.Now();
    IndexWaitSynced(*g_txindex);
    Fixture::RetryPending(manager);
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(Fixture::PendingRetry(manager, tx->GetHash()));
    BOOST_CHECK(Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(Fixture::IsMined(manager, tx->GetHash()));
}

// The transaction index keeps the entry of a block that left the chain. A transaction it still shows in such a block,
// which is in neither the mempool nor the chain, is not offered: with the index at the tip its retry ends, and the
// tracking learns no block.
BOOST_FIXTURE_TEST_CASE(retry_ends_for_a_transaction_the_index_shows_in_a_block_off_the_chain, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    const auto tx{MakeTx()};
    const auto spender{MakeChild(tx)};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::Track(manager, tx, nullptr);

    SetInstantSend(false);
    const CBlock block{CreateAndProcessBlock({CMutableTransaction{*tx}, CMutableTransaction{*spender}}, pay_to)};
    CBlockIndex* const index{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
    BOOST_REQUIRE(index->GetBlockHash() == block.GetHash());
    BOOST_REQUIRE_EQUAL(block.vtx.size(), 3U);
    // The block leaves the chain; its transactions, back in the mempool, leave that too; another block comes
    BlockValidationState state;
    BOOST_REQUIRE(m_node.chainman->ActiveChainstate().InvalidateBlock(state, index));
    BOOST_REQUIRE(WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip()) == index->pprev);
    BOOST_REQUIRE(pool.exists(tx->GetHash()));
    Remove(tx, MemPoolRemovalReason::SIZELIMIT);
    BOOST_REQUIRE(!pool.exists(tx->GetHash()));
    BOOST_REQUIRE(!pool.exists(spender->GetHash()));
    const CBlock next{CreateAndProcessBlock({}, pay_to)};
    BOOST_REQUIRE(WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip()->GetBlockHash()) == next.GetHash());
    BOOST_REQUIRE(next.GetHash() != block.GetHash());
    IndexWaitSynced(*g_txindex);
    uint256 indexed_in;
    CTransactionRef indexed;
    BOOST_REQUIRE(g_txindex->FindTx(tx->GetHash(), indexed_in, indexed));
    BOOST_REQUIRE(indexed_in == block.GetHash());
    BOOST_REQUIRE(Fixture::Tracked(manager, tx->GetHash()) != nullptr);
    BOOST_REQUIRE(Fixture::UnspentInChain(manager, *tx) == nullptr);

    Fixture::AddPendingRetry(manager, tx->GetHash());
    SetInstantSend(true);
    Fixture::SetMasternode(manager, true);
    Fixture::RetryPending(manager);
    Fixture::SetMasternode(manager, false);
    BOOST_CHECK(!Fixture::PendingRetry(manager, tx->GetHash()));
    BOOST_CHECK(!Fixture::InputRequested(manager, tx->vin[0].prevout));
    BOOST_CHECK(!Fixture::IsMined(manager, tx->GetHash()));
}

// Before the height the tracking still holds a transaction that left the mempool without a lock: the signature of its
// lock that comes after the record expired builds the lock from it, as the record did before. The lock waits for its
// transaction, and the peers are asked for it.
BOOST_FIXTURE_TEST_CASE(lock_signed_after_its_record_expired_is_built_of_the_tracked_transaction, LateLockedMempoolSetup)
{
    NameTip();
    BOOST_REQUIRE(!manager.KeepsLockedTxs());
    const auto tx{MakeTx()};
    BOOST_REQUIRE(Accepts(tx));
    SyncNode();
    Fixture::SetMasternode(manager, true);
    Fixture::Track(manager, tx, nullptr);
    const auto lock{LockFor(tx)};
    const uint256 hash{::SerializeHash(*lock)};
    BOOST_REQUIRE(Fixture::RecordCreating(manager, lock));
    Remove(tx, MemPoolRemovalReason::SIZELIMIT);
    BOOST_REQUIRE(Fixture::Tracked(manager, tx->GetHash()) != nullptr);
    SweepAfter(Fixture::Grace());
    BOOST_REQUIRE(!Fixture::CreatingRecord(manager, tx->GetHash()));

    Fixture::HearLockSig(manager, lock);
    BOOST_CHECK(Fixture::HasPending(manager, hash));
    uint256 asked;
    Fixture::SetAskPeersHook(manager, [&](const uint256& txid) { asked = txid; });
    Fixture::WorkerStep(manager, peerman);
    Fixture::SetAskPeersHook(manager, {});
    BOOST_CHECK(Fixture::HasNoTx(manager, hash));
    BOOST_CHECK(asked == tx->GetHash());
    Fixture::SetMasternode(manager, false);
}

struct KeepHeightDevNetSetup : BasicTestingSetup {
    KeepHeightDevNetSetup() : BasicTestingSetup(CBaseChainParams::DEVNET, {"-devnet=islock-keep-tests", "-listen=0", "-islockkeepheight=4000"}) {}
};

// The height is unset on the release networks and on a devnet, where only its argument sets it; regtest keeps locked
// transactions from the start.
BOOST_FIXTURE_TEST_CASE(height_is_set_on_regtest_and_by_a_devnet_argument_only, KeepHeightDevNetSetup)
{
    constexpr int never{std::numeric_limits<int>::max()};
    BOOST_CHECK_EQUAL(Params().GetConsensus().nInstantSendLockedMempoolHeight, 4000);

    ArgsManager plain;
    BOOST_CHECK_EQUAL(CreateChainParams(plain, CBaseChainParams::DEVNET)->GetConsensus().nInstantSendLockedMempoolHeight, never);
    ArgsManager args;
    args.ForceSetArg("-islockkeepheight", "4000");
    for (const std::string& chain : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET}) {
        BOOST_CHECK_EQUAL(CreateChainParams(plain, chain)->GetConsensus().nInstantSendLockedMempoolHeight, never);
        BOOST_CHECK_EQUAL(CreateChainParams(args, chain)->GetConsensus().nInstantSendLockedMempoolHeight, never);
    }
    BOOST_CHECK_EQUAL(CreateChainParams(args, CBaseChainParams::REGTEST)->GetConsensus().nInstantSendLockedMempoolHeight, 0);

    // What is no height is refused: the largest int would silently mean never
    for (const std::string value : {"", "-1", "abc", "4000x", "2147483647", "2147483648"}) {
        ArgsManager bad;
        bad.ForceSetArg("-islockkeepheight", value);
        BOOST_CHECK_EXCEPTION(CreateChainParams(bad, CBaseChainParams::DEVNET), std::runtime_error,
                              HasReason("Invalid value of islockkeepheight (" + value + ")"));
    }
    ArgsManager zero;
    zero.ForceSetArg("-islockkeepheight", "0");
    BOOST_CHECK_EQUAL(CreateChainParams(zero, CBaseChainParams::DEVNET)->GetConsensus().nInstantSendLockedMempoolHeight, 0);
}

BOOST_AUTO_TEST_SUITE_END()
