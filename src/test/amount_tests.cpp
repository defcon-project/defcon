// Copyright (c) 2016-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <consensus/amount.h>
#include <policy/feerate.h>
#include <random.h>

#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_SUITE(amount_tests)

BOOST_AUTO_TEST_CASE(MoneyRangeTest)
{
    BOOST_CHECK_EQUAL(MoneyRange(CAmount(-1)), false);
    BOOST_CHECK_EQUAL(MoneyRange(CAmount(0)), true);
    BOOST_CHECK_EQUAL(MoneyRange(CAmount(1)), true);
    BOOST_CHECK_EQUAL(MoneyRange(MAX_MONEY), true);
    BOOST_CHECK_EQUAL(MoneyRange(MAX_MONEY + CAmount(1)), false);
}

BOOST_AUTO_TEST_CASE(FeeRateConstructorTypeConstraints)
{
    static_assert(std::is_constructible_v<CFeeRate, int>);
    static_assert(std::is_constructible_v<CFeeRate, unsigned int>);
    static_assert(std::is_constructible_v<CFeeRate, int64_t>);
    static_assert(std::is_constructible_v<CFeeRate, uint64_t>);
    static_assert(std::is_copy_constructible_v<CFeeRate>);
    static_assert(std::is_move_constructible_v<CFeeRate>);
    static_assert(!std::is_constructible_v<CFeeRate, double>);
    static_assert(!std::is_constructible_v<CFeeRate, const char*>);
    // A generic constructor must not compete with optional's copy constructor.
    static_assert(!std::is_constructible_v<CFeeRate, std::optional<CFeeRate>>);

    BOOST_CHECK_EQUAL(CFeeRate{1000U}.GetFeePerK(), 1000);
    BOOST_CHECK_EQUAL(CFeeRate{int64_t{-1000}}.GetFeePerK(), -1000);
}

BOOST_AUTO_TEST_CASE(OptionalFeeRateCopy)
{
    const std::optional<CFeeRate> original{std::in_place, 1000};
    const std::optional<CFeeRate> copied{original};
    BOOST_REQUIRE(copied.has_value());
    BOOST_CHECK_EQUAL(copied->GetFeePerK(), original->GetFeePerK());

    std::optional<CFeeRate> source{std::in_place, 2000};
    const std::optional<CFeeRate> moved{std::move(source)};
    BOOST_REQUIRE(moved.has_value());
    BOOST_CHECK_EQUAL(moved->GetFeePerK(), 2000);

    const std::optional<CFeeRate> empty;
    const std::optional<CFeeRate> empty_copy{empty};
    BOOST_CHECK(!empty_copy.has_value());
}

BOOST_AUTO_TEST_CASE(GetFeeTest)
{
    CFeeRate feeRate, altFeeRate;

    feeRate = CFeeRate(0);
    // Must always return 0
    BOOST_CHECK_EQUAL(feeRate.GetFee(0), CAmount(0));
    BOOST_CHECK_EQUAL(feeRate.GetFee(1e5), CAmount(0));

    feeRate = CFeeRate(1000);
    // Must always just return the arg
    BOOST_CHECK_EQUAL(feeRate.GetFee(0), CAmount(0));
    BOOST_CHECK_EQUAL(feeRate.GetFee(1), CAmount(1));
    BOOST_CHECK_EQUAL(feeRate.GetFee(121), CAmount(121));
    BOOST_CHECK_EQUAL(feeRate.GetFee(999), CAmount(999));
    BOOST_CHECK_EQUAL(feeRate.GetFee(1e3), CAmount(1e3));
    BOOST_CHECK_EQUAL(feeRate.GetFee(9e3), CAmount(9e3));

    feeRate = CFeeRate(-1000);
    // Must always just return -1 * arg
    BOOST_CHECK_EQUAL(feeRate.GetFee(0), CAmount(0));
    BOOST_CHECK_EQUAL(feeRate.GetFee(1), CAmount(-1));
    BOOST_CHECK_EQUAL(feeRate.GetFee(121), CAmount(-121));
    BOOST_CHECK_EQUAL(feeRate.GetFee(999), CAmount(-999));
    BOOST_CHECK_EQUAL(feeRate.GetFee(1e3), CAmount(-1e3));
    BOOST_CHECK_EQUAL(feeRate.GetFee(9e3), CAmount(-9e3));

    feeRate = CFeeRate(123);
    // Truncates the result, if not integer
    BOOST_CHECK_EQUAL(feeRate.GetFee(0), CAmount(0));
    BOOST_CHECK_EQUAL(feeRate.GetFee(8), CAmount(1)); // Special case: returns 1 instead of 0
    BOOST_CHECK_EQUAL(feeRate.GetFee(9), CAmount(1));
    BOOST_CHECK_EQUAL(feeRate.GetFee(121), CAmount(14));
    BOOST_CHECK_EQUAL(feeRate.GetFee(122), CAmount(15));
    BOOST_CHECK_EQUAL(feeRate.GetFee(999), CAmount(122));
    BOOST_CHECK_EQUAL(feeRate.GetFee(1e3), CAmount(123));
    BOOST_CHECK_EQUAL(feeRate.GetFee(9e3), CAmount(1107));

    feeRate = CFeeRate(-123);
    // Truncates the result, if not integer
    BOOST_CHECK_EQUAL(feeRate.GetFee(0), CAmount(0));
    BOOST_CHECK_EQUAL(feeRate.GetFee(8), CAmount(-1)); // Special case: returns -1 instead of 0
    BOOST_CHECK_EQUAL(feeRate.GetFee(9), CAmount(-1));

    // check alternate constructor
    feeRate = CFeeRate(1000);
    altFeeRate = CFeeRate(feeRate);
    BOOST_CHECK_EQUAL(feeRate.GetFee(100), altFeeRate.GetFee(100));

    // Check full constructor
    BOOST_CHECK(CFeeRate(CAmount(-1), 0) == CFeeRate(0));
    BOOST_CHECK(CFeeRate(CAmount(0), 0) == CFeeRate(0));
    BOOST_CHECK(CFeeRate(CAmount(1), 0) == CFeeRate(0));
    // default value
    BOOST_CHECK(CFeeRate(CAmount(-1), 1000) == CFeeRate(-1));
    BOOST_CHECK(CFeeRate(CAmount(0), 1000) == CFeeRate(0));
    BOOST_CHECK(CFeeRate(CAmount(1), 1000) == CFeeRate(1));
    // lost precision (can only resolve satoshis per kB)
    BOOST_CHECK(CFeeRate(CAmount(1), 1001) == CFeeRate(0));
    BOOST_CHECK(CFeeRate(CAmount(2), 1001) == CFeeRate(1));
    // some more integer checks
    BOOST_CHECK(CFeeRate(CAmount(26), 789) == CFeeRate(32));
    BOOST_CHECK(CFeeRate(CAmount(27), 789) == CFeeRate(34));
    // Maximum size in bytes, should not crash
    CFeeRate(MAX_MONEY, std::numeric_limits<uint32_t>::max()).GetFeePerK();
}

// The options take a rate of up to MAX_MONEY per kB, and its product with a size did not fit from 185 bytes on. Where it does, the fee is what it was.
BOOST_AUTO_TEST_CASE(GetFeeOfAHighRate)
{
    constexpr int64_t max{std::numeric_limits<int64_t>::max()};
    FastRandomContext random{/*fDeterministic=*/true};
    for (int n{0}; n < 100000; ++n) {
        const uint32_t size{static_cast<uint32_t>(random.randbits(1 + random.randrange(32)))};
        const CAmount rate{static_cast<CAmount>(random.randbits(1 + random.randrange(63))) * (random.randbool() ? 1 : -1)};
        if (size == 0 || std::abs(rate) > max / size) continue;
        const CAmount fee{rate * size / 1000};
        BOOST_REQUIRE_EQUAL(CFeeRate(rate).GetFee(size), fee == 0 ? (rate > 0) - (rate < 0) : fee);
    }
    // The largest products that fit, and the next ones: exact for every standard size, and at the limit beyond
    for (const int sign : {1, -1}) {
        const CFeeRate highest{sign * MAX_MONEY};
        for (const uint32_t size : {184U, 185U, 207U, 999U, 1000U, 1001U, 100000U}) BOOST_CHECK_EQUAL(highest.GetFee(size), sign * (MAX_MONEY / 1000 * size));
        for (const uint32_t size : {100001U, 184486U, std::numeric_limits<uint32_t>::max()}) BOOST_CHECK_EQUAL(highest.GetFee(size), sign * CFeeRate::MAX_FEE);
        BOOST_CHECK_EQUAL(CFeeRate(sign * max).GetFee(std::numeric_limits<uint32_t>::max()), sign * CFeeRate::MAX_FEE);
        BOOST_CHECK_EQUAL(CFeeRate(sign * max).GetFee(1), sign * (max / 1000));
        BOOST_CHECK_EQUAL(CFeeRate(sign * (MAX_MONEY + 1)).GetFee(999), sign * (MAX_MONEY / 1000 * 999)); // a rest that is rounded toward zero
    }
    static_assert(CFeeRate::MAX_FEE == 100 * MAX_MONEY && CFeeRate::MAX_FEE <= max - 50 * MAX_MONEY);
    BOOST_CHECK_EQUAL(CFeeRate(49994970007777152).GetFee(999), 49944975037769374);
}

BOOST_AUTO_TEST_CASE(BinaryOperatorTest)
{
    CFeeRate a, b;
    a = CFeeRate(1);
    b = CFeeRate(2);
    BOOST_CHECK(a < b);
    BOOST_CHECK(b > a);
    BOOST_CHECK(a == a);
    BOOST_CHECK(a <= b);
    BOOST_CHECK(a <= a);
    BOOST_CHECK(b >= a);
    BOOST_CHECK(b >= b);
    // a should be 0.00000002 DASH/kB now
    a += a;
    BOOST_CHECK(a == b);
}

BOOST_AUTO_TEST_CASE(ToStringTest)
{
    CFeeRate feeRate;
    feeRate = CFeeRate(1);
    // The unit is this chain's, not the one it forked from: CURRENCY_UNIT is
    // DFCN. Pinned once here and read from the constant below, so a rename
    // fails in one place instead of leaving a suite red for months.
    BOOST_CHECK_EQUAL(CURRENCY_UNIT, "DFCN");
    BOOST_CHECK_EQUAL(feeRate.ToString(), "0.00000001 " + CURRENCY_UNIT + "/kB");
    BOOST_CHECK_EQUAL(feeRate.ToString(FeeEstimateMode::DASH_KB), "0.00000001 " + CURRENCY_UNIT + "/kB");
    BOOST_CHECK_EQUAL(feeRate.ToString(FeeEstimateMode::DUFF_B), "0.001 duff/B");
}

BOOST_AUTO_TEST_SUITE_END()
