// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <blockencodings.h>
#include <chain.h>
#include <chainparams.h>
#include <chainparamsbase.h>
#include <consensus/merkle.h>
#include <consensus/params.h>
#include <consensus/validation.h>
#include <evo/cbtx.h>
#include <evo/specialtx.h>
#include <crypto/common.h>
#include <hash.h>
#include <llmq/chainlocks.h>
#include <llmq/context.h>
#include <llmq/options.h>
#include <llmq/params.h>
#include <net.h>
#include <net_processing.h>
#include <node/blockstorage.h>
#include <node/miner.h>
#include <pow.h>
#include <primitives/block.h>
#include <protocol.h>
#include <script/script.h>
#include <scheduler.h>
#include <sync.h>
#include <streams.h>
#include <test/util/llmq_chainlocks.h>
#include <test/util/net.h>
#include <test/util/setup_common.h>
#include <validation.h>
#include <util/system.h>

#include <atomic>
#include <limits>
#include <cerrno>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

#ifndef WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <boost/test/unit_test.hpp>

namespace {
//! The release height: the one place this file names it. It is V23_MAINNET_ACTIVATION_HEIGHT in
//! chainparams.cpp, and moving the release height moves both.
constexpr int RELEASE_H = 144888;

uint256 TestChainLockHash(uint32_t n)
{
    uint256 hash;
    WriteLE32(hash.begin(), n);
    return hash;
}

llmq::CChainLockSig TestChainLock(int height, uint32_t block_hash_number)
{
    return {height, TestChainLockHash(block_hash_number), CBLSSignature{}};
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(llmq_chainlocks_tests, BasicTestingSetup)

#ifndef WIN32
BOOST_FIXTURE_TEST_CASE(cbtx_uses_one_chainlock_snapshot, TestChain100Setup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;
    LOCK(cs_main);
    CBlock previous;
    BOOST_REQUIRE(ReadBlockFromDisk(previous, m_node.chainman->ActiveChain().Tip(), Params().GetConsensus()));
    CCbTx cbtx;
    cbtx.nVersion = CCbTx::Version::CLSIG_AND_BALANCE;
    CMutableTransaction coinbase(*previous.vtx[0]);
    coinbase.nVersion = 3;
    coinbase.nType = TRANSACTION_COINBASE;
    SetTxPayload(coinbase, cbtx);
    previous.vtx[0] = MakeTransactionRef(coinbase);
    const uint256 previous_hash = previous.GetHash();
    CBlockIndex index;
    index.phashBlock = &previous_hash;
    index.nHeight = Params().GetConsensus().DIP0003Height;
    index.nFile = 999;
    index.nStatus = BLOCK_HAVE_DATA;
    // The two blocks below it: a coinbase takes only a lock on its own chain, and both locks are on this one.
    const uint256 parent_hash{TestChainLockHash(1)};
    const uint256 grandparent_hash{TestChainLockHash(2)};
    CBlockIndex grandparent;
    grandparent.phashBlock = &grandparent_hash;
    grandparent.nHeight = index.nHeight - 2;
    CBlockIndex parent;
    parent.phashBlock = &parent_hash;
    parent.pprev = &grandparent;
    parent.nHeight = index.nHeight - 1;
    index.pprev = &parent;

    CBLSSecretKey key;
    key.MakeNewKey();
    const auto signature_a = key.Sign(uint256::ONE, false);
    const auto signature_b = key.Sign(TestChainLockHash(2), false);
    const llmq::CChainLockSig best_a{index.nHeight - 2, grandparent_hash, signature_a};
    const llmq::CChainLockSig best_b{index.nHeight - 1, parent_hash, signature_b};
    llmq::ChainLocksTestAccess::SetBest(handler, best_a, ::SerializeHash(best_a));

    // FIFO open pairs only once CalcCbTxBestChainlock has taken snapshot A and
    // started its historical read. Publish B before unblocking that read.
    const FlatFilePos pos{999, 0};
    const auto path = GetBlockPosFilename(pos);
    BOOST_REQUIRE_EQUAL(::mkfifo(fs::PathToString(path).c_str(), 0600), 0);
    std::exception_ptr writer_error;
    std::thread writer([&] {
        try {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
            int fd{-1};
            while ((fd = ::open(fs::PathToString(path).c_str(), O_WRONLY | O_NONBLOCK)) < 0) {
                if (errno != ENXIO || std::chrono::steady_clock::now() >= deadline) {
                    throw std::runtime_error("ChainLock test FIFO reader did not arrive");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{10});
            }
            if (::fcntl(fd, F_SETFL, 0) < 0) {
                ::close(fd);
                throw std::runtime_error("Cannot make ChainLock test FIFO blocking");
            }
            std::FILE* stream = ::fdopen(fd, "wb");
            if (!stream) ::close(fd);
            CAutoFile file(stream, SER_DISK, CLIENT_VERSION);
            if (file.IsNull()) throw std::runtime_error("Cannot open ChainLock test FIFO");
            llmq::ChainLocksTestAccess::SetBest(handler, best_b, ::SerializeHash(best_b));
            file << previous;
        } catch (...) {
            writer_error = std::current_exception();
        }
    });
    uint32_t diff{0};
    CBLSSignature signature;
    bool found{false};
    std::exception_ptr reader_error;
    try {
        found = CalcCbTxBestChainlock(handler, &index, diff, signature);
    } catch (...) {
        reader_error = std::current_exception();
    }
    writer.join();
    fs::remove(path);
    if (writer_error) std::rethrow_exception(writer_error);
    if (reader_error) std::rethrow_exception(reader_error);
    BOOST_REQUIRE(found);
    BOOST_CHECK_EQUAL(diff, 2U);
    BOOST_CHECK(signature == signature_a);
    BOOST_CHECK(handler.GetBestChainLock().getSig() == signature_b);
}
#endif

// The signed-height profile resolver is the single point that keeps signing
// and verification agreeing across the Q60 activation boundary. It must be
// one-way, exact at the boundary, and inert until both halves of the V2
// configuration are present.
BOOST_AUTO_TEST_CASE(chainlock_type_resolver)
{
    Consensus::Params params;
    params.llmqTypeChainLocks = Consensus::LLMQType::LLMQ_400_60;

    // No V2 configured: the legacy type at every height.
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 0) == Consensus::LLMQType::LLMQ_400_60);
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 1000000) == Consensus::LLMQType::LLMQ_400_60);

    // A V2 type without an activation height must never fire.
    params.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 1000000) == Consensus::LLMQType::LLMQ_400_60);

    // The boundary is exact and one-way.
    params.nChainLocksV2ActivationHeight = 3240;
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 3239) == Consensus::LLMQType::LLMQ_400_60);
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 3240) == Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 1000000) == Consensus::LLMQType::LLMQ_DEFCON);

    // An activation height without a V2 type is a half-written configuration
    // and must fail closed to the legacy profile.
    params.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_NONE;
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 1000000) == Consensus::LLMQType::LLMQ_400_60);
}

// The pause over the formation lead. In [activation - lead, activation) the
// fleet is split and both halves still sign with the legacy profile, so an
// upgraded node must neither sign nor accept a lock signed at those heights.
// Height-only and one-way like the resolver; inert until both halves of the V2
// configuration are present; and the lead it pauses over is the same number
// formation opens on, read from the same place.
BOOST_AUTO_TEST_CASE(chainlock_pause_covers_exactly_the_formation_lead)
{
    Consensus::Params params;
    params.llmqTypeChainLocks = Consensus::LLMQType::LLMQ_400_60;

    // Nothing scheduled: no lead, never paused.
    BOOST_CHECK_EQUAL(llmq::ChainLocksV2FormationLead(params), 0);
    BOOST_CHECK(!llmq::IsChainLockPaused(params, 0));
    BOOST_CHECK(!llmq::IsChainLockPaused(params, 1000000));

    // Half a configuration is still nothing.
    params.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
    BOOST_CHECK_EQUAL(llmq::ChainLocksV2FormationLead(params), 0);
    BOOST_CHECK(!llmq::IsChainLockPaused(params, 1000000));

    // Scheduled: the lead is (signingActiveQuorumCount + 1) * dkgInterval of
    // llmq_defcon, 5 * 24, and the window is closed at the bottom, open at the
    // top -- the activation height itself is V2 territory, not paused.
    params.nChainLocksV2ActivationHeight = 3240;
    BOOST_CHECK_EQUAL(llmq::ChainLocksV2FormationLead(params), 120);
    BOOST_CHECK(!llmq::IsChainLockPaused(params, 3119));
    BOOST_CHECK(llmq::IsChainLockPaused(params, 3120));
    BOOST_CHECK(llmq::IsChainLockPaused(params, 3200));
    BOOST_CHECK(llmq::IsChainLockPaused(params, 3239));
    BOOST_CHECK(!llmq::IsChainLockPaused(params, 3240));
    BOOST_CHECK(!llmq::IsChainLockPaused(params, 1000000));

    // The resolver still names the legacy profile throughout the window: a
    // lock signed there IS verifiable, which is exactly why the pause exists.
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 3120) == Consensus::LLMQType::LLMQ_400_60);
    BOOST_CHECK(llmq::GetChainLocksLLMQType(params, 3239) == Consensus::LLMQType::LLMQ_400_60);

    // A height with no profile: fail closed, no pause and no lead.
    params.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_NONE;
    BOOST_CHECK_EQUAL(llmq::ChainLocksV2FormationLead(params), 0);
    BOOST_CHECK(!llmq::IsChainLockPaused(params, 3200));
}

// The Q60 profile's defining properties, pinned so a later edit cannot
// silently lose what the profile was selected for.
BOOST_AUTO_TEST_CASE(q60_profile_shape)
{
    const Consensus::LLMQParams* q60{nullptr};
    for (const auto& p : Consensus::available_llmqs) {
        if (p.type == Consensus::LLMQType::LLMQ_DEFCON) {
            q60 = &p;
        }
    }
    BOOST_REQUIRE(q60 != nullptr);

    BOOST_CHECK_EQUAL(q60->size, 60);
    BOOST_CHECK_EQUAL(q60->minSize, 44);
    BOOST_CHECK_EQUAL(q60->threshold, 41);

    // Two disjoint signer sets can never both reach the threshold: a
    // partition pauses finality instead of forking it.
    BOOST_CHECK(2 * q60->threshold > q60->size);
    BOOST_CHECK(q60->threshold <= q60->minSize);
    BOOST_CHECK(q60->minSize <= q60->size);

    // Marking a member bad takes a supermajority of the quorum, not the three
    // votes the inherited devnet profiles accepted.
    BOOST_CHECK_EQUAL(q60->dkgBadVotesThreshold, 48);
    BOOST_CHECK(q60->dkgBadVotesThreshold <= q60->size);

    // The bound that survives review. A threshold at or below the Byzantine
    // minority would let that minority alone expel honest members and have
    // them PoSe-punished, since exclusion from validMembers is what the
    // punishment loop acts on.
    //
    // There is deliberately no upper bound here. An earlier reading derived one
    // from minSize -- at 44 seated only 43 can vote, so 48 cannot fire -- and
    // concluded that expulsion becomes impossible when most needed. It does
    // not: a member that sends no contribution is marked bad by every peer
    // independently at dkgsession.cpp:458, with no vote cast, and one
    // unanswered complaint is enough at :919. What this threshold governs is
    // narrower and worth keeping high: how many accusers condemn a member
    // before it is allowed to justify itself.
    BOOST_CHECK(q60->dkgBadVotesThreshold > q60->size / 3);

    // The mining window must start after the last DKG phase.
    BOOST_CHECK(q60->dkgMiningWindowStart >= 5 * q60->dkgPhaseBlocks);
    BOOST_CHECK(q60->dkgMiningWindowEnd > q60->dkgMiningWindowStart);
    BOOST_CHECK(q60->dkgMiningWindowEnd < q60->dkgInterval);
}

// The bad-votes resolver carries the same obligation as the ChainLock one:
// every member of a DKG session must resolve the same threshold from the
// quorum height alone. A member that resolves a different one computes a
// different valid-member set, and the session then agrees on no commitment at
// all -- which is why this is height-only and one-way rather than a flag.
BOOST_AUTO_TEST_CASE(dkg_bad_votes_threshold_resolver)
{
    Consensus::Params params;
    Consensus::LLMQParams profile{};
    profile.size = 400;
    profile.dkgBadVotesThreshold = 30;

    // A profile carrying no revision keeps its value at every height, even
    // once the network has an activation height.
    BOOST_CHECK_EQUAL(llmq::GetDkgBadVotesThreshold(params, profile, 0), 30);
    params.nDkgBadVotesV2ActivationHeight = 7416;
    BOOST_CHECK_EQUAL(llmq::GetDkgBadVotesThreshold(params, profile, 1000000), 30);

    // A revision on a network that never activates it must never fire.
    const Consensus::Params never{};
    profile.dkgBadVotesThresholdV2 = 300;
    BOOST_CHECK_EQUAL(llmq::GetDkgBadVotesThreshold(never, profile, 1000000), 30);

    // The boundary is exact, and it only ever moves forwards.
    BOOST_CHECK_EQUAL(llmq::GetDkgBadVotesThreshold(params, profile, 7415), 30);
    BOOST_CHECK_EQUAL(llmq::GetDkgBadVotesThreshold(params, profile, 7416), 300);
    BOOST_CHECK_EQUAL(llmq::GetDkgBadVotesThreshold(params, profile, 1000000), 300);
}

// What every profile does or does not revise, pinned.
//
// A zero is the deliberate "no revision", and it is also what a profile gets
// when a designated-initializer literal simply does not name the field -- so
// the danger is not a wrong number but a plausible one. Anything non-zero has
// to raise the threshold and has to stay reachable, because a bad-votes value
// that is too low is precisely what this revision exists to remove.
BOOST_AUTO_TEST_CASE(bad_votes_revisions_are_sane)
{
    const Consensus::LLMQParams* p400{nullptr};
    for (const auto& p : Consensus::available_llmqs) {
        if (p.dkgBadVotesThresholdV2 != 0) {
            BOOST_CHECK_MESSAGE(p.dkgBadVotesThresholdV2 > p.dkgBadVotesThreshold,
                                std::string(p.name) + " revises its bad-votes threshold downwards");
            BOOST_CHECK_MESSAGE(p.dkgBadVotesThresholdV2 <= p.size,
                                std::string(p.name) + " cannot reach its revised bad-votes threshold");
        }
        if (p.type == Consensus::LLMQType::LLMQ_400_60) {
            p400 = &p;
        }
    }
    BOOST_REQUIRE(p400 != nullptr);

    // 30 of 400 is 7.5% -- the same disproportion that made 3-of-50 the devnet
    // ban-wave engine. 300 is the upstream value, and the one llmq_400_85 in
    // this same table has carried all along.
    BOOST_CHECK_EQUAL(p400->dkgBadVotesThreshold, 30);
    BOOST_CHECK_EQUAL(p400->dkgBadVotesThresholdV2, 300);
}

// Formation of the switchover profile is keyed on the activation height alone.
// It used to be keyed on the network name as well, which made the height
// unusable anywhere but devnet: a network could name the switchover, register
// the profile and set the height, and still never form a single quorum -- so at
// the height the resolver moved onto a profile with nothing to sign, and
// ChainLocks stopped with nothing in the configuration to explain it.
BOOST_AUTO_TEST_CASE(q60_formation_lead)
{
    const Consensus::LLMQParams* q60{nullptr};
    for (const auto& p : Consensus::available_llmqs) {
        if (p.type == Consensus::LLMQType::LLMQ_DEFCON) {
            q60 = &p;
        }
    }
    BOOST_REQUIRE(q60 != nullptr);

    // Quorums must exist by the time the resolver flips, so formation opens a
    // whole signing set of DKG cycles earlier -- and not one block before that,
    // because a commitment of a type old binaries do not know forks them off.
    // That quiet stretch is the window a fleet has to finish upgrading in.
    const int lead = (q60->signingActiveQuorumCount + 1) * q60->dkgInterval;
    BOOST_CHECK_EQUAL(lead, 120);
    BOOST_CHECK(lead > q60->signingActiveQuorumCount * q60->dkgInterval);
}

// A network that has not scheduled the switchover leaves the height
// unreachable, and nothing may key off that value arithmetically: the guard has
// to read it as "never" before it is used, or the lead subtraction alone would
// open formation on every network at once.
BOOST_AUTO_TEST_CASE(unset_switchover_height_never_forms)
{
    ArgsManager args;
    for (const std::string& chain : {CBaseChainParams::TESTNET, CBaseChainParams::REGTEST}) {
        const auto params = CreateChainParams(args, chain);
        const auto& consensus = params->GetConsensus();
        BOOST_CHECK_MESSAGE(consensus.nChainLocksV2ActivationHeight == std::numeric_limits<int>::max(),
                            chain + " has scheduled the Q60 switchover; this test needs updating "
                                    "and so does every deployment plan that assumed it had not");
        BOOST_CHECK_MESSAGE(consensus.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_NONE,
                            chain + " names a Q60 switchover profile without a height");
    }
}

// Mainnet has scheduled the switchover: the height and the profile are set
// together, the height sits on the Q60 DKG grid so that formation opens a whole
// lead ahead of it, and the resolver flips exactly there and one-way.
BOOST_AUTO_TEST_CASE(mainnet_switchover_is_scheduled)
{
    ArgsManager args;
    const auto params = CreateChainParams(args, CBaseChainParams::MAIN);
    const auto& consensus = params->GetConsensus();

    BOOST_CHECK_EQUAL(consensus.nChainLocksV2ActivationHeight, RELEASE_H);
    BOOST_CHECK(consensus.llmqTypeChainLocksV2 == Consensus::LLMQType::LLMQ_DEFCON);
    const auto q60 = params->GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_REQUIRE(q60.has_value());
    BOOST_CHECK_EQUAL(RELEASE_H % q60->dkgInterval, 0);

    BOOST_CHECK(llmq::GetChainLocksLLMQType(consensus, RELEASE_H - 1) == consensus.llmqTypeChainLocks);
    BOOST_CHECK(llmq::GetChainLocksLLMQType(consensus, RELEASE_H) == Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_CHECK(llmq::GetChainLocksLLMQType(consensus, 1000000000) == Consensus::LLMQType::LLMQ_DEFCON);
}

// The startup coherence check. Each of these configurations is one somebody can
// write while believing they have deployed the switchover, and each fails in a
// way the chain, not the log, would report.
BOOST_AUTO_TEST_CASE(llmq_configuration_coherence)
{
    ArgsManager args;
    static constexpr int UNSET = std::numeric_limits<int>::max();

    // A devnet is named, and reads its name from the global args while it is
    // being built -- the same dance pos_kernel_tests does, held by a guard so
    // a failing check below cannot leave the flag set for the next suite.
    struct DevNetArg {
        DevNetArg() { gArgs.SoftSetBoolArg("-devnet", true); }
        ~DevNetArg() { gArgs.ForceRemoveArg("devnet"); }
    } devnet_arg;

    // Everything this binary ships is coherent as configured.
    for (const std::string& chain : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET,
                                     CBaseChainParams::DEVNET, CBaseChainParams::REGTEST}) {
        BOOST_CHECK_NO_THROW(CreateChainParams(args, chain));
    }

    // A switchover onto a profile the network does not register. GetLLMQ then
    // answers nullopt and its consumers assert on it, so the first CLSIG at or
    // above the height aborts the process -- and a peer supplies that CLSIG.
    // Regtest is the network that registers llmq_defcon only when asked to;
    // mainnet and testnet have carried it dormant since the v23 bundle.
    {
        auto params = CreateChainParams(args, CBaseChainParams::REGTEST);
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        BOOST_REQUIRE(!params->GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON).has_value());
        consensus.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
        consensus.nChainLocksV2ActivationHeight = 1000;
        BOOST_CHECK_THROW(CheckLLMQConfiguration(*params), std::runtime_error);
    }

    // On mainnet the same edit passes this check, because the profile is
    // registered -- and is refused one layer up, by CheckV23ActivationBundle,
    // as a partial schedule: one gate of nine, on a release network.
    {
        auto params = CreateChainParams(args, CBaseChainParams::MAIN);
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        BOOST_REQUIRE(params->GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON).has_value());
        consensus.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
        consensus.nChainLocksV2ActivationHeight = 1008; // on the DKG grid, so only the pairing is at fault
        BOOST_CHECK_NO_THROW(CheckLLMQConfiguration(*params));
        BOOST_CHECK_THROW(CheckV23ActivationBundle(consensus, CBaseChainParams::MAIN), std::runtime_error);
    }

    const auto devnet = [&]() { return CreateChainParams(args, CBaseChainParams::DEVNET); };
    BOOST_REQUIRE(devnet()->GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON).has_value());

    // A profile with no height never activates.
    {
        auto params = devnet();
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        consensus.nChainLocksV2ActivationHeight = UNSET;
        consensus.llmqTypeDIP0024InstantSendV2 = Consensus::LLMQType::LLMQ_NONE;
        consensus.nInstantSendV2ActivationHeight = UNSET;
        BOOST_CHECK_THROW(CheckLLMQConfiguration(*params), std::runtime_error);
    }

    // A height with no profile quietly keeps the legacy one.
    {
        auto params = devnet();
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        consensus.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_NONE;
        BOOST_CHECK_THROW(CheckLLMQConfiguration(*params), std::runtime_error);
    }

    // InstantSend cannot move onto the switchover profile before the switchover
    // itself: below that height the quorums it would sign on do not exist yet.
    {
        auto params = devnet();
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        consensus.nInstantSendV2ActivationHeight = consensus.nChainLocksV2ActivationHeight - 1;
        BOOST_CHECK_THROW(CheckLLMQConfiguration(*params), std::runtime_error);
    }

    // Equal heights are allowed: the quorums have been forming since the lead.
    {
        auto params = devnet();
        auto& consensus = const_cast<Consensus::Params&>(params->GetConsensus());
        consensus.nInstantSendV2ActivationHeight = consensus.nChainLocksV2ActivationHeight;
        BOOST_CHECK_NO_THROW(CheckLLMQConfiguration(*params));
    }
}

// The decision itself, on a network that is not devnet.
//
// This is the property the old guard denied: it returned false for every
// network but devnet before it ever read the height, so no mainnet
// configuration could open formation. Regtest stands in for "some network that
// scheduled the switchover" -- what matters is only that it is not devnet, so
// the pre-fix code would answer false at every height below.
BOOST_FIXTURE_TEST_CASE(formation_follows_the_height_not_the_network, RegTestingSetup)
{
    using namespace llmq;
    BOOST_REQUIRE(Params().NetworkIDString() != CBaseChainParams::DEVNET);

    const CBlockIndex* tip = m_node.chainman->ActiveTip();
    BOOST_REQUIRE(tip != nullptr);

    Consensus::Params& consensus = const_cast<Consensus::Params&>(Params().GetConsensus());

    // Put everything back however this case ends: these params are global and
    // outlive the test.
    struct Restore {
        Consensus::Params& c;
        const std::vector<Consensus::LLMQParams> llmqs;
        const Consensus::LLMQType type;
        const int height;
        explicit Restore(Consensus::Params& params) :
            c(params), llmqs(params.llmqs), type(params.llmqTypeChainLocksV2),
            height(params.nChainLocksV2ActivationHeight) {}
        ~Restore() {
            c.llmqs = llmqs;
            c.llmqTypeChainLocksV2 = type;
            c.nChainLocksV2ActivationHeight = height;
        }
    } restore{consensus};

    // Register the profile the way AddLLMQ would, and schedule the switchover.
    BOOST_REQUIRE(!Params().GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON).has_value());
    for (const auto& profile : Consensus::available_llmqs) {
        if (profile.type == Consensus::LLMQType::LLMQ_DEFCON) {
            consensus.llmqs.push_back(profile);
        }
    }
    const auto q60 = Params().GetLLMQ(Consensus::LLMQType::LLMQ_DEFCON);
    BOOST_REQUIRE(q60.has_value());
    consensus.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;

    const int lead = (q60->signingActiveQuorumCount + 1) * q60->dkgInterval;
    const int next = tip->nHeight + 1;

    // Scheduled, but the lead has not been reached: still closed.
    consensus.nChainLocksV2ActivationHeight = next + lead + 1;
    BOOST_CHECK(!IsQuorumTypeEnabledInternal(Consensus::LLMQType::LLMQ_DEFCON, tip));

    // Exactly at the lead: open. Under the network-name guard this was false,
    // and would have stayed false all the way past the activation height.
    consensus.nChainLocksV2ActivationHeight = next + lead;
    BOOST_CHECK(IsQuorumTypeEnabledInternal(Consensus::LLMQType::LLMQ_DEFCON, tip));

    // Past the switchover it stays open -- the profile has to keep forming the
    // quorums that sign after it.
    consensus.nChainLocksV2ActivationHeight = next - 1;
    BOOST_CHECK(IsQuorumTypeEnabledInternal(Consensus::LLMQType::LLMQ_DEFCON, tip));

    // And an unscheduled network never forms it, however it is registered.
    consensus.nChainLocksV2ActivationHeight = std::numeric_limits<int>::max();
    BOOST_CHECK(!IsQuorumTypeEnabledInternal(Consensus::LLMQType::LLMQ_DEFCON, tip));
}

// Which ChainLock may replace the one held as best. The rule has to answer
// before anything is recorded, because a refusal that has already written
// itself down is worse than no rule at all: the refused signature then stands
// as the node's best ChainLock, every later lock at that height is dropped as
// old news -- the correct one included -- and ConnectBlock stops checking
// superblock payments up to that height because it believes the chain is
// locked that far.
BOOST_AUTO_TEST_CASE(chainlock_supersedes_best)
{
    const auto sig = [](int height) {
        return llmq::CChainLockSig(height, uint256::ONE, CBLSSignature{});
    };
    const llmq::CChainLockSig none{};
    BOOST_REQUIRE(none.IsNull());

    // Nothing held yet: anything with a known-consistent block is an improvement.
    BOOST_CHECK(llmq::ChainLockSupersedesBest(1, none, nullptr));
    BOOST_CHECK(llmq::ChainLockSupersedesBest(1000000, none, nullptr));

    // Held at 5000: only strictly higher wins. Equal heights lose, which is
    // what keeps the first lock seen at a height from being displaced by a
    // second one naming a different block.
    const llmq::CChainLockSig best = sig(5000);
    BOOST_CHECK(!llmq::ChainLockSupersedesBest(4999, best, nullptr));
    BOOST_CHECK(!llmq::ChainLockSupersedesBest(5000, best, nullptr));
    BOOST_CHECK(llmq::ChainLockSupersedesBest(5001, best, nullptr));

    // A block we do know about must sit exactly where the lock says it does.
    CBlockIndex index;
    index.nHeight = 5001;
    BOOST_CHECK(llmq::ChainLockSupersedesBest(5001, best, &index));
    BOOST_CHECK(!llmq::ChainLockSupersedesBest(5002, best, &index));
    BOOST_CHECK(!llmq::ChainLockSupersedesBest(6000, best, &index));

    // The mismatch is refused even when there is no best lock to compare
    // against, so a node starting cold cannot be seeded with one.
    BOOST_CHECK(!llmq::ChainLockSupersedesBest(4000, none, &index));
    BOOST_CHECK(llmq::ChainLockSupersedesBest(5001, none, &index));

    // An unknown block is not a disagreement: the lock is kept and relayed, and
    // the header arriving later is what ties it to a height.
    BOOST_CHECK(llmq::ChainLockSupersedesBest(9999, best, nullptr));

    // Both refusals at once still refuse.
    CBlockIndex low;
    low.nHeight = 10;
    BOOST_CHECK(!llmq::ChainLockSupersedesBest(4000, best, &low));
}

// A stale CLSIG is intentionally remembered even though its signature need
// not be verified: a best lock already makes it unable to supersede anything,
// and retaining the announcement suppresses repeated requests for it.
BOOST_FIXTURE_TEST_CASE(stale_chainlocks_are_remembered_for_duplicate_suppression, TestingSetup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;
    handler.CheckActiveState();
    const auto best = TestChainLock(100, 1);
    llmq::ChainLocksTestAccess::SetBest(handler, best, ::SerializeHash(best));

    BOOST_CHECK_EQUAL(llmq::ChainLocksTestAccess::SeenCacheSize(handler), 0U);

    for (uint32_t i = 0; i < 10; ++i) {
        const auto stale = TestChainLock(100, 1000 + i);
        const auto hash = ::SerializeHash(stale);

        [[maybe_unused]] const auto result = handler.ProcessNewChainLock(/*from=*/-1, stale, hash);

        BOOST_CHECK(handler.AlreadyHave(CInv{MSG_CLSIG, hash}));
        BOOST_CHECK_EQUAL(llmq::ChainLocksTestAccess::SeenCacheSize(handler), static_cast<size_t>(i) + 1U);
    }
}

BOOST_FIXTURE_TEST_CASE(seen_chainlock_cache_is_bounded, TestingSetup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;
    handler.CheckActiveState();
    const auto best = TestChainLock(std::numeric_limits<int>::max(), 2);
    llmq::ChainLocksTestAccess::SetBest(handler, best, ::SerializeHash(best));
    const size_t max_seen_chainlocks = llmq::ChainLocksTestAccess::SeenCacheMaxSize(handler);
    BOOST_REQUIRE_EQUAL(max_seen_chainlocks, 2048U);

    for (size_t i = 0; i <= max_seen_chainlocks; ++i) {
        const auto stale = TestChainLock(std::numeric_limits<int>::max(), static_cast<uint32_t>(2000 + i));
        [[maybe_unused]] const auto result = handler.ProcessNewChainLock(/*from=*/-1, stale, ::SerializeHash(stale));
        BOOST_CHECK_LE(llmq::ChainLocksTestAccess::SeenCacheSize(handler), max_seen_chainlocks);
    }

    BOOST_CHECK_EQUAL(llmq::ChainLocksTestAccess::SeenCacheSize(handler), 1024U);
}

// Once bounded-cache pruning or 24-hour ageing has dropped an announcement,
// the best ChainLock still belongs to the handler and must remain an
// AlreadyHave match. ForgetSeen models that cache miss; the two tests above
// exercise the insertion and bound independently.
BOOST_FIXTURE_TEST_CASE(best_chainlock_is_already_have_after_seen_cache_miss, TestingSetup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;
    handler.CheckActiveState();
    const auto best = TestChainLock(100, 3);
    const auto hash = ::SerializeHash(best);
    llmq::ChainLocksTestAccess::SetBest(handler, best, hash);

    // The normal stale path records the best announcement in the seen cache.
    [[maybe_unused]] const auto result = handler.ProcessNewChainLock(/*from=*/-1, best, hash);
    BOOST_CHECK_EQUAL(llmq::ChainLocksTestAccess::SeenCacheSize(handler), 1U);
    BOOST_CHECK(handler.AlreadyHave(CInv{MSG_CLSIG, hash}));

    llmq::ChainLocksTestAccess::ForgetSeen(handler, hash);
    BOOST_CHECK_EQUAL(llmq::ChainLocksTestAccess::SeenCacheSize(handler), 0U);
    BOOST_CHECK(handler.AlreadyHave(CInv{MSG_CLSIG, hash}));
}

// Stop() is the last point in shutdown that can wait for a running callback: after it the owners
// the callback borrows are released, and this handler is destroyed under cs_main, which the
// callback takes too. So the worker has to be gone when Stop() returns.
BOOST_FIXTURE_TEST_CASE(stop_waits_for_the_running_callback, TestingSetup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;

    // Owned by the callback too: with a wrong Stop() it can outlive this test case.
    struct CallbackState {
        std::promise<void> started;
        std::promise<void> release;
        std::atomic<bool> done{false};
    };
    auto callback = std::make_shared<CallbackState>();
    auto callback_started = callback->started.get_future();
    llmq::ChainLocksTestAccess::RunOnWorker(handler, [callback, released = callback->release.get_future().share()] {
        callback->started.set_value();
        released.wait();
        WITH_LOCK(cs_main, callback->done = true);
    });
    callback_started.wait();
    BOOST_CHECK(llmq::ChainLocksTestAccess::IsWorkerRunning(handler));

    std::promise<void> stop_returned;
    auto stop_returned_future = stop_returned.get_future();
    std::thread stopper{[&] {
        handler.Stop();
        stop_returned.set_value();
    }};

    // A correct Stop() cannot return while the callback runs, however long this waits. The wait
    // only gives a wrong Stop() time to return, so a slow machine can miss the bug but cannot
    // fail a correct build.
    const bool returned_during_callback{stop_returned_future.wait_for(std::chrono::milliseconds{250}) ==
                                        std::future_status::ready};
    BOOST_CHECK(!returned_during_callback);
    BOOST_CHECK(!callback->done);

    callback->release.set_value();
    stopper.join();
    BOOST_CHECK(callback->done);
    BOOST_CHECK(!llmq::ChainLocksTestAccess::IsWorkerRunning(handler));

    // Nothing is left to wait for: this returns at once, and so does the destructor's stop().
    handler.Stop();
}

namespace {
//! A sibling of `tip`: the same block with another coinbase script, so another hash, with valid proof of work.
CBlock SiblingOf(const CBlockIndex* tip)
{
    CBlock sibling;
    BOOST_REQUIRE(ReadBlockFromDisk(sibling, tip, Params().GetConsensus()));
    CMutableTransaction coinbase{*sibling.vtx[0]};
    coinbase.vin[0].scriptSig << OP_TRUE;
    sibling.vtx[0] = MakeTransactionRef(coinbase);
    sibling.hashMerkleRoot = BlockMerkleRoot(sibling);
    while (!CheckProofOfWork(sibling.GetHash(), sibling.nBits, Params().GetConsensus())) ++sibling.nNonce;
    BOOST_REQUIRE(sibling.GetHash() != tip->GetBlockHash());
    return sibling;
}

//! One headers message from `peer`, as on the wire: each header followed by a transaction count of zero.
void SendHeaders(PeerManager& peerman, CNode& peer, const std::vector<CBlockHeader>& headers)
    EXCLUSIVE_LOCKS_REQUIRED(NetEventsInterface::g_msgproc_mutex)
{
    CDataStream payload{SER_NETWORK, PROTOCOL_VERSION};
    WriteCompactSize(payload, headers.size());
    for (const auto& header : headers) {
        payload << header;
        WriteCompactSize(payload, 0);
    }
    SendMessage(peerman, peer, NetMsgType::HEADERS, std::move(payload));
}
} // namespace

// A block that lost to a ChainLock before its data came in is not asked for: it would be refused, and the peer that sends it,
// which may only not have seen the lock yet, would pay 10 points for it and be asked again. What it stands on still is.
BOOST_FIXTURE_TEST_CASE(block_that_lost_to_a_chainlock_is_not_asked_for, TestChain100Setup)
{
    auto& chainman = *Assert(m_node.chainman);
    CChainState& chainstate = chainman.ActiveChainstate();
    // A block on the tip, two on top of it, and one on top of the second of these, all by their headers only. The first of the two
    // gets a ChainLock.
    const auto on_top_of = [&](const CBlockHeader& below, uint32_t later) {
        CBlockHeader header{below};
        header.hashPrevBlock = below.GetHash();
        header.nTime = below.nTime + later;
        while (!CheckProofOfWork(header.GetHash(), header.nBits, Params().GetConsensus())) ++header.nNonce;
        return header;
    };
    const CBlockHeader parent{CreateBlock({}, CScript{} << OP_1, chainstate).GetBlockHeader()};
    const CBlockHeader winner{on_top_of(parent, 1)};
    const CBlockHeader loser{on_top_of(parent, 2)};
    const CBlockHeader on_loser{on_top_of(loser, 1)};
    BlockValidationState state;
    BOOST_REQUIRE(chainman.ProcessNewBlockHeaders({parent, winner, loser, on_loser}, state, Params()));
    const CBlockIndex* winner_index{WITH_LOCK(cs_main, return chainman.m_blockman.LookupBlockIndex(winner.GetHash()))};
    const CBlockIndex* loser_index{WITH_LOCK(cs_main, return chainman.m_blockman.LookupBlockIndex(loser.GetHash()))};
    llmq::ChainLocksTestAccess::LockAt(*Assert(m_node.llmq_ctx)->clhandler, winner_index);
    chainstate.EnforceBlock(state, winner_index);
    BOOST_REQUIRE(WITH_LOCK(cs_main, return loser_index->nStatus & BLOCK_CONFLICT_CHAINLOCK));

    // A connman and a peer manager of the case's own, for the handshake: the fixture's connman is a plain CConnman.
    auto connman = std::make_unique<ConnmanTestMsg>(0x1337, 0x1337, *m_node.addrman, *m_node.netgroupman);
    auto peerman = PeerManager::make(Params(), *connman, *m_node.addrman, m_node.banman.get(), chainman, *m_node.mempool,
                                     *m_node.mn_metaman, *m_node.mn_sync, *m_node.govman, *m_node.sporkman,
                                     /*mn_activeman=*/nullptr, m_node.dmnman, m_node.cj_ctx, m_node.llmq_ctx,
                                     m_node.dslman, /*ignore_incoming_txs=*/false);
    CConnman::Options options;
    options.m_msgproc = peerman.get();
    connman->Init(options);

    LOCK(NetEventsInterface::g_msgproc_mutex);
    NodeId id{0};
    using Heights = std::vector<int>;
    // The heights of the blocks that a new peer is asked for once it has announced `block`, by its hash or by its header: at once,
    // and after the next round of the block download.
    const auto asked_for = [&](const CBlockHeader& block, bool by_header) EXCLUSIVE_LOCKS_REQUIRED(NetEventsInterface::g_msgproc_mutex) {
        CNode peer{/*id=*/id++,
                   /*sock=*/nullptr,
                   CAddress{},
                   /*nKeyedNetGroupIn=*/0,
                   /*nLocalHostNonceIn=*/0,
                   CAddress{},
                   /*addrNameIn=*/"",
                   ConnectionType::INBOUND,
                   /*inbound_onion=*/false};
        connman->Handshake(peer, /*successfully_connected=*/true, ServiceFlags(NODE_NETWORK), ServiceFlags(NODE_NETWORK),
                           PROTOCOL_VERSION, /*relay_txs=*/true);
        if (by_header) {
            SendHeaders(*peerman, peer, {block});
        } else {
            AnnounceInv(*peerman, peer, CInv{MSG_BLOCK, block.GetHash()});
        }
        CNodeStateStats at_once, later;
        BOOST_REQUIRE(peerman->GetNodeStateStats(peer.GetId(), at_once));
        BOOST_CHECK(peerman->SendMessages(&peer));
        BOOST_REQUIRE(peerman->GetNodeStateStats(peer.GetId(), later));
        peerman->FinalizeNode(peer);
        return std::make_pair(at_once.vHeightInFlight, later.vHeightInFlight);
    };
    const int below{winner_index->nHeight - 1};
    BOOST_CHECK(asked_for(loser, /*by_header=*/false) == std::make_pair(Heights{}, Heights{below}));
    BOOST_CHECK(asked_for(on_loser, /*by_header=*/true) == std::make_pair(Heights{below}, Heights{below})); // its header is not refused
    BOOST_CHECK(asked_for(winner, /*by_header=*/false) == std::make_pair(Heights{}, Heights{below, below + 1}));
    BOOST_CHECK(asked_for(winner, /*by_header=*/true) == std::make_pair(Heights{below, below + 1}, Heights{below, below + 1}));
}

// A header that comes without its block and conflicts with a ChainLock is refused without a block index entry:
// above the last proof-of-work block such a header costs nothing to make, and each entry would stay for good.
// A block's header is still recorded as conflicting, as before.
BOOST_FIXTURE_TEST_CASE(conflicting_header_without_its_block_leaves_no_entry, TestChain100Setup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;
    auto& chainman = *Assert(m_node.chainman);
    const CBlockIndex* tip{WITH_LOCK(cs_main, return chainman.ActiveChain().Tip())};
    llmq::ChainLocksTestAccess::LockAt(handler, tip);

    // A sibling of the locked tip.
    const CBlock sibling{SiblingOf(tip)};
    const uint256 hash{sibling.GetHash()};

    // The header alone: refused as conflicting, and no entry.
    BlockValidationState state;
    BOOST_CHECK(!chainman.ProcessNewBlockHeaders({sibling.GetBlockHeader()}, state, Params()));
    BOOST_CHECK(state.GetResult() == BlockValidationResult::BLOCK_CHAINLOCK);
    BOOST_CHECK(WITH_LOCK(cs_main, return chainman.m_blockman.LookupBlockIndex(hash)) == nullptr);

    // The block: refused, and recorded as conflicting, as before.
    chainman.ProcessNewBlock(Params(), std::make_shared<const CBlock>(sibling), /*force_processing=*/true, /*new_block=*/nullptr);
    const CBlockIndex* entry{WITH_LOCK(cs_main, return chainman.m_blockman.LookupBlockIndex(hash))};
    BOOST_REQUIRE(entry != nullptr);
    BOOST_CHECK(entry->nStatus & BLOCK_CONFLICT_CHAINLOCK);
    BOOST_CHECK_EQUAL(WITH_LOCK(cs_main, return chainman.ActiveChain().Tip()), tip);
}

// The same header from a peer, by a headers message or a compact block: refused for the ChainLock without an entry,
// so what that peer, not having seen the lock yet, announces on top of it cannot connect here. Those announcements
// are not held against it for the window, as after any header the limits on headers without blocks drop. A peer
// that sent no such header still pays for the same announcements: fifty of them reach the disconnection threshold.
BOOST_FIXTURE_TEST_CASE(announcements_on_a_header_refused_for_a_chainlock_are_not_held_against_the_peer, TestChain100Setup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;
    auto& chainman = *Assert(m_node.chainman);
    auto& peerman = *Assert(m_node.peerman);
    const CBlockIndex* tip{WITH_LOCK(cs_main, return chainman.ActiveChain().Tip())};
    llmq::ChainLocksTestAccess::LockAt(handler, tip);
    const CBlock sibling{SiblingOf(tip)};

    // Fifty headers, each on the one before, the first on the refused sibling: none of them can connect here.
    std::vector<CBlockHeader> on_top;
    uint256 prev{sibling.GetHash()};
    for (int i = 0; i < 50; ++i) {
        CBlockHeader header{sibling.GetBlockHeader()};
        header.hashPrevBlock = prev;
        header.nTime = sibling.nTime + 1 + i;
        on_top.push_back(header);
        prev = header.GetHash();
    }

    LOCK(NetEventsInterface::g_msgproc_mutex);
    auto by_headers{MakeTestPeer(101)};
    auto by_compact{MakeTestPeer(102)};
    auto fresh{MakeTestPeer(103)};
    const std::vector<CNode*> peers{by_headers.get(), by_compact.get(), fresh.get()};
    for (CNode* peer : peers) peerman.InitializeNode(*peer, NODE_NETWORK);

    SendHeaders(peerman, *by_headers, {sibling.GetBlockHeader()});
    CDataStream compact{SER_NETWORK, PROTOCOL_VERSION};
    compact << CBlockHeaderAndShortTxIDs{sibling};
    SendMessage(peerman, *by_compact, NetMsgType::CMPCTBLOCK, std::move(compact));
    // The conflict itself costs what it did before, and leaves no entry either way.
    BOOST_CHECK_EQUAL(MisbehaviorScore(peerman, *by_headers), 10);
    BOOST_CHECK_EQUAL(MisbehaviorScore(peerman, *by_compact), 10);
    BOOST_CHECK(WITH_LOCK(cs_main, return chainman.m_blockman.LookupBlockIndex(sibling.GetHash())) == nullptr);

    for (const auto& header : on_top) {
        for (CNode* peer : peers) SendHeaders(peerman, *peer, {header});
    }
    BOOST_CHECK_EQUAL(MisbehaviorScore(peerman, *by_headers), 10);
    BOOST_CHECK_EQUAL(MisbehaviorScore(peerman, *by_compact), 10);
    BOOST_CHECK_EQUAL(MisbehaviorScore(peerman, *fresh), 100);

    for (CNode* peer : peers) peerman.FinalizeNode(*peer);
}

namespace {
//! A proof-of-work block on `parent`, which need not be in the active chain, at `height`.
CBlock ChildOf(const CBlock& parent, int height)
{
    CBlock child{parent};
    CMutableTransaction coinbase{*child.vtx[0]};
    coinbase.vin[0].scriptSig = CScript{} << height << OP_1;
    child.vtx[0] = MakeTransactionRef(coinbase);
    child.hashPrevBlock = parent.GetHash();
    child.hashMerkleRoot = BlockMerkleRoot(child);
    child.nTime = parent.nTime + 1;
    child.nNonce = 1; // zero is the nonce of a proof-of-stake header
    while (!CheckProofOfWork(child.GetHash(), child.nBits, Params().GetConsensus())) ++child.nNonce;
    return child;
}

//! The node has a sibling of its tip, as a side block, when the tip gets a ChainLock. Then a block on top of the sibling
//! arrives: the node tries that branch, which has more work, the lock refuses it, and the node returns to its tip. Another
//! block on top of the sibling, which came before the lock, is invalid itself: its coinbase has a wrong height.
struct LostBranchSetup : public TestChain100Setup {
    ChainstateManager& chainman{*m_node.chainman};
    const CBlockIndex* const tip{WITH_LOCK(cs_main, return chainman.ActiveChain().Tip())};
    const CBlock sibling{SiblingOf(tip)};
    const CBlock child{ChildOf(sibling, tip->nHeight + 1)};
    const CBlock broken{ChildOf(sibling, tip->nHeight + 2)};
    const CBlockIndex* sibling_index{nullptr};
    const CBlockIndex* child_index{nullptr};
    const CBlockIndex* broken_index{nullptr};

    LostBranchSetup()
    {
        sibling_index = Process(sibling);
        BOOST_REQUIRE(sibling_index != nullptr);
        BOOST_REQUIRE_EQUAL(Marks(sibling_index), 0U);
        broken_index = Process(broken);
        BOOST_REQUIRE(broken_index != nullptr);
        BOOST_REQUIRE_EQUAL(Marks(broken_index), uint32_t{BLOCK_FAILED_VALID});
        llmq::ChainLocksTestAccess::LockAt(*m_node.llmq_ctx->clhandler, tip);
        child_index = Process(child);
        BOOST_REQUIRE(child_index != nullptr);
        BOOST_REQUIRE_EQUAL(WITH_LOCK(cs_main, return chainman.ActiveChain().Tip()), tip);
    }

    const CBlockIndex* Process(const CBlock& block)
    {
        chainman.ProcessNewBlock(Params(), std::make_shared<const CBlock>(block), /*force_processing=*/true, /*new_block=*/nullptr);
        return WITH_LOCK(cs_main, return chainman.m_blockman.LookupBlockIndex(block.GetHash()));
    }

    static uint32_t Marks(const CBlockIndex* index)
    {
        return WITH_LOCK(cs_main, return index->nStatus & (BLOCK_FAILED_MASK | BLOCK_CONFLICT_CHAINLOCK));
    }
};
} // namespace

// A block that lost to a ChainLock stays marked as one that failed, and so does what is on top of it. But a peer that has not
// seen the lock yet, and announces these, is not taken for one that sends invalid blocks: where it paid 100 points, it pays 10.
BOOST_FIXTURE_TEST_CASE(announcing_the_branch_that_lost_to_a_chainlock_costs_little, LostBranchSetup)
{
    BOOST_CHECK_EQUAL(Marks(sibling_index), uint32_t{BLOCK_FAILED_VALID});
    BOOST_CHECK_EQUAL(Marks(child_index), uint32_t{BLOCK_FAILED_CHILD});

    auto& peerman = *Assert(m_node.peerman);
    const auto header_on = [](const CBlock& block, const CBlockIndex* index) { return ChildOf(block, index->nHeight + 1).GetBlockHeader(); };
    const CBlockHeader on_child{header_on(child, child_index)}, on_broken{header_on(broken, broken_index)};
    LOCK(NetEventsInterface::g_msgproc_mutex);
    NodeId id{111};
    // What a new peer pays for the header, one that the node chose or one that came in by itself; also with 50 more headers that do not connect.
    const auto cost = [&](const CBlockHeader& header, ConnectionType type, int strangers = 0) EXCLUSIVE_LOCKS_REQUIRED(NetEventsInterface::g_msgproc_mutex) {
        auto peer{MakeTestPeer(id++, PROTOCOL_VERSION, type)};
        peerman.InitializeNode(*peer, NODE_NETWORK);
        SendHeaders(peerman, *peer, {header});
        for (int i{0}; i < strangers; ++i) {
            CBlockHeader stranger{header};
            stranger.hashPrevBlock = InsecureRand256();
            SendHeaders(peerman, *peer, {stranger});
        }
        const int score{MisbehaviorScore(peerman, *peer)};
        peerman.FinalizeNode(*peer);
        return score;
    };
    // The same for the block as a compact one
    const auto cost_of_compact = [&](const CBlock& block, ConnectionType type) EXCLUSIVE_LOCKS_REQUIRED(NetEventsInterface::g_msgproc_mutex) {
        auto peer{MakeTestPeer(id++, PROTOCOL_VERSION, type)};
        peerman.InitializeNode(*peer, NODE_NETWORK);
        CDataStream compact{SER_NETWORK, PROTOCOL_VERSION};
        compact << CBlockHeaderAndShortTxIDs{block};
        SendMessage(peerman, *peer, NetMsgType::CMPCTBLOCK, std::move(compact));
        const int score{MisbehaviorScore(peerman, *peer)};
        peerman.FinalizeNode(*peer);
        return score;
    };
    const auto out{ConnectionType::OUTBOUND_FULL_RELAY}, in{ConnectionType::INBOUND};

    for (const CBlock& known : {sibling, child}) {
        BOOST_CHECK_EQUAL(cost(known.GetBlockHeader(), out), 10);
        BOOST_CHECK_EQUAL(cost(known.GetBlockHeader(), in), 0);
        BOOST_CHECK_EQUAL(cost_of_compact(known, out), 0);
    }
    BOOST_CHECK_EQUAL(cost(on_child, out), 10);
    BOOST_CHECK_EQUAL(cost(on_child, in), 10);
    // Nothing of a known header is dropped, so what does not connect later is counted. A new one is: more may come on top of it.
    BOOST_CHECK_EQUAL(cost(sibling.GetBlockHeader(), in, /*strangers=*/50), 100);
    BOOST_CHECK_EQUAL(cost(on_child, in, /*strangers=*/50), 10);

    // A block with a fault of its own costs what it did, although the one below it lost.
    BOOST_CHECK_EQUAL(cost(broken.GetBlockHeader(), out), 100);
    BOOST_CHECK_EQUAL(cost(broken.GetBlockHeader(), in), 0);
    BOOST_CHECK_EQUAL(cost(on_broken, in), 100);

    // And that is what the lost ones would cost if they had failed for anything else.
    WITH_LOCK(cs_main, chainman.m_chainlock_losers.clear());
    BOOST_CHECK_EQUAL(cost(child.GetBlockHeader(), out), 100);
    BOOST_CHECK_EQUAL(cost(child.GetBlockHeader(), in), 0);
    BOOST_CHECK_EQUAL(cost_of_compact(child, out), 0);
    BOOST_CHECK_EQUAL(cost(on_child, in), 100);
}

// A later ChainLock on that branch makes the node follow it, as before, and nothing of it counts as having lost any more.
BOOST_FIXTURE_TEST_CASE(later_chainlock_on_the_branch_that_lost, LostBranchSetup)
{
    BOOST_CHECK_EQUAL(WITH_LOCK(cs_main, return chainman.m_chainlock_losers.count(sibling_index)), 1U);
    llmq::ChainLocksTestAccess::LockAt(*m_node.llmq_ctx->clhandler, child_index);
    BlockValidationState state;
    chainman.ActiveChainstate().EnforceBlock(state, child_index);
    BOOST_CHECK(chainman.ActiveChainstate().ActivateBestChain(state));
    BOOST_CHECK_EQUAL(WITH_LOCK(cs_main, return chainman.ActiveChain().Tip()), child_index);
    BOOST_CHECK(WITH_LOCK(cs_main, return chainman.m_chainlock_losers.empty()));
}

// A new block is built only on the best ChainLock's own chain: not on a tip below that lock, its block known or
// not, nor on a tip of another branch. With ChainLocks off or no lock yet, on any tip (after dash#8121).
BOOST_FIXTURE_TEST_CASE(a_block_is_built_only_on_the_best_chainlock_chain, TestingSetup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;
    // Heights 0-9 at [0, 9], with a fork of heights 5-7 off height 4 at [10, 12].
    std::vector<CBlockIndex> indexes(13);
    std::vector<uint256> hashes(indexes.size());
    for (size_t i = 0; i < indexes.size(); ++i) {
        hashes[i] = TestChainLockHash(static_cast<uint32_t>(i) + 1);
        indexes[i].phashBlock = &hashes[i];
        if (i > 0) indexes[i].pprev = &indexes[i == 10 ? 4 : i - 1];
        indexes[i].nHeight = indexes[i].pprev ? indexes[i].pprev->nHeight + 1 : 0;
        indexes[i].BuildSkip();
    }
    const CBlockIndex& tip = indexes[9];
    const CBlockIndex& fork_tip = indexes[12];

    llmq::ChainLocksTestAccess::SetEnabled(handler, true);
    BOOST_CHECK(handler.CanBuildOn(tip));

    llmq::ChainLocksTestAccess::LockAt(handler, &tip);
    BOOST_CHECK(handler.CanBuildOn(tip));
    BOOST_CHECK_MESSAGE(!handler.CanBuildOn(indexes[7]), "a block is built below the best ChainLock");
    BOOST_CHECK(!handler.CanBuildOn(fork_tip));

    llmq::ChainLocksTestAccess::LockAt(handler, &indexes[3]);
    BOOST_CHECK(handler.CanBuildOn(tip));
    BOOST_CHECK(handler.CanBuildOn(fork_tip));

    llmq::ChainLocksTestAccess::LockAt(handler, &fork_tip);
    BOOST_CHECK(handler.CanBuildOn(fork_tip));
    BOOST_CHECK_MESSAGE(!handler.CanBuildOn(tip), "a block is built on a chain without the locked block");

    // The locked block is not known yet, above the tip and at a height the tip's chain holds another block.
    const auto above{TestChainLock(10, 1000)};
    llmq::ChainLocksTestAccess::SetBest(handler, above, ::SerializeHash(above));
    BOOST_CHECK_MESSAGE(!handler.CanBuildOn(tip), "a block is built below a ChainLock whose block is unknown");
    const auto unknown{TestChainLock(6, 1000)};
    llmq::ChainLocksTestAccess::SetBest(handler, unknown, ::SerializeHash(unknown));
    BOOST_CHECK_MESSAGE(!handler.CanBuildOn(tip), "a block is built on a chain without the unknown locked block");

    llmq::ChainLocksTestAccess::SetEnabled(handler, false);
    BOOST_CHECK(handler.CanBuildOn(tip));
}

// Below the best ChainLock no template is built: generate gets an error that names the conflict, the minter gets
// no template and so nothing to stake on, without an error, and looks again shortly.
BOOST_FIXTURE_TEST_CASE(no_template_below_the_best_chainlock, TestChain100Setup)
{
    auto& handler = *Assert(m_node.llmq_ctx)->clhandler;
    CChainState& chainstate = m_node.chainman->ActiveChainstate();
    const int height{WITH_LOCK(cs_main, return chainstate.m_chain.Height())};
    const CScript script{CScript() << OP_TRUE};
    llmq::ChainLocksTestAccess::SetEnabled(handler, true);
    const auto above{TestChainLock(height + 1, 1000)};
    llmq::ChainLocksTestAccess::SetBest(handler, above, ::SerializeHash(above));

    bool refused{false};
    try {
        BlockAssembler{chainstate, m_node, *m_node.mempool, Params()}.CreateNewBlock(script);
    } catch (const std::runtime_error& e) {
        refused = std::string{e.what()}.find("would conflict with") != std::string::npos;
    }
    BOOST_CHECK_MESSAGE(refused, "a block is built on a tip below the best ChainLock");

    std::unique_ptr<CBlockTemplate> staked;
    BOOST_CHECK_NO_THROW(staked = BlockAssembler(chainstate, m_node, *m_node.mempool, Params()).CreateNewBlock(script, /*fProofOfStake=*/true));
    BOOST_CHECK_MESSAGE(staked == nullptr, "a block is staked on a tip below the best ChainLock");
}

BOOST_AUTO_TEST_SUITE_END()
