// Copyright (c) 2019-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <llmq/instantsend.h>
#include <evo/cbtx.h>

#include <llmq/chainlocks.h>
#include <llmq/commitment.h>
#include <llmq/options.h>
#include <llmq/quorums.h>
#include <llmq/signing_shares.h>

#include <bls/bls_batchverifier.h>
#include <chainparams.h>
#include <consensus/validation.h>
#include <dbwrapper.h>
#include <index/txindex.h>
#include <masternode/sync.h>
#include <net_processing.h>
#include <node/blockstorage.h>
#include <node/storage_error.h>
#include <policy/policy.h>
#include <shutdown.h>
#include <spork.h>
#include <txmempool.h>
#include <util/check.h>
#include <util/irange.h>
#include <util/overflow.h>
#include <util/ranges.h>
#include <util/system.h>
#include <util/thread.h>
#include <validation.h>
#include <validationinterface.h>

#include <algorithm>
#include <future>
#include <map>
#include <memory>
#include <tuple>
#include <utility>

#include <cxxtimer.hpp>

namespace llmq
{

static const std::string_view INPUTLOCK_REQUESTID_PREFIX = "inlock";
static const std::string_view ISLOCK_REQUESTID_PREFIX = "islock";

namespace {
/** What validation and the mempool ask about locks is read from the lock database, often in the middle of a change to
 *  the mempool or the chain. A storage error there must not reach them: the node stops in order (HandleStorageError
 *  names the way out) and, until it does, gets the answer that removes nothing. */
template <typename T, typename Ask>
T AnswerOrStop(Ask&& ask, T if_unreadable, const char* where)
{
    try {
        return ask();
    } catch (const dbwrapper_error&) {
        HandleStorageError(std::current_exception(), where);
        return if_unreadable;
    }
}
} // namespace

static const std::string_view DB_ISLOCK_BY_HASH = "is_i";
static const std::string_view DB_HASH_BY_TXID = "is_tx";
static const std::string_view DB_HASH_BY_OUTPOINT = "is_in";
static const std::string_view DB_MINED_BY_HEIGHT_AND_HASH = "is_m";
static const std::string_view DB_ARCHIVED_BY_HEIGHT_AND_HASH = "is_a1";
static const std::string_view DB_ARCHIVED_BY_HASH = "is_a2";

static const std::string_view DB_VERSION = "is_v";

uint256 CInstantSendLock::GetRequestId() const
{
    CHashWriter hw(SER_GETHASH, 0);
    hw << ISLOCK_REQUESTID_PREFIX;
    hw << inputs;
    return hw.GetHash();
}

////////////////


CInstantSendDb::CInstantSendDb(bool unitTests, bool fWipe) :
    db(std::make_unique<CDBWrapper>(unitTests ? "" : (gArgs.GetDataDirNet() / "llmq/isdb"), 32 << 20, unitTests, fWipe))
{
    Upgrade(unitTests);
}

CInstantSendDb::~CInstantSendDb() = default;

void CInstantSendDb::Upgrade(bool unitTests)
{
    LOCK(cs_db);
    int v{0};
    if (!db->Read(DB_VERSION, v) || v < CInstantSendDb::CURRENT_VERSION) {
        // Wipe db
        db.reset();
        db = std::make_unique<CDBWrapper>(unitTests ? "" : (gArgs.GetDataDirNet() / "llmq/isdb"), 32 << 20, unitTests,
                                          /*fWipe=*/true);
        CDBBatch batch(*db);
        batch.Write(DB_VERSION, CInstantSendDb::CURRENT_VERSION);
        // Sync DB changes to disk
        db->WriteBatch(batch, /*fSync=*/true);
        batch.Clear();
    }
}

void CInstantSendDb::WriteNewInstantSendLock(const uint256& hash, const CInstantSendLock& islock)
{
    LOCK(cs_db);
    CDBBatch batch(*db);
    batch.Write(std::make_tuple(DB_ISLOCK_BY_HASH, hash), islock);
    batch.Write(std::make_tuple(DB_HASH_BY_TXID, islock.txid), hash);
    for (const auto& in : islock.inputs) {
        batch.Write(std::make_tuple(DB_HASH_BY_OUTPOINT, in), hash);
    }
    db->WriteBatch(batch);

    islockCache.insert(hash, std::make_shared<CInstantSendLock>(islock));
    txidCache.insert(islock.txid, hash);
    for (const auto& in : islock.inputs) {
        outpointCache.insert(in, hash);
    }
}

void CInstantSendDb::RemoveInstantSendLock(CDBBatch& batch, const uint256& hash, CInstantSendLockPtr islock, bool keep_cache)
{
    AssertLockHeld(cs_db);
    if (!islock) {
        islock = GetInstantSendLockByHashInternal(hash, false);
        if (!islock) {
            return;
        }
    }

    batch.Erase(std::make_tuple(DB_ISLOCK_BY_HASH, hash));
    batch.Erase(std::make_tuple(DB_HASH_BY_TXID, islock->txid));
    for (auto& in : islock->inputs) {
        batch.Erase(std::make_tuple(DB_HASH_BY_OUTPOINT, in));
    }

    if (!keep_cache) {
        islockCache.erase(hash);
        txidCache.erase(islock->txid);
        for (const auto& in : islock->inputs) {
            outpointCache.erase(in);
        }
    }
}

static std::tuple<std::string, uint32_t, uint256> BuildInversedISLockKey(std::string_view k, int nHeight, const uint256& islockHash)
{
    return std::make_tuple(std::string{k}, htobe32(std::numeric_limits<uint32_t>::max() - nHeight), islockHash);
}

void CInstantSendDb::WriteInstantSendLockMined(const uint256& hash, int nHeight)
{
    LOCK(cs_db);
    CDBBatch batch(*db);
    WriteInstantSendLockMined(batch, hash, nHeight);
    db->WriteBatch(batch);
}

void CInstantSendDb::WriteInstantSendLockMined(CDBBatch& batch, const uint256& hash, int nHeight)
{
    AssertLockHeld(cs_db);
    batch.Write(BuildInversedISLockKey(DB_MINED_BY_HEIGHT_AND_HASH, nHeight, hash), true);
}

void CInstantSendDb::RemoveInstantSendLockMined(CDBBatch& batch, const uint256& hash, int nHeight)
{
    AssertLockHeld(cs_db);
    batch.Erase(BuildInversedISLockKey(DB_MINED_BY_HEIGHT_AND_HASH, nHeight, hash));
}

void CInstantSendDb::WriteInstantSendLockArchived(CDBBatch& batch, const uint256& hash, int nHeight)
{
    AssertLockHeld(cs_db);
    batch.Write(BuildInversedISLockKey(DB_ARCHIVED_BY_HEIGHT_AND_HASH, nHeight, hash), true);
    batch.Write(std::make_tuple(DB_ARCHIVED_BY_HASH, hash), true);
}

std::unordered_map<uint256, CInstantSendLockPtr, StaticSaltedHasher> CInstantSendDb::RemoveConfirmedInstantSendLocks(int nUntilHeight)
{
    LOCK(cs_db);
    if (nUntilHeight <= best_confirmed_height) {
        LogPrint(BCLog::ALL, "CInstantSendDb::%s -- Attempting to confirm height %d, however we've already confirmed height %d. This should never happen.\n", __func__,
                 nUntilHeight, best_confirmed_height);
        return {};
    }
    best_confirmed_height = nUntilHeight;

    auto it = std::unique_ptr<CDBIterator>(db->NewIterator());

    auto firstKey = BuildInversedISLockKey(DB_MINED_BY_HEIGHT_AND_HASH, nUntilHeight, uint256());

    it->Seek(firstKey);

    CDBBatch batch(*db);
    std::unordered_map<uint256, CInstantSendLockPtr, StaticSaltedHasher> ret;
    while (it->Valid()) {
        decltype(firstKey) curKey;
        if (!it->GetKey(curKey) || std::get<0>(curKey) != DB_MINED_BY_HEIGHT_AND_HASH) {
            break;
        }
        uint32_t nHeight = std::numeric_limits<uint32_t>::max() - be32toh(std::get<1>(curKey));
        if (nHeight > uint32_t(nUntilHeight)) {
            break;
        }

        auto& islockHash = std::get<2>(curKey);

        if (auto islock = GetInstantSendLockByHashInternal(islockHash, false)) {
            RemoveInstantSendLock(batch, islockHash, islock);
            ret.try_emplace(islockHash, std::move(islock));
        }

        // archive the islock hash, so that we're still able to check if we've seen the islock in the past
        WriteInstantSendLockArchived(batch, islockHash, nHeight);

        batch.Erase(curKey);

        it->Next();
    }

    db->WriteBatch(batch);

    return ret;
}

void CInstantSendDb::RemoveArchivedInstantSendLocks(int nUntilHeight)
{
    LOCK(cs_db);
    if (nUntilHeight <= 0) {
        return;
    }

    auto it = std::unique_ptr<CDBIterator>(db->NewIterator());

    auto firstKey = BuildInversedISLockKey(DB_ARCHIVED_BY_HEIGHT_AND_HASH, nUntilHeight, uint256());

    it->Seek(firstKey);

    CDBBatch batch(*db);
    while (it->Valid()) {
        decltype(firstKey) curKey;
        if (!it->GetKey(curKey) || std::get<0>(curKey) != DB_ARCHIVED_BY_HEIGHT_AND_HASH) {
            break;
        }
        uint32_t nHeight = std::numeric_limits<uint32_t>::max() - be32toh(std::get<1>(curKey));
        if (nHeight > uint32_t(nUntilHeight)) {
            break;
        }

        auto& islockHash = std::get<2>(curKey);
        batch.Erase(std::make_tuple(DB_ARCHIVED_BY_HASH, islockHash));
        batch.Erase(curKey);

        it->Next();
    }

    db->WriteBatch(batch);
}

void CInstantSendDb::WriteBlockInstantSendLocks(const gsl::not_null<std::shared_ptr<const CBlock>>& pblock,
                                                gsl::not_null<const CBlockIndex*> pindexConnected)
{
    LOCK(cs_db);
    CDBBatch batch(*db);
    for (const auto& tx : pblock->vtx) {
        if (tx->IsCoinBase() || tx->IsCoinStake() || tx->vin.empty()) {
            // coinbase and TXs with no inputs can't be locked
            continue;
        }
        uint256 islockHash = GetInstantSendLockHashByTxidInternal(tx->GetHash());
        // update DB about when an IS lock was mined
        if (!islockHash.IsNull()) {
            WriteInstantSendLockMined(batch, islockHash, pindexConnected->nHeight);
        }
    }
    db->WriteBatch(batch);
}

void CInstantSendDb::RemoveBlockInstantSendLocks(const gsl::not_null<std::shared_ptr<const CBlock>>& pblock, gsl::not_null<const CBlockIndex*> pindexDisconnected)
{
    LOCK(cs_db);
    CDBBatch batch(*db);
    for (const auto& tx : pblock->vtx) {
        if (tx->IsCoinBase() || tx->IsCoinStake() || tx->vin.empty()) {
            // coinbase and TXs with no inputs can't be locked
            continue;
        }
        uint256 islockHash = GetInstantSendLockHashByTxidInternal(tx->GetHash());
        if (!islockHash.IsNull()) {
            RemoveInstantSendLockMined(batch, islockHash, pindexDisconnected->nHeight);
        }
    }
    db->WriteBatch(batch);
}

bool CInstantSendDb::HasActiveInstantSendLock(const uint256& txid) const
{
    if (m_read_hook_for_test) m_read_hook_for_test("active");
    LOCK(cs_db);
    uint256 hash;
    if (!txidCache.get(txid, hash)) {
        // A record that is there and cannot be decoded is not a missing one (Read() takes it for one): it is a
        // storage error, which those who ask turn into an orderly stop (AnswerOrStop)
        const auto read{db->TryRead(std::make_tuple(DB_HASH_BY_TXID, txid), hash)};
        if (!read.has_value()) throw dbwrapper_error(strprintf("the lock index record of transaction %s cannot be read", txid.ToString()));
        if (!read.value()) return false;
        txidCache.insert(txid, hash);
    }
    return !hash.IsNull() && db->Exists(std::make_tuple(DB_ISLOCK_BY_HASH, hash));
}

bool CInstantSendDb::KnownInstantSendLock(const uint256& islockHash) const
{
    LOCK(cs_db);
    return GetInstantSendLockByHashInternal(islockHash) != nullptr || db->Exists(std::make_tuple(DB_ARCHIVED_BY_HASH, islockHash));
}

size_t CInstantSendDb::GetInstantSendLockCount() const
{
    LOCK(cs_db);
    auto it = std::unique_ptr<CDBIterator>(db->NewIterator());
    auto firstKey = std::make_tuple(std::string{DB_ISLOCK_BY_HASH}, uint256());

    it->Seek(firstKey);

    size_t cnt = 0;
    while (it->Valid()) {
        decltype(firstKey) curKey;
        if (!it->GetKey(curKey) || std::get<0>(curKey) != DB_ISLOCK_BY_HASH) {
            break;
        }

        cnt++;

        it->Next();
    }

    return cnt;
}

CInstantSendLockPtr CInstantSendDb::GetInstantSendLockByHashInternal(const uint256& hash, bool use_cache) const
{
    AssertLockHeld(cs_db);
    if (hash.IsNull()) {
        return nullptr;
    }

    CInstantSendLockPtr ret;
    if (use_cache && islockCache.get(hash, ret)) {
        return ret;
    }

    ret = std::make_shared<CInstantSendLock>();
    bool exists = db->Read(std::make_tuple(DB_ISLOCK_BY_HASH, hash), *ret);
    if (!exists || (::SerializeHash(*ret) != hash)) {
        ret = std::make_shared<CInstantSendLock>();
        exists = db->Read(std::make_tuple(DB_ISLOCK_BY_HASH, hash), *ret);
        if (!exists || (::SerializeHash(*ret) != hash)) {
            ret = nullptr;
        }
    }
    islockCache.insert(hash, ret);
    return ret;
}

uint256 CInstantSendDb::GetInstantSendLockHashByTxidInternal(const uint256& txid) const
{
    AssertLockHeld(cs_db);
    uint256 islockHash;
    if (!txidCache.get(txid, islockHash)) {
        if (!db->Read(std::make_tuple(DB_HASH_BY_TXID, txid), islockHash)) {
            return {};
        }
        txidCache.insert(txid, islockHash);
    }
    return islockHash;
}

CInstantSendLockPtr CInstantSendDb::GetInstantSendLockByTxid(const uint256& txid) const
{
    LOCK(cs_db);
    return GetInstantSendLockByHashInternal(GetInstantSendLockHashByTxidInternal(txid));
}

CInstantSendLockPtr CInstantSendDb::GetInstantSendLockByInput(const COutPoint& outpoint) const
{
    LOCK(cs_db);
    uint256 islockHash;
    if (!outpointCache.get(outpoint, islockHash)) {
        if (!db->Read(std::make_tuple(DB_HASH_BY_OUTPOINT, outpoint), islockHash)) {
            return nullptr;
        }
        outpointCache.insert(outpoint, islockHash);
    }
    return GetInstantSendLockByHashInternal(islockHash);
}

std::vector<uint256> CInstantSendDb::GetInstantSendLocksByParent(const uint256& parent) const
{
    AssertLockHeld(cs_db);
    auto it = std::unique_ptr<CDBIterator>(db->NewIterator());
    auto firstKey = std::make_tuple(std::string{DB_HASH_BY_OUTPOINT}, COutPoint(parent, 0));
    it->Seek(firstKey);

    std::vector<uint256> result;

    while (it->Valid()) {
        decltype(firstKey) curKey;
        if (!it->GetKey(curKey) || std::get<0>(curKey) != DB_HASH_BY_OUTPOINT) {
            break;
        }
        const auto& outpoint = std::get<1>(curKey);
        if (outpoint.hash != parent) {
            break;
        }

        uint256 islockHash;
        if (!it->GetValue(islockHash)) {
            break;
        }
        result.emplace_back(islockHash);
        it->Next();
    }

    return result;
}

std::vector<uint256> CInstantSendDb::RemoveChainedInstantSendLocks(const uint256& islockHash, const uint256& txid, int nHeight)
{
    LOCK(cs_db);
    std::vector<uint256> result;

    std::vector<uint256> stack;
    std::unordered_set<uint256, StaticSaltedHasher> added;
    stack.emplace_back(txid);

    CDBBatch batch(*db);
    while (!stack.empty()) {
        auto children = GetInstantSendLocksByParent(stack.back());
        stack.pop_back();

        for (auto& childIslockHash : children) {
            auto childIsLock = GetInstantSendLockByHashInternal(childIslockHash, false);
            if (!childIsLock) {
                continue;
            }

            RemoveInstantSendLock(batch, childIslockHash, childIsLock, false);
            WriteInstantSendLockArchived(batch, childIslockHash, nHeight);
            result.emplace_back(childIslockHash);

            if (added.emplace(childIsLock->txid).second) {
                stack.emplace_back(childIsLock->txid);
            }
        }
    }

    RemoveInstantSendLock(batch, islockHash, nullptr, false);
    WriteInstantSendLockArchived(batch, islockHash, nHeight);
    result.emplace_back(islockHash);

    db->WriteBatch(batch);

    return result;
}

std::vector<uint256> CInstantSendDb::GetChainedLockedTxids(const uint256& txid) const
{
    LOCK(cs_db);
    std::vector<uint256> result;
    std::vector<uint256> stack{txid};
    std::unordered_set<uint256, StaticSaltedHasher> added;
    // The walk of RemoveChainedInstantSendLocks, reading only
    while (!stack.empty()) {
        const auto children = GetInstantSendLocksByParent(stack.back());
        stack.pop_back();
        for (const auto& childIslockHash : children) {
            const auto childIsLock = GetInstantSendLockByHashInternal(childIslockHash, false);
            if (!childIsLock) {
                continue;
            }
            if (added.emplace(childIsLock->txid).second) {
                result.emplace_back(childIsLock->txid);
                stack.emplace_back(childIsLock->txid);
            }
        }
    }
    return result;
}

////////////////


void CInstantSendManager::Start(PeerManager& peerman)
{
    // can't start new thread if we have one running already
    if (workThread.joinable()) {
        assert(false);
    }

    workThread = std::thread(&util::TraceThread, "isman", [this, &peerman] { WorkThreadMain(peerman); });

    sigman.RegisterRecoveredSigsListener(this);
}

void CInstantSendManager::Stop()
{
    sigman.UnregisterRecoveredSigsListener(this);

    // make sure to call InterruptWorkerThread() first
    if (!workInterrupt) {
        assert(false);
    }

    if (workThread.joinable()) {
        workThread.join();
    }
}

std::optional<CFeeRate> CInstantSendManager::GetLockFeeFloor() const
{
    // The mempool does not evict the transactions it pins for locks (instantsendusage: the entries it
    // currently marks to keep) to make room for better-paying ones, so this masternode starts
    // no new signing of a lock for an ordinary transaction in it while instantsendusage is more than
    // half of -maxmempool. A transaction that is not in the mempool, a mined one for instance, is not
    // left out for this. A mempool larger than the default does not raise the limit: the other nodes
    // have to hold these transactions too.
    LOCK(mempool.cs);
    if (IsLockSigningPaused(mempool.GetPinnedUsage(), gArgs.GetArg("-maxmempool", DEFAULT_MAX_MEMPOOL_SIZE))) return std::nullopt;
    return mempool.GetInstantSendMinFee();
}

static bool MeetsLockFee(const TxMempoolInfo& info, const CFeeRate& lock_fee)
{
    // The fee delta counts: a mixing transaction pays no fee and is prioritised instead. The mempool asks the same
    // when it marks a transaction left out (MarkLockLeftOut).
    return PaysLockFee(info, lock_fee.GetFeePerK());
}

bool CInstantSendManager::LeavesOutForMempool(const CTransaction& tx, bool whole) const
{
    // The mempool pins no special transaction for its lock, so what the transactions it pins for locks take up there
    // (instantsendusage) is no reason to leave one out
    if (!KeepsLockedTxs() || tx.HasExtraPayloadField()) return false;
    std::optional<CFeeRate> lock_fee;
    {
        // Whether the transaction is in the mempool, whether locks are signed, the feerate asked and the fee the
        // transaction pays (with its delta) are read under one hold of the mempool's lock: they belong together
        LOCK(mempool.cs);
        const TxMempoolInfo info{mempool.info(tx.GetHash())};
        // Only a transaction in the mempool takes up any of it. One that is not there is signed as it always was: the
        // transaction of a block (also one whose notice passed while InstantSend was off, or whose outputs are all
        // spent since), or one that left the mempool after it came this way.
        if (!info.tx) return false;
        lock_fee = GetLockFeeFloor();
        if (lock_fee && MeetsLockFee(info, *lock_fee)) {
            // Let through on the whole way (ProcessTx): nothing to offer again. A signature for an input leads to the
            // share for the lock only, and the shares for its other inputs may still be missing: the mark stays.
            if (whole) mempool.UnmarkLockLeftOut(tx.GetHash());
            return false;
        }
        // Marked in the mempool under this hold, while the transaction is there: the mark goes at the latest as it
        // leaves (removeUnchecked), and no notice that comes later can change it
        if (m_is_masternode) mempool.MarkLockLeftOut(tx.GetHash());
    }
    // Leaving a transaction out creates no signing state for it. On a masternode the worker offers it again once
    // signing is not paused and it pays the feerate asked then, which may have fallen (ReofferLeftOutTxs). A block that
    // mines it brings it this way again as a transaction of a block, which is not left out; the quorum may lock it
    // without this node, and its peers announce that lock to it. A retry that waits for it (the lock of a parent put it
    // there) stays, and brings it this way again too (ProcessPendingRetryLockTxs), also while it is still in the
    // mempool: it is then asked again whether signing is paused and what it pays.
    if (!lock_fee) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: not signing, instantsendusage is more than half of -maxmempool, or %u MB if that is less\n",
                 __func__, tx.GetHash().ToString(), DEFAULT_MAX_MEMPOOL_SIZE / 2);
    } else {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: not signing, pays less than %s\n", __func__,
                 tx.GetHash().ToString(), lock_fee->ToString());
    }
    if (m_left_out_hook_for_test) m_left_out_hook_for_test(tx.GetHash());
    return true;
}

void CInstantSendManager::ProcessTx(const CTransaction& tx, bool fRetroactive, const Consensus::Params& params)
{
    if (!m_is_masternode) return;
    if (!IsInstantSendEnabled() || !m_mn_sync.IsBlockchainSynced()) {
        // A reason of the whole node: a left-out transaction the worker offers again now is marked again
        // (ReofferLeftOutTxs)
        m_reoffer_saw_off = true;
        return;
    }

    const auto llmqType = GetLLMQType();
    if (llmqType == Consensus::LLMQType::LLMQ_NONE) {
        return;
    }

    if (!CheckCanLock(tx, true, params)) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: CheckCanLock returned false\n", __func__,
                  tx.GetHash().ToString());
        return;
    }

    auto conflictingLock = GetConflictingLock(tx);
    if (conflictingLock != nullptr) {
        auto conflictingLockHash = ::SerializeHash(*conflictingLock);
        LogPrintf("CInstantSendManager::%s -- txid=%s: conflicts with islock %s, txid=%s\n", __func__,
                  tx.GetHash().ToString(), conflictingLockHash.ToString(), conflictingLock->txid.ToString());
        return;
    }

    // Only sign for inlocks or islocks if mempool IS signing is enabled.
    // However, if we are processing a tx because it was included in a block we should
    // sign even if mempool IS signing is disabled. This allows a ChainLock to happen on this
    // block after we retroactively locked all transactions.
    if (!IsInstantSendMempoolSigningEnabled() && !fRetroactive) {
        m_reoffer_saw_off = true;
        return;
    }

    // A masternode that leaves the transaction out for the mempool's sake takes no part in the signing for now, and
    // leaving it out creates no signing state: what it gave before stays (a share for an input, given before the pause
    // began, counts when it signs later). The quorum may lock the transaction without it: that lock reaches the node as
    // it reaches every node, announced by its peers (masternode peers announce locks to it too: net_processing).
    if (LeavesOutForMempool(tx, /*whole=*/true)) {
        return;
    }

    if (!TrySignInputLocks(tx, fRetroactive, llmqType)) {
        return;
    }

    // We might have received all input locks before we got the corresponding TX. In this case, we have to sign the
    // islock now instead of waiting for the input locks.
    TrySignInstantSendLock(tx);
}

bool CInstantSendManager::TrySignInputLocks(const CTransaction& tx, bool fRetroactive, Consensus::LLMQType llmqType)
{
    std::vector<uint256> ids;
    ids.reserve(tx.vin.size());

    size_t alreadyVotedCount = 0;
    for (const auto& in : tx.vin) {
        auto id = ::SerializeHash(std::make_pair(INPUTLOCK_REQUESTID_PREFIX, in.prevout));
        ids.emplace_back(id);

        uint256 otherTxHash;
        if (sigman.GetVoteForId(llmqType, id, otherTxHash)) {
            if (otherTxHash != tx.GetHash()) {
                LogPrintf("CInstantSendManager::%s -- txid=%s: input %s is conflicting with previous vote for tx %s\n", __func__,
                          tx.GetHash().ToString(), in.prevout.ToStringShort(), otherTxHash.ToString());
                return false;
            }
            alreadyVotedCount++;
        }

        // don't even try the actual signing if any input is conflicting
        if (sigman.IsConflicting(llmqType, id, tx.GetHash())) {
            LogPrintf("CInstantSendManager::%s -- txid=%s: sigman.IsConflicting returned true. id=%s\n", __func__,
                      tx.GetHash().ToString(), id.ToString());
            return false;
        }
    }
    const InputRequest written{tx.GetHash(), {GetTime<std::chrono::seconds>(), std::chrono::seconds{0}}};
    if (!fRetroactive && alreadyVotedCount == ids.size()) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: already voted on all inputs, bailing out\n", __func__,
                 tx.GetHash().ToString());
        // The votes stay, a record may have expired since (the transaction came back): the recovered signature of an
        // input still has to reach the lock (HandleNewRecoveredSig)
        LOCK(cs_inputReqests);
        for (const auto& id : ids) inputRequestIds.insert_or_assign(id, written);
        return true;
    }

    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: trying to vote on %d inputs\n", __func__,
             tx.GetHash().ToString(), tx.vin.size());

    for (const auto i : irange::range(tx.vin.size())) {
        const auto& in = tx.vin[i];
        auto& id = ids[i];
        WITH_LOCK(cs_inputReqests, inputRequestIds.insert_or_assign(id, written));
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: trying to vote on input %s with id %s. fRetroactive=%d\n", __func__,
                 tx.GetHash().ToString(), in.prevout.ToStringShort(), id.ToString(), fRetroactive);
        if (sigman.AsyncSignIfMember(llmqType, shareman, id, tx.GetHash(), {}, fRetroactive)) {
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: voted on input %s with id %s\n", __func__,
                     tx.GetHash().ToString(), in.prevout.ToStringShort(), id.ToString());
        }
    }

    return true;
}

bool CInstantSendManager::CheckCanLock(const CTransaction& tx, bool printDebug, const Consensus::Params& params) const
{
    if (tx.vin.empty()) {
        // can't lock TXs without inputs (e.g. quorum commitments)
        return false;
    }

    return ranges::all_of(tx.vin,
                          [&](const auto& in) { return CheckCanLock(in.prevout, printDebug, tx.GetHash(), params); });
}

bool CInstantSendManager::CheckCanLock(const COutPoint& outpoint, bool printDebug, const uint256& txHash, const Consensus::Params& params) const
{
    int nInstantSendConfirmationsRequired = params.nInstantSendConfirmationsRequired;

    if (IsLocked(outpoint.hash)) {
        // if prevout was ix locked, allow locking of descendants (no matter if prevout is in mempool or already mined)
        return true;
    }

    auto mempoolTx = mempool.get(outpoint.hash);
    if (mempoolTx) {
        if (printDebug) {
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: parent mempool TX %s is not locked\n", __func__,
                     txHash.ToString(), outpoint.hash.ToString());
        }
        return false;
    }

    uint256 hashBlock;
    CTransactionRef tx = GetTransaction(/* block_index */ nullptr, &mempool, outpoint.hash, params, hashBlock);
    // this relies on enabled txindex and won't work if we ever try to remove the requirement for txindex for masternodes
    if (!tx) {
        if (printDebug) {
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: failed to find parent TX %s\n", __func__,
                     txHash.ToString(), outpoint.hash.ToString());
        }
        return false;
    }

    const CBlockIndex* pindexMined;
    int nTxAge;
    {
        LOCK(cs_main);
        pindexMined = m_chainstate.m_blockman.LookupBlockIndex(hashBlock);
        // Found in the mempool this time (a block was disconnected since the look above, and its transaction is
        // back there), or in a block the node does not know: not a mined parent
        if (pindexMined == nullptr) {
            if (printDebug) {
                LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: parent TX %s is in no known block\n", __func__,
                         txHash.ToString(), outpoint.hash.ToString());
            }
            return false;
        }
        nTxAge = m_chainstate.m_chain.Height() - pindexMined->nHeight + 1;
    }

    if (nTxAge < nInstantSendConfirmationsRequired && !clhandler.HasChainLock(pindexMined->nHeight, pindexMined->GetBlockHash())) {
        if (printDebug) {
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: outpoint %s too new and not ChainLocked. nTxAge=%d, nInstantSendConfirmationsRequired=%d\n", __func__,
                     txHash.ToString(), outpoint.ToStringShort(), nTxAge, nInstantSendConfirmationsRequired);
        }
        return false;
    }

    return true;
}

MessageProcessingResult CInstantSendManager::HandleNewRecoveredSig(const CRecoveredSig& recoveredSig)
{
    if (!IsInstantSendEnabled()) {
        return {};
    }

    if (GetLLMQType() == Consensus::LLMQType::LLMQ_NONE) {
        return {};
    }

    uint256 txid;
    if (LOCK(cs_inputReqests); inputRequestIds.count(recoveredSig.getId())) {
        txid = recoveredSig.getMsgHash();
    }
    if (!txid.IsNull()) {
        HandleNewInputLockRecoveredSig(recoveredSig, txid);
    } else if (/*isInstantSendLock=*/ WITH_LOCK(cs_creating, return creatingInstantSendLocks.count(recoveredSig.getId()))) {
        HandleNewInstantSendLockRecoveredSig(recoveredSig);
    } else if (m_is_masternode && recoveredSig.getLlmqType() == GetLLMQType()) {
        // No record names this signature. The records are a shortcut and do not last (ExpireSigningRecords, a
        // restart): the signature of a lock still builds the lock of a transaction the node has.
        HandleLateLockRecoveredSig(recoveredSig);
    }
    return {};
}

void CInstantSendManager::HandleLateLockRecoveredSig(const CRecoveredSig& recoveredSig)
{
    // The usual case first: the lock came from a peer before its signature did (the signing manager then hears the
    // signature of the lock itself, ProcessPendingInstantSendLocks), and is stored
    if (IsLocked(recoveredSig.getMsgHash())) return;
    // The transaction the signature is for, if it is for one: in the mempool or in a block, or one the tracking still
    // holds (before the rules of nInstantSendLockedMempoolHeight a transaction that left the mempool without a lock
    // stays tracked)
    uint256 hashBlock;
    CTransactionRef tx = GetTransaction(/* block_index */ nullptr, &mempool, recoveredSig.getMsgHash(), Params().GetConsensus(), hashBlock);
    if (!tx) tx = TrackedTx(recoveredSig.getMsgHash());
    if (!tx || tx->vin.empty()) {
        return;
    }
    // As where the node signs (ProcessTx): while the signing of mempool transactions is off, only the lock of a
    // transaction it finds in a block is built
    if (!IsInstantSendMempoolSigningEnabled() && hashBlock.IsNull() && !TrackedInChain(tx->GetHash())) {
        return;
    }
    QueueLockOfRecoveredSig(*tx, recoveredSig);
}

void CInstantSendManager::QueueLockOfRecoveredSig(const CTransaction& tx, const CRecoveredSig& recoveredSig)
{
    auto islock = std::make_shared<CInstantSendLock>();
    islock->txid = tx.GetHash();
    for (const auto& in : tx.vin) {
        islock->inputs.emplace_back(in.prevout);
    }
    // Only the signature of this very lock: of the request id of the outputs the transaction spends, for its txid
    if (recoveredSig.getId() != islock->GetRequestId() || recoveredSig.getMsgHash() != islock->txid) {
        return;
    }

    // The cycle is that of the quorum that signed, as where the node names the quorum it asks (TrySignInstantSendLock)
    const auto& llmq_params_opt = Params().GetLLMQ(recoveredSig.getLlmqType());
    const CBlockIndex* quorum_base = WITH_LOCK(::cs_main, return m_chainstate.m_blockman.LookupBlockIndex(recoveredSig.getQuorumHash()));
    if (!llmq_params_opt || quorum_base == nullptr) {
        return;
    }
    const int cycle_height = quorum_base->nHeight - quorum_base->nHeight % llmq_params_opt->dkgInterval;
    islock->cycleHash = quorum_base->GetAncestor(cycle_height)->GetBlockHash();
    islock->sig = recoveredSig.sig;

    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: building the lock from its recovered signature, no record of it is left\n", __func__,
             islock->txid.ToString());
    QueueOwnLock(islock);
}

void CInstantSendManager::HandleNewInputLockRecoveredSig(const CRecoveredSig& recoveredSig, const uint256& txid)
{
    if (g_txindex) {
        g_txindex->BlockUntilSyncedToCurrentChain();
    }

    uint256 hashBlock;
    CTransactionRef tx = GetTransaction(/* block_index */ nullptr, &mempool, txid, Params().GetConsensus(), hashBlock);
    if (!tx) {
        return;
    }

    if (LogAcceptDebug(BCLog::INSTANTSEND)) {
        for (const auto& in : tx->vin) {
            auto id = ::SerializeHash(std::make_pair(INPUTLOCK_REQUESTID_PREFIX, in.prevout));
            if (id == recoveredSig.getId()) {
                LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: got recovered sig for input %s\n", __func__,
                         txid.ToString(), in.prevout.ToStringShort());
                break;
            }
        }
    }

    // The request id of an input is that of every transaction that spends it, so the record that led here need not be
    // of this transaction, and signing may have paused, or the feerate asked risen, since the node gave its share for
    // the input. Whether the node gives its share for the lock is this transaction's own question, asked now.
    if (LeavesOutForMempool(*tx, /*whole=*/false)) return;

    TrySignInstantSendLock(*tx);
}

void CInstantSendManager::TrySignInstantSendLock(const CTransaction& tx)
try
{
    const auto llmqType = GetLLMQType();

    for (const auto& in : tx.vin) {
        auto id = ::SerializeHash(std::make_pair(INPUTLOCK_REQUESTID_PREFIX, in.prevout));
        if (!sigman.HasRecoveredSig(llmqType, id, tx.GetHash())) {
            return;
        }
    }

    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: got all recovered sigs, creating CInstantSendLock\n", __func__,
            tx.GetHash().ToString());

    CInstantSendLock islock;
    islock.txid = tx.GetHash();
    for (const auto& in : tx.vin) {
        islock.inputs.emplace_back(in.prevout);
    }

    auto id = islock.GetRequestId();

    if (sigman.HasRecoveredSigForId(llmqType, id)) {
        // The lock is signed already. Its signature may have come when no record of the lock was left
        // (ExpireSigningRecords, a restart) and the node did not have the transaction: then nobody here has built the
        // lock from it. It is built now; nothing is done for a transaction that has its lock, for a lock that is queued
        // already, nor with the signature of the lock of another transaction that spends these outputs.
        CRecoveredSig recovered;
        if (!IsLocked(tx.GetHash()) && sigman.GetRecoveredSigForId(llmqType, id, recovered)) {
            QueueLockOfRecoveredSig(tx, recovered);
        }
        return;
    }

    const auto& llmq_params_opt = Params().GetLLMQ(llmqType);
    assert(llmq_params_opt);
    const auto quorum = SelectQuorumForSigning(llmq_params_opt.value(), m_chainstate.m_chain, qman, id);

    if (!quorum) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- failed to select quorum. islock id=%s, txid=%s\n",
                 __func__, id.ToString(), tx.GetHash().ToString());
        return;
    }

    const int cycle_height = quorum->m_quorum_base_block_index->nHeight -
                             quorum->m_quorum_base_block_index->nHeight % llmq_params_opt->dkgInterval;
    islock.cycleHash = quorum->m_quorum_base_block_index->GetAncestor(cycle_height)->GetBlockHash();

    const uint256 quorum_hash{quorum->m_quorum_base_block_index->GetBlockHash()};
    if (!RecordCreatingLock(id, std::move(islock), llmqType, quorum_hash)) {
        return;
    }

    sigman.AsyncSignIfMember(llmqType, shareman, id, tx.GetHash(), quorum_hash);
} catch (const CoinbaseChainlockReadError& e) {
    LogPrintf("%s: local ChainLock history unavailable: %s\n", __func__, e.what());
    return;
}

bool CInstantSendManager::RecordCreatingLock(const uint256& id, CInstantSendLock&& islock, Consensus::LLMQType llmq_type, const uint256& quorum_hash)
{
    const SigningTimes now{GetTime<std::chrono::seconds>(), std::chrono::seconds{0}};
    const uint256 txid{islock.txid};
    LOCK(cs_creating);
    const auto [it, inserted] = creatingInstantSendLocks.try_emplace(id, CreatingLock{std::move(islock), now, llmq_type, quorum_hash});
    if (!inserted) {
        // The lock of a transaction that comes back: its record lives on from now. The node gave its share to the
        // quorum the record names, and gives none again: the record stays with that quorum.
        if (it->second.islock.txid == txid) it->second.times = now;
        return false;
    }
    txToCreatingInstantSendLocks.insert_or_assign(txid, id);
    return true;
}

bool CInstantSendManager::SigningQuorumActive(Consensus::LLMQType llmq_type, const uint256& quorum_hash) const
{
    if (m_quorum_active_hook_for_test) return m_quorum_active_hook_for_test(llmq_type, quorum_hash);
    return IsQuorumActive(llmq_type, qman, quorum_hash);
}

CInstantSendLock CInstantSendManager::TakeCreatingLock(CreatingLocks::iterator it)
{
    AssertLockHeld(cs_creating);
    // The request id is made of the outputs spent, so the caller's transaction (the one a lock or a recovered
    // signature names) need not be the record's: the index entry that goes is the record's own
    const auto by_txid = txToCreatingInstantSendLocks.find(it->second.islock.txid);
    if (by_txid != txToCreatingInstantSendLocks.end() && by_txid->second == it->first) {
        txToCreatingInstantSendLocks.erase(by_txid);
    }
    CInstantSendLock islock{std::move(it->second.islock)};
    creatingInstantSendLocks.erase(it);
    return islock;
}

void CInstantSendManager::HandleNewInstantSendLockRecoveredSig(const llmq::CRecoveredSig& recoveredSig)
{
    CInstantSendLockPtr islock;

    {
        LOCK(cs_creating);
        auto it = creatingInstantSendLocks.find(recoveredSig.getId());
        if (it == creatingInstantSendLocks.end()) {
            return;
        }

        islock = std::make_shared<CInstantSendLock>(TakeCreatingLock(it));
    }

    if (islock->txid != recoveredSig.getMsgHash()) {
        LogPrintf("CInstantSendManager::%s -- txid=%s: islock conflicts with %s, dropping own version\n", __func__,
                islock->txid.ToString(), recoveredSig.getMsgHash().ToString());
        return;
    }

    islock->sig = recoveredSig.sig;
    QueueOwnLock(islock);
}

void CInstantSendManager::QueueOwnLock(const CInstantSendLockPtr& islock)
{
    auto hash = ::SerializeHash(*islock);

    {
        LOCK(cs_pendingLocks);
        if (pendingInstantSendLocks.count(hash) != 0) {
            // A peer's copy of this lock is queued already, not verified yet: nothing is added and nothing is read
            // from the database, as it always was. The node's own recovery has verified this hash, so it is marked as
            // on its way under the same hold (the mark is read only once the rules are in force): its transaction is
            // kept until the queued copy is processed.
            MarkOnItsWay(islock->txid, hash);
            return;
        }
    }
    if (db.KnownInstantSendLock(hash)) {
        return;
    }
    LOCK(cs_pendingLocks);
    // A locally recovered lock is already verified: it is queued even at the limit, which bounds the unverified
    // locks peers send (ProcessMessageInstantSendLock). Making room by dropping an entry could drop another verified
    // lock -- one leaving the no-tx queue, or another of the node's own -- that is then kept nowhere. Verified locks
    // come only from the no-tx queue (itself bounded) and from the recovered signatures of locks that the signing
    // manager has verified (one lock for a signature: with its record, or built without one), so the queue stays
    // bounded. Its transaction is kept from here until the lock is processed.
    AddPendingLock(hash, std::make_pair(-1, islock));
    MarkOnItsWay(islock->txid, hash);
}

size_t CInstantSendManager::PendingLockBytes(const CInstantSendLock& islock)
{
    return sizeof(CInstantSendLock) + islock.inputs.size() * sizeof(COutPoint);
}

bool CInstantSendManager::AddPendingLock(const uint256& hash, std::pair<NodeId, CInstantSendLockPtr> entry)
{
    AssertLockHeld(cs_pendingLocks);
    const size_t bytes{PendingLockBytes(*entry.second)};
    if (!pendingInstantSendLocks.try_emplace(hash, std::move(entry)).second) return false;
    m_pending_locks_bytes += bytes;
    return true;
}

PeerMsgRet CInstantSendManager::ProcessMessage(const CNode& pfrom, PeerManager& peerman, std::string_view msg_type,
                                               CDataStream& vRecv)
{
    if (IsInstantSendEnabled() && msg_type == NetMsgType::ISDLOCK) {
        const auto islock = std::make_shared<CInstantSendLock>();
        vRecv >> *islock;
        return ProcessMessageInstantSendLock(pfrom, peerman, islock);
    }
    return {};
}

NoTxLockQueue::AddResult NoTxLockQueue::Add(const uint256& hash, const Entry& entry, std::chrono::seconds now)
{
    if (m_locks.size() >= m_limit || now - m_last_expire >= std::chrono::minutes{1}) Expire(now);
    if (m_hash_by_txid.count(entry.second->txid) != 0) return AddResult::HAVE_TXID;
    if (m_locks.size() >= m_limit) return AddResult::FULL;
    m_locks.emplace(hash, Item{entry, now});
    m_hash_by_txid.emplace(entry.second->txid, hash);
    return AddResult::ADDED;
}

void NoTxLockQueue::Expire(std::chrono::seconds now)
{
    m_last_expire = now;
    for (auto it = m_locks.begin(); it != m_locks.end();) {
        if (now - it->second.added >= m_max_age) {
            m_hash_by_txid.erase(it->second.entry.second->txid);
            it = m_locks.erase(it);
        } else {
            ++it;
        }
    }
}

std::optional<std::pair<uint256, NoTxLockQueue::Entry>> NoTxLockQueue::TakeByTxid(const uint256& txid)
{
    const auto by_txid = m_hash_by_txid.find(txid);
    if (by_txid == m_hash_by_txid.end()) return std::nullopt;
    const auto it = m_locks.find(by_txid->second);
    assert(it != m_locks.end());
    std::pair<uint256, Entry> taken{it->first, it->second.entry};
    m_locks.erase(it);
    m_hash_by_txid.erase(by_txid);
    return taken;
}

const uint256* NoTxLockQueue::FindTxid(const uint256& txid) const
{
    const auto it = m_hash_by_txid.find(txid);
    return it == m_hash_by_txid.end() ? nullptr : &it->second;
}

CInstantSendLockPtr NoTxLockQueue::Get(const uint256& hash) const
{
    const auto it = m_locks.find(hash);
    return it == m_locks.end() ? nullptr : it->second.entry.second;
}

PeerMsgRet CInstantSendManager::ProcessMessageInstantSendLock(const CNode& pfrom, PeerManager& peerman,
                                                              const llmq::CInstantSendLockPtr& islock)
{
    // Hashing is bounded by the message size; the input ceiling still comes before walking the input set.
    auto hash = ::SerializeHash(*islock);

    // This peer's request is settled once the lock is decided on, on every return: erased for every peer, as before
    // (EraseObjectRequest), unless the full queue drops the lock. Then only this peer's request is consumed
    // (ConsumeObjectRequest): the erased mark has no expiry, and with it the next peer that announces the lock would not
    // be asked for it.
    struct SettleRequest {
        PeerManager& peerman;
        const NodeId from;
        const CInv inv;
        bool queue_full{false};
        ~SettleRequest()
        {
            LOCK(::cs_main);
            if (queue_full) {
                (void)peerman.ConsumeObjectRequest(from, inv);
            } else {
                peerman.EraseObjectRequest(from, inv);
            }
        }
    } settle{peerman, pfrom.GetId(), CInv(MSG_ISDLOCK, hash)};

    // Invalid, but not certainly the sender's fault: v23.0.0 relays a lock whose signature it cannot read without
    // checking it, so an honest older node can forward one this large. Drop it without a penalty.
    if (islock->inputs.size() > CInstantSendLock::MAX_INPUTS) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s: %u inputs, more than %u, dropping islock, peer=%d\n", __func__,
                 islock->txid.ToString(), hash.ToString(), islock->inputs.size(), CInstantSendLock::MAX_INPUTS, pfrom.GetId());
        return {};
    }

    if (!islock->TriviallyValid()) {
        return tl::unexpected{100};
    }

    const auto blockIndex = WITH_LOCK(cs_main, return m_chainstate.m_blockman.LookupBlockIndex(islock->cycleHash));
    if (blockIndex == nullptr) {
        // Maybe we don't have the block yet or maybe some peer spams invalid values for cycleHash
        return tl::unexpected{1};
    }

    // A deterministic islock's cycleHash is the start of the signing quorum's
    // DKG cycle, whichever profile the resolver names at this tip.
    const auto& llmq_params_opt = Params().GetLLMQ(GetLLMQType());
    if (!llmq_params_opt) {
        // InstantSend is not configured here; nothing to verify against.
        return {};
    }
    if (blockIndex->nHeight % llmq_params_opt->dkgInterval != 0) {
        return tl::unexpected{100};
    }

    if (WITH_LOCK(cs_pendingLocks, return pendingInstantSendLocks.count(hash) || pendingNoTxInstantSendLocks.Contains(hash))
            || db.KnownInstantSendLock(hash)) {
        return {};
    }

    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s: received islock, peer=%d\n", __func__,
            islock->txid.ToString(), hash.ToString(), pfrom.GetId());

    LOCK(cs_pendingLocks);
    if (pendingInstantSendLocks.size() >= MAX_PENDING_INSTANTSEND_LOCKS ||
        m_pending_locks_bytes + PendingLockBytes(*islock) > MAX_PENDING_INSTANTSEND_LOCKS_BYTES) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- pending islock queue full (count=%d, bytes=%d), dropping islock=%s\n", __func__,
                 pendingInstantSendLocks.size(), m_pending_locks_bytes, hash.ToString());
        settle.queue_full = true;
        return {};
    }
    AddPendingLock(hash, std::make_pair(pfrom.GetId(), islock));
    return {};
}

/**
 * Handles trivial ISLock verification
 * @return returns false if verification failed, otherwise true
 */
bool CInstantSendLock::TriviallyValid() const
{
    if (txid.IsNull() || inputs.empty() || inputs.size() > MAX_INPUTS) {
        return false;
    }

    // Check that each input is unique
    std::set<COutPoint> dups;
    for (const auto& o : inputs) {
        if (!dups.emplace(o).second) {
            return false;
        }
    }

    return true;
}

bool CInstantSendManager::ProcessPendingInstantSendLocks(PeerManager& peerman)
{
    decltype(pendingInstantSendLocks) pend;
    bool fMoreWork{false};

    if (!IsInstantSendEnabled()) {
        return false;
    }

    {
        LOCK(cs_pendingLocks);
        // only process a max 32 locks at a time to avoid duplicate verification of recovered signatures which have been
        // verified by CSigningManager in parallel
        const size_t maxCount = 32;
        // The keys of the removed values are temporaily stored here to avoid invalidating an iterator
        std::vector<uint256> removed;
        removed.reserve(maxCount);

        for (const auto& [islockHash, nodeid_islptr_pair] : pendingInstantSendLocks) {
            // Check if we've reached max count
            if (pend.size() >= maxCount) {
                fMoreWork = true;
                break;
            }
            const size_t bytes{PendingLockBytes(*nodeid_islptr_pair.second)};
            Assume(bytes <= m_pending_locks_bytes);
            m_pending_locks_bytes -= std::min(bytes, m_pending_locks_bytes);
            pend.emplace(islockHash, std::move(nodeid_islptr_pair));
            removed.emplace_back(islockHash);
        }

        for (const auto& islockHash : removed) {
            pendingInstantSendLocks.erase(islockHash);
        }
    }

    if (pend.empty()) {
        return false;
    }

    // A verified lock is marked as on its way (MarkOnItsWay): one from the no-tx queue or of the node's own as it is
    // queued, one of this batch once it has passed its checks. Its mark goes when the lock is processed or refused for
    // good (ForgetRequeued), and what is left of the batch's marks goes once the batch is done with. A lock queued
    // again meanwhile keeps its mark, and so does every lock a batch puts back in the queue.
    std::vector<std::pair<uint256, uint256>> batch_locks; // txid, lock hash
    for (const auto& [hash, entry] : pend) batch_locks.emplace_back(entry.second->txid, hash);
    const auto forget_requeued = [&] {
        LOCK(cs_pendingLocks);
        for (const auto& [txid, hash] : batch_locks) ForgetRequeuedLocked(txid, hash);
    };
    bool verified{false};
    try {
        verified = ProcessPendingInstantSendLocksBatch(peerman, pend);
    } catch (const CoinbaseChainlockReadError&) {
        throw; // the batch is back in the queue (RequeueOnHistoryReadError)
    } catch (...) {
        forget_requeued();
        throw;
    }
    forget_requeued();
    return verified && fMoreWork;
}

bool CInstantSendManager::ProcessPendingInstantSendLocksBatch(PeerManager& peerman, std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher>& pend)
{
    // The whole batch verifies against the profile resolved at this tip. A lock
    // signed a block earlier under the other profile, right at the switchover,
    // fails verification and is dropped -- the same brink the quorum selection
    // already accepts, and it costs one lock, never a block.
    const auto& llmq_params_opt = Params().GetLLMQ(GetLLMQType());
    if (!llmq_params_opt) {
        return false;
    }
    const auto& llmq_params = llmq_params_opt.value();
    auto dkgInterval = llmq_params.dkgInterval;

    RequeueOnHistoryReadError(pend, [&] {
        // First check against the current active set and don't ban
        auto badISLocks = ProcessPendingInstantSendLocks(llmq_params, peerman, /*signOffset=*/0, pend, false);
        if (!badISLocks.empty()) {
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- doing verification on old active set\n", __func__);

            // filter out valid IS locks from "pend"
            for (auto it = pend.begin(); it != pend.end(); ) {
                if (!badISLocks.count(it->first)) {
                    it = pend.erase(it);
                } else {
                    ++it;
                }
            }
            // Now check against the previous active set and perform banning if this fails
            ProcessPendingInstantSendLocks(llmq_params, peerman, dkgInterval, pend, true);
        }
    });

    return true;
}

void CInstantSendManager::RequeueOnHistoryReadError(
    std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher>& pend,
    const std::function<void()>& work)
{
    // The quorum lookup during verification can hit a local history read error after the batch has left the queue.
    // Its locks -- verified ones among them, back from the no-tx queue or the node's own -- are then kept nowhere,
    // so put back what `pend` still holds before passing the error on: all of it, or the locks left for the older
    // quorum set. One processed before the error is handled again later; a known lock ends early there. This can
    // exceed the queue limit by at most one batch, as a verified lock already may.
    try {
        work();
    } catch (const CoinbaseChainlockReadError&) {
        LOCK(cs_pendingLocks);
        for (auto& [hash, entry] : pend) {
            AddPendingLock(hash, std::move(entry));
        }
        throw;
    }
}

std::unordered_set<uint256, StaticSaltedHasher> CInstantSendManager::ProcessPendingInstantSendLocks(
    const Consensus::LLMQParams& llmq_params, PeerManager& peerman, int signOffset,
    const std::unordered_map<uint256, std::pair<NodeId, CInstantSendLockPtr>, StaticSaltedHasher>& pend, bool ban)
{
    CBLSBatchVerifier<NodeId, uint256> batchVerifier(false, true, 8, bls::bls_legacy_scheme.load());
    std::unordered_map<uint256, CRecoveredSig, StaticSaltedHasher> recSigs;
    // The locks this node has checked: handed to the verifier below, or whose request id and txid a recovered sig
    // this node has already verified covers. Only these may be processed. A lock skipped on the way -- an unreadable
    // signature or an unknown cycle block -- never reaches the verifier, so it cannot show up among its bad messages
    // either; those alone do not tell which locks were checked. Such a lock marks its source bad, but the source's
    // other locks are still judged one by one: one of them may be a lock verified before, back from the no-tx queue
    // under the peer it came from.
    std::unordered_set<uint256, StaticSaltedHasher> checked;

    size_t verifyCount = 0;
    size_t alreadyVerified = 0;
    for (const auto& p : pend) {
        const auto& hash = p.first;
        auto nodeId = p.second.first;
        const auto& islock = p.second.second;

        if (!islock->sig.Get().IsValid()) {
            batchVerifier.MarkBadSource(nodeId);
            continue;
        }

        auto id = islock->GetRequestId();

        // no need to verify an ISLOCK if we already have verified the recovered sig that belongs to it
        if (sigman.HasRecoveredSig(llmq_params.type, id, islock->txid)) {
            alreadyVerified++;
            checked.emplace(hash);
            continue;
        }

        const auto blockIndex = WITH_LOCK(cs_main, return m_chainstate.m_blockman.LookupBlockIndex(islock->cycleHash));
        if (blockIndex == nullptr) {
            batchVerifier.MarkBadSource(nodeId);
            continue;
        }

        // Which quorum signed this lock.
        //
        // No InstantSend profile of this chain rotates, so cycleHash IS the
        // signing quorum's own base block, and the signer is named outright.
        //
        // Replaying the selection in the non-rotated case is what this fork did
        // until now, and it rejected locks the network had signed. The signer
        // picks the lowest-scoring of the signingActiveQuorumCount quorums
        // active at its own tip, which can be several cycles old; the replay ran
        // it at cycleHash + dkgInterval - 1, where the candidate set is {that
        // quorum and OLDER ones} instead of {that quorum and NEWER ones}.
        // Whenever an older quorum outscored the real signer the lock failed as
        // "invalid sig in islock" -- measured on the devnet at about 1/5, 1/3 and
        // 3/7 of locks at two, three and four cycles of age, and only when the
        // ISLOCK outran its recovered signature, which carries the quorum
        // explicitly. Safety was never at stake (the masternodes hold the lock
        // and the double spend is refused), but the node that dropped it then
        // waited out the unlocked mining delay and scored its sender as bad.
        //
        // Naming is not trust: the quorum still has to be one this node holds and
        // still counts as active, and the signature is still checked against its
        // public key below. When it is neither -- a node too far behind to know
        // it, or a lock old enough to have aged out -- the old path is what runs,
        // so this can add an acceptance and never remove one.
        //
        // "Active" is IsQuorumActive, the bound this node already applies to sig
        // shares and recovered signatures: the keepOldConnections newest, more
        // than signingActiveQuorumCount on every profile. The signer chooses
        // among the quorums active SIGN_HEIGHT_OFFSET blocks below its tip, so
        // for a few blocks after a new commitment is mined it can still pick the
        // one that has just dropped out of this node's signingActiveQuorumCount;
        // with that narrower bound the lock fell back to the replay and could be
        // rejected again.
        //
        // The bound is checked before the quorum is looked up, as on the
        // recovered-signature path: GetQuorum can rebuild a historical quorum on
        // a cache miss, and a lock naming an old cycle must not force that work.
        CQuorumCPtr quorum;
        if (IsQuorumActive(llmq_params.type, qman, islock->cycleHash)) {
            quorum = qman.GetQuorum(llmq_params.type, islock->cycleHash);
        }
        if (quorum == nullptr) {
            int nSignHeight{-1};
            const auto dkgInterval = llmq_params.dkgInterval;
            if (blockIndex->nHeight + dkgInterval < m_chainstate.m_chain.Height()) {
                nSignHeight = blockIndex->nHeight + dkgInterval - 1;
            }

            quorum = llmq::SelectQuorumForSigning(llmq_params, m_chainstate.m_chain, qman, id, nSignHeight, signOffset);
        }
        if (!quorum) {
            // No quorum to check this lock against (a cycleHash with none, such as the genesis block): drop this lock
            // alone. Its source is not scored: the second pass selects with another signOffset and can miss a quorum
            // the first one found, so a missing quorum says nothing about the sender.
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s: no quorum to verify against (cycleHash=%s, signOffset=%d), peer=%d\n", __func__,
                     islock->txid.ToString(), hash.ToString(), islock->cycleHash.ToString(), signOffset, nodeId);
            continue;
        }
        uint256 signHash = BuildSignHash(llmq_params.type, quorum->qc->quorumHash, id, islock->txid);
        batchVerifier.PushMessage(nodeId, hash, signHash, islock->sig.Get(), quorum->qc->quorumPublicKey);
        checked.emplace(hash);
        verifyCount++;

        // We can reconstruct the CRecoveredSig objects from the islock and pass it to the signing manager, which
        // avoids unnecessary double-verification of the signature. We however only do this when verification here
        // turns out to be good (which is checked further down)
        if (!sigman.HasRecoveredSigForId(llmq_params.type, id)) {
            recSigs.try_emplace(hash, CRecoveredSig(llmq_params.type, quorum->qc->quorumHash, id, islock->txid, islock->sig));
        }
    }

    cxxtimer::Timer verifyTimer(true);
    batchVerifier.Verify();
    verifyTimer.stop();

    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- verified locks. count=%d, alreadyVerified=%d, vt=%d, nodes=%d\n", __func__,
            verifyCount, alreadyVerified, verifyTimer.count(), batchVerifier.GetUniqueSourceCount());

    std::unordered_set<uint256, StaticSaltedHasher> badISLocks;

    // The locks that passed their checks are on their way from here until each is processed: the transaction of
    // each is kept meanwhile, also between its lookup and the lock being stored
    {
        LOCK(cs_pendingLocks);
        for (const auto& [hash, entry] : pend) {
            if (checked.count(hash) && !batchVerifier.badMessages.count(hash)) MarkOnItsWay(entry.second->txid, hash);
        }
    }

    if (ban && !batchVerifier.badSources.empty()) {
        LOCK(cs_main);
        for (const auto& nodeId : batchVerifier.badSources) {
            // Not a source whose wrong signatures make up for each other in a sum without weights: a node that
            // verifies without them accepts and relays such locks (CBLSBatchVerifier). They are refused here all the
            // same (badMessages).
            if (batchVerifier.excusedSources.count(nodeId)) continue;
            // Let's not be too harsh, as the peer might simply be unlucky and might have sent us an old lock which
            // does not validate anymore due to changed quorums
            peerman.Misbehaving(nodeId, 20, "invalid InstantSend lock");
        }
    }
    for (const auto& p : pend) {
        const auto& hash = p.first;
        auto nodeId = p.second.first;
        const auto& islock = p.second.second;

        if (!checked.count(hash)) {
            // Never verified (see `checked`), so dropped. Unlike a bad signature it is not retried against the older
            // quorum set, the only pass that scores sources.
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s: not verified, dropping islock, peer=%d\n", __func__,
                     islock->txid.ToString(), hash.ToString(), nodeId);
            ForgetRequeued(islock->txid, hash);
            continue;
        }

        if (batchVerifier.badMessages.count(hash)) {
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s: invalid sig in islock, peer=%d\n", __func__,
                     islock->txid.ToString(), hash.ToString(), nodeId);
            badISLocks.emplace(hash);
            // The pass that scores sources is the last one: a lock that fails it is refused for good
            if (ban) ForgetRequeued(islock->txid, hash);
            continue;
        }

        ProcessInstantSendLock(nodeId, peerman, hash, islock);
        // Stored, waiting again or dropped: the lock is on its way no more
        ForgetRequeued(islock->txid, hash);

        // See comment further on top. We pass a reconstructed recovered sig to the signing manager to avoid
        // double-verification of the sig.
        auto it = recSigs.find(hash);
        if (it != recSigs.end()) {
            auto recSig = std::make_shared<CRecoveredSig>(std::move(it->second));
            if (!sigman.HasRecoveredSigForId(llmq_params.type, recSig->getId())) {
                LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s: passing reconstructed recSig to signing mgr, peer=%d\n", __func__,
                         islock->txid.ToString(), hash.ToString(), nodeId);
                sigman.PushReconstructedRecoveredSig(recSig);
            }
        }
    }

    return badISLocks;
}

CInstantSendManager::LockOutcome CInstantSendManager::ProcessInstantSendLock(NodeId from, PeerManager& peerman, const uint256& hash,
                                                                              const CInstantSendLockPtr& islock)
{
    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s: processing islock, peer=%d\n", __func__,
             islock->txid.ToString(), hash.ToString(), from);
    {
        // A lock for these outputs is here: the one this node was creating for them goes, of whichever transaction it
        // was (with the index entry of that transaction, not of the one this lock names)
        LOCK(cs_creating);
        if (const auto it = creatingInstantSendLocks.find(islock->GetRequestId()); it != creatingInstantSendLocks.end()) {
            TakeCreatingLock(it);
        }
    }
    const LockOutcome dropped{LockStep::DROPPED, std::nullopt};
    if (db.KnownInstantSendLock(hash)) {
        return dropped;
    }

    uint256 hashBlock;
    CTransactionRef tx = GetTransaction(/* block_index */ nullptr, &mempool, islock->txid, Params().GetConsensus(), hashBlock);
    const CBlockIndex* pindexMined{nullptr};
    // we ignore failure here as we must be able to propagate the lock even if we don't have the TX locally
    if (tx && !hashBlock.IsNull()) {
        pindexMined = WITH_LOCK(cs_main, return m_chainstate.m_blockman.LookupBlockIndex(hashBlock));

        // Let's see if the TX that was locked by this islock is already mined in a ChainLocked block. If yes,
        // we can simply ignore the islock, as the ChainLock implies locking of all TXs in that chain
        if (pindexMined != nullptr && clhandler.HasChainLock(pindexMined->nHeight, pindexMined->GetBlockHash())) {
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txlock=%s, islock=%s: dropping islock as it already got a ChainLock in block %s, peer=%d\n", __func__,
                     islock->txid.ToString(), hash.ToString(), hashBlock.ToString(), from);
            return dropped;
        }
    }

    const auto sameTxIsLock = db.GetInstantSendLockByTxid(islock->txid);
    if (sameTxIsLock != nullptr) {
        // can happen, nothing to do
        return dropped;
    }
    for (const auto& in : islock->inputs) {
        const auto sameOutpointIsLock = db.GetInstantSendLockByInput(in);
        if (sameOutpointIsLock != nullptr) {
            LogPrintf("CInstantSendManager::%s -- txid=%s, islock=%s: conflicting outpoint in islock. input=%s, other islock=%s, peer=%d\n", __func__,
                      islock->txid.ToString(), hash.ToString(), in.ToStringShort(), ::SerializeHash(*sameOutpointIsLock).ToString(), from);
        }
    }

    if (m_after_lookup_hook_for_test) m_after_lookup_hook_for_test();

    // Whether the rules are in force for this lock. They start under the mempool's lock (SetTipHeight), and are asked
    // about under it once: everything below is decided on one side of that start.
    bool keeps{false};
    {
        LOCK2(::cs_main, mempool.cs);
        keeps = KeepsLockedTxs();
        if (keeps && hashBlock.IsNull()) {
            // Once the rules are in force a lock is stored only together with its transaction, and where the
            // transaction is now is decided here, under the mempool's lock: it cannot enter or leave the mempool, nor
            // can a block be connected, in between. Either it is seen here, or it sees the waiting lock when it is
            // added or mined (AddNonLockedTx), and the lock is checked again. (Before the rules the transaction is not
            // looked for again: the lock is stored for the one that was found, or waits, or is dropped by a full
            // queue, as it always was.)
            const CTransactionRef looked_up{tx};
            const CTransactionRef in_mempool{mempool.get(islock->txid)};
            if ((looked_up != nullptr && looked_up->HasExtraPayloadField()) || (in_mempool != nullptr && in_mempool->HasExtraPayloadField())) {
                // Special transactions go on as they did before: what the lookup found decides. The lock is stored for
                // the one it found, or waits for one it did not find (and a full queue drops it).
                tx = looked_up;
            } else if (in_mempool != nullptr) {
                tx = in_mempool;
            } else {
                // Not in the mempool now. It left for a block of the active chain, or arrived in one after the lookup
                // found nothing and the block's notice came before this lock is queued (the tracking has it then):
                // the chain's coins show it, and the lock is handled as it would have been, had the lookup found the
                // transaction in that block. Otherwise the lock waits for it, like the lock of a transaction that is
                // not known, and the peers are asked for it below.
                tx = nullptr;
                const CTransactionRef known{looked_up != nullptr ? looked_up : TrackedTx(islock->txid)};
                if (known != nullptr && !known->HasExtraPayloadField() && (pindexMined = FindUnspentInChain(*known)) != nullptr) {
                    if (clhandler.HasChainLock(pindexMined->nHeight, pindexMined->GetBlockHash())) return dropped;
                    tx = known;
                }
            }
        }
        if (tx == nullptr) {
            // put it in a separate pending map and try again later
            LOCK(cs_pendingLocks);
            if (!pendingNoTxInstantSendLocks.Contains(hash)) {
                // A dropped lock (another lock for the transaction waits already, or the queue is full) is kept nowhere: not in the database, not in a queue. Everything below
                // acts on a lock this node holds -- relaying it, dropping the recovered sigs of its inputs,
                // resolving block conflicts as if its transaction were known -- so stop here, as if it
                // had never arrived; a later announcement can bring it again.
                switch (pendingNoTxInstantSendLocks.Add(hash, std::make_pair(from, islock), GetTime<std::chrono::seconds>())) {
                case NoTxLockQueue::AddResult::ADDED:
                    break;
                case NoTxLockQueue::AddResult::HAVE_TXID:
                    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: a lock for this transaction waits already, dropping islock=%s\n", __func__,
                             islock->txid.ToString(), hash.ToString());
                    return {LockStep::DROPPED, std::nullopt};
                case NoTxLockQueue::AddResult::FULL:
                    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- no-tx islock queue full, dropping islock=%s\n", __func__, hash.ToString());
                    return {LockStep::DROPPED, std::nullopt};
                }
            }
        } else {
            StoreLockForTx(hash, *islock, *tx, pindexMined);
        }
    }

    // This will also add children TXs to pendingRetryTxs
    RemoveNonLockedTx(islock->txid, true);
    // We don't need the recovered sigs for the inputs anymore. This prevents unnecessary propagation of these sigs.
    // We only need the ISLOCK from now on to detect conflicts
    TruncateRecoveredSigsForInputs(*islock);

    CInv inv(MSG_ISDLOCK, hash);
    if (tx != nullptr) {
        peerman.RelayInvFiltered(inv, *tx, ISDLOCK_PROTO_VERSION);
    } else {
        // we don't have the TX yet, so we only filter based on txid. Later when that TX arrives, we will re-announce
        // with the TX taken into account.
        peerman.RelayInvFiltered(inv, islock->txid, ISDLOCK_PROTO_VERSION);
    }

    // A ChainLock on a transaction the lock conflicts with refuses the lock for good: a stored one is in the database
    // no more. Once the rules are in force the lock is held nowhere from here (one that waits for its transaction
    // leaves its queue), and nothing more is done for it. (Before them the steps below ran for such a lock too, and
    // still do.)
    WaitForNotices();
    const bool refused{ResolveBlockConflicts(hash, *islock)};
    if (refused && keeps) {
        if (tx == nullptr) WITH_LOCK(cs_pendingLocks, pendingNoTxInstantSendLocks.TakeByTxid(islock->txid));
        return dropped;
    }

    // The transaction the peers were asked for, if any: for the caller (LockOutcome)
    std::optional<uint256> asked_tx;
    if (tx != nullptr) {
        // A conflicting transaction took the locked one's place in the mempool
        if (RemoveMempoolConflictsForLock(peerman, hash, *islock)) asked_tx = islock->txid;
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- notify about lock %s for tx %s\n", __func__,
                hash.ToString(), tx->GetHash().ToString());
        GetMainSignals().NotifyTransactionLock(tx, islock);
        // bump mempool counter to make sure newly locked txes are picked up by getblocktemplate
        mempool.AddTransactionsUpdated(1);
    } else {
        AskPeersForTx(peerman, islock->txid);
        asked_tx = islock->txid;
    }
    if (refused) return {LockStep::DROPPED, asked_tx};
    return {tx != nullptr ? LockStep::STORED : LockStep::WAITING, asked_tx};
}

void CInstantSendManager::StoreLockForTx(const uint256& hash, const CInstantSendLock& islock, const CTransaction& tx, const CBlockIndex* pindexMined)
{
    AssertLockHeld(mempool.cs);
    db.WriteNewInstantSendLock(hash, islock);
    if (pindexMined) {
        db.WriteInstantSendLockMined(hash, pindexMined->nHeight);
    }
    // Stored and pinned under one hold of the mempool's lock: the mempool keeps the transaction from here on.
    // Special transactions go on as they did before (no pin), and so does every transaction before the rules.
    if (KeepsLockedTxs() && !tx.HasExtraPayloadField()) {
        mempool.PinInstantSendLocked(islock.txid);
    }
    // Locked (by the quorum without this node, if it left the transaction out): nothing to offer again
    mempool.UnmarkLockLeftOut(islock.txid);
}

const CBlockIndex* CInstantSendManager::FindUnspentInChain(const CTransaction& tx) const
{
    AssertLockHeld(::cs_main);
    // The coins of the active chain's tip: an output found there was created by a block of that chain
    const CCoinsViewCache& coins{m_chainstate.CoinsTip()};
    for (uint32_t n{0}; n < tx.vout.size(); ++n) {
        if (const Coin& coin{coins.AccessCoin(COutPoint{tx.GetHash(), n})}; !coin.IsSpent()) {
            return m_chainstate.m_chain[coin.nHeight];
        }
    }
    return nullptr;
}

std::pair<const CBlockIndex*, bool> CInstantSendManager::FindIndexedInChain(const uint256& txid) const
{
    if (!g_txindex) return {nullptr, true};
    // The index's best block first: the index has written every block up to it and takes no entry out, so what it does
    // not have after this, no block up to that one has
    const IndexSummary summary{g_txindex->GetSummary()};
    uint256 block_hash;
    CTransactionRef found;
    const bool indexed{g_txindex->FindTx(txid, block_hash, found)};
    LOCK(::cs_main);
    if (indexed) {
        // (The index keeps the entry of a block that was disconnected until another block has the transaction)
        const CBlockIndex* pindex{m_chainstate.m_blockman.LookupBlockIndex(block_hash)};
        if (pindex != nullptr && m_chainstate.m_chain.Contains(pindex)) return {pindex, true};
    }
    const CBlockIndex* tip{m_chainstate.m_chain.Tip()};
    return {nullptr, summary.synced && tip != nullptr && summary.best_block_hash == tip->GetBlockHash()};
}

std::optional<std::pair<uint256, NoTxLockQueue::Entry>> CInstantSendManager::RequeueWaitingLock(const uint256& txid)
{
    AssertLockHeld(cs_pendingLocks);
    // The lock goes through the checks again, as before, on the quorums and the profile of the tip it now
    // meets its transaction at. A verified lock is queued even at the limit (see
    // HandleNewInstantSendLockRecoveredSig): it must not be stranded in the no-tx queue, nor push out another
    // verified lock.
    auto waiting{pendingNoTxInstantSendLocks.TakeByTxid(txid)};
    if (!waiting) return std::nullopt;
    // Out of the no-tx queue, the lock is in no queue the mempool asks about until it is processed. The mark tells
    // HoldsLock that it is on its way (the mempool's own asking, IsWaitingForTx, is as before).
    MarkOnItsWay(txid, waiting->first);
    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s\n", __func__, txid.ToString(), waiting->first.ToString());
    AddPendingLock(waiting->first, waiting->second);
    return waiting;
}

void CInstantSendManager::MarkOnItsWay(const uint256& txid, const uint256& hash)
{
    AssertLockHeld(cs_pendingLocks);
    m_requeued_txids[txid].insert(hash);
}

void CInstantSendManager::ForgetRequeued(const uint256& txid, const uint256& hash)
{
    LOCK(cs_pendingLocks);
    ForgetRequeuedLocked(txid, hash);
}

void CInstantSendManager::ForgetRequeuedLocked(const uint256& txid, const uint256& hash)
{
    AssertLockHeld(cs_pendingLocks);
    // Queued again while it was processed (its transaction arrived and took it out of the no-tx queue, or the batch
    // put it back): the run that takes it next owns the mark
    if (pendingInstantSendLocks.count(hash) != 0) return;
    const auto it{m_requeued_txids.find(txid)};
    if (it == m_requeued_txids.end()) return;
    it->second.erase(hash);
    if (it->second.empty()) m_requeued_txids.erase(it);
}

CTransactionRef CInstantSendManager::TrackedTx(const uint256& txid) const
{
    LOCK(cs_nonLocked);
    const auto it{nonLockedTxs.find(txid)};
    return it == nonLockedTxs.end() ? nullptr : it->second.tx;
}

bool CInstantSendManager::TrackedInChain(const uint256& txid) const
{
    const CBlockIndex* mined{nullptr};
    {
        LOCK(cs_nonLocked);
        if (const auto it{nonLockedTxs.find(txid)}; it != nonLockedTxs.end()) mined = it->second.pindexMined;
    }
    return mined != nullptr && WITH_LOCK(::cs_main, return m_chainstate.m_chain.Contains(mined));
}

void CInstantSendManager::AskPeersForTx(PeerManager& peerman, const uint256& txid)
{
    if (m_ask_peers_hook_for_test) m_ask_peers_hook_for_test(txid);
    peerman.AskPeersForTransaction(txid, m_is_masternode);
}

void CInstantSendManager::TransactionAddedToMempool(PeerManager& peerman, const CTransactionRef& tx)
{
    if (!IsInstantSendEnabled() || !m_mn_sync.IsBlockchainSynced() || tx->vin.empty()) {
        return;
    }

    // we received an islock earlier?
    const auto requeued{WITH_LOCK(cs_pendingLocks, return RequeueWaitingLock(tx->GetHash()))};

    if (!requeued) {
        ProcessTx(*tx, false, Params().GetConsensus());
        // TX is not locked, so make sure it is tracked
        AddNonLockedTx(tx, nullptr);
    } else {
        RemoveMempoolConflictsForLock(peerman, requeued->first, *requeued->second.second);
    }
}

void CInstantSendManager::TransactionRemovedFromMempool(const CTransactionRef& tx, std::optional<MemPoolRemovalReason> reason)
{
    if (tx->vin.empty()) {
        return;
    }

    CInstantSendLockPtr islock = db.GetInstantSendLockByTxid(tx->GetHash());

    if (islock == nullptr) {
        // Once the rules are in force, a transaction without a lock is no longer tracked, unless it is mined: this
        // is also called for a transaction a peer sent that was not accepted. (Before them it stays tracked, as it
        // always did.)
        if (KeepsLockedTxs()) RemoveNonLockedTx(tx->GetHash(), false, /*keepMined=*/true);
        // A removal from the mempool starts the grace of the signing records; a transaction that was not accepted says
        // nothing of the mempool
        if (reason) SigningRecordsLeft(*tx);
        return;
    }

    const auto remove_lock = [&] {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- transaction %s was removed from mempool\n", __func__, tx->GetHash().ToString());
        RemoveConflictingLock(::SerializeHash(*islock), *islock);
    };
    // The lock of a special transaction goes with every removal, as it always did: such a transaction can leave the
    // mempool for reasons other than its inputs
    if (tx->HasExtraPayloadField()) {
        remove_lock();
        return;
    }
    if (m_removal_hook_for_test) m_removal_hook_for_test();
    // For an ordinary transaction, which rules apply, whether it is in the mempool and whether it is mined are looked
    // at and acted on under one hold of the mempool's lock (cs_main first: the removal of the lock takes it): the
    // rules cannot start (SetTipHeight), the transaction cannot come back, nor a block be connected, in between.
    LOCK2(::cs_main, mempool.cs);
    const bool keeps{KeepsLockedTxs()};
    // Before the rules, as it always was: the lock goes with every removal, and with a transaction of a peer that was
    // not accepted
    if (!keeps) {
        remove_lock();
        return;
    }
    // Once they are in force, the lock goes only with a removal of the transaction from the mempool. A transaction of
    // a peer that was not accepted was not removed: it says nothing about the lock.
    if (!reason) return;
    // The notification of a removal comes after the removal: the transaction may be back in the mempool since, or in
    // a block of the active chain. Its coins show that, unless blocks have spent all of its outputs meanwhile: then a
    // transaction in the mempool that a stored lock builds on it shows it. Such a removal says nothing about the lock.
    if (mempool.exists(tx->GetHash()) || FindUnspentInChain(*tx) != nullptr || HasLockedDescendantInMempool(tx->GetHash())) return;
    // The transaction is gone: its lock goes, and the locks built on it go with it, as they always did
    // (RemoveChainedInstantSendLocks). A transaction built on one that is gone is not in the mempool either, and may not
    // be heard of on its own: its lock can be stored without it (after a restart that does not load the mempool).
    remove_lock();
}

bool CInstantSendManager::HasLockedDescendantInMempool(const uint256& txid) const
{
    const auto built_on{db.GetChainedLockedTxids(txid)};
    return std::any_of(built_on.begin(), built_on.end(), [&](const uint256& descendant) { return mempool.exists(descendant); });
}

void CInstantSendManager::BlockConnected(const std::shared_ptr<const CBlock>& pblock, const CBlockIndex* pindex)
{
    if (!IsInstantSendEnabled()) {
        m_notified_tip = pindex;
        return;
    }

    if (m_mn_sync.IsBlockchainSynced()) {
        const bool has_chainlock = clhandler.HasChainLock(pindex->nHeight, pindex->GetBlockHash());
        for (const auto& tx : pblock->vtx) {
            if (tx->IsCoinBase() || tx->IsCoinStake() || tx->vin.empty()) {
                // coinbase and TXs with no inputs can't be locked
                continue;
            }

            if (!IsLocked(tx->GetHash()) && !has_chainlock) {
                ProcessTx(*tx, true, Params().GetConsensus());
                // TX is not locked, so make sure it is tracked
                AddNonLockedTx(tx, pindex);
            } else {
                // TX is locked, so make sure we don't track it anymore
                RemoveNonLockedTx(tx->GetHash(), true);
            }
        }
    }

    db.WriteBlockInstantSendLocks(pblock, pindex);
    m_notified_tip = pindex;
}

void CInstantSendManager::BlockDisconnected(const std::shared_ptr<const CBlock>& pblock, const CBlockIndex* pindexDisconnected)
{
    db.RemoveBlockInstantSendLocks(pblock, pindexDisconnected);
    m_notified_tip = pindexDisconnected->pprev;
}

void CInstantSendManager::AddNonLockedTx(const CTransactionRef& tx, const CBlockIndex* pindexMined)
{
    {
        LOCK(cs_nonLocked);
        auto [it, did_insert] = nonLockedTxs.emplace(tx->GetHash(), NonLockedTxInfo());
        auto& nonLockedTxInfo = it->second;
        nonLockedTxInfo.pindexMined = pindexMined;

        // A child that arrived first has left an entry without the transaction, which keeps its children. Once the
        // rules are in force it is filled in; before, it stays empty, as it always did, so a later lock's search for
        // conflicting blocks (ResolveBlockConflicts) finds what it found before.
        if (did_insert || (nonLockedTxInfo.tx == nullptr && KeepsLockedTxs())) {
            nonLockedTxInfo.tx = tx;
            for (const auto &in: tx->vin) {
                nonLockedTxs[in.prevout.hash].children.emplace(tx->GetHash());
                nonLockedTxsByOutpoints.emplace(in.prevout, tx->GetHash());
            }
        }
    }
    {
        LOCK(cs_pendingLocks);
        // we received an islock earlier? let's put it into pending and verify/lock
        RequeueWaitingLock(tx->GetHash());

    }
    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, pindexMined=%s\n", __func__,
             tx->GetHash().ToString(), pindexMined ? pindexMined->GetBlockHash().ToString() : "");
}

void CInstantSendManager::RemoveNonLockedTx(const uint256& txid, bool retryChildren, bool keepMined)
{
    LOCK(cs_nonLocked);

    auto it = nonLockedTxs.find(txid);
    if (it == nonLockedTxs.end()) {
        return;
    }
    const auto& info = it->second;
    if (keepMined && info.pindexMined) {
        return;
    }

    size_t retryChildrenCount = 0;
    if (retryChildren) {
        // TX got locked, so we can retry locking children
        LOCK(cs_pendingRetry);
        for (const auto& childTxid : info.children) {
            pendingRetryTxs.emplace(childTxid);
            retryChildrenCount++;
        }
    }
    // don't try to lock it anymore
    WITH_LOCK(cs_pendingRetry, pendingRetryTxs.erase(txid));

    if (info.tx) {
        for (const auto& in : info.tx->vin) {
            if (auto jt = nonLockedTxs.find(in.prevout.hash); jt != nonLockedTxs.end()) {
                jt->second.children.erase(txid);
                if (!jt->second.tx && jt->second.children.empty()) {
                    nonLockedTxs.erase(jt);
                }
            }
            // The index keeps the first tracked spender of an outpoint, which may be another transaction: once the
            // rules are in force the entry goes with the transaction it names only. (Before them it goes with any
            // spender of the outpoint, as it always did.)
            if (auto kt = nonLockedTxsByOutpoints.find(in.prevout); kt != nonLockedTxsByOutpoints.end() && (kt->second == txid || !KeepsLockedTxs())) {
                nonLockedTxsByOutpoints.erase(kt);
            }
        }
    }

    nonLockedTxs.erase(it);

    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, retryChildren=%d, retryChildrenCount=%d\n", __func__,
             txid.ToString(), retryChildren, retryChildrenCount);
}

void CInstantSendManager::RemoveConflictedTx(const CTransaction& tx)
{
    RemoveNonLockedTx(tx.GetHash(), false);

    LOCK(cs_inputReqests);
    for (const auto& in : tx.vin) {
        // The request id of an input is made from the output it spends, as everywhere else (TrySignInputLocks)
        auto inputRequestId = ::SerializeHash(std::make_pair(INPUTLOCK_REQUESTID_PREFIX, in.prevout));
        inputRequestIds.erase(inputRequestId);
    }
}

void CInstantSendManager::SigningRecordsLeft(const CTransaction& tx)
{
    const auto now{GetTime<std::chrono::seconds>()};
    const uint256& txid{tx.GetHash()};
    {
        LOCK(cs_inputReqests);
        for (const auto& in : tx.vin) {
            const auto it{inputRequestIds.find(::SerializeHash(std::make_pair(INPUTLOCK_REQUESTID_PREFIX, in.prevout)))};
            // Of the transactions that spend an output, the record is of the one that wrote it last
            if (it != inputRequestIds.end() && it->second.txid == txid) it->second.times.left = now;
        }
    }
    LOCK(cs_creating);
    const auto by_txid{txToCreatingInstantSendLocks.find(txid)};
    if (by_txid == txToCreatingInstantSendLocks.end()) return;
    const auto it{creatingInstantSendLocks.find(by_txid->second)};
    if (it != creatingInstantSendLocks.end() && it->second.islock.txid == txid) it->second.times.left = now;
}

bool CInstantSendManager::ExpireSigningRecords()
{
    if (!m_is_masternode) return false;
    const auto now{GetTime<std::chrono::seconds>()};
    // At most every SIGNING_RECORD_SWEEP; a clock set back does not hold the sweep up
    if (now >= m_last_signing_sweep && now - m_last_signing_sweep < SIGNING_RECORD_SWEEP) return false;
    // The time a record's grace runs from: when its transaction was seen leaving the mempool, else when it was written.
    // One whose grace may have passed is looked at (one written ahead of a clock set back too).
    const auto grace_start = [](const SigningTimes& times) { return times.left.count() != 0 ? times.left : times.written; };
    const auto due = [&](const SigningTimes& times) {
        const auto start{grace_start(times)};
        return now < start || now - start >= SIGNING_RECORD_GRACE;
    };

    // 1. The records due, each store under its own lock, one after the other
    struct DueLock {
        uint256 id;
        uint256 txid;
        SigningTimes times;
        std::pair<Consensus::LLMQType, uint256> quorum;
    };
    std::vector<std::pair<uint256, InputRequest>> inputs;
    std::vector<DueLock> creating;
    bool any{false};
    {
        LOCK(cs_inputReqests);
        any = !inputRequestIds.empty();
        for (const auto& [id, request] : inputRequestIds) {
            if (due(request.times)) inputs.emplace_back(id, request);
        }
    }
    {
        LOCK(cs_creating);
        any = any || !creatingInstantSendLocks.empty();
        for (const auto& [id, record] : creatingInstantSendLocks) {
            if (due(record.times)) creating.push_back({id, record.islock.txid, record.times, {record.llmq_type, record.quorum_hash}});
        }
    }
    if (!any) return false;
    m_last_signing_sweep = now;
    if (inputs.empty() && creating.empty()) return true;

    // 2. Which of their transactions are in the mempool, under one hold of its lock and none of the two above
    std::unordered_set<uint256, StaticSaltedHasher> in_mempool;
    {
        LOCK(mempool.cs);
        for (const auto& input : inputs) {
            if (mempool.exists(input.second.txid)) in_mempool.insert(input.second.txid);
        }
        for (const auto& record : creating) {
            if (mempool.exists(record.txid)) in_mempool.insert(record.txid);
        }
    }
    // And which of the quorums asked to sign the other locks are still active: each quorum is asked once, with none of
    // the locks above held. (If the question cannot be answered, a local read error, the sweep ends here and has erased
    // nothing: the worker takes the error.)
    std::map<std::pair<Consensus::LLMQType, uint256>, bool> quorum_active;
    for (const auto& record : creating) {
        if (in_mempool.count(record.txid) != 0) continue;
        const auto [it, inserted] = quorum_active.try_emplace(record.quorum, false);
        if (inserted) it->second = SigningQuorumActive(record.quorum.first, record.quorum.second);
    }
    if (m_sweep_hook_for_test) m_sweep_hook_for_test();

    // 3. Each record that has not changed since the first step: written anew while it is alive (its transaction is in
    // the mempool; for a lock being created also while its quorum is active, whose signature can still come); else its
    // grace starts now, if it had not started (or started ahead of a clock set back); else it goes
    enum class Fate { KEEP, ERASE };
    const auto settle = [&](SigningTimes& times, bool alive) {
        if (alive) {
            times = {now, std::chrono::seconds{0}};
            return Fate::KEEP;
        }
        if (times.left.count() == 0 || times.left > now) {
            times.left = now;
            return Fate::KEEP;
        }
        return Fate::ERASE;
    };
    size_t erased{0};
    {
        LOCK(cs_inputReqests);
        for (const auto& [id, seen] : inputs) {
            const auto it{inputRequestIds.find(id)};
            if (it == inputRequestIds.end() || !(it->second == seen)) continue;
            if (settle(it->second.times, in_mempool.count(seen.txid) != 0) == Fate::ERASE) {
                inputRequestIds.erase(it);
                ++erased;
            }
        }
    }
    {
        LOCK(cs_creating);
        for (const auto& seen : creating) {
            const auto it{creatingInstantSendLocks.find(seen.id)};
            if (it == creatingInstantSendLocks.end() || it->second.islock.txid != seen.txid || !(it->second.times == seen.times)) continue;
            const bool alive{in_mempool.count(seen.txid) != 0 || quorum_active.at(seen.quorum)};
            if (settle(it->second.times, alive) == Fate::ERASE) {
                TakeCreatingLock(it);
                ++erased;
            }
        }
    }
    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- looked at %d input and %d lock signing records, %d expired\n",
             __func__, inputs.size(), creating.size(), erased);
    return true;
}

void CInstantSendManager::TruncateRecoveredSigsForInputs(const llmq::CInstantSendLock& islock)
{
    const auto llmqType = GetLLMQType();
    for (const auto& in : islock.inputs) {
        auto inputRequestId = ::SerializeHash(std::make_pair(INPUTLOCK_REQUESTID_PREFIX, in));
        WITH_LOCK(cs_inputReqests, inputRequestIds.erase(inputRequestId));
        sigman.TruncateRecoveredSig(llmqType, inputRequestId);
    }
}

void CInstantSendManager::NotifyChainLock(const CBlockIndex* pindexChainLock)
{
    HandleFullyConfirmedBlock(pindexChainLock);
}

void CInstantSendManager::UpdatedBlockTip(const CBlockIndex* pindexNew)
{
    bool fDIP0008Active = pindexNew->pprev && pindexNew->pprev->nHeight >= Params().GetConsensus().DIP0008Height;

    if (AreChainLocksEnabled(spork_manager) && fDIP0008Active) {
        // Nothing to do here. We should keep all islocks and let chainlocks handle them.
        return;
    }

    int nConfirmedHeight = pindexNew->nHeight - Params().GetConsensus().nInstantSendKeepLock;
    const CBlockIndex* pindex = pindexNew->GetAncestor(nConfirmedHeight);

    if (pindex) {
        HandleFullyConfirmedBlock(pindex);
    }
}

void CInstantSendManager::HandleFullyConfirmedBlock(const CBlockIndex* pindex)
{
    if (!IsInstantSendEnabled()) {
        return;
    }

    auto removeISLocks = db.RemoveConfirmedInstantSendLocks(pindex->nHeight);

    for (const auto& [islockHash, islock] : removeISLocks) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s: removed islock as it got fully confirmed\n", __func__,
                 islock->txid.ToString(), islockHash.ToString());

        // No need to keep recovered sigs for fully confirmed IS locks, as there is no chance for conflicts
        // from now on. All inputs are spent now and can't be spend in any other TX.
        TruncateRecoveredSigsForInputs(*islock);

        // And we don't need the recovered sig for the ISLOCK anymore, as the block in which it got mined is considered
        // fully confirmed now
        sigman.TruncateRecoveredSig(GetLLMQType(), islock->GetRequestId());
    }

    db.RemoveArchivedInstantSendLocks(pindex->nHeight - 100);

    // Find all previously unlocked TXs that got locked by this fully confirmed (ChainLock) block and remove them
    // from the nonLockedTxs map. Also collect all children of these TXs and mark them for retrying of IS locking.
    std::vector<uint256> toRemove;
    {
        LOCK(cs_nonLocked);
        for (const auto& p: nonLockedTxs) {
            const auto* pindexMined = p.second.pindexMined;

            if (pindexMined && pindex->GetAncestor(pindexMined->nHeight) == pindexMined) {
                toRemove.emplace_back(p.first);
            }
        }
    }
    for (const auto& txid : toRemove) {
        // This will also add children to pendingRetryTxs
        RemoveNonLockedTx(txid, true);
    }
}

bool CInstantSendManager::RemoveMempoolConflictsForLock(PeerManager& peerman, const uint256& hash,
                                                        const CInstantSendLock& islock)
{
    std::unordered_map<uint256, CTransactionRef, StaticSaltedHasher> toDelete;

    {
        LOCK(mempool.cs);

        for (const auto& in : islock.inputs) {
            auto it = mempool.mapNextTx.find(in);
            if (it == mempool.mapNextTx.end()) {
                continue;
            }
            if (it->second->GetHash() != islock.txid) {
                toDelete.emplace(it->second->GetHash(), mempool.get(it->second->GetHash()));

                LogPrintf("CInstantSendManager::%s -- txid=%s, islock=%s: mempool TX %s with input %s conflicts with islock\n", __func__,
                         islock.txid.ToString(), hash.ToString(), it->second->GetHash().ToString(), in.ToStringShort());
            }
        }

        for (const auto& p : toDelete) {
            mempool.removeRecursive(*p.second, MemPoolRemovalReason::CONFLICT);
        }
    }

    if (toDelete.empty()) return false;
    for (const auto& p : toDelete) {
        RemoveConflictedTx(*p.second);
    }
    AskPeersForTx(peerman, islock.txid);
    return true;
}

void CInstantSendManager::WaitForNotices()
{
    const CBlockIndex* const tip{WITH_LOCK(::cs_main, return m_chainstate.m_chain.Tip())};
    if (tip == m_notified_tip || tip == m_waited_in_vain) return;
    // All that is in the queue by now comes before this. The queue's thread can be held up, by a wallet that has much to do: the lock goes on then as if the
    // notices had come, and so do the next ones at this tip, without a wait.
    const auto come{std::make_shared<std::promise<void>>()};
    CallFunctionInValidationInterfaceQueue([come] { come->set_value(); });
    if (come->get_future().wait_for(m_notice_wait) != std::future_status::ready) m_waited_in_vain = tip;
}

bool CInstantSendManager::ResolveBlockConflicts(const uint256& islockHash, const llmq::CInstantSendLock& islock)
{
    // Lets first collect all non-locked TXs which conflict with the given ISLOCK
    std::unordered_map<const CBlockIndex*, std::unordered_map<uint256, CTransactionRef, StaticSaltedHasher>> conflicts;
    {
        LOCK(cs_nonLocked);
        for (const auto& in : islock.inputs) {
            auto it = nonLockedTxsByOutpoints.find(in);
            if (it != nonLockedTxsByOutpoints.end()) {
                auto& conflictTxid = it->second;
                if (conflictTxid == islock.txid) {
                    continue;
                }
                auto jt = nonLockedTxs.find(conflictTxid);
                if (jt == nonLockedTxs.end()) {
                    continue;
                }
                auto& info = jt->second;
                if (!info.pindexMined || !info.tx) {
                    continue;
                }
                LogPrintf("CInstantSendManager::%s -- txid=%s, islock=%s: mined TX %s with input %s and mined in block %s conflicts with islock\n", __func__,
                          islock.txid.ToString(), islockHash.ToString(), conflictTxid.ToString(), in.ToStringShort(), info.pindexMined->GetBlockHash().ToString());
                conflicts[info.pindexMined].emplace(conflictTxid, info.tx);
            }
        }
    }

    // Lets see if any of the conflicts was already mined into a ChainLocked block
    bool hasChainLockedConflict = false;
    for (const auto& p : conflicts) {
        const auto* pindex = p.first;
        if (clhandler.HasChainLock(pindex->nHeight, pindex->GetBlockHash())) {
            hasChainLockedConflict = true;
            break;
        }
    }

    // If a conflict was mined into a ChainLocked block, then we have no other choice and must prune the ISLOCK and all
    // chained ISLOCKs that build on top of this one. The probability of this is practically zero and can only happen
    // when large parts of the masternode network are controlled by an attacker. In this case we must still find consensus
    // and its better to sacrifice individual ISLOCKs then to sacrifice whole ChainLocks.
    if (hasChainLockedConflict) {
        LogPrintf("CInstantSendManager::%s -- txid=%s, islock=%s: at least one conflicted TX already got a ChainLock\n", __func__,
                  islock.txid.ToString(), islockHash.ToString());
        RemoveConflictingLock(islockHash, islock);
        return true;
    }

    bool isLockedTxKnown = WITH_LOCK(cs_pendingLocks, return !pendingNoTxInstantSendLocks.Contains(islockHash));

    bool activateBestChain = false;
    for (const auto& p : conflicts) {
        const auto* pindex = p.first;
        for (const auto& p2 : p.second) {
            const auto& tx = *p2.second;
            RemoveConflictedTx(tx);
        }

        LogPrintf("CInstantSendManager::%s -- invalidating block %s\n", __func__, pindex->GetBlockHash().ToString());

        BlockValidationState state;
        // need non-const pointer
        auto pindex2 = WITH_LOCK(::cs_main, return m_chainstate.m_blockman.LookupBlockIndex(pindex->GetBlockHash()));
        if (!m_chainstate.InvalidateBlock(state, pindex2)) {
            if (ShutdownRequested()) return false; // it stops between two blocks then
            LogPrintf("CInstantSendManager::%s -- InvalidateBlock failed: %s\n", __func__, state.ToString());
            // This should not have happened and we are in a state were it's not safe to continue anymore
            assert(false);
        }
        if (isLockedTxKnown) {
            activateBestChain = true;
        } else {
            LogPrintf("CInstantSendManager::%s -- resetting block %s\n", __func__, pindex2->GetBlockHash().ToString());
            LOCK(cs_main);
            m_chainstate.ResetBlockFailureFlags(pindex2);
        }
    }

    if (activateBestChain) {
        BlockValidationState state;
        if (!m_chainstate.ActivateBestChain(state)) {
            LogPrintf("CChainLocksHandler::%s -- ActivateBestChain failed: %s\n", __func__, state.ToString());
            // This should not have happened and we are in a state were it's not safe to continue anymore
            assert(false);
        }
    }
    return false;
}

void CInstantSendManager::RemoveConflictingLock(const uint256& islockHash, const llmq::CInstantSendLock& islock)
{
    LogPrintf("CInstantSendManager::%s -- txid=%s, islock=%s: Removing ISLOCK and its chained children\n", __func__,
              islock.txid.ToString(), islockHash.ToString());
    int tipHeight = WITH_LOCK(cs_main, return m_chainstate.m_chain.Height());

    auto removedIslocks = db.RemoveChainedInstantSendLocks(islockHash, islock.txid, tipHeight);
    for (const auto& h : removedIslocks) {
        LogPrintf("CInstantSendManager::%s -- txid=%s, islock=%s: removed (child) ISLOCK %s\n", __func__,
                  islock.txid.ToString(), islockHash.ToString(), h.ToString());
    }
}

void CInstantSendManager::ProcessPendingRetryLockTxs()
{
    const auto retryTxs = WITH_LOCK(cs_pendingRetry, return pendingRetryTxs);

    if (retryTxs.empty()) {
        return;
    }

    if (!IsInstantSendEnabled()) {
        return;
    }

    int retryCount = 0;
    for (const auto& txid : retryTxs) {
        CTransactionRef tx;
        const CBlockIndex* pindexMined{nullptr};
        {
            {
                LOCK(cs_nonLocked);
                auto it = nonLockedTxs.find(txid);
                if (it == nonLockedTxs.end()) {
                    continue;
                }
                tx = it->second.tx;
                pindexMined = it->second.pindexMined;
            }
            if (!tx) {
                continue;
            }
            // Offered again only while the node has it: in its mempool, or in a block of the active chain. Before the
            // rules of nInstantSendLockedMempoolHeight a transaction that left the mempool without a lock stays tracked,
            // and the lock of a parent puts it here: offered again in every round of the worker, it would write its
            // signing records anew each time, and they would never expire (ExpireSigningRecords). Its retry ends
            // instead; back in the mempool or in a block, it comes to ProcessTx on its own.
            if (!mempool.exists(txid)) {
                const CBlockIndex* in_chain{nullptr};
                bool final{true};
                {
                    LOCK(::cs_main);
                    in_chain = pindexMined != nullptr && m_chainstate.m_chain.Contains(pindexMined) ? pindexMined : FindUnspentInChain(*tx);
                }
                // Mined and every output spent by blocks since (or by its own block): the coins no longer show it, the
                // transaction index does
                if (in_chain == nullptr) std::tie(in_chain, final) = FindIndexedInChain(txid);
                if (in_chain == nullptr) {
                    // In neither. While the index has not read up to the tip the answer is not final: the next round
                    // asks again, and nothing is offered meanwhile.
                    if (final) WITH_LOCK(cs_pendingRetry, pendingRetryTxs.erase(txid));
                    continue;
                }
                if (in_chain != pindexMined) {
                    // Mined while the node did not look at blocks (InstantSend was off: BlockConnected), or in another
                    // block since. The tracking learns the block, as from that block's notice: it lets the transaction
                    // go, and its retry with it, once the block is confirmed (HandleFullyConfirmedBlock).
                    LOCK(cs_nonLocked);
                    if (auto it = nonLockedTxs.find(txid); it != nonLockedTxs.end()) {
                        it->second.pindexMined = in_chain;
                    }
                }
            }

            if (LOCK(cs_creating); txToCreatingInstantSendLocks.count(tx->GetHash())) {
                // we're already in the middle of locking this one
                continue;
            }
            if (IsLocked(tx->GetHash())) {
                continue;
            }
            if (GetConflictingLock(*tx) != nullptr) {
                // should not really happen as we have already filtered these out
                continue;
            }
        }

        // CheckCanLock is already called by ProcessTx, so we should avoid calling it twice. But we also shouldn't spam
        // the logs when retrying TXs that are not ready yet.
        if (LogAcceptDebug(BCLog::INSTANTSEND)) {
            if (!CheckCanLock(*tx, false, Params().GetConsensus())) {
                continue;
            }
            LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s: retrying to lock\n", __func__,
                     tx->GetHash().ToString());
        }

        ProcessTx(*tx, false, Params().GetConsensus());
        retryCount++;
    }

    if (retryCount != 0) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- retried %d TXs. nonLockedTxs.size=%d\n", __func__,
                 retryCount, WITH_LOCK(cs_nonLocked, return nonLockedTxs.size()));
    }
}

bool CInstantSendManager::AlreadyHave(const CInv& inv) const
{
    if (!IsInstantSendEnabled()) {
        return true;
    }

    return WITH_LOCK(cs_pendingLocks, return pendingInstantSendLocks.count(inv.hash) != 0 || pendingNoTxInstantSendLocks.Contains(inv.hash))
            || db.KnownInstantSendLock(inv.hash);
}

bool CInstantSendManager::GetInstantSendLockByHash(const uint256& hash, llmq::CInstantSendLock& ret) const
{
    if (!IsInstantSendEnabled()) {
        return false;
    }

    auto islock = db.GetInstantSendLockByHash(hash);
    if (!islock) {
        LOCK(cs_pendingLocks);
        auto it = pendingInstantSendLocks.find(hash);
        if (it != pendingInstantSendLocks.end()) {
            islock = it->second.second;
        } else {
            islock = pendingNoTxInstantSendLocks.Get(hash);
            if (!islock) {
                return false;
            }
        }
    }
    ret = *islock;
    return true;
}

CInstantSendLockPtr CInstantSendManager::GetInstantSendLockByTxid(const uint256& txid) const
{
    if (!IsInstantSendEnabled()) {
        return nullptr;
    }

    return db.GetInstantSendLockByTxid(txid);
}

bool CInstantSendManager::IsLocked(const uint256& txHash) const
{
    if (!IsInstantSendEnabled()) {
        // A parent asked for while InstantSend is off counts as not locked (CheckCanLock): a left-out transaction the
        // worker offers again now is marked again (ReofferLeftOutTxs)
        m_reoffer_saw_off = true;
        return false;
    }

    return db.KnownInstantSendLock(db.GetInstantSendLockHashByTxid(txHash));
}

bool CInstantSendManager::IsWaitingForTx(const uint256& txHash) const
{
    if (!IsInstantSendEnabled()) {
        return false;
    }

    LOCK(cs_pendingLocks);
    if (const auto* hash = pendingNoTxInstantSendLocks.FindTxid(txHash)) {
        LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- txid=%s, islock=%s\n", __func__,
                 txHash.ToString(), hash->ToString());
        return true;
    }
    return false;
}

void CInstantSendManager::InitKeepsLockedTxs()
{
    // Where the height is zero the rules hold from the start, before any tip is named
    m_keeps_locked_txs = Params().GetConsensus().nInstantSendLockedMempoolHeight <= 0;
}

bool CInstantSendManager::KeepsLockedTxs() const
{
    return m_keeps_locked_txs.load();
}

void CInstantSendManager::SetTipHeight(int height)
{
    // The rules hold for the block after the tip. An unset height is the largest int: the comparison cannot
    // overflow. Once in force they stay: see m_keeps_locked_txs.
    if (m_keeps_locked_txs.load() || height < Params().GetConsensus().nInstantSendLockedMempoolHeight - 1) return;
    // Under the mempool's lock nothing is added, removed or asked about in between: the locked transactions that
    // are in the mempool already are pinned and counted in the same step that puts the rules in force.
    LOCK(mempool.cs);
    if (m_keeps_locked_txs.load()) return;
    // Nothing here throws into the caller (the connection of a block): a lock that cannot be read pins its entry, and
    // the node stops in order (AnswerOrStop)
    const auto locked{mempool.EntriesToPin([this](const CTransaction& tx) {
        return AnswerOrStop([&] { return HoldsLock(tx); }, /*if_unreadable=*/true, "the InstantSend lock database (the start of the rules)");
    })};
    m_keeps_locked_txs = true;
    mempool.PinEntries(locked);
}

bool CInstantSendManager::HoldsLock(const CTransaction& tx) const
{
    // Special transactions go on as they did before locked transactions were kept; with InstantSend switched off no
    // lock holds anything, and the worker learns that a decision found it off (ReviewMempoolPins)
    if (tx.HasExtraPayloadField()) return false;
    if (!IsInstantSendEnabled()) {
        m_decided_while_off = true;
        return false;
    }
    const uint256& txid{tx.GetHash()};
    // A stored lock counts while its record is active: an archived one (its transaction was confirmed) keeps nothing,
    // whatever the caches still hold for it. A lock that waits for the transaction counts, and so does one that has
    // left the queue of those for its checks and is not processed yet (RequeueWaitingLock).
    if (db.HasActiveInstantSendLock(txid) || IsWaitingForTx(txid)) return true;
    return WITH_LOCK(cs_pendingLocks, return m_requeued_txids.count(txid) != 0);
}

bool CInstantSendManager::KeepsInMempool(const CTransaction& tx) const
{
    return KeepsLockedTxs() && AnswerOrStop([&] { return HoldsLock(tx); }, /*if_unreadable=*/true, "the InstantSend lock database (a transaction the mempool keeps)");
}

void CInstantSendManager::ReviewMempoolPins()
{
    // Whether InstantSend has been switched on since the last look is followed before the rules are in force too. Off
    // in between counts whether this look saw it or a decision about keeping an entry did (HoldsLock): switched off
    // and on again between two looks is not missed, and the entries decided about meanwhile are looked at again.
    const bool enabled{IsInstantSendEnabled()};
    const bool was_off{m_decided_while_off.exchange(false) || !m_pin_review_saw_enabled};
    const bool switched_on{enabled && was_off};
    m_pin_review_saw_enabled = enabled;
    if (!KeepsLockedTxs()) return;
    // A clock that was set back does not put the review off: it counts as time passed
    const auto now{GetTime<std::chrono::seconds>()};
    const bool due{now < m_last_pin_review || now - m_last_pin_review >= PIN_REVIEW_INTERVAL};
    if (!switched_on && !due && !mempool.HasPinCandidates()) return;

    LOCK(mempool.cs);
    // Entries the mempool names became ones a lock may keep: their special parent was mined
    mempool.PinCandidates();
    // While InstantSend was off no entry was kept for a lock, and the reviews dropped the pins: every entry is
    // looked at again
    if (switched_on) mempool.PinEntries(mempool.EntriesToPin([this](const CTransaction& tx) { return KeepsInMempool(tx); }));
    if (due) {
        m_last_pin_review = now;
        mempool.ReviewInstantSendPins();
    }
}

size_t CInstantSendManager::ReofferLeftOutTxs()
{
    // Only a masternode marks what it leaves out: with nothing marked, no lock is taken
    if (!m_is_masternode || !mempool.HasLockLeftOut()) return 0;
    // A decision of this batch that stops for a reason of the whole node sets it again
    m_reoffer_saw_off = false;
    // While the node does not sign locks for the mempool, the marks stay: they are taken once it does again
    if (!IsInstantSendEnabled() || !IsInstantSendMempoolSigningEnabled() || !m_mn_sync.IsBlockchainSynced() ||
        GetLLMQType() == Consensus::LLMQType::LLMQ_NONE) {
        return 0;
    }
    std::vector<CTransactionRef> batch;
    {
        // Whether signing is paused, the feerate asked and the marks are read under one hold of the mempool's lock, as
        // LeavesOutForMempool reads them. Only a transaction left out under the rules is marked, and once in force the
        // rules stay (KeepsLockedTxs).
        LOCK(mempool.cs);
        const auto lock_fee{GetLockFeeFloor()};
        if (!lock_fee) return 0;
        batch = mempool.TakeLockLeftOut(lock_fee->GetFeePerK(), MAX_REOFFER_BATCH);
    }
    if (batch.empty()) return 0;
    const auto& params{Params().GetConsensus()};
    size_t offered{0};
    size_t next{0};
    try {
        for (; next < batch.size(); ++next) {
            const auto& tx{batch[next]};
            // Locked since it was marked: nothing to sign (StoreLockForTx takes the mark of a lock stored before the
            // batch)
            if (db.HasActiveInstantSendLock(tx->GetHash())) continue;
            // Gone from the mempool since the batch was taken (mined, or removed as the conflict of a block): not offered
            // again. What is left between this look and the decision is what the arrival of a transaction has too.
            if (!mempool.exists(tx->GetHash())) continue;
            if (m_reoffer_hook_for_test) m_reoffer_hook_for_test(tx->GetHash());
            // What the transaction's arrival does (TransactionAddedToMempool): LeavesOutForMempool asks again, and
            // marks it again if it is still left out
            ProcessTx(*tx, /*fRetroactive=*/false, params);
            ++offered;
        }
    } catch (...) {
        // What was not offered yet is marked again, for a node that goes on after the error; all of the batch where a
        // decision of it stopped for a reason of the whole node (one locked since is passed over in the next batch)
        const size_t from{m_reoffer_saw_off.exchange(false) ? 0 : next};
        LOCK(mempool.cs);
        for (size_t i{from}; i < batch.size(); ++i) mempool.MarkLockLeftOut(batch[i]->GetHash());
        throw;
    }
    if (m_reoffer_saw_off.exchange(false)) {
        // A decision of the batch may have stopped for a reason of the whole node: the batch is marked again, and taken
        // once the node signs again. What left the mempool is not marked (MarkLockLeftOut), nor what is locked.
        std::vector<uint256> again;
        for (const auto& tx : batch) {
            if (!db.HasActiveInstantSendLock(tx->GetHash())) again.push_back(tx->GetHash());
        }
        LOCK(mempool.cs);
        for (const auto& txid : again) mempool.MarkLockLeftOut(txid);
    }
    LogPrint(BCLog::INSTANTSEND, "CInstantSendManager::%s -- offered %d of %d left-out transactions again\n", __func__,
             offered, batch.size());
    return offered;
}

bool CInstantSendManager::HasInstantSendEvidence(const CTransaction& tx) const
{
    if (!KeepsLockedTxs() || !IsInstantSendEnabled() || tx.HasExtraPayloadField()) {
        return false;
    }
    // Asked while a transaction is accepted: a storage error does not reach that (AnswerOrStop), and the fee floor
    // applies as it would without evidence
    return AnswerOrStop([&] {
        const uint256& txid{tx.GetHash()};
        if (HoldsLock(tx)) {
            return true;
        }
        const auto llmqType = GetLLMQType();
        if (llmqType == Consensus::LLMQType::LLMQ_NONE) {
            return false;
        }
        // A recovered signature locks an input to this very transaction: the quorum has committed to it
        return std::any_of(tx.vin.begin(), tx.vin.end(), [&](const CTxIn& in) {
            return sigman.HasRecoveredSig(llmqType, ::SerializeHash(std::make_pair(INPUTLOCK_REQUESTID_PREFIX, in.prevout)), txid);
        });
    }, /*if_unreadable=*/false, "the InstantSend lock database (the fee floor of a transaction with a lock)");
}

CInstantSendLockPtr CInstantSendManager::GetConflictingLock(const CTransaction& tx) const
{
    if (!IsInstantSendEnabled()) {
        return nullptr;
    }

    for (const auto& in : tx.vin) {
        auto otherIsLock = db.GetInstantSendLockByInput(in.prevout);
        if (!otherIsLock) {
            continue;
        }

        if (otherIsLock->txid != tx.GetHash()) {
            return otherIsLock;
        }
    }
    return nullptr;
}

size_t CInstantSendManager::GetInstantSendLockCount() const
{
    return db.GetInstantSendLockCount();
}

void CInstantSendManager::WorkThreadMain(PeerManager& peerman)
{
    while (!workInterrupt) {
        bool fMoreWork{false};
        try {
            fMoreWork = ProcessPendingInstantSendLocks(peerman);
            ReviewMempoolPins();
            ProcessPendingRetryLockTxs();
            // One batch a round: a round with nothing else to do sleeps as before, and the steps above do not run
            // again for each batch of a long list
            ReofferLeftOutTxs();
            // At most every SIGNING_RECORD_SWEEP
            ExpireSigningRecords();
        } catch (const CoinbaseChainlockReadError& e) {
            LogPrintf("%s: local ChainLock history unavailable: %s\n", __func__, e.what());
            // The batch is back in the queue (RequeueOnHistoryReadError). Retry after a pause rather than at the
            // idle pace: a block missing or damaged on disk stays so until the operator acts.
            if (!workInterrupt.sleep_for(HISTORY_READ_RETRY_DELAY)) {
                return;
            }
            continue;
        }

        if (!fMoreWork && !workInterrupt.sleep_for(std::chrono::milliseconds(100))) {
            return;
        }
    }
}

Consensus::LLMQType CInstantSendManager::GetLLMQType() const
{
    const int height = WITH_LOCK(::cs_main, return m_chainstate.m_chain.Height());
    return GetInstantSendLLMQType(Params().GetConsensus(), height);
}

bool CInstantSendManager::IsInstantSendEnabled() const
{
    return !fReindex && !fImporting && spork_manager.IsSporkActive(SPORK_2_INSTANTSEND_ENABLED);
}

bool CInstantSendManager::IsInstantSendMempoolSigningEnabled() const
{
    return !fReindex && !fImporting && spork_manager.GetSporkValue(SPORK_2_INSTANTSEND_ENABLED) == 0;
}

bool CInstantSendManager::RejectConflictingBlocks() const
{
    if (!m_mn_sync.IsBlockchainSynced()) {
        return false;
    }
    if (!spork_manager.IsSporkActive(SPORK_3_INSTANTSEND_BLOCK_FILTERING)) {
        LogPrint(BCLog::INSTANTSEND, "%s: spork3 is off, skipping transaction locking checks\n", __func__);
        return false;
    }
    return true;
}

} // namespace llmq
