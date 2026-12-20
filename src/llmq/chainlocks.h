// Copyright (c) 2019-2025 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_LLMQ_CHAINLOCKS_H
#define BITCOIN_LLMQ_CHAINLOCKS_H

#include <llmq/clsig.h>

#include <limitedmap.h>

#include <crypto/common.h> // For ReadLE64
#include <llmq/signing.h>
#include <net.h> // For NodeId
#include <net_types.h>
#include <primitives/transaction.h>
#include <saltedhasher.h>
#include <sync.h>

#include <gsl/pointers.h>

#include <atomic>
#include <map>
#include <unordered_map>

class CBlock;
class CBlockIndex;
class CChainState;
class CMasternodeSync;
class CScheduler;
class CSporkManager;
class CTxMemPool;

namespace llmq
{
class CInstantSendManager;
class CSigningManager;
class CSigSharesManager;
enum class VerifyRecSigStatus;

class CChainLocksHandler : public CRecoveredSigsListener
{
    static constexpr int64_t CLEANUP_INTERVAL = 1000 * 30;
    static constexpr int64_t CLEANUP_SEEN_TIMEOUT = 24 * 60 * 60 * 1000;

    // How long to wait for islocks until a block with non-islocked TXs is
    // considered safe to sign and to mine (IsTxSafeForMining reads it too).
    // Two minutes, down from the ten this chain inherited: an ISLOCK crosses the
    // network in about a second, so ten minutes bought nothing while InstantSend
    // worked and stalled every block for ten minutes while it did not.
    static constexpr int64_t WAIT_FOR_ISLOCK_TIMEOUT = 2 * 60;

    friend struct ChainLocksTestAccess;

private:
    CChainState& m_chainstate;
    CQuorumManager& qman;
    CSigningManager& sigman;
    CSigSharesManager& shareman;
    CSporkManager& spork_manager;
    CTxMemPool& mempool;
    const CMasternodeSync& m_mn_sync;

    const bool m_is_masternode;
    std::unique_ptr<CScheduler> scheduler;
    mutable Mutex cs_try_sign;
    mutable Mutex cs;
    std::atomic<bool> tryLockChainTipScheduled{false};
    std::atomic<bool> isEnabled{false};

    uint256 bestChainLockHash GUARDED_BY(cs);
    CChainLockSig bestChainLock GUARDED_BY(cs);

    CChainLockSig bestChainLockWithKnownBlock GUARDED_BY(cs);
    const CBlockIndex* bestChainLockBlockIndex GUARDED_BY(cs) {nullptr};
    const CBlockIndex* lastNotifyChainLockBlockIndex GUARDED_BY(cs) {nullptr};

    int32_t lastSignedHeight GUARDED_BY(cs) {-1};
    uint256 lastSignedRequestId GUARDED_BY(cs);
    uint256 lastSignedMsgHash GUARDED_BY(cs);
    // The height of the last signing attempt that stopped at a local history read error before anything was voted
    // or signed: the next scheduled run may try it again, -1 when there is none. lastSigned* stay set meanwhile, so
    // a recovered sig for that attempt is still recognized.
    int32_t retrySignHeight GUARDED_BY(cs) {-1};

    // We keep track of txids from recently received blocks so that we can check if all TXs got islocked
    struct BlockHasher
    {
        size_t operator()(const uint256& hash) const { return ReadLE64(hash.begin()); }
    };
    using BlockTxs = std::unordered_map<uint256, std::shared_ptr<std::unordered_set<uint256, StaticSaltedHasher>>, BlockHasher>;
    BlockTxs blockTxs GUARDED_BY(cs);
    std::unordered_map<uint256, int64_t, StaticSaltedHasher> txFirstSeenTime GUARDED_BY(cs);

    // Bounded: every CLSIG announcement a peer sends lands here, and the time-based
    // cleanup below only runs once per CLEANUP_INTERVAL. Between two cleanups an
    // unbounded map grows as fast as a peer cares to announce.
    //
    // The prune trims back to the cutoff only once the map has grown to the
    // maximum. With the two equal, every insert past the limit would pay the
    // prune's full O(n) selection on its own -- and a peer decides how often
    // that happens, because entries are recorded before the signature check.
    static constexpr size_t SEEN_CHAINLOCKS_CUTOFF{1024};
    static constexpr size_t MAX_SEEN_CHAINLOCKS{2 * SEEN_CHAINLOCKS_CUTOFF};
    unordered_limitedmap<uint256, int64_t, StaticSaltedHasher> seenChainLocks GUARDED_BY(cs);

    std::atomic<int64_t> lastCleanupTime{0};

public:
    explicit CChainLocksHandler(CChainState& chainstate, CQuorumManager& _qman, CSigningManager& _sigman,
                                CSigSharesManager& _shareman, CSporkManager& sporkman, CTxMemPool& _mempool,
                                const CMasternodeSync& mn_sync, bool is_masternode);
    ~CChainLocksHandler();

    void Start(const llmq::CInstantSendManager& isman);
    void Stop();

    bool AlreadyHave(const CInv& inv) const EXCLUSIVE_LOCKS_REQUIRED(!cs);
    bool GetChainLockByHash(const uint256& hash, CChainLockSig& ret) const EXCLUSIVE_LOCKS_REQUIRED(!cs);
    CChainLockSig GetBestChainLock() const EXCLUSIVE_LOCKS_REQUIRED(!cs);
    // The block of the newest ChainLock this node enforces, the one HasChainLock answers from;
    // nullptr while ChainLocks are off or no lock names a block this node knows yet.
    const CBlockIndex* GetBestChainLockBlockIndex() const EXCLUSIVE_LOCKS_REQUIRED(!cs);
    bool IsEnabled() const { return isEnabled; }

    [[nodiscard]] MessageProcessingResult ProcessNewChainLock(NodeId from, const CChainLockSig& clsig,
                                                              const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(!cs);

    void AcceptedBlockHeader(gsl::not_null<const CBlockIndex*> pindexNew) EXCLUSIVE_LOCKS_REQUIRED(!cs);
    void UpdatedBlockTip(const llmq::CInstantSendManager& isman) EXCLUSIVE_LOCKS_REQUIRED(!cs_try_sign, !cs);
    void TransactionAddedToMempool(const CTransactionRef& tx, int64_t nAcceptTime) EXCLUSIVE_LOCKS_REQUIRED(!cs);
    void BlockConnected(const std::shared_ptr<const CBlock>& pblock, gsl::not_null<const CBlockIndex*> pindex) EXCLUSIVE_LOCKS_REQUIRED(!cs);
    void BlockDisconnected(const std::shared_ptr<const CBlock>& pblock, gsl::not_null<const CBlockIndex*> pindexDisconnected) EXCLUSIVE_LOCKS_REQUIRED(!cs);
    void CheckActiveState() EXCLUSIVE_LOCKS_REQUIRED(!cs);
    void TrySignChainTip(const llmq::CInstantSendManager& isman) EXCLUSIVE_LOCKS_REQUIRED(!cs_try_sign, !cs);
    void EnforceBestChainLock() EXCLUSIVE_LOCKS_REQUIRED(!cs);
    [[nodiscard]] MessageProcessingResult HandleNewRecoveredSig(const CRecoveredSig& recoveredSig) override
        EXCLUSIVE_LOCKS_REQUIRED(!cs);

    bool HasChainLock(int nHeight, const uint256& blockHash) const EXCLUSIVE_LOCKS_REQUIRED(!cs);
    bool HasConflictingChainLock(int nHeight, const uint256& blockHash) const EXCLUSIVE_LOCKS_REQUIRED(!cs);
    //! Whether a new block on top of tip would agree with the best ChainLock: not while that lock is above tip,
    //! whether its block is known yet or not, nor while it names a block tip's chain does not hold.
    [[nodiscard]] bool CanBuildOn(const CBlockIndex& tip) const EXCLUSIVE_LOCKS_REQUIRED(!cs);
    VerifyRecSigStatus VerifyChainLock(const CChainLockSig& clsig) const;

    bool IsTxSafeForMining(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(!cs);

private:
    // these require locks to be held already
    bool InternalHasChainLock(int nHeight, const uint256& blockHash) const EXCLUSIVE_LOCKS_REQUIRED(cs);
    bool InternalHasConflictingChainLock(int nHeight, const uint256& blockHash) const EXCLUSIVE_LOCKS_REQUIRED(cs);

    BlockTxs::mapped_type GetBlockTxs(const uint256& blockHash) EXCLUSIVE_LOCKS_REQUIRED(!cs);

    void Cleanup() EXCLUSIVE_LOCKS_REQUIRED(!cs);
};

bool AreChainLocksEnabled(const CSporkManager& sporkman);

/**
 * Whether a ChainLock may replace the one currently held as best.
 *
 * Judged on heights alone, so the whole decision is a pure function of
 * (candidate height, current best, the block the candidate names) and can be
 * tested exhaustively -- the enforcing caller needs a chain, a quorum manager
 * and a scheduler, and no unit fixture builds those.
 *
 * Two reasons to refuse, and both must be answered before anything is written
 * down. A candidate no higher than the current best is simply old news. A
 * candidate whose named block sits at a different height than it claims is
 * something the signing quorum should never have produced -- and recording it
 * before noticing would leave the node holding, as its best ChainLock, a
 * signature it had just refused. That is not only untidy: the best ChainLock's
 * height decides whether ConnectBlock still checks superblock payments, so a
 * refused signature would go on to relax a validation rule.
 *
 * pindex may be null, meaning the block is not known yet; there is nothing to
 * disagree with then, and the caller records the lock and relays it onward.
 */
bool ChainLockSupersedesBest(int candidate_height, const CChainLockSig& current_best,
                             const CBlockIndex* pindex);
} // namespace llmq

#endif // BITCOIN_LLMQ_CHAINLOCKS_H
