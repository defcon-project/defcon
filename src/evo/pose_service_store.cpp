// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <evo/pose_service_store.h>

#include <consensus/params.h>
#include <evo/deterministicmns.h>
#include <evo/pose_service_metrics.h>
#include <logging.h>

#include <algorithm>
#include <atomic>

namespace dsl {

namespace {
//! Tests only (SetStoreInsertTestHookForTest): called by AddReport under the lock right after it holds a report.
std::atomic<void (*)()> g_insert_test_hook{nullptr};
//! Tests only (SetStoreQueryTestHookForTest): called by the three questions with the answer made and the lock let go.
std::atomic<void (*)(StoreQuery)> g_query_test_hook{nullptr};
void Asked(StoreQuery query)
{
    if (const auto hook = g_query_test_hook.load()) hook(query);
}
} // namespace

void SetStoreInsertTestHookForTest(void (*hook)()) { g_insert_test_hook = hook; }
void SetStoreQueryTestHookForTest(void (*hook)(StoreQuery)) { g_query_test_hook = hook; }

uint32_t CServiceReportStore::OldestKeptEpoch() const
{
    AssertLockHeld(m_mutex);
    if (m_currentEpoch < m_keepEpochs) return 0;
    return m_currentEpoch - m_keepEpochs + 1;
}

bool CServiceReportStore::ReportAgedOut(uint32_t nEpoch) const
{
    LOCK(m_mutex);
    return nEpoch < OldestKeptEpoch();
}

bool CServiceReportStore::EpochInWindow(uint32_t nEpoch) const
{
    // The two tests AddReport begins with.
    bool in_window;
    {
        LOCK(m_mutex);
        in_window = nEpoch <= m_currentEpoch && nEpoch >= OldestKeptEpoch();
    }
    Asked(StoreQuery::EPOCH_IN_WINDOW);
    return in_window;
}

bool CServiceReportStore::AddReport(const CPoSeServiceReport& report, const CDeterministicMNList& epochList,
                                    const uint256& epochBlockHash, const Consensus::Params& params)
{
    PerfTimer wait_timer(report.nEpoch, epochBlockHash, PerfMetric::STORE_WAIT);
    LOCK(m_mutex);
    wait_timer.Stop();
    PerfTimer hold_timer(report.nEpoch, epochBlockHash, PerfMetric::STORE_HOLD);

    // Every refusal below names its reason under the dsl category, except the
    // duplicate: on a gossip mesh each report arrives many times over, and a
    // line per copy would drown the rest.
    const auto refuse = [&](const char* why) {
        RecordPerf(report.nEpoch, epochBlockHash, PerfMetric::REFUSED);
        LogPrint(BCLog::DSL, "DSL -- report by %s on %s for epoch %u refused: %s\n",
                 report.sentinelProTxHash.ToString(), report.targetProTxHash.ToString(), report.nEpoch, why);
        return false;
    };

    // Inside the retained epoch window: never a future epoch, never one that has
    // already aged out.
    if (report.nEpoch > m_currentEpoch) return refuse("future epoch");
    if (report.nEpoch < OldestKeptEpoch()) return refuse("epoch aged out");

    // The list has to be the epoch base's own. The assignment memo below is
    // keyed by the epoch and its base hash, not by the list it is derived from,
    // so a list of any other block would fill it for the whole epoch and every
    // later report would be judged against that list's sentinels.
    if (epochList.GetBlockHash() != epochBlockHash) return refuse("the list is not the epoch base's");

    const Key key{report.nEpoch, report.targetProTxHash, report.sentinelProTxHash};
    if (m_reports.count(key)) {
        RecordPerf(report.nEpoch, epochBlockHash, PerfMetric::DUPLICATE);
        return false; // one report per sentinel per target per epoch
    }

    // Both ends have to be masternodes the epoch knew about, and the target is
    // the one that bounds this store. The assignment below is derived FROM the
    // target hash, so every 256-bit value has a sentinel set of its own --
    // including values that name no masternode at all. Without this check an
    // operator could grind hashes until its own node fell in the set and mint a
    // distinct, correctly signed report for each one; every accepted report is
    // held until its epoch ages out and flooded to every peer, and the map has
    // no bound of its own. With it, a key can file only the handful of reports
    // the epoch actually assigned it. The verdict was never at risk -- the
    // aggregation walks the canonical list, so a report about a target that
    // does not exist reaches no bit -- the memory and the bandwidth were.
    const auto tdmn = epochList.GetMN(report.targetProTxHash);
    if (!tdmn) return refuse("target is not a masternode of the epoch's list");
    const auto sdmn = epochList.GetMN(report.sentinelProTxHash);
    if (!sdmn) return refuse("sentinel is not a masternode of the epoch's list");

    // The sentinel must be one this epoch assigned to the target -- a node that
    // was never asked to probe this target cannot contribute an observation.
    //
    // This check used to come second, on the reasoning that verifying a signature
    // costs the same at any network size while deriving the assignment sorts the
    // whole list, so the cheap test should go first. That holds only against an
    // attacker who cannot sign. A registered masternode signs with its own
    // operator key, so it passes the signature check on every report it cares to
    // invent, naming itself sentinel for every target in the list; each one then
    // paid a full derivation while holding m_mutex. Memoised, assignment is a
    // lookup after the first report for a target -- so it is now both the cheaper
    // test and the only one that stops the case the other cannot.
    const auto& sentinels = SentinelsFor(report.nEpoch, epochList, report.targetProTxHash, epochBlockHash,
                                         static_cast<size_t>(params.nDSLSentinelCount));
    if (std::find(sentinels.begin(), sentinels.end(), report.sentinelProTxHash) == sentinels.end()) {
        return refuse("sentinel was not assigned to this target");
    }

    if (!report.VerifySig(sdmn->pdmnState->pubKeyOperator.Get(), epochBlockHash)) return refuse("bad signature");

    // The signature's bytes are made here, once, and kept with the report:
    // HaveIdenticalReport compares every later copy with them.
    HeldReport held{report, {}};
    {
        PerfTimer bytes_timer(report.nEpoch, epochBlockHash, PerfMetric::STORE_SIG_BYTES);
        held.sig_bytes = report.sig.ToBytes(/*specificLegacyScheme=*/false);
    }
    // Nothing refuses it from here. The observers -- the report pre-verifiers -- hear of it under this same lock, before
    // it is held: a job of its key has either started already, or never starts (SF1-C2).
    NotifyInsert(report);
    m_reports.emplace(key, std::move(held));
    if (const auto hook = g_insert_test_hook.load()) hook();
    RecordPerf(report.nEpoch, epochBlockHash, PerfMetric::ACCEPTED);
    LogPrint(BCLog::DSL, "DSL -- report by %s on %s for epoch %u kept: %s (%d reports held)\n",
             report.sentinelProTxHash.ToString(), report.targetProTxHash.ToString(), report.nEpoch,
             report.status == static_cast<uint8_t>(ServiceStatus::MISSED) ? "missed" : "online", m_reports.size());
    return true;
}

const std::vector<uint256>& CServiceReportStore::SentinelsFor(uint32_t nEpoch, const CDeterministicMNList& epochList,
                                                              const uint256& targetProTxHash,
                                                              const uint256& epochBlockHash,
                                                              size_t count)
{
    AssertLockHeld(m_mutex);
    auto& cache = m_assignCache[nEpoch];
    if (cache.base != epochBlockHash || cache.count != count) {
        cache.base = epochBlockHash;
        cache.count = count;
        cache.targets.clear();
    }
    if (const auto it = cache.targets.find(targetProTxHash); it != cache.targets.end()) {
        RecordPerf(nEpoch, epochBlockHash, PerfMetric::ASSIGNMENT_HIT);
        return it->second;
    }
    RecordPerf(nEpoch, epochBlockHash, PerfMetric::ASSIGNMENT_MISS);
    PerfTimer assignment_timer(nEpoch, epochBlockHash, PerfMetric::ASSIGNMENT);
    return cache.targets
        .emplace(targetProTxHash,
                 CalcSentinelsForMN(epochList, targetProTxHash, epochBlockHash, count))
        .first->second;
}

std::vector<CPoSeServiceReport> CServiceReportStore::GetReportsForEpoch(uint32_t nEpoch) const
{
    LOCK(m_mutex);
    std::vector<CPoSeServiceReport> out;
    for (const auto& [key, held] : m_reports) {
        if (std::get<0>(key) == nEpoch) out.push_back(held.report);
    }
    return out;
}

bool CServiceReportStore::HaveReport(uint32_t nEpoch, const uint256& target, const uint256& sentinel) const
{
    bool held;
    {
        LOCK(m_mutex);
        held = m_reports.count(Key{nEpoch, target, sentinel}) > 0;
    }
    Asked(StoreQuery::HAVE_REPORT);
    return held;
}

bool CServiceReportStore::IdenticalReportLocked(const ReportWire& wire, uint64_t* generation) const
{
    AssertLockHeld(m_mutex);
    // Where AddReport would refuse for the window and never reach its duplicate
    // test, say nothing: the caller's ordinary path produces that refusal.
    if (wire.nEpoch > m_currentEpoch || wire.nEpoch < OldestKeptEpoch()) return false;
    const auto it = m_reports.find(Key{wire.nEpoch, wire.targetProTxHash, wire.sentinelProTxHash});
    if (it == m_reports.end()) return false;
    const HeldReport& held = it->second;
    if (held.report.status != wire.status) return false;
    if (!std::equal(held.sig_bytes.begin(), held.sig_bytes.end(), wire.sig.begin(), wire.sig.end())) return false;
    if (generation != nullptr) *generation = m_generation.load();
    return true;
}

bool CServiceReportStore::HaveIdenticalReport(const ReportWire& wire) const
{
    bool identical;
    {
        LOCK(m_mutex);
        identical = IdenticalReportLocked(wire, nullptr);
    }
    Asked(StoreQuery::HAVE_IDENTICAL);
    return identical;
}

bool CServiceReportStore::HaveIdenticalReport(const ReportWire& wire, uint64_t& generation) const
{
    bool identical;
    {
        LOCK(m_mutex); // one hold for the match and its generation
        identical = IdenticalReportLocked(wire, &generation);
    }
    Asked(StoreQuery::HAVE_IDENTICAL);
    return identical;
}

void CServiceReportStore::SetCurrentEpoch(uint32_t nEpoch)
{
    LOCK(m_mutex);
    // The generation first, while nothing has changed yet: a move back can put a held report's epoch in the future (a
    // true HaveIdenticalReport answer turns false), and the drop below forgets reports. A move forward that drops
    // nothing changes no true answer.
    {
        const uint32_t next_oldest{nEpoch >= m_keepEpochs ? nEpoch - m_keepEpochs + 1 : 0};
        if (nEpoch < m_currentEpoch || (!m_reports.empty() && std::get<0>(m_reports.begin()->first) < next_oldest)) {
            ++m_generation;
        }
    }
    // A rewind may replace epoch bases. Refill lazily from the caller's new
    // chain view, without retaining assignments above the rewound tip.
    if (nEpoch < m_currentEpoch) m_assignCache.clear();
    m_currentEpoch = nEpoch;
    const uint32_t oldest = OldestKeptEpoch();
    m_assignCache.erase(m_assignCache.begin(), m_assignCache.lower_bound(oldest));
    for (auto it = m_reports.begin(); it != m_reports.end();) {
        if (std::get<0>(it->first) < oldest) {
            it = m_reports.erase(it);
        } else {
            ++it;
        }
    }
}

void CServiceReportStore::DropEpoch(uint32_t nEpoch)
{
    LOCK(m_mutex);
    ++m_generation; // before anything is forgotten (Generation())
    m_assignCache.erase(nEpoch);
    size_t dropped{0};
    for (auto it = m_reports.begin(); it != m_reports.end();) {
        if (std::get<0>(it->first) == nEpoch) {
            it = m_reports.erase(it);
            ++dropped;
        } else {
            ++it;
        }
    }
    LogPrint(BCLog::DSL, "DSL -- epoch %u dropped from the report store: %d report(s) discarded\n", nEpoch, dropped);
}

size_t CServiceReportStore::Size() const
{
    LOCK(m_mutex);
    return m_reports.size();
}

void CServiceReportStore::AddInsertObserver(std::weak_ptr<const InsertObserver> observer)
{
    LOCK(m_mutex);
    m_insert_observers.push_back(std::move(observer));
}

void CServiceReportStore::NotifyInsert(const CPoSeServiceReport& report)
{
    AssertLockHeld(m_mutex);
    for (auto it = m_insert_observers.begin(); it != m_insert_observers.end();) {
        if (const auto observer = it->lock()) {
            (*observer)(report.nEpoch, report.targetProTxHash, report.sentinelProTxHash);
            ++it;
        } else {
            it = m_insert_observers.erase(it);
        }
    }
}

bool CServiceReportStore::IfAbsent(uint32_t nEpoch, const uint256& target, const uint256& sentinel,
                                   const std::function<void()>& fn) const
{
    LOCK(m_mutex);
    if (m_reports.count(Key{nEpoch, target, sentinel}) > 0) return false;
    fn();
    return true;
}

} // namespace dsl
