// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

//! The v23 activation bundle: one number, nine gates and the Sentinel start, two networks.
//!
//! Three things are pinned here. That mainnet is scheduled at the release
//! height while testnet stays dormant, both with the Q60 profile registered,
//! so that moving the height is a number and not code. That applying a height
//! sets every gate in the bundle and nothing outside it. And that a partial
//! edit -- some heights set, some not, or a height with no profile -- is
//! refused at startup on the two networks that release together, and only
//! there.
//!
//! The Sentinel layer rides the same number: it starts observing a fixed
//! offset after H, and its enforcing half gets NO height from v23 -- that is a
//! later release's decision (owner, 2026-09-20) -- so a value for it on the
//! release networks is refused exactly as M-02's is.

#include <chain.h>
#include <chainparams.h>
#include <chainparamsbase.h>
#include <coinjoin/common.h>
#include <consensus/params.h>
#include <llmq/options.h>
#include <llmq/params.h>
#include <util/string.h>
#include <util/system.h>
#include <validation.h>

#include <test/util/setup_common.h>

#include <boost/test/unit_test.hpp>

#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

BOOST_FIXTURE_TEST_SUITE(chainparams_v23_bundle_tests, BasicTestingSetup)

namespace {

constexpr int UNSET = std::numeric_limits<int>::max();
constexpr int Q60_DKG_INTERVAL = 24; // llmq_defcon, Consensus::available_llmqs
constexpr int DSL_OFFSET = 24 * 24;   // V23_DSL_ACTIVATION_OFFSET, chainparams.cpp: one day of Q60 intervals
//! The release height: the one place this file names it. It is V23_MAINNET_ACTIVATION_HEIGHT in
//! chainparams.cpp, and moving the release height moves both.
constexpr int RELEASE_H = 144888;

//! The nine heights the bundle owns, by name, so a failure names the field.
std::vector<std::pair<std::string, int>> BundleHeights(const Consensus::Params& c)
{
    return {
        {"nChainLocksV2ActivationHeight", c.nChainLocksV2ActivationHeight},
        {"nInstantSendV2ActivationHeight", c.nInstantSendV2ActivationHeight},
        {"nPosKernelV2ActivationHeight", c.nPosKernelV2ActivationHeight},
        {"nPosCoinbaseBoundActivationHeight", c.nPosCoinbaseBoundActivationHeight},
        {"nPosStakeModifierV2ActivationHeight", c.nPosStakeModifierV2ActivationHeight},
        {"nPosBlockTimeBoundActivationHeight", c.nPosBlockTimeBoundActivationHeight},
        {"nPosFeeBurnActivationHeight", c.nPosFeeBurnActivationHeight},
        {"nDkgBadVotesV2ActivationHeight", c.nDkgBadVotesV2ActivationHeight},
        {"nSuperblocksRetiredHeight", c.nSuperblocksRetiredHeight},
    };
}

void ExpectAllHeights(const Consensus::Params& c, int expected, const std::string& where)
{
    for (const auto& [name, height] : BundleHeights(c)) {
        BOOST_CHECK_MESSAGE(height == expected,
                            where + ": " + name + " is " + ToString(height) + ", expected " +
                                ToString(expected));
    }
}

//! Consensus parameters with the bundle unset: testnet's, because the release leaves testnet
//! dormant. Mainnet's carry the release height, and applying an unset height is a no-op, so they
//! cannot be turned back into a dormant base.
Consensus::Params DormantBase()
{
    ArgsManager args;
    return CreateChainParams(args, CBaseChainParams::TESTNET)->GetConsensus();
}

} // namespace

// The state testnet ships in: dormant, with the profile registered so that
// scheduling it later is a number and not code. A height appearing here by
// accident is a consensus change nobody decided to make.
BOOST_AUTO_TEST_CASE(testnet_is_dormant_with_the_profile_registered)
{
    ArgsManager args;
    const std::string chain{CBaseChainParams::TESTNET};
    const auto params = CreateChainParams(args, chain);
    const auto& c = params->GetConsensus();

    ExpectAllHeights(c, UNSET, chain);
    BOOST_CHECK_MESSAGE(c.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_NONE,
                        chain + " names a ChainLock switchover profile while the bundle is unset");
    BOOST_CHECK_MESSAGE(c.llmqTypeDIP0024InstantSendV2 == Consensus::LLMQType::LLMQ_NONE,
                        chain + " names an InstantSend switchover profile while the bundle is unset");

    // Registered and dormant: the profile is present so that scheduling it
    // changes a number, and disabled because its height is unset.
    BOOST_CHECK_MESSAGE(params->GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON).has_value(),
                        chain + " does not register llmq_defcon");

    // Outside the bundle by decision, and unset until a release says otherwise:
    // M-02 (dropped 2026-09-05), the Compute masternode type, and both DSL heights.
    BOOST_CHECK_EQUAL(c.nStrictBLSSigSizeActivationHeight, UNSET);
    BOOST_CHECK_EQUAL(c.nComputeNodeActivationHeight, UNSET);
    BOOST_CHECK_EQUAL(c.nDSLActivationHeight, UNSET);
    BOOST_CHECK_EQUAL(c.nDSLEnforcementHeight, UNSET);
    // No version-1 history here, so version 2 from the first commitment.
    BOOST_CHECK_EQUAL(c.nDSLCommitmentV2Height, 0);
}

// The state mainnet ships in: the whole bundle at the release height, the
// Sentinel layer's observing half one day later, both profiles named, and
// nothing outside the bundle. A moved or missing height here is a consensus
// change nobody decided to make.
BOOST_AUTO_TEST_CASE(mainnet_is_scheduled_at_the_release_height)
{
    ArgsManager args;
    const std::string chain{CBaseChainParams::MAIN};
    const auto params = CreateChainParams(args, chain);
    const auto& c = params->GetConsensus();

    ExpectAllHeights(c, RELEASE_H, chain);
    BOOST_CHECK(c.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_CHECK(c.llmqTypeDIP0024InstantSendV2 == Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_CHECK(params->GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON).has_value());

    // The two grids the bundle needs, read off the number itself.
    BOOST_CHECK_EQUAL(RELEASE_H % Q60_DKG_INTERVAL, 0);
    BOOST_CHECK_EQUAL((RELEASE_H + DSL_OFFSET) % c.nDSLEpochInterval, 0);

    // The Sentinel layer's observing half follows a day later; its enforcing
    // half rides no release yet, and nothing outside the bundle moved.
    BOOST_CHECK_EQUAL(c.nDSLActivationHeight, RELEASE_H + DSL_OFFSET);
    BOOST_CHECK_EQUAL(c.nDSLEnforcementHeight, UNSET);
    BOOST_CHECK_EQUAL(c.nStrictBLSSigSizeActivationHeight, UNSET);
    BOOST_CHECK_EQUAL(c.nComputeNodeActivationHeight, UNSET);
    BOOST_CHECK_EQUAL(c.nDSLCommitmentV2Height, 0);

    // The startup guard accepts it, as it does at every start.
    BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, chain));
}

// One call, every gate, the same height -- and nothing outside the bundle.
BOOST_AUTO_TEST_CASE(apply_sets_the_nine_gates_and_both_profiles_together)
{
    const Consensus::Params base = DormantBase();
    constexpr int H = 7 * Q60_DKG_INTERVAL * 1000; // 168000, on the grid

    Consensus::Params scheduled = base;
    ApplyV23ActivationBundle(scheduled, H);
    ExpectAllHeights(scheduled, H, "scheduled");
    BOOST_CHECK(scheduled.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_CHECK(scheduled.llmqTypeDIP0024InstantSendV2 == Consensus::LLMQType::LLMQ_DEFCON);
    // The dropped candidates are not the bundle's to touch.
    BOOST_CHECK_EQUAL(scheduled.nStrictBLSSigSizeActivationHeight, UNSET);
    BOOST_CHECK_EQUAL(scheduled.nComputeNodeActivationHeight, UNSET);
    // The Sentinel layer follows H at a fixed offset. Its enforcing half does
    // not ride v23 at all, and the format is version 2 from the first commitment.
    BOOST_CHECK_EQUAL(scheduled.nDSLActivationHeight, H + DSL_OFFSET);
    BOOST_CHECK_EQUAL(scheduled.nDSLEnforcementHeight, UNSET);
    BOOST_CHECK_EQUAL(scheduled.nDSLCommitmentV2Height, 0);

    // Unset is a no-op, which is what keeps a network dormant.
    Consensus::Params dormant = base;
    ApplyV23ActivationBundle(dormant, UNSET);
    ExpectAllHeights(dormant, UNSET, "dormant");
    BOOST_CHECK_EQUAL(dormant.nDSLActivationHeight, UNSET);
    BOOST_CHECK(dormant.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_NONE);
    BOOST_CHECK(dormant.llmqTypeDIP0024InstantSendV2 == Consensus::LLMQType::LLMQ_NONE);
}

// The formation lead is measured in DKG intervals from the height; a height
// off the grid silently shortens the first one. Refused, loudly, and before
// any field is written.
BOOST_AUTO_TEST_CASE(apply_refuses_a_height_off_the_grid_or_not_positive)
{
    const Consensus::Params base = DormantBase();

    // The last value sits on the grid but leaves no room for the Sentinel offset.
    constexpr int NEAR_TOP = (UNSET / Q60_DKG_INTERVAL) * Q60_DKG_INTERVAL;
    for (const int bad : {1, Q60_DKG_INTERVAL + 1, 168001, 0, -Q60_DKG_INTERVAL, NEAR_TOP}) {
        Consensus::Params c = base;
        BOOST_CHECK_THROW(ApplyV23ActivationBundle(c, bad), std::runtime_error);
        // Nothing was written before the refusal.
        ExpectAllHeights(c, UNSET, "after refusing " + ToString(bad));
        BOOST_CHECK(c.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_NONE);
        BOOST_CHECK_EQUAL(c.nDSLActivationHeight, UNSET);
    }
    // The Sentinel start must sit on the DSL epoch grid, which is not the Q60
    // grid by construction: with a 25-block epoch a height on the Q60 grid is
    // refused, and nothing is written.
    {
        Consensus::Params c = base;
        c.nDSLEpochInterval = 25;
        BOOST_CHECK_THROW(ApplyV23ActivationBundle(c, 168000), std::runtime_error);
        ExpectAllHeights(c, UNSET, "after refusing an off-grid Sentinel start");
        BOOST_CHECK_EQUAL(c.nDSLActivationHeight, UNSET);
    }
}

// The startup guard: each of these is an edit someone can make while
// believing they have scheduled the release, and each is refused where a
// unit test sees it rather than where the chain does.
BOOST_AUTO_TEST_CASE(check_refuses_a_partial_edit_on_the_release_networks_only)
{
    const Consensus::Params base = DormantBase();
    constexpr int H = 168000;

    // Complete, and dormant: both fine.
    {
        Consensus::Params c = base;
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN));
        ApplyV23ActivationBundle(c, H);
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN));
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, CBaseChainParams::TESTNET));
    }
    // One height set on its own -- the edit this check exists for.
    {
        Consensus::Params c = base;
        c.nChainLocksV2ActivationHeight = H;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::TESTNET), std::runtime_error);
    }
    // Every height set, but one left behind.
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        c.nPosFeeBurnActivationHeight = UNSET;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    // The ninth as well: superblocks kept alive past H, or retired without H.
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        c.nSuperblocksRetiredHeight = UNSET;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::TESTNET), std::runtime_error);
    }
    {
        Consensus::Params c = base;
        c.nSuperblocksRetiredHeight = H;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::TESTNET), std::runtime_error);
    }
    // Heights scheduled, profiles forgotten: the resolver would never switch.
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        c.llmqTypeDIP0024InstantSendV2 = Consensus::LLMQType::LLMQ_NONE;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    // Profiles named, heights unset: the mirror image.
    {
        Consensus::Params c = base;
        c.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
        c.llmqTypeDIP0024InstantSendV2 = Consensus::LLMQType::LLMQ_DEFCON;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    // M-02 is out of v23 by decision; a height for it here is that decision undone by accident.
    {
        Consensus::Params c = base;
        c.nStrictBLSSigSizeActivationHeight = H;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    // The Sentinel start is the bundle's: scheduled without it, or at the wrong
    // distance from H, is a partial edit like any other.
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        c.nDSLActivationHeight = UNSET;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        c.nDSLActivationHeight = H; // a real height, the wrong distance
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    // The layer scheduled while the bundle is unset would attest with a quorum
    // that never forms.
    {
        Consensus::Params c = base;
        c.nDSLActivationHeight = H + DSL_OFFSET;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    // Enforcement is a later release's decision; a height for it here is that
    // decision undone by accident, on either release network.
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        c.nDSLEnforcementHeight = H + 10 * DSL_OFFSET;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::TESTNET), std::runtime_error);
    }
    // A hand edit just below the unset value: the mismatch has to be found
    // without the int sum overflowing (the check computes in 64 bits).
    {
        Consensus::Params c = base;
        constexpr int near_top = (UNSET / Q60_DKG_INTERVAL) * Q60_DKG_INTERVAL;
        for (int* h : {&c.nChainLocksV2ActivationHeight, &c.nInstantSendV2ActivationHeight,
                       &c.nPosKernelV2ActivationHeight, &c.nPosCoinbaseBoundActivationHeight,
                       &c.nPosStakeModifierV2ActivationHeight, &c.nPosBlockTimeBoundActivationHeight,
                       &c.nPosFeeBurnActivationHeight, &c.nDkgBadVotesV2ActivationHeight,
                       &c.nSuperblocksRetiredHeight}) {
            *h = near_top;
        }
        c.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
        c.llmqTypeDIP0024InstantSendV2 = Consensus::LLMQType::LLMQ_DEFCON;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    // A devnet flip height copied onto a release network would require the
    // healing version-1 format below it, on a chain that has no version-1 history.
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        c.nDSLCommitmentV2Height = 12744;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
    // The number itself. Nine equal heights agree with each other whatever
    // they are, so a hand edit that moves all nine -- profiles named, the
    // Sentinel start at the right distance, everything the comparisons above
    // look at -- used to pass with a height Apply would have refused. The first
    // block is the control: the same hand edit, on the grid, is fine.
    const auto move_every_gate_by_hand = [](Consensus::Params& c, int height) {
        for (int* h : {&c.nChainLocksV2ActivationHeight, &c.nInstantSendV2ActivationHeight,
                       &c.nPosKernelV2ActivationHeight, &c.nPosCoinbaseBoundActivationHeight,
                       &c.nPosStakeModifierV2ActivationHeight, &c.nPosBlockTimeBoundActivationHeight,
                       &c.nPosFeeBurnActivationHeight, &c.nDkgBadVotesV2ActivationHeight,
                       &c.nSuperblocksRetiredHeight}) {
            *h = height;
        }
        c.nDSLActivationHeight = height + DSL_OFFSET;
    };
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        move_every_gate_by_hand(c, H + Q60_DKG_INTERVAL);
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN));
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, CBaseChainParams::TESTNET));
    }
    for (const int off_the_grid_or_not_positive : {H + 1, H + Q60_DKG_INTERVAL / 2, 0, -Q60_DKG_INTERVAL}) {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        move_every_gate_by_hand(c, off_the_grid_or_not_positive);
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::TESTNET), std::runtime_error);
    }
    // Two devnet instruments a release network does not carry: the ComputeNode
    // layer's height, and an end to a profile's formation. Neither is reachable
    // from the command line on these networks, so the edit is the only way in --
    // with the bundle scheduled or without it.
    for (const bool scheduled : {false, true}) {
        Consensus::Params c = base;
        if (scheduled) ApplyV23ActivationBundle(c, H);
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN));

        Consensus::Params with_compute = c;
        with_compute.nComputeNodeActivationHeight = H;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(with_compute, CBaseChainParams::MAIN), std::runtime_error);
        BOOST_CHECK_THROW(CheckV23ActivationBundle(with_compute, CBaseChainParams::TESTNET), std::runtime_error);

        Consensus::Params with_formation_end = c;
        with_formation_end.llmqFormationEndHeights[Consensus::LLMQType::LLMQ_50_60] = H;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(with_formation_end, CBaseChainParams::MAIN), std::runtime_error);
        BOOST_CHECK_THROW(CheckV23ActivationBundle(with_formation_end, CBaseChainParams::TESTNET), std::runtime_error);
    }
    // The same partial edits are legitimate where gates are scheduled one by one.
    {
        Consensus::Params c = base;
        c.nChainLocksV2ActivationHeight = H + 1; // off the grid as well: the grid is Apply's rule there, not this check's
        c.nStrictBLSSigSizeActivationHeight = 0;
        c.nDSLActivationHeight = 1;
        c.nDSLEnforcementHeight = 1;
        c.nDSLCommitmentV2Height = 12744;
        c.nComputeNodeActivationHeight = 1;
        c.llmqFormationEndHeights[Consensus::LLMQType::LLMQ_50_60] = H;
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, CBaseChainParams::REGTEST));
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(c, CBaseChainParams::DEVNET));
    }
}

// Apply divides by the Sentinel epoch interval. A parameter set that carries a
// non-positive one is refused by name instead of being divided by.
BOOST_AUTO_TEST_CASE(apply_refuses_a_non_positive_sentinel_epoch_interval)
{
    const Consensus::Params base = DormantBase();
    constexpr int H = 168000;
    for (const int interval : {0, -24}) {
        Consensus::Params c = base;
        c.nDSLEpochInterval = interval;
        BOOST_CHECK_THROW(ApplyV23ActivationBundle(c, H), std::runtime_error);
        // Refused before any field was written.
        ExpectAllHeights(c, UNSET, "after a refused Apply");
        BOOST_CHECK_EQUAL(c.nDSLActivationHeight, UNSET);
    }
    // And the hand-edit path: a complete schedule with the interval zeroed afterwards.
    {
        Consensus::Params c = base;
        ApplyV23ActivationBundle(c, H);
        c.nDSLEpochInterval = 0;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(c, CBaseChainParams::MAIN), std::runtime_error);
    }
}

// Regtest can schedule the bundle the way the release does, so a functional
// test can cross H with every rule flipping at once -- and it can still
// schedule the gates one by one, at different heights, which is what tells a
// resolver reading its own height from one reading another's.
BOOST_AUTO_TEST_CASE(regtest_v23_alias_schedules_the_whole_bundle)
{
    {
        ArgsManager args;
        args.ForceSetArg("-testactivationheight", "v23@480");
        const auto params = CreateChainParams(args, CBaseChainParams::REGTEST);
        const auto& c = params->GetConsensus();
        ExpectAllHeights(c, 480, "regtest v23@480");
        // The alias schedules the Sentinel start too, at the release's offset,
        // and leaves enforcement where the release leaves it.
        BOOST_CHECK_EQUAL(c.nDSLActivationHeight, 480 + DSL_OFFSET);
        BOOST_CHECK_EQUAL(c.nDSLEnforcementHeight, UNSET);
        BOOST_CHECK(c.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_DEFCON);
        BOOST_CHECK(c.llmqTypeDIP0024InstantSendV2 == Consensus::LLMQType::LLMQ_DEFCON);
        BOOST_CHECK(params->GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON).has_value());
    }
    {
        ArgsManager args;
        args.ForceSetArg("-testactivationheight", "v23@481");
        BOOST_CHECK_THROW(CreateChainParams(args, CBaseChainParams::REGTEST), std::runtime_error);
    }
    {
        // The per-gate names keep working, at heights of their own.
        ArgsManager args;
        args.ForceSetArg("-testactivationheight", "chainlocksv2@600");
        const auto params = CreateChainParams(args, CBaseChainParams::REGTEST);
        const auto& c = params->GetConsensus();
        BOOST_CHECK_EQUAL(c.nChainLocksV2ActivationHeight, 600);
        BOOST_CHECK_EQUAL(c.nInstantSendV2ActivationHeight, UNSET);
        BOOST_CHECK_EQUAL(c.nPosKernelV2ActivationHeight, 0); // regtest's own default, untouched
        BOOST_CHECK_EQUAL(c.nDSLActivationHeight, UNSET);      // only the alias brings the layer along
        BOOST_CHECK(c.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_DEFCON);
        BOOST_CHECK(c.llmqTypeDIP0024InstantSendV2 == Consensus::LLMQType::LLMQ_NONE);
    }
}

// Testnet is where the DAO rehearses the switchover, so its quorum table has to
// be mainnet's: the same registered profiles in the same order and the same
// profile in every role, the two switchover roles aside, which follow the
// schedule (below). A difference means the rehearsal
// crosses from a profile mainnet does not use, or punishes on DKG rounds mainnet
// never runs.
BOOST_AUTO_TEST_CASE(testnet_quorum_table_is_mainnets)
{
    ArgsManager args;
    const auto main = CreateChainParams(args, CBaseChainParams::MAIN);
    const auto test = CreateChainParams(args, CBaseChainParams::TESTNET);
    const auto& m = main->GetConsensus();
    const auto& t = test->GetConsensus();

    std::vector<Consensus::LLMQType> main_types, test_types;
    for (const auto& p : m.llmqs) main_types.push_back(p.type);
    for (const auto& p : t.llmqs) test_types.push_back(p.type);
    BOOST_CHECK(main_types == test_types);
    BOOST_CHECK_EQUAL(test_types.size(), 6U);
    BOOST_CHECK(!test->GetLLMQ(Consensus::LLMQType::LLMQ_25_67).has_value());

    BOOST_CHECK(t.llmqTypeChainLocks == m.llmqTypeChainLocks);
    BOOST_CHECK(t.llmqTypeChainLocks == Consensus::LLMQType::LLMQ_400_60);
    BOOST_CHECK(t.llmqTypeDIP0024InstantSend == m.llmqTypeDIP0024InstantSend);
    BOOST_CHECK(t.llmqTypePlatform == m.llmqTypePlatform);
    BOOST_CHECK(t.llmqTypeMnhf == m.llmqTypeMnhf);
    // The switchover roles differ only by the schedule: mainnet is scheduled at the
    // release height and names the Q60 profile, testnet is dormant and names none.
    BOOST_CHECK(m.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_CHECK(m.llmqTypeDIP0024InstantSendV2 == Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_CHECK(t.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_NONE);
    BOOST_CHECK(t.llmqTypeDIP0024InstantSendV2 == Consensus::LLMQType::LLMQ_NONE);
}

namespace {

//! The two profiles mainnet registers and never forms. The rule reads the
//! selected network, so each case selects it for real rather than faking it.
void CheckRegisteredButUnformedProfiles(bool expect_formed, int prev_height = 100000)
{
    CBlockIndex index;
    index.nHeight = prev_height;
    for (const auto type : {Consensus::LLMQType::LLMQ_50_60, Consensus::LLMQType::LLMQ_60_75}) {
        BOOST_CHECK_EQUAL(llmq::IsQuorumTypeEnabledInternal(type, &index), expect_formed);
    }
}

struct TestNetSetup : public BasicTestingSetup {
    TestNetSetup() : BasicTestingSetup(CBaseChainParams::TESTNET) {}
};

struct DevNetSetup : public BasicTestingSetup {
    DevNetSetup() : BasicTestingSetup(CBaseChainParams::DEVNET, {"-devnet=v23-bundle-tests", "-listen=0"}) {}
};

} // namespace

BOOST_AUTO_TEST_CASE(mainnet_never_forms_its_unused_profiles)
{
    BOOST_REQUIRE_EQUAL(Params().NetworkIDString(), CBaseChainParams::MAIN);
    CheckRegisteredButUnformedProfiles(/*expect_formed=*/false);
}

BOOST_FIXTURE_TEST_CASE(testnet_never_forms_mainnets_unused_profiles, TestNetSetup)
{
    BOOST_REQUIRE_EQUAL(Params().NetworkIDString(), CBaseChainParams::TESTNET);
    CheckRegisteredButUnformedProfiles(/*expect_formed=*/false);
}

// The control: devnet formed them below its formation end height, so the two
// checks above can fail and are not reading a constant. Where devnet stops them
// is pinned in llmq_formation_end_tests.
BOOST_FIXTURE_TEST_CASE(devnet_still_forms_them, DevNetSetup)
{
    BOOST_REQUIRE_EQUAL(Params().NetworkIDString(), CBaseChainParams::DEVNET);
    CheckRegisteredButUnformedProfiles(/*expect_formed=*/true, /*prev_height=*/1000);
}

constexpr int TEST_V231_H = 576000;

std::unique_ptr<const CChainParams> ScheduledV231Params(const std::string& network)
{
    auto params = CreateChainParams(gArgs, network);
    auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
    if (network == CBaseChainParams::TESTNET) {
        // Testnet rehearses v23.1 only on top of the complete earlier bundle.
        ApplyV23ActivationBundle(consensus, 288000);
    }
    ApplyV231ActivationBundle(consensus, TEST_V231_H, network);
    return params;
}

// The release schedules mainnet at H = 191232 and leaves testnet dormant. The
// other heights in this file are fixture heights, not scheduled ones.
constexpr int MAINNET_V231_H = 191232;

BOOST_AUTO_TEST_CASE(v231_bundle_is_scheduled_on_mainnet_and_dormant_on_testnet)
{
    {
        const auto params = CreateChainParams(gArgs, CBaseChainParams::MAIN);
        const auto& consensus = params->GetConsensus();
        BOOST_CHECK_EQUAL(consensus.nV231ActivationHeight, MAINNET_V231_H);
        BOOST_CHECK_EQUAL(MAINNET_V231_H % 576, 0);
        BOOST_CHECK_EQUAL(consensus.llmqFormationEndHeights.at(Consensus::LLMQType::LLMQ_400_60), MAINNET_V231_H);
        BOOST_CHECK_EQUAL(consensus.llmqFormationEndHeights.at(Consensus::LLMQType::LLMQ_400_85), MAINNET_V231_H);
        BOOST_CHECK_EQUAL(consensus.nComputeNodeActivationHeight, std::numeric_limits<int>::max());
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(consensus, CBaseChainParams::MAIN));
        BOOST_CHECK_NO_THROW(CheckV231ActivationBundle(consensus, CBaseChainParams::MAIN));
        // CJ4: masternodes open the larger amounts from H, wallets mix them from H + 576.
        BOOST_CHECK(!CoinJoin::DfcnScaleSessionsOpenAt(consensus.nV231ActivationHeight, MAINNET_V231_H - 2));
        BOOST_CHECK(CoinJoin::DfcnScaleSessionsOpenAt(consensus.nV231ActivationHeight, MAINNET_V231_H - 1));
        BOOST_CHECK(CoinJoin::DfcnScaleMixingHeight(consensus.nV231ActivationHeight, std::nullopt) == int64_t{MAINNET_V231_H + 576});
    }
    {
        auto params = CreateChainParams(gArgs, CBaseChainParams::TESTNET);
        auto consensus = params->GetConsensus();
        BOOST_CHECK_EQUAL(consensus.nV231ActivationHeight, std::numeric_limits<int>::max());
        const auto ends = consensus.llmqFormationEndHeights;
        const int compute = consensus.nComputeNodeActivationHeight;
        ApplyV231ActivationBundle(consensus, std::numeric_limits<int>::max(), CBaseChainParams::TESTNET);
        BOOST_CHECK(consensus.llmqFormationEndHeights == ends);
        BOOST_CHECK_EQUAL(consensus.nComputeNodeActivationHeight, compute);
        BOOST_CHECK_NO_THROW(CheckV231ActivationBundle(consensus, CBaseChainParams::TESTNET));
    }
}

// The release's mainnet data names one block: the newest checkpoint and the
// default assumevalid block are block 177408, below H. The fork-recovery
// anchor stays block 103536, a checkpoint too: the anchor must lie below its
// activation height, because from there a chain whose tip is below the anchor
// is refused (IsForkRecoveryAnchorValid).
BOOST_AUTO_TEST_CASE(mainnet_release_data_names_one_block)
{
    const auto params = CreateChainParams(gArgs, CBaseChainParams::MAIN);
    const auto& consensus = params->GetConsensus();
    const auto& checkpoints = params->Checkpoints().mapCheckpoints;
    BOOST_CHECK_EQUAL(params->Checkpoints().GetHeight(), 177408);
    BOOST_CHECK(checkpoints.at(177408) == consensus.defaultAssumeValid);
    BOOST_CHECK(consensus.defaultAssumeValid == uint256S("0xb1cc57b2ab3863976420b5d4d0fc1c97c22b313d406bc35a4e92aa39a05eb977"));
    BOOST_CHECK_EQUAL(consensus.nForkRecoveryAnchorHeight, 103536);
    BOOST_CHECK(checkpoints.at(consensus.nForkRecoveryAnchorHeight) == consensus.hashForkRecoveryAnchor);
    BOOST_CHECK(consensus.hashForkRecoveryAnchor == uint256S("0x7b9b767a13d10f2ffa012f8ca05aa80ad9df0719ae3f47cd66251c2a2044d863"));
    BOOST_CHECK(consensus.nForkRecoveryAnchorHeight < consensus.nForkRecoveryActivationHeight);
    BOOST_CHECK_EQUAL(checkpoints.size(), 3U);
    BOOST_CHECK(params->Checkpoints().GetHeight() < consensus.nV231ActivationHeight);
    BOOST_CHECK_EQUAL(params->TxData().nTime, 1795765640);
}

// The fixture runs on mainnet: the payment changes at the release height itself.
BOOST_AUTO_TEST_CASE(v231_mainnet_masternode_payment_changes_at_the_release_height)
{
    BOOST_REQUIRE_EQUAL(Params().NetworkIDString(), CBaseChainParams::MAIN);
    BOOST_CHECK_EQUAL(GetMasternodePayment(MAINNET_V231_H - 1), 10000 * COIN);
    BOOST_CHECK_EQUAL(GetMasternodePayment(MAINNET_V231_H), 5000 * COIN);
}

BOOST_AUTO_TEST_CASE(v231_bundle_uses_one_height_for_both_retirements_and_testnet_compute)
{
    for (const auto& network : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET}) {
        const auto params = ScheduledV231Params(network);
        const auto& consensus = params->GetConsensus();
        BOOST_CHECK_EQUAL(consensus.nV231ActivationHeight, TEST_V231_H);
        BOOST_CHECK_EQUAL(consensus.llmqFormationEndHeights.at(Consensus::LLMQType::LLMQ_400_60), TEST_V231_H);
        BOOST_CHECK_EQUAL(consensus.llmqFormationEndHeights.at(Consensus::LLMQType::LLMQ_400_85), TEST_V231_H);
        BOOST_CHECK_EQUAL(consensus.nComputeNodeActivationHeight,
                          network == CBaseChainParams::TESTNET ? TEST_V231_H : std::numeric_limits<int>::max());
        BOOST_CHECK_NO_THROW(CheckV23ActivationBundle(consensus, network));
        BOOST_CHECK_NO_THROW(CheckV231ActivationBundle(consensus, network));

        for (const auto type : {Consensus::LLMQType::LLMQ_400_60, Consensus::LLMQType::LLMQ_400_85}) {
            auto mismatched = consensus;
            mismatched.llmqFormationEndHeights[type] = TEST_V231_H + 24;
            BOOST_CHECK_THROW(CheckV231ActivationBundle(mismatched, network), std::runtime_error);
            auto missing = consensus;
            missing.llmqFormationEndHeights.erase(type);
            BOOST_CHECK_THROW(CheckV231ActivationBundle(missing, network), std::runtime_error);
        }

        auto third_retirement = consensus;
        third_retirement.llmqFormationEndHeights[Consensus::LLMQType::LLMQ_50_60] = TEST_V231_H;
        BOOST_CHECK_THROW(CheckV23ActivationBundle(third_retirement, network), std::runtime_error);

        if (network == CBaseChainParams::TESTNET) {
            for (const int compute : {UNSET, TEST_V231_H + 1}) {
                auto bad_compute = consensus;
                bad_compute.nComputeNodeActivationHeight = compute;
                BOOST_CHECK_THROW(CheckV231ActivationBundle(bad_compute, network), std::runtime_error);
            }
        } else {
            auto bad_compute = consensus;
            bad_compute.nComputeNodeActivationHeight = TEST_V231_H;
            BOOST_CHECK_THROW(CheckV231ActivationBundle(bad_compute, network), std::runtime_error);
            BOOST_CHECK_THROW(CheckV23ActivationBundle(bad_compute, network), std::runtime_error);
        }
    }

    auto dormant_testnet = CreateChainParams(gArgs, CBaseChainParams::TESTNET)->GetConsensus();
    dormant_testnet.nComputeNodeActivationHeight = TEST_V231_H;
    BOOST_CHECK_THROW(CheckV23ActivationBundle(dormant_testnet, CBaseChainParams::TESTNET), std::runtime_error);
}

// From H a staked block with no payable masternode holds only its empty first
// coinbase output, so nothing else may ask that coinbase for an output of its
// own: superblocks must be retired by H, and the platform share of mn_rr may
// not be scheduled at all -- on every network, regtest included.
BOOST_AUTO_TEST_CASE(v231_refuses_superblocks_past_the_height_and_mn_rr)
{
    constexpr int UNSET = std::numeric_limits<int>::max();
    for (const auto& network : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET}) {
        const auto params = CreateChainParams(gArgs, network);
        Consensus::Params consensus = params->GetConsensus();
        if (network == CBaseChainParams::TESTNET) ApplyV23ActivationBundle(consensus, 288000);
        Consensus::Params scheduled = consensus;
        BOOST_CHECK_NO_THROW(ApplyV231ActivationBundle(scheduled, TEST_V231_H, network));
        BOOST_CHECK(scheduled.nSuperblocksRetiredHeight <= TEST_V231_H);
        BOOST_CHECK(scheduled.MN_RRHeight == UNSET);
        Consensus::Params late_superblocks = consensus;
        late_superblocks.nSuperblocksRetiredHeight = TEST_V231_H + 1;
        BOOST_CHECK_EXCEPTION(ApplyV231ActivationBundle(late_superblocks, TEST_V231_H, network), std::runtime_error, HasReason("retirement of superblocks"));
        Consensus::Params with_mn_rr = consensus;
        with_mn_rr.MN_RRHeight = TEST_V231_H;
        BOOST_CHECK_EXCEPTION(ApplyV231ActivationBundle(with_mn_rr, TEST_V231_H, network), std::runtime_error, HasReason("together with mn_rr"));
    }
    {
        // Regtest sets its gates one by one, and runs mn_rr from 900 unless told otherwise.
        Consensus::Params consensus = CreateChainParams(gArgs, CBaseChainParams::REGTEST)->GetConsensus();
        BOOST_REQUIRE(consensus.nSuperblocksRetiredHeight == UNSET);
        BOOST_REQUIRE(consensus.MN_RRHeight != UNSET);
        BOOST_CHECK_EXCEPTION(ApplyV231ActivationBundle(consensus, TEST_V231_H, CBaseChainParams::REGTEST), std::runtime_error, HasReason("retirement of superblocks"));
        consensus.nSuperblocksRetiredHeight = TEST_V231_H;
        BOOST_CHECK_EXCEPTION(ApplyV231ActivationBundle(consensus, TEST_V231_H, CBaseChainParams::REGTEST), std::runtime_error, HasReason("together with mn_rr"));
        consensus.MN_RRHeight = UNSET;
        BOOST_CHECK_NO_THROW(ApplyV231ActivationBundle(consensus, TEST_V231_H, CBaseChainParams::REGTEST));
    }
}

BOOST_FIXTURE_TEST_CASE(v231_refuses_superblocks_past_the_height_and_mn_rr_on_devnet, DevNetSetup)
{
    Consensus::Params consensus = Params().GetConsensus();
    BOOST_REQUIRE_EQUAL(consensus.nSuperblocksRetiredHeight, 0);
    BOOST_REQUIRE(consensus.MN_RRHeight == std::numeric_limits<int>::max());
    Consensus::Params scheduled = consensus;
    BOOST_CHECK_NO_THROW(ApplyV231ActivationBundle(scheduled, TEST_V231_H, CBaseChainParams::DEVNET));
    Consensus::Params late_superblocks = consensus;
    late_superblocks.nSuperblocksRetiredHeight = TEST_V231_H + 1;
    BOOST_CHECK_EXCEPTION(ApplyV231ActivationBundle(late_superblocks, TEST_V231_H, CBaseChainParams::DEVNET), std::runtime_error, HasReason("retirement of superblocks"));
    Consensus::Params with_mn_rr = consensus;
    with_mn_rr.MN_RRHeight = TEST_V231_H;
    BOOST_CHECK_EXCEPTION(ApplyV231ActivationBundle(with_mn_rr, TEST_V231_H, CBaseChainParams::DEVNET), std::runtime_error, HasReason("together with mn_rr"));
}

BOOST_AUTO_TEST_CASE(v231_mnhf_retirement_startup_guard)
{
    for (const auto& network : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET}) {
        const auto params = ScheduledV231Params(network);
        BOOST_CHECK_NO_THROW(CheckLLMQConfiguration(*params));
    }

    {
        const auto params = ScheduledV231Params(CBaseChainParams::MAIN);
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        consensus.V20Height = TEST_V231_H;
        BOOST_CHECK_THROW(CheckLLMQConfiguration(*params), std::runtime_error);
    }
    {
        const auto params = ScheduledV231Params(CBaseChainParams::MAIN);
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        consensus.llmqFormationEndHeights[Consensus::LLMQType::LLMQ_400_85] = TEST_V231_H + 576;
        BOOST_CHECK_THROW(CheckLLMQConfiguration(*params), std::runtime_error);
    }
    {
        const auto params = ScheduledV231Params(CBaseChainParams::MAIN);
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        consensus.nV231ActivationHeight = UNSET;
        BOOST_CHECK_THROW(CheckLLMQConfiguration(*params), std::runtime_error);
    }
    {
        auto params = CreateChainParams(gArgs, CBaseChainParams::MAIN);
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        constexpr int OFF_400_85_GRID = 576 * 1000 + 72;
        ApplyV231ActivationBundle(consensus, OFF_400_85_GRID, CBaseChainParams::MAIN);
        BOOST_CHECK_THROW(CheckLLMQConfiguration(*params), std::runtime_error);
    }
}

BOOST_AUTO_TEST_CASE(v231_rejected_bundle_does_not_partially_modify_consensus)
{
    auto consensus = CreateChainParams(gArgs, CBaseChainParams::MAIN)->GetConsensus();
    const auto ends = consensus.llmqFormationEndHeights;
    const int saved_height = consensus.nV231ActivationHeight;
    for (int height : {0, -1, consensus.nChainLocksV2ActivationHeight}) {
        BOOST_CHECK_THROW(ApplyV231ActivationBundle(consensus, height, CBaseChainParams::MAIN), std::runtime_error);
        BOOST_CHECK_EQUAL(consensus.nV231ActivationHeight, saved_height);
        BOOST_CHECK(consensus.llmqFormationEndHeights == ends);
    }
    consensus.V20Height = 100;
    BOOST_CHECK_THROW(ApplyV231ActivationBundle(consensus, 576000, CBaseChainParams::MAIN), std::runtime_error);
    BOOST_CHECK_EQUAL(consensus.nV231ActivationHeight, saved_height);
    BOOST_CHECK(consensus.llmqFormationEndHeights == ends);
}

BOOST_FIXTURE_TEST_CASE(v231_devnet_preserves_its_existing_compute_and_profile_history, DevNetSetup)
{
    auto consensus = Params().GetConsensus();
    const int compute = consensus.nComputeNodeActivationHeight;
    const auto previous_ends = consensus.llmqFormationEndHeights;
    ApplyV231ActivationBundle(consensus, 576000, CBaseChainParams::DEVNET);
    BOOST_CHECK_EQUAL(consensus.nComputeNodeActivationHeight, compute);
    for (const auto& [type, height] : previous_ends) {
        if (type != Consensus::LLMQType::LLMQ_400_60 && type != Consensus::LLMQType::LLMQ_400_85) {
            BOOST_CHECK_EQUAL(consensus.llmqFormationEndHeights.at(type), height);
        }
    }
    BOOST_CHECK_NO_THROW(CheckV231ActivationBundle(consensus, CBaseChainParams::DEVNET));

    auto params = CreateChainParams(gArgs, CBaseChainParams::DEVNET);
    auto& startup_consensus = const_cast<Consensus::Params&>(params->GetConsensus());
    ApplyV231ActivationBundle(startup_consensus, TEST_V231_H, CBaseChainParams::DEVNET);
    BOOST_REQUIRE(params->GetLLMQ(Consensus::LLMQType::LLMQ_400_85).has_value());
    BOOST_CHECK(params->GetConsensus().llmqTypeMnhf == Consensus::LLMQType::LLMQ_400_85);
    BOOST_CHECK_EQUAL(startup_consensus.llmqFormationEndHeights.at(Consensus::LLMQType::LLMQ_400_85), TEST_V231_H);
    BOOST_CHECK_NO_THROW(CheckLLMQConfiguration(*params));
}

BOOST_AUTO_TEST_CASE(v231_masternode_reward_changes_only_from_the_shared_height)
{
    auto& consensus = const_cast<Consensus::Params&>(Params().GetConsensus());
    struct RestoreHeight {
        int& target;
        const int saved{target};
        ~RestoreHeight() { target = saved; }
    } restore{consensus.nV231ActivationHeight};
    consensus.nV231ActivationHeight = std::numeric_limits<int>::max();
    BOOST_CHECK_EQUAL(GetMasternodePayment(576000), 10000 * COIN);
    BOOST_CHECK_EQUAL(GetMasternodePayment(std::numeric_limits<int>::max()), 10000 * COIN);
    consensus.nV231ActivationHeight = 576000;
    BOOST_CHECK_EQUAL(GetMasternodePayment(575999), 10000 * COIN);
    BOOST_CHECK_EQUAL(GetMasternodePayment(576000), 5000 * COIN);
    BOOST_CHECK_EQUAL(GetMasternodePayment(576001), 5000 * COIN);
}

namespace {

struct V231DevNetSetup : public BasicTestingSetup {
    V231DevNetSetup() : BasicTestingSetup(CBaseChainParams::DEVNET, {"-devnet=v231-argument-tests", "-listen=0", "-v231activationheight=576000"}) {}
};

bool FormsNextBlock(Consensus::LLMQType type, int prev_height)
{
    CBlockIndex index;
    index.nHeight = prev_height;
    return llmq::IsQuorumTypeEnabledInternal(type, &index);
}

} // namespace

// The rehearsal's argument gives the whole bundle from one number, and what the
// rehearsal then watches turns at that number and not a block away from it.
BOOST_FIXTURE_TEST_CASE(v231_devnet_argument_schedules_the_whole_bundle, V231DevNetSetup)
{
    BOOST_REQUIRE_EQUAL(Params().NetworkIDString(), CBaseChainParams::DEVNET);
    const auto& consensus = Params().GetConsensus();
    BOOST_CHECK_EQUAL(consensus.nV231ActivationHeight, TEST_V231_H);
    BOOST_CHECK_NO_THROW(CheckV231ActivationBundle(consensus, CBaseChainParams::DEVNET));

    BOOST_CHECK_EQUAL(GetMasternodePayment(TEST_V231_H - 1), 10000 * COIN);
    BOOST_CHECK_EQUAL(GetMasternodePayment(TEST_V231_H), 5000 * COIN);

    for (const auto type : {Consensus::LLMQType::LLMQ_400_60, Consensus::LLMQType::LLMQ_400_85}) {
        BOOST_CHECK_EQUAL(llmq::GetQuorumFormationEndHeight(consensus, type), TEST_V231_H);
        BOOST_CHECK(FormsNextBlock(type, TEST_V231_H - 2));
        BOOST_CHECK(!FormsNextBlock(type, TEST_V231_H - 1));
        BOOST_CHECK(!FormsNextBlock(type, TEST_V231_H));
    }
    BOOST_CHECK(FormsNextBlock(Consensus::LLMQType::LLMQ_DEFCON, TEST_V231_H));

    // What this devnet carries already is not the argument's to change.
    ArgsManager no_argument;
    const auto plain = CreateChainParams(no_argument, CBaseChainParams::DEVNET);
    BOOST_CHECK_EQUAL(plain->GetConsensus().nV231ActivationHeight, std::numeric_limits<int>::max());
    BOOST_CHECK_EQUAL(consensus.nComputeNodeActivationHeight, plain->GetConsensus().nComputeNodeActivationHeight);
    for (const auto type : {Consensus::LLMQType::LLMQ_50_60, Consensus::LLMQType::LLMQ_60_75}) {
        BOOST_CHECK_EQUAL(llmq::GetQuorumFormationEndHeight(consensus, type),
                          llmq::GetQuorumFormationEndHeight(plain->GetConsensus(), type));
    }
}

BOOST_FIXTURE_TEST_CASE(v231_devnet_argument_refuses_what_it_cannot_schedule, DevNetSetup)
{
    const auto check = [](const std::string& value, const std::string& reason) {
        ArgsManager args;
        args.ForceSetArg("-v231activationheight", value);
        BOOST_CHECK_EXCEPTION(CreateChainParams(args, CBaseChainParams::DEVNET), std::runtime_error, HasReason(reason));
    };
    for (const std::string value : {"", "0", "-576", "abc", "576000x", "2147483647", "2147483648", "4294967872"}) {
        check(value, "Invalid value of v231activationheight (" + value + ")");
    }
    check("576001", "is not on its DKG grid");
    check("8136", "is not on its DKG grid");   // on llmq_400_60's 72-block grid, not on llmq_400_85's
    check("2880", "must follow the Q60 ChainLocks switchover");
    check("3456", "must not precede the proof-of-stake coinbase bound");
    check("7488", "must not precede the proof-of-stake coinbase bound");

    // The lowest height it can take, and a block there cannot pay the old amount
    // with a second output: the bound is in force from it on.
    ArgsManager args;
    args.ForceSetArg("-v231activationheight", "8064");
    const auto params = CreateChainParams(args, CBaseChainParams::DEVNET);
    const auto& consensus = params->GetConsensus();
    BOOST_CHECK_EQUAL(consensus.nV231ActivationHeight, 8064);
    BOOST_CHECK(!CheckPosCoinbaseValue(8064, 10000 * COIN, 5000 * COIN, consensus));
    BOOST_CHECK(CheckPosCoinbaseValue(8064, 5000 * COIN, 5000 * COIN, consensus));
}

BOOST_AUTO_TEST_CASE(v231_argument_changes_no_other_network)
{
    ArgsManager args;
    args.ForceSetArg("-v231activationheight", "576000");
    for (const std::string& chain : {CBaseChainParams::TESTNET, CBaseChainParams::REGTEST}) {
        const auto params = CreateChainParams(args, chain);
        BOOST_CHECK_EQUAL(params->GetConsensus().nV231ActivationHeight, std::numeric_limits<int>::max());
        BOOST_CHECK(params->GetConsensus().llmqFormationEndHeights.empty());
    }
    // Mainnet keeps the release height and the two retirements at it.
    const auto main = CreateChainParams(args, CBaseChainParams::MAIN);
    BOOST_CHECK_EQUAL(main->GetConsensus().nV231ActivationHeight, MAINNET_V231_H);
    BOOST_CHECK_EQUAL(main->GetConsensus().llmqFormationEndHeights.size(), 2U);
    BOOST_CHECK_EQUAL(main->GetConsensus().llmqFormationEndHeights.at(Consensus::LLMQType::LLMQ_400_60), MAINNET_V231_H);
    BOOST_CHECK_EQUAL(main->GetConsensus().llmqFormationEndHeights.at(Consensus::LLMQType::LLMQ_400_85), MAINNET_V231_H);
}

// Regtest has its own name for the height, and only regtest escapes the check
// that both legacy profiles end at it.
BOOST_AUTO_TEST_CASE(v231_regtest_name_sets_only_the_height)
{
    ArgsManager args;
    args.AddArg("-testactivationheight", "", ArgsManager::ALLOW_ANY, OptionsCategory::DEBUG_TEST);
    {
        // The height, the retirement of superblocks it may not precede, and
        // mn_rr, which regtest runs from 900 otherwise, pushed to never.
        const char* argv[] = {"test", "-testactivationheight=v231@720", "-testactivationheight=superblocksretired@720", "-testactivationheight=mn_rr@2147483647"};
        std::string error;
        BOOST_REQUIRE_MESSAGE(args.ParseParameters(4, argv, error), error);
    }
    const auto params = CreateChainParams(args, CBaseChainParams::REGTEST);
    const auto& consensus = params->GetConsensus();
    BOOST_CHECK_EQUAL(consensus.nV231ActivationHeight, 720);
    BOOST_CHECK(consensus.MN_RRHeight == std::numeric_limits<int>::max());
    BOOST_CHECK(consensus.llmqFormationEndHeights.empty());
    BOOST_CHECK_NO_THROW(CheckV231ActivationBundle(consensus, CBaseChainParams::REGTEST));
    for (const std::string& network : {CBaseChainParams::DEVNET, CBaseChainParams::TESTNET, CBaseChainParams::MAIN}) {
        BOOST_CHECK_EXCEPTION(CheckV231ActivationBundle(consensus, network), std::runtime_error, HasReason("must end both legacy quorum formations"));
    }

    // The height with the retirement but mn_rr left at 900 is refused at startup.
    {
        ArgsManager with_mn_rr;
        with_mn_rr.AddArg("-testactivationheight", "", ArgsManager::ALLOW_ANY, OptionsCategory::DEBUG_TEST);
        const char* argv[] = {"test", "-testactivationheight=v231@720", "-testactivationheight=superblocksretired@720"};
        std::string error;
        BOOST_REQUIRE_MESSAGE(with_mn_rr.ParseParameters(3, argv, error), error);
        BOOST_CHECK_EXCEPTION(CreateChainParams(with_mn_rr, CBaseChainParams::REGTEST), std::runtime_error, HasReason("together with mn_rr"));
    }

    // The height alone, with superblocks never retired, is refused at startup.
    ArgsManager alone;
    alone.ForceSetArg("-testactivationheight", "v231@720");
    BOOST_CHECK_EXCEPTION(CreateChainParams(alone, CBaseChainParams::REGTEST), std::runtime_error, HasReason("retirement of superblocks"));

    alone.ForceSetArg("-testactivationheight", "v231@0");
    BOOST_CHECK_EXCEPTION(CreateChainParams(alone, CBaseChainParams::REGTEST), std::runtime_error, HasReason("must be positive"));
}

// CJ4-B2b: cj4use sets U on regtest in place of H + 576. It is checked after the whole list, so it may come before v231;
// it is refused without v231 and below it (design note § 9.2). Without it nothing changes.
BOOST_AUTO_TEST_CASE(cj4use_regtest_name_sets_the_mixing_height)
{
    const auto make = [](const std::vector<std::string>& heights) {
        ArgsManager args;
        args.AddArg("-testactivationheight", "", ArgsManager::ALLOW_ANY, OptionsCategory::DEBUG_TEST);
        std::vector<std::string> strings{"test"};
        for (const auto& height : heights) strings.push_back("-testactivationheight=" + height);
        std::vector<const char*> argv;
        for (const auto& s : strings) argv.push_back(s.c_str());
        std::string error;
        BOOST_REQUIRE_MESSAGE(args.ParseParameters(static_cast<int>(argv.size()), argv.data(), error), error);
        return CreateChainParams(args, CBaseChainParams::REGTEST);
    };
    const std::vector<std::string> v231{"superblocksretired@720", "mn_rr@2147483647"};
    const auto with = [&](std::vector<std::string> first, std::vector<std::string> last) {
        first.insert(first.end(), v231.begin(), v231.end());
        first.insert(first.end(), last.begin(), last.end());
        return first;
    };

    // Without cj4use: no override, U = H + 576.
    BOOST_CHECK(!make(with({"v231@720"}, {}))->GetConsensus().nDfcnScaleMixingHeightOverride.has_value());
    // After v231 and before it in the list alike.
    for (const auto& heights : {with({"v231@720"}, {"cj4use@800"}), with({"cj4use@800"}, {"v231@720"})}) {
        const auto params{make(heights)};
        BOOST_CHECK(params->GetConsensus().nDfcnScaleMixingHeightOverride == std::optional<int>{800});
        BOOST_CHECK_EQUAL(params->GetConsensus().nV231ActivationHeight, 720);
        // The client's gate from the parsed parameters: closed on the tip 798, open on 799.
        const auto& c{params->GetConsensus()};
        BOOST_CHECK(!CoinJoin::DfcnScaleMixingOpenAt(c.nV231ActivationHeight, c.nDfcnScaleMixingHeightOverride, 798));
        BOOST_CHECK(CoinJoin::DfcnScaleMixingOpenAt(c.nV231ActivationHeight, c.nDfcnScaleMixingHeightOverride, 799));
    }
    // U = H is allowed; the largest int means never.
    BOOST_CHECK(make(with({"v231@720"}, {"cj4use@720"}))->GetConsensus().nDfcnScaleMixingHeightOverride == std::optional<int>{720});
    BOOST_CHECK(make(with({"v231@720"}, {"cj4use@2147483647"}))->GetConsensus().nDfcnScaleMixingHeightOverride ==
                std::optional<int>{std::numeric_limits<int>::max()});
    // Refused: below H, and without H.
    BOOST_CHECK_EXCEPTION(make(with({"cj4use@719"}, {"v231@720"})), std::runtime_error, HasReason("is below v231@720"));
    BOOST_CHECK_EXCEPTION(make({"cj4use@800"}), std::runtime_error, HasReason("needs v231"));
}

BOOST_AUTO_TEST_SUITE_END()
