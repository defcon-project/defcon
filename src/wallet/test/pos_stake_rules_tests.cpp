// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <chainparams.h>
#include <coinjoin/common.h>
#include <coins.h>
#include <consensus/consensus.h>
#include <interfaces/chain.h>
#include <interfaces/handler.h>
#include <key.h>
#include <policy/feerate.h>
#include <pos/stake.h>
#include <primitives/block.h>
#include <rpc/server.h>
#include <rpc/util.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/standard.h>
#include <test/util/setup_common.h>
#include <tinyformat.h>
#include <univalue.h>
#include <util/time.h>
#include <util/translation.h>
#include <validation.h>
#include <wallet/coincontrol.h>
#include <wallet/ismine.h>
#include <wallet/rpcwallet.h>
#include <wallet/test/forwarding_chain.h>
#include <wallet/test/wallet_test_fixture.h>
#include <wallet/wallet.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <vector>

BOOST_FIXTURE_TEST_SUITE(pos_stake_rules_tests, WalletTestingSetup)

namespace {
//! Mainnet's stake limits, stated here so the rules under test are visible
//! rather than inherited from whichever network the fixture selected.
Consensus::Params MainnetLikeLimits()
{
    Consensus::Params params = Params().GetConsensus();
    params.stakeValueRange = {10000 * COIN, 12500000 * COIN};
    params.regularMnCollateral = 1000000 * COIN;
    params.evoMnCollateral = 4000000 * COIN;
    params.nPosKernelV2ActivationHeight = 1000;
    params.stakeAgeRange = {60 * 60, 60 * 60 * 24 * 60};
    params.posTargetSpacing = 150;
    return params;
}

//! The full stakeable rule -- both bounds, the collateral exclusions and the CoinJoin denomination amounts.
bool Stakeable(const Consensus::Params& params, CAmount value)
{
    return value >= params.stakeValueRange[0] &&
           value <= params.stakeValueRange[1] &&
           value != params.regularMnCollateral &&
           value != params.evoMnCollateral &&
           !CoinJoin::IsKnownDenominationAmount(value);
}
} // namespace

/**
 * A win must never leave the winner with a coin that can no longer stake, and
 * must not walk its coins down to the floor either.
 *
 * The rule this replaced halved an output on every win from 15,000 up, so every
 * output ended between 10,000 and 20,000 and a wallet held its balance in
 * thousands of them. A split now happens only from twice the target, into equal
 * pieces of about the target. What must not change is the older guarantee:
 * below the minimum stakeable amount, above the maximum, or exactly on a
 * collateral amount, a piece is skipped from then on with nothing said.
 */
BOOST_AUTO_TEST_CASE(a_split_never_produces_an_output_that_cannot_stake)
{
    Consensus::Params params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);

    for (const CAmount target : {20000 * COIN, 50000 * COIN, 1000000 * COIN}) {
        for (CAmount credit = 10000 * COIN; credit <= 12 * target; credit += target / 37 + 13 * CENT) {
            const std::vector<CAmount> outputs = staker.SplitStakeCredit(credit, target);
            BOOST_REQUIRE(!outputs.empty());
            BOOST_CHECK(outputs.size() <= MAX_STAKE_SPLIT_OUTPUTS + 2);

            CAmount sum = 0;
            CAmount smallest = MAX_MONEY;
            CAmount largest = 0;
            for (const CAmount value : outputs) {
                sum += value;
                smallest = std::min(smallest, value);
                largest = std::max(largest, value);
            }
            BOOST_CHECK_EQUAL(sum, credit);

            // Under twice the target a credit stays whole: a piece smaller
            // than the target is exactly what the target exists to prevent.
            if (credit < 2 * target) {
                BOOST_CHECK_EQUAL(outputs.size(), 1u);
                continue;
            }
            BOOST_CHECK_MESSAGE(outputs.size() >= 2, "a credit of " << credit / COIN << " was not split at target " << target / COIN);
            for (const CAmount value : outputs) {
                BOOST_CHECK_MESSAGE(Stakeable(params, value),
                                    "splitting " << credit / COIN << " produced "
                                                 << value / COIN << ", which cannot stake");
                // About the target: never under it, never twice it.
                BOOST_CHECK(value >= target);
                BOOST_CHECK(value < 2 * target);
            }
            // Equal pieces: the first carries the rounding, less than a cent a piece.
            BOOST_CHECK(largest - smallest < static_cast<CAmount>(outputs.size()) * CENT);
        }
    }

    // Twice a collateral amount at a target of one collateral would land both
    // pieces on it; a third piece moves every piece off it.
    for (const CAmount collateral : {params.regularMnCollateral, params.evoMnCollateral}) {
        const std::vector<CAmount> outputs = staker.SplitStakeCredit(2 * collateral, collateral);
        BOOST_CHECK_EQUAL(outputs.size(), 3u);
        for (const CAmount value : outputs) {
            BOOST_CHECK(Stakeable(params, value));
        }
    }

    // One win writes at most MAX_STAKE_SPLIT_OUTPUTS pieces, however large the
    // credit is against the target; later wins keep dividing the pieces.
    BOOST_CHECK_EQUAL(staker.SplitStakeCredit(12000000 * COIN, 20000 * COIN).size(), MAX_STAKE_SPLIT_OUTPUTS);

    // A credit over the ceiling is split far enough that every piece is under
    // it, even at a target that would otherwise leave it whole.
    const CAmount over = 3 * params.stakeValueRange[1];
    BOOST_CHECK(!Stakeable(params, over));
    for (const CAmount value : staker.SplitStakeCredit(over, params.stakeValueRange[1] / 2)) {
        BOOST_CHECK(Stakeable(params, value));
    }

    // A target of zero or less never splits: the caller's guard, not a crash.
    BOOST_CHECK_EQUAL(staker.SplitStakeCredit(100000 * COIN, 0).size(), 1u);
}

/**
 * The target is sized from the network, not from the wallet.
 *
 * Whatever wins rests for about COINBASE_MATURITY blocks, and a wallet wins in
 * proportion to its share of the network's weight, so the value resting at
 * once is close to rest_blocks * target / network_weight for every wallet. A
 * target chosen as a share of the wallet's own balance -- the first design --
 * cost a two-million wallet 11 % of its reward at a 250,000 target on a
 * network of today's weight, in simulation. The automatic size keeps the
 * resting value near STAKE_REST_BUDGET_BPS instead.
 */
BOOST_AUTO_TEST_CASE(the_stake_target_follows_the_network_weight)
{
    Consensus::Params params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);
    const CAmount floor = 2 * params.stakeValueRange[0];   // 20,000
    const CAmount ceiling = params.stakeValueRange[1] / 2; // 6,250,000
    BOOST_REQUIRE_EQUAL(floor, MIN_STAKE_TARGET);

    // Nothing to go on: the floor, never a size made up from a bad estimate.
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(0, 0), floor);
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(-1, 0), floor);
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(std::nan(""), 0), floor);
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(std::numeric_limits<double>::infinity(), 0), floor);

    // The rest is the kernel's depth rule, 27 blocks, which outlasts the hour
    // of minimum age at 150 s spacing (24 blocks). One per cent of a billion
    // over 27 blocks is 370,370 whole coins.
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(1000000000.0 * COIN, 0), 370370 * COIN);
    // A network of today's measured weight sits at the floor.
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(42000000.0 * COIN, 0), floor);
    // And it cannot pass the ceiling, where a credit of just under two targets
    // would no longer be stakeable.
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(1e30, 0), ceiling);

    // Where the minimum age is the longer wait, it sets the rest instead.
    Consensus::Params slow = params;
    slow.stakeAgeRange[0] = 2 * 60 * 60; // 48 blocks at 150 s
    CStakeWallet slow_staker(nullptr, slow);
    BOOST_CHECK_EQUAL(slow_staker.StakeTargetSize(1000000000.0 * COIN, 0), 208333 * COIN);

    // A configured size wins over the network, inside the same bounds.
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(1000000000.0 * COIN, 100000 * COIN), 100000 * COIN);
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(0, 5000 * COIN), floor);
    BOOST_CHECK_EQUAL(staker.StakeTargetSize(0, MAX_MONEY), ceiling);

    // Where the network has no floor at all (regtest), MIN_STAKE_TARGET is it.
    Consensus::Params open = params;
    open.stakeValueRange = {0, MAX_MONEY};
    CStakeWallet open_staker(nullptr, open);
    BOOST_CHECK_EQUAL(open_staker.StakeTargetSize(0, 0), MIN_STAKE_TARGET);
}

/**
 * Every reason a coin is held back has a name.
 *
 * Seven rules can each remove a coin from the staking loop, and one of them
 * removes it permanently. They shared a single outcome -- a `continue` -- so a
 * wallet with a full balance and no weight had nothing to consult. One
 * classifier now answers for the loop and for getstakinginfo alike, which is
 * what stops the report and the rule from drifting apart.
 */
BOOST_AUTO_TEST_CASE(every_exclusion_has_a_name)
{
    Consensus::Params params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);

    const CAmount good = 100000 * COIN;
    const int64_t min_age = params.stakeAgeRange[0];
    const int64_t max_age = params.stakeAgeRange[1];
    // GetDepthInMainChain() counts the coin's own block and the kernel does
    // not, so a coin the kernel accepts at COINBASE_MATURITY + 1 is one
    // deeper by the wallet's measure.
    const int deep = COINBASE_MATURITY + 2;
    const int before_v2 = params.nPosKernelV2ActivationHeight - 1;
    const int after_v2 = params.nPosKernelV2ActivationHeight;

    const auto why = [&](CAmount value, int depth, TxoutType type,
                         int64_t age, int height) {
        return staker.ClassifyForStaking(value, depth, type, age, height);
    };

    BOOST_CHECK(why(good, deep, TxoutType::PUBKEYHASH, min_age, before_v2) == StakeEligibility::Eligible);
    BOOST_CHECK(why(good, deep - 1, TxoutType::PUBKEYHASH, min_age, before_v2) == StakeEligibility::Immature);

    // The rule is not restricted to generated outputs: CheckProofOfStake applies
    // it to every staking input. A received coin this shallow answered Eligible
    // until the classifier was brought in line, and the selection loop then
    // spent kernel attempts on a coin the network would have refused.
    BOOST_CHECK(why(good, 1, TxoutType::PUBKEYHASH, min_age, before_v2) == StakeEligibility::Immature);

    BOOST_CHECK(why(good, deep, TxoutType::BLSPUBKEY, min_age, before_v2) == StakeEligibility::BLSAddress);

    BOOST_CHECK(why(params.stakeValueRange[0] - 1, deep, TxoutType::PUBKEYHASH, min_age, before_v2)
                == StakeEligibility::BelowMin);
    BOOST_CHECK(why(params.stakeValueRange[1] + 1, deep, TxoutType::PUBKEYHASH, min_age, before_v2)
                == StakeEligibility::AboveMax);

    BOOST_CHECK(why(params.regularMnCollateral, deep, TxoutType::PUBKEYHASH, min_age, before_v2)
                == StakeEligibility::Collateral);
    BOOST_CHECK(why(params.evoMnCollateral, deep, TxoutType::PUBKEYHASH, min_age, before_v2)
                == StakeEligibility::Collateral);

    BOOST_CHECK(why(good, deep, TxoutType::PUBKEYHASH, min_age - 1, before_v2) == StakeEligibility::TooYoung);

    // The age cap is one of the rules the activation height lifts, and coin
    // selection has to follow validation across that line or the wallet either
    // builds blocks the network rejects or skips coins it would accept.
    BOOST_CHECK(why(good, deep, TxoutType::PUBKEYHASH, max_age + 1, before_v2) == StakeEligibility::TooOld);
    BOOST_CHECK(why(good, deep, TxoutType::PUBKEYHASH, max_age + 1, after_v2) == StakeEligibility::Eligible);
}

/**
 * Value that is waiting and value that is stuck are different answers.
 *
 * A coin that is immature becomes stakeable with depth, and one that is too
 * young becomes stakeable with time; warning about either would be noise that
 * clears itself. The rest do not clear: under the floor, over the ceiling, on a
 * collateral amount, or at a BLS address, a coin stays out until somebody spends
 * it into a different shape, and too_old only drifts further out.
 */
BOOST_AUTO_TEST_CASE(only_the_stuck_value_counts_as_permanently_excluded)
{
    StakeSkipReport report;
    report.immature = 500 * COIN;
    report.too_young = 700 * COIN;
    BOOST_CHECK_EQUAL(PermanentlyExcluded(report), 0);
    BOOST_CHECK_EQUAL(report.Total(), 1200 * COIN);

    report.below_min = 11 * COIN;
    report.above_max = 13 * COIN;
    report.collateral = 17 * COIN;
    report.bls = 19 * COIN;
    report.too_old = 23 * COIN;
    BOOST_CHECK_EQUAL(PermanentlyExcluded(report), 83 * COIN);

    // Total still counts everything: the two answers are different questions,
    // and getstakinginfo reports the full breakdown either way.
    BOOST_CHECK_EQUAL(report.Total(), 1283 * COIN);
}

/**
 * The warning fires on an amount, not on a share.
 *
 * The case it exists for was 700,800 DFCN held permanently outside the rules by
 * a wallet carrying 567 million -- worth seventy stakes, and 0.12% of the
 * balance. A percentage threshold loose enough to catch that would fire on
 * almost anything, so the line is one whole stake's worth, taken from the
 * network's own stakeValueRange floor: under it nothing could be recovered by a
 * consolidating transaction, and at or over it something can.
 */
BOOST_AUTO_TEST_CASE(the_excluded_value_warning_triggers_on_a_recoverable_stake)
{
    const CAmount floor_value = 10000 * COIN;

    StakeSkipReport report;
    BOOST_CHECK(!ShouldWarnAboutExcludedValue(report, floor_value));

    // Waiting value never triggers it, however much of it there is.
    report.immature = 50000000 * COIN;
    report.too_young = 50000000 * COIN;
    BOOST_CHECK(!ShouldWarnAboutExcludedValue(report, floor_value));

    // A satoshi under a whole stake is still nothing anyone could act on.
    report.below_min = floor_value - 1;
    BOOST_CHECK(!ShouldWarnAboutExcludedValue(report, floor_value));

    // Exactly one stake's worth is the first amount worth reporting.
    report.below_min = floor_value;
    BOOST_CHECK(ShouldWarnAboutExcludedValue(report, floor_value));

    // The real case, at the real proportion: 0.12% of the balance, and seventy
    // stakes' worth of it.
    StakeSkipReport observed;
    observed.below_min = 70080094336983;
    BOOST_CHECK(ShouldWarnAboutExcludedValue(observed, floor_value));

    // Regtest lifts the amount rules entirely, so nothing can be excluded by
    // amount and the question does not arise.
    BOOST_CHECK(!ShouldWarnAboutExcludedValue(observed, 0));

    // The reasons are named with the same words getstakinginfo uses, so the log
    // line and the RPC cannot describe the same coins differently.
    StakeSkipReport named;
    named.below_min = 1 * COIN;
    named.collateral = 2 * COIN;
    named.immature = 99 * COIN;
    const std::string described = DescribePermanentExclusions(named);
    BOOST_CHECK(described.find("too_small") != std::string::npos);
    BOOST_CHECK(described.find("collateral_amount") != std::string::npos);
    // Waiting value is not a reason to warn, so it is not named as one either.
    BOOST_CHECK(described.find("immature") == std::string::npos);
}

/**
 * Value the user keeps out of staking (setstakingexclusion) is reported, but it
 * is kept there on purpose, not stuck: it is never a reason to warn.
 */
BOOST_AUTO_TEST_CASE(a_staking_exclusion_is_never_a_permanent_exclusion)
{
    const CAmount floor_value = 10000 * COIN;
    StakeSkipReport report;
    report.staking_exclusion = 50000000 * COIN;
    BOOST_CHECK_EQUAL(report.Total(), 50000000 * COIN);
    BOOST_CHECK_EQUAL(PermanentlyExcluded(report), 0);
    BOOST_CHECK(!ShouldWarnAboutExcludedValue(report, floor_value));
    BOOST_CHECK(DescribePermanentExclusions(report).empty());

    report.below_min = floor_value;
    BOOST_CHECK_EQUAL(PermanentlyExcluded(report), floor_value);
    BOOST_CHECK(DescribePermanentExclusions(report).find("staking_exclusion") == std::string::npos);
}

/**
 * The wallet has to measure a coin's age the way the kernel does.
 *
 * CheckProofOfStake takes the time of the block being mined and subtracts the
 * time of the block holding the coin. The wallet used to subtract its own
 * bookkeeping time from the wall clock, which is a different quantity on both
 * sides. Near stakeAgeRange[0] the two disagree, and each disagreement costs
 * something in silence: either an attempt spent on a coin the kernel refuses,
 * or a coin withheld that it would have accepted.
 */
BOOST_AUTO_TEST_CASE(stake_age_is_measured_the_way_consensus_measures_it)
{
    Consensus::Params params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);

    const int64_t candidate = 2000000;
    const int64_t min_age = params.stakeAgeRange[0];
    const int64_t coin_block = candidate - min_age;   // exactly old enough

    BOOST_CHECK_EQUAL(StakeInputAge(candidate, coin_block, /*wallet_time=*/0), min_age);

    // A block time wins over the wallet's record even when the two disagree,
    // which is the entire point: the record is not the quantity consensus uses.
    const int64_t looks_brand_new = candidate;
    BOOST_CHECK_EQUAL(StakeInputAge(candidate, coin_block, looks_brand_new), min_age);

    const int deep = COINBASE_MATURITY + 2;
    const auto classify = [&](int64_t age) {
        return staker.ClassifyForStaking(100000 * COIN, deep, TxoutType::PUBKEYHASH, age,
                                         params.nPosKernelV2ActivationHeight);
    };

    // The disagreement, both ways round. Measured against its block the coin
    // qualifies and the kernel would take it; measured against a wallet record
    // that says "seen just now" it does not, and the wallet would have held
    // back a coin the network was willing to accept.
    BOOST_CHECK(classify(StakeInputAge(candidate, coin_block, looks_brand_new)) == StakeEligibility::Eligible);
    BOOST_CHECK(classify(StakeInputAge(candidate, /*coin_block_time=*/0, looks_brand_new)) == StakeEligibility::TooYoung);

    // With no block time to read there is only the wallet's record. A coin in
    // that state is unconfirmed, so the depth rule excludes it whatever the age
    // says -- the fallback exists to keep the answer defined, not to decide.
    BOOST_CHECK_EQUAL(StakeInputAge(candidate, /*coin_block_time=*/0, coin_block), min_age);
    BOOST_CHECK(staker.ClassifyForStaking(100000 * COIN, 1, TxoutType::PUBKEYHASH,
                                          StakeInputAge(candidate, 0, coin_block),
                                          params.nPosKernelV2ActivationHeight)
                == StakeEligibility::Immature);

    // A coin younger than the floor by one second is still too young, so the
    // change moves which quantity is measured and not where the line sits.
    BOOST_CHECK(classify(StakeInputAge(candidate, coin_block + 1, 0)) == StakeEligibility::TooYoung);
}

/**
 * The wallet has to hold back its own coinstake outputs, because consensus does.
 *
 * consensus/tx_verify.cpp refuses a spend of either a coinbase or a coinstake
 * under COINBASE_MATURITY. The wallet asked only about coinbases, so a staking
 * wallet counted its freshly won outputs as spendable: selection took one, the
 * transaction was built, signed and written to the wallet, and only the
 * broadcast failed -- with bad-txns-premature-spend-of-coinbase, after the
 * sender had already been shown a completed send.
 *
 * The value being tested is which transactions generate coins at all. The
 * arithmetic was never wrong.
 */
BOOST_AUTO_TEST_CASE(a_coinstake_is_immature_to_the_wallet_as_well)
{
    // Generates nothing: no wait, at any depth.
    BOOST_CHECK_EQUAL(BlocksToMaturity(false, false, 0), 0);
    BOOST_CHECK_EQUAL(BlocksToMaturity(false, false, 1), 0);
    BOOST_CHECK_EQUAL(BlocksToMaturity(false, false, COINBASE_MATURITY + 5), 0);

    // A coinbase behaves exactly as before.
    BOOST_CHECK(BlocksToMaturity(true, false, 1) > 0);
    BOOST_CHECK_EQUAL(BlocksToMaturity(true, false, COINBASE_MATURITY + 1), 0);

    // The regression, at the depth that actually produced a failed send: this
    // answered 0 -- mature -- and the coin was spent into a transaction the
    // network would not take.
    BOOST_CHECK(BlocksToMaturity(false, true, 8) > 0);

    // A coinstake matures on the same schedule as a coinbase, because the rule
    // consensus applies to the two is one rule.
    for (int depth = 0; depth <= COINBASE_MATURITY + 2; ++depth) {
        BOOST_CHECK_EQUAL(BlocksToMaturity(false, true, depth),
                          BlocksToMaturity(true, false, depth));
    }
    BOOST_CHECK_EQUAL(BlocksToMaturity(false, true, COINBASE_MATURITY + 1), 0);

    // Conflicted. A coinbase cannot reach this state, which is why the old code
    // asserted on it; an orphaned coinstake can, and nothing about a
    // transaction outside the chain is spendable.
    BOOST_CHECK(BlocksToMaturity(false, true, -1) > 0);
    BOOST_CHECK(BlocksToMaturity(true, false, -1) > 0);
}

/**
 * Immature value is counted exactly once, by exactly one of two mechanisms.
 *
 * Holding back immature coinstake outputs made AvailableCoins drop them before
 * ExplainExcludedCoins could classify them, so the staking report lost sight of
 * them and read 10,000 against an immature balance of 2.68 million. The report
 * now adds the wallet's immature balance to cover what the loop can no longer
 * see -- which is only correct while the two sets stay disjoint.
 *
 * They are disjoint because the thresholds sit one block apart: AvailableCoins
 * releases a generated coin at COINBASE_MATURITY + 1, and ClassifyForStaking
 * calls it Immature until COINBASE_MATURITY + 2. Move either without the other
 * and the sum double-counts a block or drops one, silently. That is what this
 * pins.
 *
 * Neither fix could have caught this alone; it lives where the two meet.
 */
BOOST_AUTO_TEST_CASE(stake_immature_accounting_has_no_gap)
{
    Consensus::Params params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);

    // What AvailableCoins releases: a generated coin whose maturity is done.
    const auto released_for_spending = [](int depth) {
        return BlocksToMaturity(/*is_coinbase=*/false, /*is_coinstake=*/true, depth) == 0;
    };

    // What the staking classifier still holds back, on depth alone: value, age
    // and script are all chosen so nothing else can decide the answer.
    const auto immature_to_staking = [&](int depth) {
        return staker.ClassifyForStaking(100000 * COIN, depth, TxoutType::PUBKEYHASH,
                                         params.stakeAgeRange[0], params.nPosKernelV2ActivationHeight)
               == StakeEligibility::Immature;
    };

    // Below the spending threshold the loop never sees the coin, so only the
    // balance can account for it.
    for (int depth = 0; depth <= COINBASE_MATURITY; ++depth) {
        BOOST_CHECK(!released_for_spending(depth));
        BOOST_CHECK(immature_to_staking(depth));
    }

    // The sliver, exactly one block wide: released for spending, so the loop
    // counts it, and still immature for staking, so it belongs in the report.
    BOOST_CHECK(released_for_spending(COINBASE_MATURITY + 1));
    BOOST_CHECK(immature_to_staking(COINBASE_MATURITY + 1));

    // And past it, eligible -- counted by neither.
    BOOST_CHECK(released_for_spending(COINBASE_MATURITY + 2));
    BOOST_CHECK(!immature_to_staking(COINBASE_MATURITY + 2));

    // The property the addition rests on, across the whole range: a coin the
    // staking rules hold back is counted once, by the balance or by the loop
    // and never by both, and a coin they accept is counted by neither.
    for (int depth = 0; depth <= COINBASE_MATURITY + 4; ++depth) {
        const int by_balance = released_for_spending(depth) ? 0 : 1;
        const int by_loop = (released_for_spending(depth) && immature_to_staking(depth)) ? 1 : 0;
        const int expected = immature_to_staking(depth) ? 1 : 0;
        BOOST_CHECK_MESSAGE(by_balance + by_loop == expected,
                            "depth " << depth << " counted " << (by_balance + by_loop)
                                     << " times, expected " << expected);
    }
}

// The miner rested a wallet for a minute after every failed attempt, because
// the guard it consulted compared a member that no code assigns against
// COINBASE_MATURITY + 1 and was therefore always true. The outcome it treated
// as a maturity problem is the ordinary result of a staking attempt, so a
// wallet with perfectly good coins examined roughly one search time per minute
// instead of every one it was offered.
BOOST_AUTO_TEST_CASE(stake_attempt_rests_only_a_wallet_with_nothing_to_stake)
{
    // The regression. A kernel that did not win says nothing about the wallet's
    // coins, and must cost it no search times at all.
    BOOST_CHECK(!StakeAttemptWarrantsPause(StakeAttempt::NoKernelFound));

    // The one case that earns a rest: there is nothing to look for.
    BOOST_CHECK(StakeAttemptWarrantsPause(StakeAttempt::NoEligibleCoins));

    // Success is not a reason to wait, and neither is a shutdown or a fault --
    // one has its own delay after submitting, the other two want the loop to
    // reach its own exit rather than sleep first.
    BOOST_CHECK(!StakeAttemptWarrantsPause(StakeAttempt::BlockFound));
    BOOST_CHECK(!StakeAttemptWarrantsPause(StakeAttempt::Stopped));
    BOOST_CHECK(!StakeAttemptWarrantsPause(StakeAttempt::Error));
}

/**
 * A coin this wallet cannot sign must never be offered as a kernel.
 *
 * AvailableCoins lists watch-only outputs too, flagged not spendable, and the
 * selection loop used to read only value, depth, script type and age -- all of
 * which a watch-only coin can satisfy. The test builds two outputs that are
 * identical in every one of those respects and differ only in whether the
 * wallet holds the key, checks that the classifier really does accept them
 * both, and then expects exactly one of them to be selected.
 */
BOOST_FIXTURE_TEST_CASE(a_watch_only_output_is_never_offered_as_a_kernel, TestChain100Setup)
{
    Consensus::Params params = Params().GetConsensus();
    const CAmount value = 12345 * COIN; // not a collateral amount, inside the range

    // One transaction, two equal outputs: to a key this wallet will hold, and
    // to a key it will only watch. Funded from the fixture's first, long-mature
    // coinbase and mined in the next block. The wallet is not given the
    // coinbase key: selection stops as soon as it has gathered the target, and
    // the fixture's coinbases would satisfy any target before the loop reached
    // the outputs under test, so the held output must be the only spendable
    // coin the wallet has.
    CKey held;
    held.MakeNewKey(true);
    CKey watched;
    watched.MakeNewKey(true);
    const CScript spendable = GetScriptForDestination(PKHash(held.GetPubKey()));
    const CScript watch_only = GetScriptForDestination(PKHash(watched.GetPubKey()));

    CMutableTransaction funding;
    funding.vin.emplace_back(COutPoint(m_coinbase_txns[0]->GetHash(), 0));
    funding.vout.emplace_back(value, spendable);
    funding.vout.emplace_back(value, watch_only);
    {
        FillableSigningProvider keystore;
        keystore.AddKey(coinbaseKey);
        BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], funding, 0, SIGHASH_ALL));
    }
    const uint256 funding_txid = funding.GetHash();
    CreateAndProcessBlock({funding}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    // Deep enough for the kernel's maturity rule, with room to spare.
    for (int i = 0; i < COINBASE_MATURITY + 5; ++i) {
        CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    }

    // The wallet: one key held, the other watched, then a rescan so both
    // outputs are known with their confirmations.
    auto wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    {
        LOCK(wallet->cs_wallet);
        wallet->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
    }
    wallet->LoadWallet();
    {
        auto* spk_man = wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(wallet->cs_wallet, spk_man->cs_KeyStore);
        BOOST_REQUIRE(spk_man->AddKeyPubKey(held, held.GetPubKey()));
        BOOST_REQUIRE(spk_man->AddWatchOnly(watch_only, /*nCreateTime=*/0));
    }
    {
        WalletRescanReserver reserver(*wallet);
        reserver.reserve();
        const CWallet::ScanResult result = wallet->ScanForWalletTransactions(
            m_node.chainman->ActiveChain().Genesis()->GetBlockHash(), /*start_height=*/0, /*max_height=*/{}, reserver, /*fUpdate=*/true);
        BOOST_REQUIRE_EQUAL(result.status, CWallet::ScanResult::SUCCESS);
    }

    // The setup is what it claims: the wallet sees both outputs, one as its own
    // and one as watched, at the same depth.
    const CWalletTx* wtx = nullptr;
    int depth = 0;
    {
        LOCK(wallet->cs_wallet);
        const auto it = wallet->mapWallet.find(funding_txid);
        BOOST_REQUIRE(it != wallet->mapWallet.end());
        wtx = &it->second;
        depth = wtx->GetDepthInMainChain();
        BOOST_CHECK(wallet->IsMine(wtx->tx->vout[0]) & ISMINE_SPENDABLE);
        BOOST_CHECK(wallet->IsMine(wtx->tx->vout[1]) & ISMINE_WATCH_ONLY);
        BOOST_CHECK(!(wallet->IsMine(wtx->tx->vout[1]) & ISMINE_SPENDABLE));
    }
    BOOST_REQUIRE(depth - 1 >= COINBASE_MATURITY + 1);

    // A candidate block an hour past the wall clock, so every coin above is
    // older than the minimum age by a wide margin; the age given to the
    // classifier below is a conservative lower bound of what selection sees.
    const int64_t nTime = GetTime() + 3600;
    const int nHeight = m_node.chainman->ActiveChain().Height() + 1;
    CStakeWallet staker(wallet, params);
    BOOST_CHECK(staker.ClassifyForStaking(value, depth, TxoutType::PUBKEYHASH, 3600 - 60, nHeight) == StakeEligibility::Eligible);

    // Every other rule accepts both outputs; only the key decides. The target
    // is more than either output alone, so neither ends the search by itself
    // and both would be taken if both were eligible.
    std::set<std::pair<const CWalletTx*, unsigned int>> chosen;
    CAmount chosen_value = 0;
    BOOST_REQUIRE(staker.SelectCoinsForStaking(2 * value, nTime, nHeight, chosen, chosen_value));
    BOOST_CHECK_EQUAL(chosen_value, value);
    BOOST_CHECK_EQUAL(chosen.count({wtx, 0}), 1U);
    BOOST_CHECK_EQUAL(chosen.count({wtx, 1}), 0U);
}

/**
 * The staking thread asks whether it may stake at the height after the tip, and only then makes the template. When the
 * tip has moved in between, back by one block for one, the template is for a height nobody asked about, and it is not
 * signed. The wallet is empty: an attempt that goes on ends at NoEligibleCoins.
 */
BOOST_FIXTURE_TEST_CASE(a_template_is_signed_only_for_the_height_the_attempt_began_at, TestChain100Setup)
{
    const auto wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    wallet->LoadWallet();
    Consensus::Params params = Params().GetConsensus();
    CStakeWallet staker(wallet, params);
    CChainState& chainstate{m_node.chainman->ActiveChainstate()};
    const auto tip = [&] { return WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip()); };
    const auto attempt = [&](const CBlockIndex* parent, int height) {
        CMutableTransaction coinbase;
        coinbase.vin.emplace_back();
        coinbase.vout.emplace_back();
        CBlockTemplate block_template;
        block_template.block.vtx.push_back(MakeTransactionRef(coinbase));
        block_template.block.hashPrevBlock = parent->GetBlockHash();
        block_template.block.nTime = parent->GetBlockTime() + 1;
        block_template.vTxFees.push_back(0);
        return staker.SignBlock(chainstate, &block_template, height, /*nSearchTime=*/parent->GetBlockTime() + 1);
    };

    CBlockIndex* const first{tip()};
    const int height{first->nHeight + 1};
    const bool goes_on{attempt(first, height) == StakeAttempt::NoEligibleCoins};
    BOOST_CHECK(goes_on);

    // the attempt began here; the tip goes back before the template is made
    BlockValidationState state;
    BOOST_REQUIRE(chainstate.InvalidateBlock(state, first));
    BOOST_REQUIRE_EQUAL(tip()->nHeight, height - 2);
    const bool refused_after_a_step_back{attempt(tip(), height) == StakeAttempt::Error};
    BOOST_CHECK(refused_after_a_step_back);
    const bool refused_on_a_block_left{attempt(first, height - 1) == StakeAttempt::Error};
    BOOST_CHECK(refused_on_a_block_left);
    const bool goes_on_at_the_new_height{attempt(tip(), height - 1) == StakeAttempt::NoEligibleCoins};
    BOOST_CHECK(goes_on_at_the_new_height);
}

BOOST_FIXTURE_TEST_CASE(a_full_block_counts_every_combine_candidate_under_size, TestChain100Setup)
{
    // Five equal outputs to one held key, mined and buried past the kernel's
    // depth rule; the first plays the kernel, the other four are what a win
    // could combine with it.
    Consensus::Params params = Params().GetConsensus();
    CKey held;
    held.MakeNewKey(true);
    const CScript to_held = GetScriptForDestination(PKHash(held.GetPubKey()));
    // Under the target and off the regtest collateral amount (1000).
    const CAmount piece = 2000 * COIN;
    BOOST_REQUIRE(m_coinbase_txns[0]->vout[0].nValue >= 5 * piece);
    CMutableTransaction funding;
    funding.vin.emplace_back(COutPoint(m_coinbase_txns[0]->GetHash(), 0));
    for (int i = 0; i < 5; ++i) funding.vout.emplace_back(piece, to_held);
    {
        FillableSigningProvider keystore;
        keystore.AddKey(coinbaseKey);
        BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], funding, 0, SIGHASH_ALL));
    }
    const uint256 funding_txid = funding.GetHash();
    CreateAndProcessBlock({funding}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    for (int i = 0; i < COINBASE_MATURITY + 5; ++i) {
        CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    }
    auto wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    {
        LOCK(wallet->cs_wallet);
        wallet->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
    }
    wallet->LoadWallet();
    {
        auto* spk_man = wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(wallet->cs_wallet, spk_man->cs_KeyStore);
        BOOST_REQUIRE(spk_man->AddKeyPubKey(held, held.GetPubKey()));
    }
    {
        WalletRescanReserver reserver(*wallet);
        reserver.reserve();
        const CWallet::ScanResult result = wallet->ScanForWalletTransactions(
            m_node.chainman->ActiveChain().Genesis()->GetBlockHash(), /*start_height=*/0, /*max_height=*/{}, reserver, /*fUpdate=*/true);
        BOOST_REQUIRE_EQUAL(result.status, CWallet::ScanResult::SUCCESS);
    }
    CStakeWallet staker(wallet, params);
    const COutPoint kernel{funding_txid, 0};
    LOCK(wallet->cs_wallet);

    // No room in the block: nothing is taken, and each of the four is counted under size.
    const auto none = staker.PlanCombine(*wallet, kernel, held.GetPubKey(), piece, COIN, MIN_STAKE_TARGET,
                                         /*max_extra=*/0, MAX_MONEY, MAX_MONEY);
    BOOST_CHECK(none.plan.extra_inputs.empty());
    BOOST_CHECK(!none.plan.output_values.empty());
    BOOST_CHECK_EQUAL(none.refs.size(), 4u);
    BOOST_CHECK_EQUAL(none.plan.skipped.size, 4u);
    BOOST_CHECK_EQUAL(none.plan.skipped.Total(), 4u);
    // Room for two: two are taken and two left out for size; the kernel is never a candidate.
    const auto two = staker.PlanCombine(*wallet, kernel, held.GetPubKey(), piece, COIN, MIN_STAKE_TARGET,
                                        /*max_extra=*/2, MAX_MONEY, MAX_MONEY);
    BOOST_CHECK_EQUAL(two.plan.extra_inputs.size(), 2u);
    BOOST_CHECK_EQUAL(two.plan.skipped.size, 2u);
    BOOST_CHECK_EQUAL(two.plan.skipped.Total(), 2u);
    for (const auto& [wtx, n] : two.refs) BOOST_CHECK(COutPoint(wtx->GetHash(), n) != kernel);
    // Nothing left to spend beside the kernel: the scan counts all four under budget.
    const auto broke = staker.PlanCombine(*wallet, kernel, held.GetPubKey(), piece, COIN, MIN_STAKE_TARGET,
                                          /*max_extra=*/19, /*allowance=*/0, MAX_MONEY);
    BOOST_CHECK(broke.plan.extra_inputs.empty());
    BOOST_CHECK_EQUAL(broke.plan.skipped.budget, 4u);
    BOOST_CHECK_EQUAL(broke.plan.skipped.Total(), 4u);
}

BOOST_AUTO_TEST_CASE(the_coinjoin_amount_rule_is_exact)
{
    // What stake combining and combineoutputs leave out: the eight denominations
    // of the wire table and the collateral range, inclusive, and nothing next to them.
    for (int bit = 0; bit < 8; ++bit) {
        const CAmount denom{CoinJoin::DenominationToAmount(1 << bit)};
        BOOST_CHECK(CoinJoin::IsKnownDenominationOrCollateralAmount(denom));
        BOOST_CHECK(!CoinJoin::IsKnownDenominationOrCollateralAmount(denom - 1));
        BOOST_CHECK(!CoinJoin::IsKnownDenominationOrCollateralAmount(denom + 1));
        // The wallet list's own rule stays the five amounts of v23.0.0.
        BOOST_CHECK_EQUAL(CoinJoin::IsDenominatedOrCollateralAmount(denom), bit < 5);
        BOOST_CHECK(!CoinJoin::IsDenominatedOrCollateralAmount(denom - 1));
        BOOST_CHECK(!CoinJoin::IsDenominatedOrCollateralAmount(denom + 1));
    }
    for (const CAmount collateral : {CoinJoin::GetCollateralAmount(), CAmount{25000}, CoinJoin::GetMaxCollateralAmount()}) {
        BOOST_CHECK(CoinJoin::IsKnownDenominationOrCollateralAmount(collateral));
        BOOST_CHECK(CoinJoin::IsDenominatedOrCollateralAmount(collateral));
    }
    for (const CAmount other : {CAmount{0}, CoinJoin::GetCollateralAmount() - 1, CoinJoin::GetMaxCollateralAmount() + 1, COIN, 10 * COIN}) {
        BOOST_CHECK(!CoinJoin::IsKnownDenominationOrCollateralAmount(other));
        BOOST_CHECK(!CoinJoin::IsDenominatedOrCollateralAmount(other));
    }
}

/**
 * CJ4-B (design note § 7, § 9.5): a coin of exactly one of the eight CoinJoin denomination amounts does not stake, with
 * a reason of its own after the collateral check, and a satoshi either way stakes. Under mainnet-like limits only
 * 10 000.1 DFCN is above the floor; where the floor is zero all eight are. The reason counts as permanent.
 */
BOOST_AUTO_TEST_CASE(coinjoin_amounts_do_not_stake)
{
    Consensus::Params mainnet = MainnetLikeLimits();
    Consensus::Params zero_floor = MainnetLikeLimits();
    zero_floor.stakeValueRange[0] = 0;
    const CStakeWallet main_staker(nullptr, mainnet);
    const CStakeWallet zero_staker(nullptr, zero_floor);
    const int deep = COINBASE_MATURITY + 2;
    const auto why = [&](const CStakeWallet& staker, CAmount value) {
        return staker.ClassifyForStaking(value, deep, TxoutType::PUBKEYHASH, mainnet.stakeAgeRange[0],
                                         mainnet.nPosKernelV2ActivationHeight);
    };

    const CAmount top{CoinJoin::DenominationToAmount(1 << 7)}; // 10 000.1
    BOOST_CHECK_MESSAGE(why(main_staker, top) == StakeEligibility::CoinJoinAmount, "a 10 000.1 DFCN coin does not stake");
    BOOST_CHECK(why(main_staker, top - 1) == StakeEligibility::Eligible);
    BOOST_CHECK(why(main_staker, top + 1) == StakeEligibility::Eligible);
    BOOST_CHECK(why(main_staker, CoinJoin::DenominationToAmount(1 << 6)) == StakeEligibility::BelowMin);
    for (int bit = 0; bit < 8; ++bit) {
        const CAmount amount{CoinJoin::DenominationToAmount(1 << bit)};
        BOOST_CHECK_MESSAGE(why(zero_staker, amount) == StakeEligibility::CoinJoinAmount,
                            "where the floor is zero no CoinJoin amount stakes");
        BOOST_CHECK(why(zero_staker, amount - 1) == StakeEligibility::Eligible);
        BOOST_CHECK(why(zero_staker, amount + 1) == StakeEligibility::Eligible);
    }

    StakeSkipReport report;
    report.Add(StakeEligibility::CoinJoinAmount, top);
    BOOST_CHECK_EQUAL(report.coinjoin, top);
    BOOST_CHECK_EQUAL(report.Total(), top);
    BOOST_CHECK_MESSAGE(PermanentlyExcluded(report) == top, "a CoinJoin amount stays out until it is spent");
    BOOST_CHECK(DescribePermanentExclusions(report).find("coinjoin") != std::string::npos);
}

/**
 * CJ4-B (design note § 9.5): a stake split makes no piece of exactly a CoinJoin amount. Where the floor is zero and the
 * target 20 000, a 10 000.1 credit is not kept whole; equal halves that would each be 10 000.1 take one more piece.
 */
BOOST_AUTO_TEST_CASE(a_stake_split_avoids_the_coinjoin_amounts)
{
    Consensus::Params zero_floor = MainnetLikeLimits();
    zero_floor.stakeValueRange[0] = 0;
    const CStakeWallet staker(nullptr, zero_floor);
    const CAmount top{CoinJoin::DenominationToAmount(1 << 7)};
    const auto clean = [&](CAmount credit, CAmount target, size_t pieces_at_least) {
        const std::vector<CAmount> pieces = staker.SplitStakeCredit(credit, target);
        CAmount sum{0};
        bool none{!pieces.empty()};
        for (const CAmount piece : pieces) {
            sum += piece;
            none = none && !CoinJoin::IsKnownDenominationAmount(piece);
        }
        return none && sum == credit && pieces.size() >= pieces_at_least;
    };
    BOOST_CHECK_MESSAGE(clean(top, 20000 * COIN, 2), "a 10 000.1 credit is split, not kept whole");
    BOOST_CHECK_MESSAGE(clean(2 * top, 10000 * COIN, 3), "a split that would land on 10 000.1 takes one more piece");
}

namespace {
//! One wallet, two keys, and outputs that differ only in amount: at each key
//! every CoinJoin denomination of the wallet's list, three collateral amounts and
//! the DFCN-scale 100.001 and 1000.01 DFCN (CJ4-B), and beside them near misses
//! that are neither. Two transactions in one block, the same scripts and the
//! same depth, so only the amount rule can keep the CoinJoin ones out.
struct CoinJoinDecoySetup : public TestChain100Setup {
    //! Stakeable under MainnetLikeLimits too, so neither plan is empty.
    static constexpr CAmount KERNEL_VALUE{12000 * COIN};
    CKey held;  //!< the kernel's key
    CKey other; //!< another key of the same wallet
    COutPoint kernel;
    COutPoint coinjoin_kernel; //!< the largest of the wallet list's five denominations at held, as a kernel where the floor is zero
    CAmount coinjoin_kernel_value{CoinJoin::GetStandardDenominations()[0]};
    COutPoint dfcn_scale_kernel; //!< the 100.001 DFCN coin at held, as a kernel where the floor is zero
    CAmount dfcn_scale_kernel_value{CoinJoin::DenominationToAmount(1 << 5)};
    std::set<COutPoint> coinjoin;       //!< 10 CoinJoin amounts at each key
    std::set<COutPoint> controls_held;  //!< 9999 and 40001 sat, each of the seven denominations + 1 sat
    std::set<COutPoint> controls_other; //!< 9999 and 40001 sat, each of the seven denominations - 1 sat
    std::map<COutPoint, CAmount> control_value;
    std::shared_ptr<CWallet> wallet;

    CoinJoinDecoySetup()
    {
        held.MakeNewKey(true);
        other.MakeNewKey(true);
        const CScript to_held = GetScriptForDestination(PKHash(held.GetPubKey()));
        const CScript to_other = GetScriptForDestination(PKHash(other.GetPubKey()));
        std::vector<CAmount> decoys{CoinJoin::GetCollateralAmount(), 25000, CoinJoin::GetMaxCollateralAmount()};
        std::vector<CAmount> above{CoinJoin::GetCollateralAmount() - 1, CoinJoin::GetMaxCollateralAmount() + 1};
        std::vector<CAmount> below(above);
        for (const CAmount denom : CoinJoin::GetStandardDenominations()) {
            decoys.push_back(denom);
            above.push_back(denom + 1);
            below.push_back(denom - 1);
        }
        CMutableTransaction funding;
        funding.vin.emplace_back(COutPoint(m_coinbase_txns[0]->GetHash(), 0));
        funding.vout.emplace_back(KERNEL_VALUE, to_held);
        std::vector<std::pair<size_t, std::set<COutPoint>*>> placed;
        const auto pay = [&](CAmount value, const CScript& script, std::set<COutPoint>& into) {
            placed.emplace_back(funding.vout.size(), &into);
            funding.vout.emplace_back(value, script);
        };
        size_t coinjoin_kernel_n{0};
        for (const CAmount value : decoys) {
            if (value == coinjoin_kernel_value) coinjoin_kernel_n = funding.vout.size();
            pay(value, to_held, coinjoin);
            pay(value, to_other, coinjoin);
        }
        BOOST_REQUIRE(coinjoin_kernel_n != 0);
        for (const CAmount value : above) pay(value, to_held, controls_held);
        for (const CAmount value : below) pay(value, to_other, controls_other);
        BOOST_REQUIRE(m_coinbase_txns[0]->vout[0].nValue >= CTransaction(funding).GetValueOut());

        // The DFCN-scale amounts the wallet does not create (bits 5 and 6), from a second coinbase.
        CMutableTransaction dfcn_scale;
        dfcn_scale.vin.emplace_back(COutPoint(m_coinbase_txns[1]->GetHash(), 0));
        std::vector<std::pair<size_t, std::set<COutPoint>*>> placed_dfcn_scale;
        for (const int bit : {5, 6}) {
            const CAmount denom{CoinJoin::DenominationToAmount(1 << bit)};
            for (const auto& [value, script, into] : {std::make_tuple(denom, to_held, &coinjoin), std::make_tuple(denom, to_other, &coinjoin),
                                                      std::make_tuple(denom + 1, to_held, &controls_held),
                                                      std::make_tuple(denom - 1, to_other, &controls_other)}) {
                placed_dfcn_scale.emplace_back(dfcn_scale.vout.size(), into);
                dfcn_scale.vout.emplace_back(value, script);
            }
        }
        BOOST_REQUIRE(m_coinbase_txns[1]->vout[0].nValue >= CTransaction(dfcn_scale).GetValueOut());
        BOOST_REQUIRE(dfcn_scale.vout[0] == CTxOut(dfcn_scale_kernel_value, to_held));
        {
            FillableSigningProvider keystore;
            keystore.AddKey(coinbaseKey);
            BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], funding, 0, SIGHASH_ALL));
            BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[1], dfcn_scale, 0, SIGHASH_ALL));
        }
        const uint256 txid = funding.GetHash();
        kernel = COutPoint(txid, 0);
        coinjoin_kernel = COutPoint(txid, static_cast<uint32_t>(coinjoin_kernel_n));
        dfcn_scale_kernel = COutPoint(dfcn_scale.GetHash(), 0);
        for (const auto& [tx, positions] : {std::make_pair(&funding, &placed), std::make_pair(&dfcn_scale, &placed_dfcn_scale)}) {
            const uint256 hash = tx->GetHash();
            for (const auto& [n, into] : *positions) {
                const COutPoint outpoint(hash, static_cast<uint32_t>(n));
                into->insert(outpoint);
                if (into != &coinjoin) control_value.emplace(outpoint, tx->vout[n].nValue);
            }
        }
        CreateAndProcessBlock({funding, dfcn_scale}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
        for (int i = 0; i < COINBASE_MATURITY + 5; ++i) {
            CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
        }
        wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
        {
            LOCK(wallet->cs_wallet);
            wallet->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        }
        wallet->LoadWallet();
        {
            auto* spk_man = wallet->GetOrCreateLegacyScriptPubKeyMan();
            LOCK2(wallet->cs_wallet, spk_man->cs_KeyStore);
            BOOST_REQUIRE(spk_man->AddKeyPubKey(held, held.GetPubKey()));
            BOOST_REQUIRE(spk_man->AddKeyPubKey(other, other.GetPubKey()));
        }
        {
            WalletRescanReserver reserver(*wallet);
            reserver.reserve();
            const CWallet::ScanResult result = wallet->ScanForWalletTransactions(
                m_node.chainman->ActiveChain().Genesis()->GetBlockHash(), /*start_height=*/0, /*max_height=*/{}, reserver, /*fUpdate=*/true);
            BOOST_REQUIRE_EQUAL(result.status, CWallet::ScanResult::SUCCESS);
        }
        // Last, so a failed check above leaves no wallet loaded for later tests.
        BOOST_REQUIRE(AddWallet(wallet));
    }
    ~CoinJoinDecoySetup() { RemoveWallet(wallet, std::nullopt); }
};
} // namespace

BOOST_FIXTURE_TEST_CASE(staking_never_combines_a_coinjoin_amount_in_either_scope, CoinJoinDecoySetup)
{
    LOCK(wallet->cs_wallet);
    const auto deep_spendable = [&](const CCoinControl* control) {
        std::vector<COutput> coins;
        wallet->AvailableCoins(coins, control);
        std::set<COutPoint> outpoints;
        for (const COutput& out : coins) {
            if (out.fSpendable && out.nDepth - 1 >= COINBASE_MATURITY + 1) outpoints.emplace(out.tx->GetHash(), out.i);
        }
        return outpoints;
    };
    // Otherwise ordinary: every output is available, spendable and deep enough
    // for PlanCombine, so only the amount rule can leave the decoys out.
    const std::set<COutPoint> available = deep_spendable(nullptr);
    for (const auto* group : {&coinjoin, &controls_held, &controls_other}) {
        for (const COutPoint& outpoint : *group) BOOST_REQUIRE(available.count(outpoint));
    }
    // The same outputs the wallet's own ONLY_NONDENOMINATED rule leaves out.
    const CCoinControl nondenominated_only(CoinType::ONLY_NONDENOMINATED);
    const std::set<COutPoint> nondenominated = deep_spendable(&nondenominated_only);
    for (const COutPoint& outpoint : coinjoin) BOOST_CHECK(!nondenominated.count(outpoint));
    for (const auto* group : {&controls_held, &controls_other}) {
        for (const COutPoint& outpoint : *group) BOOST_CHECK(nondenominated.count(outpoint));
    }

    std::vector<Consensus::Params> networks{Params().GetConsensus(), MainnetLikeLimits()};
    for (Consensus::Params& params : networks) {
        CStakeWallet staker(wallet, params);
        for (const bool wallet_scope : {true, false}) {
            wallet->m_stake_combine_wallet = wallet_scope;
            std::set<COutPoint> expected(controls_held);
            if (wallet_scope) expected.insert(controls_other.begin(), controls_other.end());
            const std::string context = strprintf("floor %d COIN, scope %s", params.stakeValueRange[0] / COIN, wallet_scope ? "wallet" : "key");
            const auto choice = staker.PlanCombine(*wallet, kernel, held.GetPubKey(), KERNEL_VALUE, GetProofOfStakeReward(),
                                                   MIN_STAKE_TARGET, /*max_extra=*/19, MAX_MONEY, MAX_MONEY);
            std::set<COutPoint> refs;
            for (const auto& [wtx, n] : choice.refs) refs.emplace(wtx->GetHash(), n);
            BOOST_CHECK_MESSAGE(refs == expected, context);
            BOOST_CHECK_MESSAGE(!choice.plan.output_values.empty(), context);
            BOOST_CHECK_MESSAGE(choice.plan.extra_inputs.size() == expected.size(), context);
            for (const size_t i : choice.plan.extra_inputs) {
                BOOST_CHECK_MESSAGE(!coinjoin.count(COutPoint(choice.refs[i].first->GetHash(), choice.refs[i].second)), context);
            }
            BOOST_CHECK_MESSAGE(choice.plan.skipped.Total() == 0, context);
        }
    }

    // Smallest first, the collaterals would lead; with room for three the plan
    // takes the three smallest near misses instead.
    wallet->m_stake_combine_wallet = true;
    Consensus::Params mainnet = MainnetLikeLimits();
    CStakeWallet staker(wallet, mainnet);
    const auto three = staker.PlanCombine(*wallet, kernel, held.GetPubKey(), KERNEL_VALUE, GetProofOfStakeReward(),
                                          MIN_STAKE_TARGET, /*max_extra=*/3, MAX_MONEY, MAX_MONEY);
    std::multiset<CAmount> taken;
    for (const size_t i : three.plan.extra_inputs) taken.insert(three.refs[i].first->tx->vout[three.refs[i].second].nValue);
    const CAmount low = CoinJoin::GetCollateralAmount() - 1;
    const CAmount high = CoinJoin::GetMaxCollateralAmount() + 1;
    BOOST_CHECK(taken == (std::multiset<CAmount>{low, low, high}));
    BOOST_CHECK_EQUAL(three.plan.skipped.size, controls_held.size() + controls_other.size() - 3);
    BOOST_CHECK_EQUAL(three.plan.skipped.Total(), three.plan.skipped.size);

    // The combine plan's own rule for a CoinJoin-amount kernel, given one directly: it wins
    // alone, nothing taken with it, nothing scanned or counted. (The staking classifier no
    // longer offers a denomination as a kernel; a collateral amount where the floor is zero
    // still reaches this path.)
    BOOST_REQUIRE(coinjoin.count(coinjoin_kernel));
    BOOST_REQUIRE(coinjoin.count(dfcn_scale_kernel));
    Consensus::Params zero_floor = Params().GetConsensus();
    BOOST_REQUIRE_EQUAL(zero_floor.stakeValueRange[0], CAmount{0});
    CStakeWallet regtest_staker(wallet, zero_floor);
    for (const auto& [kernel_outpoint, kernel_value, name] : {std::make_tuple(coinjoin_kernel, coinjoin_kernel_value, "10.0001"),
                                                               std::make_tuple(dfcn_scale_kernel, dfcn_scale_kernel_value, "100.001")}) {
        for (const bool wallet_scope : {true, false}) {
            wallet->m_stake_combine_wallet = wallet_scope;
            const std::string context = strprintf("CoinJoin kernel %s DFCN, scope %s", name, wallet_scope ? "wallet" : "key");
            const auto alone = regtest_staker.PlanCombine(*wallet, kernel_outpoint, held.GetPubKey(), kernel_value,
                                                          GetProofOfStakeReward(), MIN_STAKE_TARGET, /*max_extra=*/19, MAX_MONEY, MAX_MONEY);
            BOOST_CHECK_MESSAGE(alone.refs.empty(), context);
            BOOST_CHECK_MESSAGE(alone.plan.extra_inputs.empty(), context);
            BOOST_CHECK_MESSAGE(!alone.plan.output_values.empty(), context);
            BOOST_CHECK_MESSAGE(alone.plan.skipped.Total() == 0, context);
        }
    }
}

BOOST_FIXTURE_TEST_CASE(combineoutputs_never_takes_a_coinjoin_amount, CoinJoinDecoySetup)
{
    // Unit tests ignore the request URI (URL_DECODE is null), so the call
    // goes to the one loaded wallet, which must be this one.
    BOOST_REQUIRE_EQUAL(GetWallets().size(), 1u);
    const CRPCCommand* combine{nullptr};
    for (const CRPCCommand& command : GetWalletRPCCommands()) {
        if (command.name == "combineoutputs") combine = &command;
    }
    BOOST_REQUIRE(combine);
    // A dry run with every default: on regtest max_amount is the smaller
    // masternode collateral (1000), which is also its highest value. It leaves
    // out the kernel and the outputs at 1000.01 DFCN and a satoshi either side; the
    // 100.001 DFCN coins are left out by the amount rule alone, a satoshi either side is taken.
    const CAmount max_amount{1000 * COIN};
    BOOST_REQUIRE_EQUAL(std::min(Params().GetConsensus().regularMnCollateral, Params().GetConsensus().evoMnCollateral), max_amount);
    JSONRPCRequest request;
    request.params.setArray();
    UniValue result;
    BOOST_REQUIRE(combine->actor(request, result, /*last_handler=*/true));
    int64_t expected{0};
    CAmount expected_amount{0};
    bool dfcn_scale_controls{false};
    for (const auto& [outpoint, value] : control_value) {
        if (value >= max_amount) continue;
        ++expected;
        expected_amount += value;
        dfcn_scale_controls |= value == CoinJoin::DenominationToAmount(1 << 5) + 1;
    }
    BOOST_REQUIRE(dfcn_scale_controls);
    BOOST_CHECK(find_value(result, "dry_run").get_bool());
    BOOST_CHECK_EQUAL(find_value(result, "candidates").get_int64(), expected);
    BOOST_CHECK_EQUAL(AmountFromValue(find_value(result, "candidate_amount")), expected_amount);
    // Which coins, not only how many: swapping the two 100.001 DFCN coins for their two
    // neighbours would keep the count and the sum. In [D - 1, D) only D - 1 is a candidate,
    // in [D, D + 2) only D + 1.
    const CAmount d{CoinJoin::DenominationToAmount(1 << 5)};
    for (const auto& [low, high, only] : {std::make_tuple(d - 1, d, d - 1), std::make_tuple(d, d + 2, d + 1)}) {
        JSONRPCRequest narrow;
        narrow.params.setArray();
        narrow.params.push_back(true);                   // dry_run
        narrow.params.push_back(ValueFromAmount(high)); // max_amount, exclusive
        narrow.params.push_back(ValueFromAmount(low));  // min_amount
        UniValue narrowed;
        BOOST_REQUIRE(combine->actor(narrow, narrowed, /*last_handler=*/true));
        BOOST_CHECK_EQUAL(find_value(narrowed, "candidates").get_int64(), 1);
        BOOST_CHECK_EQUAL(AmountFromValue(find_value(narrowed, "candidate_amount")), only);
    }
    const UniValue& batches = find_value(result, "batches");
    BOOST_REQUIRE_EQUAL(batches.size(), 1u);
    BOOST_CHECK_EQUAL(find_value(batches[0], "inputs").get_int64(), expected);
    // Built as well: the RPC refuses a transaction with any other inputs.
    BOOST_CHECK(find_value(batches[0], "error").isNull());
}

static CTransactionRef CleanupTx(uint32_t id, bool coinstake = true)
{
    CMutableTransaction tx;
    tx.nLockTime = id;
    tx.vin.emplace_back(COutPoint(uint256S("ab"), id));
    if (coinstake) {
        tx.vout.emplace_back();
        tx.vout.back().SetEmpty();
    }
    tx.vout.emplace_back(COIN, CScript() << OP_TRUE);
    return MakeTransactionRef(tx);
}

BOOST_AUTO_TEST_CASE(orphan_cleanup_tracks_updates_and_descendants)
{
    LOCK(m_wallet.cs_wallet);
    const uint256 block_hash = m_node.chainman->ActiveChain().Tip()->GetBlockHash();
    m_wallet.SetLastBlockProcessed(10, block_hash);
    // Finish the initial scan before adding anything: subsequent calls must
    // discover new/updated coinstakes through the wallet's normal entry points.
    m_wallet.AbandonOrphanedCoinstakes();
    const auto regular = CleanupTx(1, false);
    const auto confirmed = CleanupTx(2);
    const auto orphan = CleanupTx(3);
    const CWalletTx::Confirmation confirmation{CWalletTx::CONFIRMED, 5, block_hash, 0};
    BOOST_REQUIRE(m_wallet.AddToWallet(regular, {}));
    BOOST_REQUIRE(m_wallet.AddToWallet(confirmed, confirmation));
    BOOST_REQUIRE(m_wallet.AddToWallet(orphan, {}));
    CMutableTransaction child;
    child.vin.emplace_back(COutPoint(orphan->GetHash(), 1));
    child.vout.emplace_back(COIN - 1, CScript() << OP_TRUE);
    const auto descendant = MakeTransactionRef(child);
    BOOST_REQUIRE(m_wallet.AddToWallet(descendant, {}));

    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(!m_wallet.GetWalletTx(regular->GetHash())->isAbandoned());
    BOOST_CHECK(!m_wallet.GetWalletTx(confirmed->GetHash())->isAbandoned());
    BOOST_CHECK(m_wallet.GetWalletTx(orphan->GetHash())->isAbandoned());
    BOOST_CHECK(m_wallet.GetWalletTx(descendant->GetHash())->isAbandoned());

    // Disconnect/reconfirm/disconnect an existing entry without changing the
    // number of transactions in the wallet.
    BOOST_REQUIRE(m_wallet.AddToWallet(confirmed, {}));
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(m_wallet.GetWalletTx(confirmed->GetHash())->isAbandoned());
    BOOST_REQUIRE(m_wallet.AddToWallet(confirmed, confirmation));
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(!m_wallet.GetWalletTx(confirmed->GetHash())->isAbandoned());
    BOOST_REQUIRE(m_wallet.AddToWallet(confirmed, {}));
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(m_wallet.GetWalletTx(confirmed->GetHash())->isAbandoned());
}

BOOST_AUTO_TEST_CASE(orphan_cleanup_retries_and_loads)
{
    LOCK(m_wallet.cs_wallet);
    m_wallet.SetLastBlockProcessed(10, m_node.chainman->ActiveChain().Tip()->GetBlockHash());
    m_wallet.AbandonOrphanedCoinstakes();
    const auto pending = CleanupTx(10);
    auto* wtx = m_wallet.AddToWallet(pending, {});
    BOOST_REQUIRE(wtx);
    wtx->fInMempool = true;
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(!wtx->isAbandoned());
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(!wtx->isAbandoned());
    wtx->fInMempool = false;
    // Clearing the mempool flag does not queue a new transaction.
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(wtx->isAbandoned());

    const auto loaded = CleanupTx(11);
    BOOST_REQUIRE(m_wallet.LoadToWallet(loaded->GetHash(), [&](CWalletTx& tx, bool) {
        tx.tx = loaded;
        // The saved confirming block is absent, as after an offline reorg.
        tx.m_confirm = {CWalletTx::CONFIRMED, 1, uint256S("abcd"), 0};
        return true;
    }));
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(m_wallet.GetWalletTx(loaded->GetHash())->isAbandoned());
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(m_wallet.GetWalletTx(loaded->GetHash())->isAbandoned());
}

BOOST_AUTO_TEST_CASE(orphan_cleanup_rechecks_conflicts_after_rollback)
{
    LOCK(m_wallet.cs_wallet);
    const uint256 block_hash = m_node.chainman->ActiveChain().Tip()->GetBlockHash();
    m_wallet.SetLastBlockProcessed(10, block_hash);
    const auto conflict = CleanupTx(20);
    BOOST_REQUIRE(m_wallet.AddToWallet(conflict, {CWalletTx::CONFLICTED, 5, block_hash, 0}));
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(!m_wallet.GetWalletTx(conflict->GetHash())->isAbandoned());
    CBlock disconnected;
    disconnected.hashPrevBlock = block_hash;
    // This coinstake is not in the disconnected block, but its conflict depth
    // becomes zero. A transaction-update-only index must not miss that case.
    m_wallet.blockDisconnected(disconnected, 5);
    BOOST_CHECK_EQUAL(m_wallet.GetWalletTx(conflict->GetHash())->GetDepthInMainChain(), 0);
    m_wallet.AbandonOrphanedCoinstakes();
    BOOST_CHECK(m_wallet.GetWalletTx(conflict->GetHash())->isAbandoned());

    const auto removed = CleanupTx(21);
    BOOST_REQUIRE(m_wallet.AddToWallet(removed, {}));
    std::vector<uint256> requested{removed->GetHash()}, erased;
    BOOST_CHECK(m_wallet.ZapSelectTx(requested, erased) == DBErrors::LOAD_OK);
    BOOST_REQUIRE_EQUAL(erased.size(), 1U);
    BOOST_CHECK(!m_wallet.GetWalletTx(removed->GetHash()));
    m_wallet.AbandonOrphanedCoinstakes();
}

// Compare the RPC's shared collection with the independent entry points and
// with explicit amounts, so a shared filtering regression cannot pass both.
BOOST_FIXTURE_TEST_CASE(staking_info_preserves_selection_and_exclusions, TestChain100Setup)
{
    for (int i = 0; i < 3; ++i) CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    const CBlockIndex* tip = m_node.chainman->ActiveChain().Tip();
    const CBlockIndex* old = m_node.chainman->ActiveChain()[1];
    Consensus::Params params = Params().GetConsensus();
    params.stakeValueRange = {10 * COIN, 50 * COIN};
    params.regularMnCollateral = 20 * COIN;
    params.evoMnCollateral = 40 * COIN;
    params.stakeAgeRange = {600, 1800};
    params.nPosKernelV2ActivationHeight = tip->nHeight + 1;

    auto wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "staking-info", CreateMockWalletDatabase());
    wallet->LoadWallet();
    CKey held, watched;
    held.MakeNewKey(true);
    watched.MakeNewKey(true);
    const CScript owned = GetScriptForDestination(PKHash(held.GetPubKey()));
    const CScript watch = GetScriptForDestination(PKHash(watched.GetPubKey()));
    {
        auto* manager = wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(wallet->cs_wallet, manager->cs_KeyStore);
        BOOST_REQUIRE(manager->AddKeyPubKey(held, held.GetPubKey()));
        BOOST_REQUIRE(manager->AddWatchOnly(watch, 0));
        wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
        const auto load = [&](const CMutableTransaction& tx, const CBlockIndex* block) {
            const auto ref = MakeTransactionRef(tx);
            BOOST_REQUIRE(wallet->LoadToWallet(ref->GetHash(), [&](CWalletTx& wtx, bool) {
                wtx.tx = ref;
                wtx.m_confirm = {CWalletTx::CONFIRMED, block->nHeight, block->GetBlockHash(), 0};
                return true;
            }));
        };
        CMutableTransaction tx;
        tx.vin.emplace_back(COutPoint(uint256S("01"), 0));
        // One tx fixes the relative order of the eligible 10 and 15 outputs.
        for (CAmount amount : {5, 10, 15, 20, 35, 50, 60, 0, 13}) tx.vout.emplace_back(amount * COIN, owned);
        tx.vout.emplace_back(7 * COIN, watch);
        tx.vout.emplace_back(25 * COIN, watch);
        load(tx, old);
        wallet->LockCoin(COutPoint(tx.GetHash(), 8));

        CMutableTransaction immature;
        immature.vin.emplace_back(COutPoint(uint256S("02"), 0));
        immature.vout.emplace_back();
        immature.vout.back().SetEmpty();
        immature.vout.emplace_back(17 * COIN, owned);
        load(immature, tip);

        CMutableTransaction edge;
        edge.vin.emplace_back(COutPoint(uint256S("03"), 0));
        edge.vout.emplace_back(23 * COIN, owned);
        // Available to spend, still one block short of staking maturity.
        load(edge, m_node.chainman->ActiveChain()[tip->nHeight - COINBASE_MATURITY]);
        wallet->AutoLockMasternodeCollaterals();
    }
    CStakeWallet staker(wallet, params);
    const CAmount balance = wallet->GetBalance().m_mine_trusted;
    BOOST_REQUIRE_EQUAL(balance, 231 * COIN);
    const auto check_report = [](const StakeSkipReport& a, const StakeSkipReport& b) {
        BOOST_CHECK_EQUAL(a.immature, b.immature);
        BOOST_CHECK_EQUAL(a.bls, b.bls);
        BOOST_CHECK_EQUAL(a.below_min, b.below_min);
        BOOST_CHECK_EQUAL(a.above_max, b.above_max);
        BOOST_CHECK_EQUAL(a.collateral, b.collateral);
        BOOST_CHECK_EQUAL(a.too_young, b.too_young);
        BOOST_CHECK_EQUAL(a.too_old, b.too_old);
    };
    for (int age : {599, 600, 1800, 1801}) {
        for (int height : {params.nPosKernelV2ActivationHeight - 1, params.nPosKernelV2ActivationHeight}) {
            for (CAmount target : {CAmount{0}, COIN, 12 * COIN, 25 * COIN, balance}) {
                wallet->nReserveBalance = balance - target;
                const int64_t time = old->GetBlockTime() + age;
                const auto info = staker.GetStakingInfo(time, height);
                BOOST_CHECK_EQUAL(info.weight, staker.GetStakeWeight(time, height));
                BOOST_CHECK_EQUAL(info.spendable_outputs, staker.CountSpendableOutputs());
                check_report(info.excluded, staker.ExplainExcludedCoins(time, height));
                const bool old_age = age > 1800 && height < params.nPosKernelV2ActivationHeight;
                const bool eligible = age >= 600 && !old_age;
                const CAmount expected = !eligible || target == 0 ? 0 : target == COIN ? 10 * COIN : target <= 25 * COIN ? 25 * COIN : 110 * COIN;
                BOOST_CHECK_EQUAL(info.weight, expected);
                BOOST_CHECK_EQUAL(info.excluded.immature, 40 * COIN);
                BOOST_CHECK_EQUAL(info.excluded.below_min, 12 * COIN);
                BOOST_CHECK_EQUAL(info.excluded.above_max, 60 * COIN);
                BOOST_CHECK_EQUAL(info.excluded.collateral, 20 * COIN);
                BOOST_CHECK_EQUAL(info.excluded.bls, 0);
                BOOST_CHECK_EQUAL(info.excluded.too_young, age < 600 ? 135 * COIN : 0);
                BOOST_CHECK_EQUAL(info.excluded.too_old, old_age ? 135 * COIN : 0);
            }
        }
    }
    wallet->nReserveBalance = balance + COIN;
    BOOST_CHECK_EQUAL(staker.GetStakingInfo(old->GetBlockTime() + 600, tip->nHeight + 1).weight, 0U);
    // The zero-valued input accepted by regtest must not narrow the report.
    params.stakeValueRange = {0, MAX_MONEY};
    CStakeWallet regtest_staker(wallet, params);
    wallet->nReserveBalance = 0;
    const auto regtest = regtest_staker.GetStakingInfo(old->GetBlockTime() + 600, tip->nHeight + 1);
    BOOST_CHECK_EQUAL(regtest.weight, regtest_staker.GetStakeWeight(old->GetBlockTime() + 600, tip->nHeight + 1));
    check_report(regtest.excluded, regtest_staker.ExplainExcludedCoins(old->GetBlockTime() + 600, tip->nHeight + 1));
    CStakeWallet expired(nullptr, params);
    BOOST_CHECK_EQUAL(expired.GetStakingInfo(0, 0).weight, 0U);
    BOOST_CHECK_EQUAL(expired.GetStakingInfo(0, 0).excluded.Total(), 0);
}

/**
 * An address kept out of staking (setstakingexclusion): its outputs are never
 * offered as a kernel, carry no weight, are never combined into a stake and are
 * reported under their own name. A pay-to-pubkey output of the address's key is
 * the same address. Clearing the exclusion brings the outputs back, and the
 * stored record brings it back when the wallet loads.
 */
BOOST_FIXTURE_TEST_CASE(an_excluded_address_neither_stakes_nor_combines, TestChain100Setup)
{
    for (int i = 0; i < 3; ++i) CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    const CBlockIndex* tip = m_node.chainman->ActiveChain().Tip();
    const CBlockIndex* old = m_node.chainman->ActiveChain()[1];
    // Regtest's limits: every amount stakes, so only the exclusion decides.
    Consensus::Params params = Params().GetConsensus();
    BOOST_REQUIRE_EQUAL(params.stakeValueRange[0], CAmount{0});

    auto wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "exclusion", CreateMockWalletDatabase());
    wallet->LoadWallet();
    CKey stake_key, fee_key;
    stake_key.MakeNewKey(true);
    fee_key.MakeNewKey(true);
    const CScript stake_pkh = GetScriptForDestination(PKHash(stake_key.GetPubKey()));
    const CTxDestination fee_address = PKHash(fee_key.GetPubKey());
    const CScript fee_pkh = GetScriptForDestination(fee_address);
    const CScript fee_pk = GetScriptForRawPubKey(fee_key.GetPubKey());
    // 0 is the kernel, 1 a small output of its key, 2 and 3 the fee address as P2PKH and as P2PK; all deep and old.
    CMutableTransaction tx;
    tx.vin.emplace_back(COutPoint(uint256S("01"), 0));
    tx.vout.emplace_back(20 * COIN, stake_pkh);
    tx.vout.emplace_back(3 * COIN, stake_pkh);
    tx.vout.emplace_back(2 * COIN, fee_pkh);
    tx.vout.emplace_back(1 * COIN, fee_pk);
    const CTransactionRef ref = MakeTransactionRef(tx);
    // And one more at the fee address in the tip's block, too shallow to stake: immature unless excluded.
    CMutableTransaction shallow;
    shallow.vin.emplace_back(COutPoint(uint256S("02"), 0));
    shallow.vout.emplace_back(4 * COIN, fee_pkh);
    const CTransactionRef shallow_ref = MakeTransactionRef(shallow);
    {
        auto* manager = wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(wallet->cs_wallet, manager->cs_KeyStore);
        BOOST_REQUIRE(manager->AddKeyPubKey(stake_key, stake_key.GetPubKey()));
        BOOST_REQUIRE(manager->AddKeyPubKey(fee_key, fee_key.GetPubKey()));
        wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
        const auto load = [&](const CTransactionRef& loaded, const CBlockIndex* block) {
            BOOST_REQUIRE(wallet->LoadToWallet(loaded->GetHash(), [&](CWalletTx& wtx, bool) {
                wtx.tx = loaded;
                wtx.m_confirm = {CWalletTx::CONFIRMED, block->nHeight, block->GetBlockHash(), 0};
                return true;
            }));
        };
        load(ref, old);
        load(shallow_ref, tip);
        // Rebuilds the spendable-output index that AvailableCoins and staking walk; loading a
        // transaction does not add to it.
        wallet->AutoLockMasternodeCollaterals();
        std::vector<COutput> coins;
        wallet->AvailableCoins(coins);
        BOOST_REQUIRE_EQUAL(coins.size(), size_t{5});
        BOOST_REQUIRE(wallet->IsMine(fee_pk) & ISMINE_SPENDABLE);
    }
    wallet->m_stake_combine_wallet = true;

    CStakeWallet staker(wallet, params);
    const int64_t time = old->GetBlockTime() + params.stakeAgeRange[0];
    const int height = tip->nHeight + 1;
    const auto out = [&](uint32_t n) { return COutPoint(ref->GetHash(), n); };
    const auto selected = [&] {
        std::set<std::pair<const CWalletTx*, unsigned int>> coins;
        CAmount value = 0;
        BOOST_REQUIRE(staker.SelectCoinsForStaking(100 * COIN, time, height, coins, value));
        std::set<COutPoint> outputs;
        for (const auto& [wtx, n] : coins) outputs.insert(COutPoint(wtx->GetHash(), n));
        return outputs;
    };
    // The candidates a win of output 0 could combine, from any key of the wallet.
    const auto combined = [&] {
        LOCK(wallet->cs_wallet);
        const auto choice = staker.PlanCombine(*wallet, out(0), stake_key.GetPubKey(), 20 * COIN,
                                               COIN, MIN_STAKE_TARGET, /*max_extra=*/19, MAX_MONEY, MAX_MONEY);
        std::set<COutPoint> outputs;
        for (const auto& [wtx, n] : choice.refs) outputs.insert(COutPoint(wtx->GetHash(), n));
        return outputs;
    };

    // Without an exclusion every deep output stakes and every other one can be combined; the shallow one is immature.
    BOOST_CHECK(selected() == (std::set<COutPoint>{out(0), out(1), out(2), out(3)}));
    BOOST_CHECK_EQUAL(staker.GetStakeWeight(time, height), uint64_t(26 * COIN));
    BOOST_CHECK(combined() == (std::set<COutPoint>{out(1), out(2), out(3)}));
    StakeSkipReport report = staker.ExplainExcludedCoins(time, height);
    BOOST_CHECK_EQUAL(report.staking_exclusion, 0);
    BOOST_CHECK_EQUAL(report.immature, 4 * COIN);

    {
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(!wallet->SetStakingExcluded(CNoDestination(), true));
        BOOST_REQUIRE(wallet->SetStakingExcluded(fee_address, true));
        BOOST_CHECK(wallet->IsStakingExcluded(fee_pkh));
        BOOST_CHECK(wallet->IsStakingExcluded(fee_pk));
        BOOST_CHECK(!wallet->IsStakingExcluded(stake_pkh));
        BOOST_CHECK(wallet->GetStakingExclusions() == std::set<CTxDestination>{fee_address});
    }
    // Both forms of the address are out of selection, weight and combining. All three of its outputs are reported
    // as excluded and under no other reason, the shallow one included.
    BOOST_CHECK(selected() == (std::set<COutPoint>{out(0), out(1)}));
    BOOST_CHECK_EQUAL(staker.GetStakeWeight(time, height), uint64_t(23 * COIN));
    BOOST_CHECK(combined() == std::set<COutPoint>{out(1)});
    report = staker.ExplainExcludedCoins(time, height);
    BOOST_CHECK_EQUAL(report.staking_exclusion, 7 * COIN);
    BOOST_CHECK_EQUAL(report.immature, 0);
    BOOST_CHECK_EQUAL(report.Total(), 7 * COIN);
    BOOST_CHECK_EQUAL(PermanentlyExcluded(report), 0);
    const StakeWalletInfo info = staker.GetStakingInfo(time, height);
    BOOST_CHECK_EQUAL(info.weight, uint64_t(23 * COIN));
    BOOST_CHECK_EQUAL(info.excluded.staking_exclusion, 7 * COIN);
    // Still the wallet's to spend.
    BOOST_CHECK_EQUAL(wallet->GetAvailableBalance(), 30 * COIN);

    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->SetStakingExcluded(fee_address, false));
        BOOST_CHECK(!wallet->IsStakingExcluded(fee_pk));
        BOOST_CHECK(wallet->GetStakingExclusions().empty());
    }
    BOOST_CHECK(selected() == (std::set<COutPoint>{out(0), out(1), out(2), out(3)}));
    BOOST_CHECK_EQUAL(staker.GetStakeWeight(time, height), uint64_t(26 * COIN));
    BOOST_CHECK_EQUAL(staker.ExplainExcludedCoins(time, height).staking_exclusion, 0);

    // The record a wallet loads from its database is the exclusion itself.
    {
        LOCK(wallet->cs_wallet);
        wallet->LoadDestData(fee_address, DESTDATA_STAKING_EXCLUDED, "1");
        BOOST_CHECK(wallet->IsStakingExcluded(fee_pk));
    }
    BOOST_CHECK(selected() == (std::set<COutPoint>{out(0), out(1)}));
}

namespace {
/**
 * The node's chain, with the block lookup the excluded-coin scan makes for
 * every coin turned into a probe of cs_wallet.
 *
 * The probe runs on a second thread, because on the recursive cs_wallet a try
 * from the scanning thread itself succeeds whether or not that thread holds the
 * lock. From any other thread the try fails exactly when the scanning thread
 * holds it. The thread is spawned and joined inside the lookup, so the probe
 * happens at a known point of the scan and nothing is left to scheduling.
 */
class ProbingChain final : public ForwardingChain
{
public:
    using ForwardingChain::ForwardingChain;

    //! Probe cs_wallet of `wallet` at every block lookup until Disarm().
    void Arm(CWallet& wallet) { m_wallet = &wallet; }
    void Disarm() { m_wallet = nullptr; }

    //! Lookups made while armed, and how many of them found cs_wallet free.
    int probes{0};
    int lock_free{0};

    bool findBlock(const uint256& hash, const interfaces::FoundBlock& block) override
    {
        if (m_wallet) {
            bool taken = false;
            std::thread([&] {
                TRY_LOCK(m_wallet->cs_wallet, lock);
                taken = static_cast<bool>(lock);
            }).join();
            ++probes;
            if (taken) ++lock_free;
        }
        return m_inner.findBlock(hash, block);
    }

private:
    CWallet* m_wallet{nullptr};
};
} // namespace

/**
 * The excluded-coin report holds cs_wallet for its whole scan.
 *
 * COutput carries raw pointers into mapWallet, and the wallet erases entries
 * under cs_wallet whenever removeprunedfunds or zapwallettxes asks it to. The
 * minter's hourly scan is the one caller that brings no lock of its own, and
 * the report used to take the lock only around AvailableCoins and each depth
 * lookup, so between two coins the pointers it was about to read were held by
 * nothing.
 *
 * A dangling pointer is not something a unit test can observe reliably; the
 * lock discipline that keeps the pointers alive is. The scan looks up the block
 * of every coin through the chain interface, from the stretch that used to run
 * without the lock, and a probing chain checks there, from a second thread,
 * whether cs_wallet is held. One probe per coin, at a fixed point of the scan:
 * the old code is seen with the lock free at every coin, the new code never.
 */
BOOST_FIXTURE_TEST_CASE(the_excluded_coin_report_holds_the_wallet_lock_for_its_whole_scan, TestChain100Setup)
{
    const CBlockIndex* tip = m_node.chainman->ActiveChain().Tip();
    Consensus::Params params = Params().GetConsensus();
    params.stakeValueRange = {10 * COIN, 50 * COIN};
    params.regularMnCollateral = 30 * COIN;
    params.evoMnCollateral = 40 * COIN;
    params.stakeAgeRange = {600, 1800};
    params.nPosKernelV2ActivationHeight = tip->nHeight + 1;
    constexpr int TXS = 4;
    constexpr int OUTPUTS = 10;
    constexpr CAmount VALUE = 20 * COIN;
    constexpr CAmount TOTAL = TXS * OUTPUTS * VALUE;

    ProbingChain chain(*m_node.chain);
    auto wallet = std::make_shared<CWallet>(&chain, m_node.coinjoin_loader.get(), "excluded-scan", CreateMockWalletDatabase());
    wallet->LoadWallet();
    CKey held;
    held.MakeNewKey(true);
    const CScript owned = GetScriptForDestination(PKHash(held.GetPubKey()));
    {
        auto* manager = wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(wallet->cs_wallet, manager->cs_KeyStore);
        BOOST_REQUIRE(manager->AddKeyPubKey(held, held.GetPubKey()));
        wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
        for (int n = 0; n < TXS; ++n) {
            CMutableTransaction tx;
            tx.vin.emplace_back(COutPoint(uint256S(strprintf("%x", n + 1)), 0));
            for (int i = 0; i < OUTPUTS; ++i) tx.vout.emplace_back(VALUE, owned);
            const auto ref = MakeTransactionRef(tx);
            // Confirmed in the tip block: one block deep, which the staking
            // rules call immature, while the amount, script and age are all
            // chosen so that nothing else would exclude the coin.
            BOOST_REQUIRE(wallet->LoadToWallet(ref->GetHash(), [&](CWalletTx& wtx, bool) {
                wtx.tx = ref;
                wtx.m_confirm = {CWalletTx::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 0};
                return true;
            }));
        }
        // Rebuilds the spendable-output index that AvailableCoins walks; loading
        // a transaction does not add to it.
        wallet->AutoLockMasternodeCollaterals();
        std::vector<COutput> coins;
        wallet->AvailableCoins(coins);
        BOOST_REQUIRE_EQUAL(coins.size(), static_cast<size_t>(TXS * OUTPUTS));
    }
    CStakeWallet staker(wallet, params);
    const int64_t time = tip->GetBlockTime() + 1000;
    const int height = tip->nHeight + 1;

    // The minter's call: no lock of its own.
    chain.Arm(*wallet);
    const StakeSkipReport report = staker.ExplainExcludedCoins(time, height);
    chain.Disarm();
    // The scan looked up the block of every coin, and held cs_wallet each time.
    BOOST_CHECK_EQUAL(chain.probes, TXS * OUTPUTS);
    BOOST_CHECK_EQUAL(chain.lock_free, 0);
    BOOST_CHECK_EQUAL(report.immature, TOTAL);
    BOOST_CHECK_EQUAL(report.Total(), TOTAL);

    // getstakinginfo's call brings its own lock, which the scan nests under.
    chain.Arm(*wallet);
    const StakeWalletInfo info = staker.GetStakingInfo(time, height);
    chain.Disarm();
    BOOST_CHECK(chain.probes >= 2 * TXS * OUTPUTS);
    BOOST_CHECK_EQUAL(chain.lock_free, 0);
    BOOST_CHECK_EQUAL(info.excluded.immature, TOTAL);
}

BOOST_AUTO_TEST_CASE(the_coinstake_size_bounds_hold_for_an_uncompressed_key)
{
    // The kernel's key can be uncompressed, and every piece of a split pays to
    // the kernel's own script. A bound that assumed a compressed key let a
    // nearly full block take more combined inputs than fit, and the stake
    // attempt was then lost at the final size check.
    CKey key;
    key.MakeNewKey(/*fCompressed=*/false);
    const CPubKey pubkey = key.GetPubKey();
    BOOST_REQUIRE(!pubkey.IsCompressed());
    const CScript pay_to_pubkey = CScript() << ToByteVector(pubkey) << OP_CHECKSIG;
    // The largest DER signature with its hash type, then the key: a spend of a
    // pay-to-pubkey-hash output, the larger of the two input forms.
    const CScript script_sig = CScript() << std::vector<unsigned char>(73, 0x30) << ToByteVector(pubkey);

    for (const size_t inputs : {size_t{1}, size_t{2}, MAX_STAKE_COMBINE_INPUTS}) {
        CMutableTransaction tx;
        for (size_t i = 0; i < inputs; ++i) {
            tx.vin.emplace_back(COutPoint(uint256S(strprintf("%064x", i + 1)), 1), script_sig);
        }
        tx.vout.emplace_back(0, CScript()); // the coinstake's empty first output
        for (size_t k = 0; k < MAX_STAKE_SPLIT_OUTPUTS + 2; ++k) {
            tx.vout.emplace_back(10000 * COIN, pay_to_pubkey);
        }
        const size_t actual = ::GetSerializeSize(CTransaction(tx), PROTOCOL_VERSION);
        const size_t bound = COINSTAKE_FIXED_BYTES + inputs * COINSTAKE_INPUT_BYTES +
                             (MAX_STAKE_SPLIT_OUTPUTS + 3) * COINSTAKE_OUTPUT_BYTES;
        BOOST_CHECK_MESSAGE(actual <= bound, strprintf("%u inputs: %u bytes, bound %u", inputs, actual, bound));
    }
}

BOOST_AUTO_TEST_CASE(a_combine_batch_is_never_sent_under_the_stakeable_floor)
{
    // combineoutputs with an output size takes the fee out of the pieces. One
    // piece fewer mends a piece the fee took under the floor; a single piece
    // under it cannot be mended, and the batch fails rather than send an output
    // that cannot stake. Regtest's floor is zero, so the functional test cannot
    // reach this: the rule is pinned here.
    BOOST_CHECK(NextCombinePieceStep(false, false, 3) == CombinePieceStep::Done);
    BOOST_CHECK(NextCombinePieceStep(true, false, 3) == CombinePieceStep::Fewer);
    BOOST_CHECK(NextCombinePieceStep(true, false, 2) == CombinePieceStep::Fewer);
    BOOST_CHECK(NextCombinePieceStep(true, false, 1) == CombinePieceStep::Fail);
    BOOST_CHECK(NextCombinePieceStep(false, true, 1) == CombinePieceStep::More);
    BOOST_CHECK(NextCombinePieceStep(false, true, 4) == CombinePieceStep::More);

}


BOOST_AUTO_TEST_CASE(unsplit_stake_credit_must_remain_stakeable)
{
    auto params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);
    for (CAmount collateral : {params.regularMnCollateral, params.evoMnCollateral}) {
        for (CAmount offset : {CAmount{-1}, CAmount{0}, CAmount{1}}) {
            const CAmount credit = collateral + offset;
            const auto outputs = staker.SplitStakeCredit(credit, collateral);
            BOOST_REQUIRE(!outputs.empty());
            CAmount total{0};
            for (CAmount value : outputs) {
                BOOST_CHECK(Stakeable(params, value));
                total += value;
            }
            BOOST_CHECK_EQUAL(total, credit);
            BOOST_CHECK_EQUAL(outputs.size(), offset == 0 ? 2U : 1U);
        }
    }
    BOOST_CHECK(staker.SplitStakeCredit(params.stakeValueRange[0] - 1, 20000 * COIN).empty());
    const auto upper = staker.SplitStakeCredit(params.stakeValueRange[1] + 500 * COIN, params.stakeValueRange[1] / 2);
    BOOST_REQUIRE(!upper.empty());
    for (CAmount value : upper) BOOST_CHECK(Stakeable(params, value));
}


BOOST_AUTO_TEST_CASE(abandon_restores_the_spendable_input_index)
{
    auto* manager = m_wallet.GetOrCreateLegacyScriptPubKeyMan();
    LOCK2(m_wallet.cs_wallet, manager->cs_KeyStore);
    CKey key;
    key.MakeNewKey(true);
    BOOST_REQUIRE(manager->AddKeyPubKey(key, key.GetPubKey()));
    const CScript script = GetScriptForDestination(PKHash(key.GetPubKey()));
    CMutableTransaction parent;
    parent.vin.emplace_back(COutPoint(uint256S("abcd"), 0));
    parent.vout.emplace_back(10 * COIN, script);
    parent.vout.emplace_back(20 * COIN, script);
    const auto parent_ref = MakeTransactionRef(parent);
    const uint256 block_hash = m_node.chainman->ActiveChain().Tip()->GetBlockHash();
    m_wallet.SetLastBlockProcessed(10, block_hash);
    const CWalletTx::Confirmation confirmation{CWalletTx::CONFIRMED, 5, block_hash, 0};
    const auto* parent_wtx = m_wallet.AddToWallet(parent_ref, confirmation);
    BOOST_REQUIRE(parent_wtx);
    const auto available_parent_outputs = [&] {
        std::vector<COutput> coins;
        m_wallet.AvailableCoins(coins);
        return std::count_if(coins.begin(), coins.end(), [&](const COutput& coin) { return coin.tx == parent_wtx; });
    };
    BOOST_CHECK_EQUAL(available_parent_outputs(), 2U);

    CMutableTransaction combined;
    combined.vin.emplace_back(COutPoint(parent.GetHash(), 0));
    combined.vin.emplace_back(COutPoint(parent.GetHash(), 1));
    combined.vout.emplace_back(30 * COIN - 1000, script);
    const auto child = MakeTransactionRef(combined);
    BOOST_REQUIRE(m_wallet.AddToWallet(child, {}));
    BOOST_CHECK_EQUAL(available_parent_outputs(), 0U);
    BOOST_REQUIRE(m_wallet.AbandonTransaction(child->GetHash()));
    BOOST_CHECK(!m_wallet.IsSpent(parent.GetHash(), 0));
    BOOST_CHECK(!m_wallet.IsSpent(parent.GetHash(), 1));
    BOOST_CHECK_EQUAL(available_parent_outputs(), 2U);
}


BOOST_AUTO_TEST_CASE(continuous_consolidation_plans_inputs_and_outputs_together)
{
    auto params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);
    const CAmount base = 250000 * COIN;
    auto plan = staker.PlanCoinstake(200000 * COIN, 500 * COIN,
                                    {50000 * COIN, 100000 * COIN, 150000 * COIN}, base, 19, MAX_MONEY, MAX_MONEY);
    // The additional eligible-value budget is one base target, so take the
    // two smallest pieces, not all three. Principal and reward are conserved.
    BOOST_CHECK_EQUAL(plan.extra_inputs.size(), 2u);
    BOOST_REQUIRE_EQUAL(plan.output_values.size(), 1u);
    BOOST_CHECK_EQUAL(plan.output_values[0], 350500 * COIN);
    BOOST_CHECK_EQUAL(plan.UtxoDelta(), -2);
    const auto next = staker.PlanCoinstake(plan.output_values[0], 500 * COIN, {}, base, 19, MAX_MONEY, MAX_MONEY);
    BOOST_REQUIRE_EQUAL(next.output_values.size(), 1u);
    BOOST_CHECK_EQUAL(next.output_values[0], 351000 * COIN);

    // Pieces at the OLD target can now combine. Neither is below that target.
    plan = staker.PlanCoinstake(base, 500 * COIN, {base}, base, 19, MAX_MONEY, MAX_MONEY);
    BOOST_CHECK_EQUAL(plan.UtxoDelta(), -1);
    BOOST_CHECK_EQUAL(plan.extra_inputs.size(), 1u);
    // Two just-split pieces cannot be combined only to split them again.
    plan = staker.PlanCoinstake(400000 * COIN, 500 * COIN, {400000 * COIN}, base, 19, MAX_MONEY, MAX_MONEY);
    BOOST_CHECK(plan.extra_inputs.empty());
    BOOST_CHECK_EQUAL(plan.output_values.size(), 1u);

    // Dust can be reclaimed even while the additional eligible-value budget
    // is exhausted. Reward + principal, never a synthetic fee or bonus.
    plan = staker.PlanCoinstake(base, 500 * COIN, {2900 * COIN, base}, base, 19, MAX_MONEY, 0);
    BOOST_REQUIRE_EQUAL(plan.extra_inputs.size(), 1u);
    BOOST_CHECK_EQUAL(plan.extra_inputs[0], 0u);
    BOOST_CHECK_EQUAL(plan.output_values[0], 253400 * COIN);
    BOOST_CHECK_EQUAL(plan.extra_resting_value, 0);

    const std::vector<CAmount> dust(100, COIN);
    plan = staker.PlanCoinstake(base, 500 * COIN, dust, base, 100, MAX_MONEY, 0);
    BOOST_CHECK_EQUAL(plan.extra_inputs.size(), MAX_STAKE_COMBINE_INPUTS - 1);
    plan = staker.PlanCoinstake(base, 500 * COIN, dust, base, 0, MAX_MONEY, MAX_MONEY);
    BOOST_CHECK(plan.extra_inputs.empty());
    plan = staker.PlanCoinstake(base, 500 * COIN, dust, base, 19, 2 * COIN, MAX_MONEY);
    BOOST_CHECK_EQUAL(plan.extra_inputs.size(), 2u);

    plan = staker.PlanCoinstake(base, 500 * COIN,
        {0, -1, params.regularMnCollateral, params.evoMnCollateral, MAX_MONEY}, base, 19, MAX_MONEY, MAX_MONEY);
    BOOST_CHECK(plan.extra_inputs.empty());
    BOOST_CHECK(staker.PlanCoinstake(MAX_MONEY, COIN, {}, base, 0, 0, 0).output_values.empty());
    BOOST_CHECK(staker.PlanCoinstake(base, -1, {}, base, 0, 0, 0).output_values.empty());
}

BOOST_AUTO_TEST_CASE(continuous_consolidation_counts_why_it_left_candidates_out)
{
    auto params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);
    const CAmount base = 250000 * COIN;
    const auto check = [](const CoinstakePlan& plan, size_t taken, size_t budget, size_t size, size_t split) {
        BOOST_CHECK_EQUAL(plan.extra_inputs.size(), taken);
        BOOST_CHECK_EQUAL(plan.skipped.budget, budget);
        BOOST_CHECK_EQUAL(plan.skipped.size, size);
        BOOST_CHECK_EQUAL(plan.skipped.split, split);
        // Signing is checked by the caller, which owns the wallet.
        BOOST_CHECK_EQUAL(plan.skipped.signature, 0u);
    };

    // One base target may rest per win: the third piece is over that budget.
    check(staker.PlanCoinstake(200000 * COIN, 500 * COIN, {50000 * COIN, 100000 * COIN, 150000 * COIN},
                               base, 19, MAX_MONEY, MAX_MONEY), 2, 1, 0, 0);
    // A coinstake takes at most 19 more inputs, and none if there is no room.
    const std::vector<CAmount> dust(100, COIN);
    check(staker.PlanCoinstake(base, 500 * COIN, dust, base, 100, MAX_MONEY, 0), 19, 0, 81, 0);
    check(staker.PlanCoinstake(base, 500 * COIN, dust, base, 0, MAX_MONEY, MAX_MONEY), 0, 0, 100, 0);
    // What may still be spent: two coins, so two of the hundred.
    check(staker.PlanCoinstake(base, 500 * COIN, dust, base, 19, 2 * COIN, MAX_MONEY), 2, 98, 0, 0);
    check(staker.PlanCoinstake(base, 500 * COIN, dust, base, 19, 0, MAX_MONEY), 0, 100, 0, 0);
    // Taking it would push the credit over the split boundary (three base
    // targets) and leave as many outputs as it removes.
    check(staker.PlanCoinstake(749000 * COIN, 500 * COIN, {5000 * COIN}, base, 19, MAX_MONEY, MAX_MONEY), 0, 0, 0, 1);
    // Amounts no stake can take are not candidates at all.
    const auto none = staker.PlanCoinstake(base, 500 * COIN,
        {0, -1, params.regularMnCollateral, params.evoMnCollateral, MAX_MONEY}, base, 19, MAX_MONEY, MAX_MONEY);
    BOOST_CHECK_EQUAL(none.skipped.Total(), 0u);
    // Every candidate is either taken or counted, once.
    for (const CAmount allowance : {CAmount{0}, 3 * COIN, MAX_MONEY}) {
        for (const size_t room : {size_t{0}, size_t{5}, size_t{100}}) {
            const auto plan = staker.PlanCoinstake(base, 500 * COIN, dust, base, room, allowance, MAX_MONEY);
            BOOST_CHECK_EQUAL(plan.extra_inputs.size() + plan.skipped.Total(), dust.size());
        }
    }
}

BOOST_AUTO_TEST_CASE(continuous_consolidation_preserves_amounts_and_stakeability)
{
    auto params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);
    for (const CAmount base : {20000 * COIN, 250000 * COIN, 1000000 * COIN, 6250000 * COIN}) {
        for (CAmount kernel = 10000 * COIN; kernel <= params.stakeValueRange[1]; kernel += 137113 * COIN) {
            const std::vector<CAmount> candidates{COIN, 2900 * COIN, 10000 * COIN, base, params.regularMnCollateral};
            const auto plan = staker.PlanCoinstake(kernel, 500 * COIN, candidates, base, 19, MAX_MONEY, MAX_MONEY);
            BOOST_REQUIRE(!plan.output_values.empty());
            CAmount expected = kernel + 500 * COIN;
            for (const size_t i : plan.extra_inputs) expected += candidates[i];
            CAmount actual = 0;
            for (const CAmount out : plan.output_values) {
                BOOST_CHECK(Stakeable(params, out));
                actual += out;
            }
            BOOST_CHECK_EQUAL(actual, expected);
            BOOST_CHECK(plan.output_values.size() <= MAX_STAKE_SPLIT_OUTPUTS + 2);
            if (!plan.extra_inputs.empty()) BOOST_CHECK(plan.UtxoDelta() < 0);
        }
    }
}

BOOST_AUTO_TEST_CASE(continuous_consolidation_rest_budget_is_wallet_local)
{
    BOOST_CHECK_EQUAL(CStakeWallet::CombineRestAllowance(10000000 * COIN, 0, 100000 * COIN), 400000 * COIN);
    BOOST_CHECK_EQUAL(CStakeWallet::CombineRestAllowance(9600000 * COIN, 400000 * COIN, 100000 * COIN), 0);
    BOOST_CHECK_EQUAL(CStakeWallet::CombineRestAllowance(100000 * COIN, 0, 100000 * COIN), 0);
    BOOST_CHECK_EQUAL(CStakeWallet::CombineRestAllowance(std::numeric_limits<CAmount>::max(), COIN, COIN), 0);
    BOOST_CHECK_EQUAL(CStakeWallet::CombineRestAllowance(-1, 0, 0), 0);
}

BOOST_AUTO_TEST_CASE(continuous_consolidation_reduces_fragmentation_over_repeated_wins)
{
    auto params = MainnetLikeLimits();
    CStakeWallet staker(nullptr, params);
    const CAmount base = 250000 * COIN;
    std::vector<CAmount> coins(80, base);
    const CAmount starting = 80 * base;
    CAmount rewards = 0;
    // Deterministic mature snapshots isolate the policy from kernel luck;
    // functional tests separately exercise actual maturity and block acceptance.
    for (size_t win = 0; win < 100; ++win) {
        const CAmount kernel = coins.front();
        coins.erase(coins.begin());
        const auto plan = staker.PlanCoinstake(kernel, 500 * COIN, coins, base, 19, MAX_MONEY, MAX_MONEY);
        auto used = plan.extra_inputs;
        std::sort(used.rbegin(), used.rend());
        for (const size_t i : used) coins.erase(coins.begin() + i);
        coins.insert(coins.end(), plan.output_values.begin(), plan.output_values.end());
        rewards += 500 * COIN;
    }
    BOOST_CHECK(coins.size() < 80);
    CAmount total = 0;
    for (const CAmount value : coins) { total += value; BOOST_CHECK(Stakeable(params, value)); }
    BOOST_CHECK_EQUAL(total, starting + rewards);
}

namespace {
//! A wallet of one key holding a mature 10 000.1 DFCN coin and a mature coin one satoshi larger, nothing else.
struct CoinJoinAmountStakeSetup : public TestChain100Setup {
    const CAmount top{CoinJoin::DenominationToAmount(1 << 7)};
    std::shared_ptr<CWallet> wallet;
    int64_t funding_time{0}; //!< the time of the block holding both coins, from which their age counts

    CoinJoinAmountStakeSetup()
    {
        CKey key;
        key.MakeNewKey(true);
        const CScript script = GetScriptForDestination(PKHash(key.GetPubKey()));
        std::vector<CMutableTransaction> funding;
        for (int i = 0; i < 2; ++i) {
            CMutableTransaction tx;
            tx.vin.emplace_back(COutPoint(m_coinbase_txns[i]->GetHash(), 0));
            tx.vout.emplace_back(top + i, script);
            BOOST_REQUIRE(m_coinbase_txns[i]->vout[0].nValue >= CTransaction(tx).GetValueOut());
            FillableSigningProvider keystore;
            keystore.AddKey(coinbaseKey);
            BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[i], tx, 0, SIGHASH_ALL));
            funding.push_back(tx);
        }
        const CBlock block = CreateAndProcessBlock(funding, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
        funding_time = block.GetBlockTime();
        for (int i = 0; i < COINBASE_MATURITY + 5; ++i) {
            CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
        }
        wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
        {
            LOCK(wallet->cs_wallet);
            wallet->SetLastBlockProcessed(m_node.chainman->ActiveChain().Height(), m_node.chainman->ActiveChain().Tip()->GetBlockHash());
        }
        wallet->LoadWallet();
        {
            auto* spk_man = wallet->GetOrCreateLegacyScriptPubKeyMan();
            LOCK2(wallet->cs_wallet, spk_man->cs_KeyStore);
            BOOST_REQUIRE(spk_man->AddKeyPubKey(key, key.GetPubKey()));
        }
        {
            WalletRescanReserver reserver(*wallet);
            reserver.reserve();
            const CWallet::ScanResult result = wallet->ScanForWalletTransactions(
                m_node.chainman->ActiveChain().Genesis()->GetBlockHash(), /*start_height=*/0, /*max_height=*/{}, reserver, /*fUpdate=*/true);
            BOOST_REQUIRE_EQUAL(result.status, CWallet::ScanResult::SUCCESS);
        }
        BOOST_REQUIRE(AddWallet(wallet));
    }
    ~CoinJoinAmountStakeSetup() { RemoveWallet(wallet, std::nullopt); }
};
} // namespace

/**
 * CJ4-B (design note § 9.5): under mainnet-like limits a mature 10 000.1 DFCN coin has no weight and is reported once,
 * under coinjoin, in the total and as permanently excluded; the coin one satoshi larger stakes from exactly the minimum
 * age, counted from the block holding both, and a second earlier it is too young. The minter and getstakinginfo read
 * both from GetStakingInfo.
 */
BOOST_FIXTURE_TEST_CASE(a_coinjoin_amount_has_no_weight, CoinJoinAmountStakeSetup)
{
    Consensus::Params params = MainnetLikeLimits();
    const CStakeWallet staker(wallet, params);
    const int height{params.nPosKernelV2ActivationHeight};
    const StakeWalletInfo at_age = staker.GetStakingInfo(funding_time + params.stakeAgeRange[0], height);
    BOOST_CHECK_MESSAGE(at_age.weight == static_cast<uint64_t>(top + 1), "only the coin a satoshi off the CoinJoin amount weighs");
    BOOST_CHECK_EQUAL(at_age.excluded.coinjoin, top);
    BOOST_CHECK_EQUAL(at_age.excluded.Total(), top);
    BOOST_CHECK_EQUAL(PermanentlyExcluded(at_age.excluded), top);
    // The minter's hourly warning asks ExplainExcludedCoins on its own: the same answer.
    const StakeSkipReport own = staker.ExplainExcludedCoins(funding_time + params.stakeAgeRange[0], height);
    BOOST_CHECK_EQUAL(own.coinjoin, top);
    BOOST_CHECK_EQUAL(PermanentlyExcluded(own), top);
    // A second before the minimum age the other coin is too young; the CoinJoin amount is still counted once, as such.
    const StakeWalletInfo young = staker.GetStakingInfo(funding_time + params.stakeAgeRange[0] - 1, height);
    BOOST_CHECK_EQUAL(young.weight, uint64_t{0});
    BOOST_CHECK_EQUAL(young.excluded.too_young, top + 1);
    BOOST_CHECK_EQUAL(young.excluded.coinjoin, top);
}

BOOST_AUTO_TEST_SUITE_END()
