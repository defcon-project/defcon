// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_EVO_POSE_SERVICE_STORE_H
#define BITCOIN_EVO_POSE_SERVICE_STORE_H

#include <evo/pose_service_sentinels.h>
#include <sync.h>
#include <uint256.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

class CDeterministicMNList;
namespace Consensus {
struct Params;
}

namespace dsl {

/**
 * An in-memory, spam-resistant store of the signed service reports a node has
 * seen for the current epoch and a few before it.
 *
 * It is a relay filter, not the authority. It accepts a report only when the
 * report is signed by a masternode's operator key and its sentinel is one the
 * epoch actually assigned to the target -- so a peer cannot flood junk, and
 * cannot inject observations from nodes that were never asked to probe. But the
 * on-chain verdict is recomputed from the canonical list by
 * BuildServiceCommitment, which re-checks assignment and signatures itself, so a
 * report the store accepted a little too liberally (for instance across a reorg
 * that moved the epoch base) never becomes a punishment on its own. That
 * layering is deliberate: the store is cheap gossip hygiene; the aggregator is
 * consensus.
 *
 * Reports are held per epoch and dropped once their epoch falls outside the
 * retained window, which is advanced by SetCurrentEpoch.
 */
class CServiceReportStore
{
public:
    explicit CServiceReportStore(uint32_t keepEpochs = 8) : m_keepEpochs(keepEpochs) {}

    /**
     * Validate and store one report. Returns true when the report is newly
     * accepted -- the caller then relays it onward. Rejects a report for a
     * future epoch or one older than the retained window, a duplicate of an
     * (epoch, target, sentinel) already held, a sentinel the epoch did not
     * assign to the target, or a signature that does not verify against that
     * sentinel's operator key.
     */
    bool AddReport(const CPoSeServiceReport& report, const CDeterministicMNList& epochList,
                   const uint256& epochBlockHash, const Consensus::Params& params);

    /** Every accepted report for one epoch, for the aggregator to build a bitfield. */
    std::vector<CPoSeServiceReport> GetReportsForEpoch(uint32_t nEpoch) const;

    /** True if a report for this exact (epoch, target, sentinel) is already held. */
    bool HaveReport(uint32_t nEpoch, const uint256& target, const uint256& sentinel) const;

    /**
     * True when `wire` is, byte for byte, the serialization of a report held
     * here, and AddReport would therefore refuse what it decodes to as a
     * duplicate. That is all it says. Reports are flooded without an inventory
     * step, so each one reaches a node about as often as it has peers, and
     * nearly every arrival is such a copy; asking before the signature is
     * decoded spares that cost for the ones that need no answer.
     *
     * The two checks AddReport makes ahead of its duplicate test -- the epoch
     * may not lie in the future or beyond the retained window -- are repeated
     * here, so a report that is held but out of the window is left to AddReport
     * to refuse as before. The held report's status and signature bytes must
     * equal the wire's: a copy that differs in any byte, however slightly, is
     * not recognised and takes the full path. Only held reports are compared,
     * and every one of them passed signature verification when it was stored,
     * so its signature serializes. The bytes compared are the ones kept with
     * the report when it was stored (HeldReport), so asking serializes
     * nothing. Never changes the store.
     */
    bool HaveIdenticalReport(const ReportWire& wire) const;
    /**
     * The same question, and with a true answer the store's generation (Generation()) read under the same lock: for as
     * long as the generation is still that one, the answer stays true. (Only SetCurrentEpoch and DropEpoch can make a
     * true answer false, and each moves the generation on first; a held report is never replaced.)
     */
    bool HaveIdenticalReport(const ReportWire& wire, uint64_t& generation) const;
    /**
     * Moves on, under the store's lock and before the change, whenever a true HaveIdenticalReport answer could turn
     * false: DropEpoch, and SetCurrentEpoch when it moves the epoch back or drops a held report. Read without a lock.
     */
    uint64_t Generation() const { return m_generation.load(); }
    const std::atomic<uint64_t>& GenerationCounter() const { return m_generation; }

    /** Advance the current epoch and drop everything older than the window. */
    void SetCurrentEpoch(uint32_t nEpoch);
    //! AddReport's own "epoch aged out" refusal, asked ahead of it: true for an epoch older than the retained
    //! window. The caller checks it before it builds the list of the epoch's base block.
    bool ReportAgedOut(uint32_t nEpoch) const;
    //! AddReport's two window refusals together, asked ahead of it under the same lock: true for an epoch neither in
    //! the future nor aged out. The report pre-verification scan asks it (SF1-C2).
    bool EpochInWindow(uint32_t nEpoch) const;

    /**
     * Discard every report for one epoch. Used when a reorg swaps that epoch's
     * base block: reports gathered under the old base were about a chain that no
     * longer exists and must not count toward the new base's verdict.
     */
    void DropEpoch(uint32_t nEpoch);

    size_t Size() const;

    /**
     * Called under the store's lock for every report AddReport is about to hold, once nothing can refuse it any
     * more, with its (epoch, target, sentinel). The report pre-verifier's tie to the store (SF1-C2): it drops the jobs
     * of that key that have not started in the same step, so that none starts once the store holds a report of the
     * key. It must not call back into the store.
     */
    using InsertObserver = std::function<void(uint32_t nEpoch, const uint256& target, const uint256& sentinel)>;
    /**
     * Adds an observer, held weakly: every observer added is called, for as long as its owner keeps the shared pointer.
     * An owner leaves by letting its pointer go -- without touching the store, so it may go after the store, or when
     * its own construction stops half way -- and the store then forgets the observer.
     */
    void AddInsertObserver(std::weak_ptr<const InsertObserver> observer);
    /**
     * Runs `fn` under the store's lock if no report of (epoch, target, sentinel) is held, and says whether it ran.
     * `fn` must not call back into the store. The pre-verification scan's last look at the store and its offer, as
     * one step against AddReport (SF1-C2).
     */
    bool IfAbsent(uint32_t nEpoch, const uint256& target, const uint256& sentinel, const std::function<void()>& fn) const;

private:
    friend struct CServiceReportStoreTestAccess;
    using Key = std::tuple<uint32_t, uint256, uint256>; // (epoch, target, sentinel)

    // A held report with the bytes its signature serializes to. The bytes are
    // made once, when the report is stored, and go when it goes: every copy of
    // the report that arrives later is compared with them (HaveIdenticalReport).
    struct HeldReport {
        CPoSeServiceReport report;
        std::array<uint8_t, BLS_CURVE_SIG_SIZE> sig_bytes;
    };

    mutable Mutex m_mutex;
    std::map<Key, HeldReport> m_reports GUARDED_BY(m_mutex);
    uint32_t m_currentEpoch GUARDED_BY(m_mutex){0};
    const uint32_t m_keepEpochs;
    //! Written under m_mutex, read without it (Generation()); never 0, which a caller may keep for "none".
    std::atomic<uint64_t> m_generation{1};
    std::vector<std::weak_ptr<const InsertObserver>> m_insert_observers GUARDED_BY(m_mutex);

    // Every observer whose owner is still there hears of `report`; the others are forgotten.
    void NotifyInsert(const CPoSeServiceReport& report) EXCLUSIVE_LOCKS_REQUIRED(m_mutex);
    // HaveIdenticalReport's answer, and with a true one, for a caller that asks (generation not null), the generation,
    // both read in the caller's one hold of the lock.
    bool IdenticalReportLocked(const ReportWire& wire, uint64_t* generation) const EXCLUSIVE_LOCKS_REQUIRED(m_mutex);

    // Sentinel assignments, memoised per retained epoch and target.
    //
    // Deriving one target's set scores the whole masternode list, and AddReport
    // runs on every report the network floods: seven per target at the healthy
    // rate, and up to one per target from any single masternode that chooses to
    // spam, since it can sign reports naming itself. Recomputing per report made
    // receiving an epoch quadratic in the network size -- measured at 33.7s for
    // 5000 masternodes, all of it holding this mutex. Memoised, an epoch costs at
    // most one derivation per target however many reports arrive.
    //
    // Interleaved reports from retained epochs must not evict each other.
    // Keep one base/count variant per epoch, bounded by the report window and
    // the known targets in each epoch's list. Replacing a base discards only
    // that epoch's assignments; dropping/aging an epoch also drops its cache.
    struct AssignmentEpoch {
        uint256 base;
        size_t count{0};
        std::map<uint256, std::vector<uint256>> targets;
    };
    std::map<uint32_t, AssignmentEpoch> m_assignCache GUARDED_BY(m_mutex);

    // Lowest epoch still inside the retained window for m_currentEpoch.
    uint32_t OldestKeptEpoch() const EXCLUSIVE_LOCKS_REQUIRED(m_mutex);

    // This epoch's sentinels for one target, deriving them at most once.
    const std::vector<uint256>& SentinelsFor(uint32_t nEpoch, const CDeterministicMNList& epochList,
                                             const uint256& targetProTxHash,
                                             const uint256& epochBlockHash,
                                             size_t count) EXCLUSIVE_LOCKS_REQUIRED(m_mutex);
};

/** Tests only: called by AddReport under the store's lock right after it holds a report (nullptr: none). */
void SetStoreInsertTestHookForTest(void (*hook)());
//! The store's questions a test hook hears of (SetStoreQueryTestHookForTest).
enum class StoreQuery : uint8_t { EPOCH_IN_WINDOW, HAVE_REPORT, HAVE_IDENTICAL };
/** Tests only: called by EpochInWindow, HaveReport and HaveIdenticalReport with the answer made and the store's lock let
 *  go (nullptr: none). */
void SetStoreQueryTestHookForTest(void (*hook)(StoreQuery));

} // namespace dsl

#endif // BITCOIN_EVO_POSE_SERVICE_STORE_H
