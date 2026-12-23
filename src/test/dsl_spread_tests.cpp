// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <arith_uint256.h>
#include <chainparams.h>
#include <chainparamsbase.h>
#include <evo/pose_service_sentinels.h>
#include <evo/pose_service_spread.h>
#include <test/util/setup_common.h>
#include <uint256.h>
#include <util/string.h>
#include <util/system.h>

#include <boost/test/unit_test.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {
uint256 Id(uint64_t n) { return ArithToUint256(arith_uint256{n}); }

dsl::CPoSeServiceReport Report(uint64_t target, uint64_t sentinel)
{
    dsl::CPoSeServiceReport report;
    report.nEpoch = 7;
    report.targetProTxHash = Id(target);
    report.sentinelProTxHash = Id(sentinel);
    return report;
}

std::vector<uint256> Targets(const std::vector<dsl::WaitingReports::Entry>& entries)
{
    std::vector<uint256> out;
    for (const auto& entry : entries) out.push_back(entry.report.targetProTxHash);
    return out;
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(dsl_spread_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(a_report_has_one_place_and_the_places_fill_the_spread)
{
    const uint256 base{Id(99)};
    BOOST_CHECK(dsl::EmitOffset(base, Report(1, 2), 0s) == 0ms);
    // The same for the same report, whatever its status and signature; another for another base.
    auto missed = Report(1, 2);
    missed.status = 1;
    BOOST_CHECK(dsl::EmitOffset(base, Report(1, 2), 120s) == dsl::EmitOffset(base, missed, 120s));
    BOOST_CHECK(dsl::EmitOffset(base, Report(1, 2), 120s) != dsl::EmitOffset(Id(98), Report(1, 2), 120s));
    BOOST_CHECK(dsl::EmitOffset(base, Report(1, 2), 120s) != dsl::EmitOffset(base, Report(2, 1), 120s));
    // 122 masternodes with 7 sentinels each: every twelfth of the spread gets its share, within a half.
    std::array<int, 12> parts{};
    constexpr int TARGETS{122};
    constexpr int SENTINELS{7};
    for (int target{0}; target < TARGETS; ++target) {
        for (int sentinel{0}; sentinel < SENTINELS; ++sentinel) {
            const auto offset = dsl::EmitOffset(base, Report(target, 1000 + (target * 31 + sentinel) % TARGETS), 120s);
            BOOST_REQUIRE(offset >= 0ms && offset < 120s);
            ++parts.at(offset / 10s);
        }
    }
    constexpr int SHARE{TARGETS * SENTINELS / 12};
    for (const int part : parts) BOOST_CHECK_MESSAGE(part > SHARE / 2 && part < SHARE * 3 / 2, part << " of a share of " << SHARE);
}

BOOST_AUTO_TEST_CASE(waiting_reports_are_taken_once_as_they_fall_due)
{
    const auto start = dsl::WaitingReports::Clock::time_point{} + 1000s;
    dsl::WaitingReports waiting;
    BOOST_CHECK(waiting.TakeDue(start).empty());
    waiting.Add({start + 3s, Id(99), Report(3, 1)});
    waiting.Add({start + 1s, Id(99), Report(1, 1)});
    waiting.Add({start + 2s, Id(98), Report(4, 1)});
    waiting.Add({start + 4s, Id(99), Report(4, 1)}); // in the place of the one before
    waiting.Add({start + 1s, Id(99), Report(2, 1)}); // the same time: after the one that was there
    BOOST_CHECK_EQUAL(waiting.Size(), 4U);
    BOOST_CHECK(waiting.TakeDue(start + 999ms).empty());
    BOOST_CHECK(Targets(waiting.TakeDue(start + 1s)) == (std::vector<uint256>{Id(1), Id(2)}));
    BOOST_CHECK(waiting.TakeDue(start + 1s).empty());
    BOOST_CHECK(Targets(waiting.TakeAll()) == (std::vector<uint256>{Id(3), Id(4)}));
    BOOST_CHECK_EQUAL(waiting.Size(), 0U);
}

BOOST_AUTO_TEST_CASE(the_spread_is_two_minutes_but_on_regtest_and_set_on_test_chains_only)
{
    for (const auto& chain : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET}) {
        const auto params = CreateChainParams(ArgsManager{}, chain);
        BOOST_CHECK_EQUAL(dsl::DefaultEmitSpread(*params), 120);
        const auto refusal = dsl::EmitSpreadRefusal(*params, "60");
        BOOST_REQUIRE(refusal);
        BOOST_CHECK(refusal->find("-dslemitspread") != std::string::npos && refusal->find(chain) != std::string::npos);
        BOOST_CHECK(dsl::EmitSpreadRefusal(*params, "0"));
    }
    const auto regtest = CreateChainParams(ArgsManager{}, CBaseChainParams::REGTEST);
    BOOST_CHECK_EQUAL(dsl::DefaultEmitSpread(*regtest), 0);
    BOOST_CHECK(!dsl::EmitSpreadRefusal(*regtest, "0"));
    BOOST_CHECK(!dsl::EmitSpreadRefusal(*regtest, ToString(dsl::MAX_EMIT_SPREAD_S)));
    for (const std::string& value : {std::string{"-1"}, ToString(dsl::MAX_EMIT_SPREAD_S + 1), std::string{"abc"}, std::string{"20s"}, std::string{}}) {
        BOOST_CHECK_MESSAGE(dsl::EmitSpreadRefusal(*regtest, value), "\"" << value << "\"");
    }
}

BOOST_AUTO_TEST_SUITE_END()
