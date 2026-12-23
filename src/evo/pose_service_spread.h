// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_EVO_POSE_SERVICE_SPREAD_H
#define BITCOIN_EVO_POSE_SERVICE_SPREAD_H

#include <evo/pose_service_sentinels.h>
#include <sync.h>
#include <uint256.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class CChainParams;

namespace dsl {

/** -dslemitspread: over how many seconds a masternode spreads the first relay of its own reports of an epoch. */
extern const char* const EMIT_SPREAD_ARG;
static constexpr int64_t MAX_EMIT_SPREAD_S{600};
/** The spread without the option: none on regtest, whose tests mine an epoch in seconds. */
int64_t DefaultEmitSpread(const CChainParams& params);
/** Refused unless it is a whole number of seconds from 0 to MAX_EMIT_SPREAD_S, on devnet or regtest. */
std::optional<std::string> EmitSpreadRefusal(const CChainParams& params, const std::string& value);
void SetEmitSpread(std::chrono::seconds spread);
std::chrono::seconds EmitSpread();

/** A report's place in the spread: the same on every node and run, and even over [0, spread), so that the masternodes
 *  need no agreement to share the time out. */
std::chrono::milliseconds EmitOffset(const uint256& epoch_base, const CPoSeServiceReport& report, std::chrono::seconds spread);

/**
 * This node's own reports that wait for their first relay. Each is signed and in the node's store already; only its way
 * to the peers waits here, in memory: a restart in between loses it, as a restart before the emission would.
 */
class WaitingReports
{
public:
    using Clock = std::chrono::steady_clock;
    struct Entry {
        Clock::time_point due;
        uint256 epoch_base; //!< the epoch's base block the report is signed for
        CPoSeServiceReport report;
    };

    /** One report of an epoch, target and sentinel waits: a later one takes the place of the one there. */
    void Add(Entry entry) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    /** The reports due at `now`, in the order they are due; they no longer wait. */
    std::vector<Entry> TakeDue(Clock::time_point now) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    /** All of them, in the order they are due. */
    std::vector<Entry> TakeAll() EXCLUSIVE_LOCKS_REQUIRED(!m_mutex) { return TakeDue(Clock::time_point::max()); }
    size_t Size() const EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);

private:
    mutable Mutex m_mutex;
    std::vector<Entry> m_entries GUARDED_BY(m_mutex);
};

} // namespace dsl

#endif // BITCOIN_EVO_POSE_SERVICE_SPREAD_H
