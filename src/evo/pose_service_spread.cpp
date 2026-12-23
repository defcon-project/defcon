// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <evo/pose_service_spread.h>

#include <chainparams.h>
#include <chainparamsbase.h>
#include <evo/pose_service_faults.h>
#include <hash.h>
#include <tinyformat.h>
#include <util/strencodings.h>

#include <algorithm>
#include <atomic>
#include <iterator>
#include <utility>

namespace dsl {
namespace {
std::atomic<int64_t> g_emit_spread_s{0};
} // namespace

const char* const EMIT_SPREAD_ARG{"-dslemitspread"};

int64_t DefaultEmitSpread(const CChainParams& params)
{
    return params.NetworkIDString() == CBaseChainParams::REGTEST ? 0 : 120;
}

std::optional<std::string> EmitSpreadRefusal(const CChainParams& params, const std::string& value)
{
    int64_t spread_s;
    if (!ParseInt64(value, &spread_s) || spread_s < 0 || spread_s > MAX_EMIT_SPREAD_S) {
        return strprintf("%s must be a whole number of seconds from 0 to %d", EMIT_SPREAD_ARG, MAX_EMIT_SPREAD_S);
    }
    if (!FaultInjectionAllowedOn(params)) {
        return strprintf("%s is not available on the %s chain: it is set on devnet and regtest only", EMIT_SPREAD_ARG,
                         params.NetworkIDString());
    }
    return std::nullopt;
}

void SetEmitSpread(std::chrono::seconds spread) { g_emit_spread_s = std::max<int64_t>(0, spread.count()); }
std::chrono::seconds EmitSpread() { return std::chrono::seconds{g_emit_spread_s.load()}; }

std::chrono::milliseconds EmitOffset(const uint256& epoch_base, const CPoSeServiceReport& report, std::chrono::seconds spread)
{
    const auto window = std::chrono::milliseconds{spread}.count();
    if (window <= 0) return std::chrono::milliseconds{0};
    CHashWriter hash(SER_GETHASH, 0);
    hash << std::string{"dsl-emit-spread"} << epoch_base << report.sentinelProTxHash << report.targetProTxHash;
    return std::chrono::milliseconds{static_cast<int64_t>(hash.GetHash().GetUint64(0) % static_cast<uint64_t>(window))};
}

void WaitingReports::Add(Entry entry)
{
    LOCK(m_mutex);
    const auto same = [&](const Entry& other) {
        return other.report.nEpoch == entry.report.nEpoch && other.report.targetProTxHash == entry.report.targetProTxHash &&
               other.report.sentinelProTxHash == entry.report.sentinelProTxHash;
    };
    m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), same), m_entries.end());
    const auto at = std::upper_bound(m_entries.begin(), m_entries.end(), entry.due,
                                     [](Clock::time_point time, const Entry& other) { return time < other.due; });
    m_entries.insert(at, std::move(entry));
}

std::vector<WaitingReports::Entry> WaitingReports::TakeDue(Clock::time_point now)
{
    LOCK(m_mutex);
    const auto end = std::upper_bound(m_entries.begin(), m_entries.end(), now,
                                      [](Clock::time_point time, const Entry& entry) { return time < entry.due; });
    std::vector<Entry> out{std::make_move_iterator(m_entries.begin()), std::make_move_iterator(end)};
    m_entries.erase(m_entries.begin(), end);
    return out;
}

size_t WaitingReports::Size() const
{
    LOCK(m_mutex);
    return m_entries.size();
}

} // namespace dsl
