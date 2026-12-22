// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <chain.h>
#include <chainparams.h>
#include <compat/endian.h>
#include <consensus/validation.h>
#include <evo/evodb.h>
#include <evo/specialtx.h>
#include <hash.h>
#include <llmq/blockprocessor.h>
#include <llmq/commitment.h>
#include <llmq/context.h>
#include <llmq/options.h>
#include <llmq/quorums.h>
#include <primitives/block.h>
#include <uint256.h>
#include <validation.h>

#include <test/util/setup_common.h>

#include <boost/test/unit_test.hpp>

#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

BOOST_FIXTURE_TEST_SUITE(llmq_blockprocessor_tests, TestingSetup)

namespace {
constexpr auto TEST_TYPE = Consensus::LLMQType::LLMQ_50_60;
constexpr int TEST_SIZE = 50;

// A commitment carrying nothing but what the mineable-commitment bookkeeping
// reads: the quorum it belongs to and how many members signed it. Nothing here
// is verified -- AddMineableCommitment is reached only after Verify() has
// already passed, and the two competing commitments this test models are both
// consensus-valid.
llmq::CFinalCommitment MakeCommitment(const uint256& quorumHash, int signers)
{
    llmq::CFinalCommitment fqc;
    fqc.llmqType = TEST_TYPE;
    fqc.quorumHash = quorumHash;
    fqc.signers.assign(TEST_SIZE, false);
    fqc.validMembers.assign(TEST_SIZE, true);
    for (int i = 0; i < signers; ++i) {
        fqc.signers[i] = true;
    }
    assert(fqc.CountSigners() == signers);
    return fqc;
}

// A chain whose next block is the first one of the test quorums' mining window: DIP3 is active from 432, which
// is also where a DKG cycle starts, and the window opens ten blocks into it.
struct MiningWindowSetup : public TestChainSetup {
    static constexpr int CYCLE_START{432};
    uint256 next_hash{uint256S("77")};
    CBlockIndex next;

    MiningWindowSetup() : TestChainSetup(430)
    {
        for (int height{431}; height <= CYCLE_START + 9; ++height) {
            CreateAndProcessBlock({}, coinbaseKey);
            BOOST_REQUIRE_EQUAL(WITH_LOCK(::cs_main, return m_node.chainman->ActiveHeight()), height);
        }
        LOCK(::cs_main);
        next.pprev = m_node.chainman->ActiveTip();
        next.nHeight = next.pprev->nHeight + 1;
        next.phashBlock = &next_hash;
        next.BuildSkip();
    }

    llmq::CQuorumBlockProcessor& Processor() { return *Assert(Assert(m_node.llmq_ctx)->quorum_block_processor); }

    // How the next block is judged if it carries no commitment.
    std::string JudgeWithoutCommitment() EXCLUSIVE_LOCKS_REQUIRED(::cs_main)
    {
        BlockValidationState state;
        const bool ok{Processor().ProcessBlock(CBlock{}, &next, state, /*fJustCheck=*/true, /*fBLSChecks=*/false)};
        return ok ? "valid" : state.GetRejectReason();
    }

    // The records of the cycle's commitments, as connecting a block with them leaves them in the database (the
    // commitments here are null ones).
    void WriteMinedCommitments() EXCLUSIVE_LOCKS_REQUIRED(::cs_main)
    {
        const uint256 quorum_hash{next.GetAncestor(CYCLE_START)->GetBlockHash()};
        for (const Consensus::LLMQParams& params : llmq::GetEnabledQuorumParams(next.pprev)) {
            m_node.evodb->Write(std::make_pair(std::string{"q_mc"}, std::make_pair(params.type, quorum_hash)),
                                std::make_pair(llmq::CFinalCommitment{params, quorum_hash}, next_hash));
        }
    }

    // A network thread's lookups (CQuorumManager::GetQuorum): how many of the cycle's quorums have a commitment?
    size_t LookUp() EXCLUSIVE_LOCKS_REQUIRED(::cs_main)
    {
        const uint256 quorum_hash{next.GetAncestor(CYCLE_START)->GetBlockHash()};
        size_t found{0};
        for (const Consensus::LLMQParams& params : llmq::GetEnabledQuorumParams(next.pprev)) {
            found += Processor().HasMinedCommitment(params.type, quorum_hash);
        }
        return found;
    }
};
} // namespace

// Competing final commitments for one quorum are normal: members that saw
// different contributions produce different validMembers views, and each view
// that minSize members agree on becomes a commitment in its own right. The node
// keeps the one with the most signers, because that is the only discriminator
// the protocol offers between two otherwise valid commitments for the same slot.
//
// Superseding one used to leave the other behind. The reference into
// minableCommitmentsByQuorum was repointed at the new hash *before* it was used
// to erase, so the erase removed a key that had not been inserted yet and the
// displaced commitment stayed in minableCommitments -- served by
// GetMineableCommitmentByHash and never freed.
BOOST_AUTO_TEST_CASE(mineable_commitment_replacement_erases_the_old_one)
{
    BOOST_REQUIRE(m_node.llmq_ctx && m_node.llmq_ctx->quorum_block_processor);
    auto& blockprocessor = *m_node.llmq_ctx->quorum_block_processor;

    const uint256 quorumHash = uint256S("01");
    const auto weak = MakeCommitment(quorumHash, 4);
    const auto strong = MakeCommitment(quorumHash, 40);
    const uint256 weakHash = ::SerializeHash(weak);
    const uint256 strongHash = ::SerializeHash(strong);
    BOOST_REQUIRE(weakHash != strongHash);

    BOOST_CHECK(blockprocessor.AddMineableCommitment(weak).has_value());

    llmq::CFinalCommitment out;
    BOOST_CHECK(blockprocessor.GetMineableCommitmentByHash(weakHash, out));
    BOOST_CHECK_EQUAL(out.CountSigners(), 4);

    // The better commitment must take the slot, and be relayed for doing so.
    BOOST_CHECK(blockprocessor.AddMineableCommitment(strong).has_value());
    BOOST_CHECK(blockprocessor.GetMineableCommitmentByHash(strongHash, out));
    BOOST_CHECK_EQUAL(out.CountSigners(), 40);

    // The regression: the superseded commitment must be gone, not merely
    // unreferenced.
    BOOST_CHECK(!blockprocessor.GetMineableCommitmentByHash(weakHash, out));
}

// The other direction, which has always worked and must keep working: a weaker
// commitment arriving second changes nothing and is not relayed onward.
BOOST_AUTO_TEST_CASE(mineable_commitment_weaker_does_not_displace_stronger)
{
    BOOST_REQUIRE(m_node.llmq_ctx && m_node.llmq_ctx->quorum_block_processor);
    auto& blockprocessor = *m_node.llmq_ctx->quorum_block_processor;

    const uint256 quorumHash = uint256S("02");
    const auto strong = MakeCommitment(quorumHash, 40);
    const auto weak = MakeCommitment(quorumHash, 4);
    const uint256 strongHash = ::SerializeHash(strong);
    const uint256 weakHash = ::SerializeHash(weak);

    BOOST_CHECK(blockprocessor.AddMineableCommitment(strong).has_value());
    BOOST_CHECK(!blockprocessor.AddMineableCommitment(weak).has_value());

    llmq::CFinalCommitment out;
    BOOST_CHECK(blockprocessor.GetMineableCommitmentByHash(strongHash, out));
    BOOST_CHECK_EQUAL(out.CountSigners(), 40);
    BOOST_CHECK(!blockprocessor.GetMineableCommitmentByHash(weakHash, out));
}

// Equal signer counts are two different commitments for the same slot with
// nothing to choose between them. The first one seen is kept, and the second is
// not relayed -- otherwise two nodes could relay each other's copy forever.
BOOST_AUTO_TEST_CASE(mineable_commitment_equal_signers_keeps_the_first)
{
    BOOST_REQUIRE(m_node.llmq_ctx && m_node.llmq_ctx->quorum_block_processor);
    auto& blockprocessor = *m_node.llmq_ctx->quorum_block_processor;

    const uint256 quorumHash = uint256S("03");
    auto first = MakeCommitment(quorumHash, 10);
    auto second = MakeCommitment(quorumHash, 10);
    // Same signer count, a different set of signers -- which is what two
    // competing commitments for one slot actually look like. quorumIndex is not
    // usable here: this commitment version is the NON_INDEXED one, so the field
    // is not serialised and both would hash identically.
    second.signers[0] = false;
    second.signers[10] = true;
    const uint256 firstHash = ::SerializeHash(first);
    const uint256 secondHash = ::SerializeHash(second);
    BOOST_REQUIRE(firstHash != secondHash);

    BOOST_CHECK(blockprocessor.AddMineableCommitment(first).has_value());
    BOOST_CHECK(!blockprocessor.AddMineableCommitment(second).has_value());

    llmq::CFinalCommitment out;
    BOOST_CHECK(blockprocessor.GetMineableCommitmentByHash(firstHash, out));
    BOOST_CHECK(!blockprocessor.GetMineableCommitmentByHash(secondHash, out));
}

namespace {
// A block with one quorum commitment transaction, with the commitment as its payload or with no payload
CBlock MakeCommitmentBlock(const std::optional<llmq::CFinalCommitment>& commitment)
{
    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_QUORUM_COMMITMENT;
    if (commitment) {
        llmq::CFinalCommitmentTxPayload payload;
        payload.commitment = *commitment;
        SetTxPayload(tx, payload);
    }
    CBlock block;
    block.vtx.push_back(MakeTransactionRef(tx));
    return block;
}
} // namespace

// A block that has been connected takes the commitment held for its quorum out of the mineable ones, also when that is
// another one than the block's, and no other quorum's.
BOOST_AUTO_TEST_CASE(connected_block_removes_the_commitments_of_its_quorums_only)
{
    auto& blockprocessor = *Assert(Assert(m_node.llmq_ctx)->quorum_block_processor);
    const auto mined = MakeCommitment(uint256S("0a"), 5);
    const auto other_quorum = MakeCommitment(uint256S("0b"), 5);
    const auto competing_mined = MakeCommitment(uint256S("0c"), 5);
    const auto competing_held = MakeCommitment(uint256S("0c"), 6);
    for (const auto& commitment : {mined, other_quorum, competing_held}) {
        BOOST_REQUIRE(blockprocessor.AddMineableCommitment(commitment).has_value());
    }
    CBlockIndex index;
    index.nHeight = Params().GetConsensus().DIP0003Height;

    for (const auto& commitment : {mined, competing_mined}) {
        WITH_LOCK(::cs_main, blockprocessor.RemoveMineableCommitmentsForBlock(MakeCommitmentBlock(commitment), &index));
    }
    BOOST_CHECK(!blockprocessor.HasMineableCommitment(::SerializeHash(mined)));
    BOOST_CHECK(!blockprocessor.HasMineableCommitment(::SerializeHash(competing_held)));
    BOOST_CHECK(blockprocessor.HasMineableCommitment(::SerializeHash(other_quorum)));
    // The quorums have no commitment any more: one with fewer signers is taken again (UndoBlock)
    BOOST_CHECK(blockprocessor.AddMineableCommitment(MakeCommitment(uint256S("0a"), 4)).has_value());
    BOOST_CHECK(blockprocessor.AddMineableCommitment(competing_mined).has_value());
}

// Before DIP3 the type of a transaction means nothing, and a block that was connected may have one of this type without
// a payload: nothing is read out of it.
BOOST_AUTO_TEST_CASE(connected_block_before_dip3_removes_nothing)
{
    auto& blockprocessor = *Assert(Assert(m_node.llmq_ctx)->quorum_block_processor);
    const auto held = MakeCommitment(uint256S("0a"), 5);
    BOOST_REQUIRE(blockprocessor.AddMineableCommitment(held).has_value());
    CBlockIndex index;
    index.nHeight = Params().GetConsensus().DIP0003Height - 1;

    WITH_LOCK(::cs_main, blockprocessor.RemoveMineableCommitmentsForBlock(MakeCommitmentBlock(std::nullopt), &index));
    WITH_LOCK(::cs_main, blockprocessor.RemoveMineableCommitmentsForBlock(MakeCommitmentBlock(held), &index));
    BOOST_CHECK(blockprocessor.HasMineableCommitment(::SerializeHash(held)));
}

// Once a quorum's commitment is mined, the blocks after it must not carry another. A lookup that read "not mined"
// just before that block was connected could store its answer just after, and the node then refused the next
// honest block for good. This makes the state that was left behind, not the race itself: a lookup has answered "not
// mined", and the records are then written past ProcessCommitment, which dropped the answers stored by then. The
// same height is judged before and after.
BOOST_FIXTURE_TEST_CASE(a_lookup_before_the_commitment_is_mined_does_not_judge_the_next_block, MiningWindowSetup)
{
    LOCK(::cs_main);
    BOOST_REQUIRE(!llmq::GetEnabledQuorumParams(next.pprev).empty());
    BOOST_CHECK_EQUAL(JudgeWithoutCommitment(), "bad-qc-missing");
    BOOST_CHECK_EQUAL(LookUp(), 0U);

    {
        auto transaction = m_node.evodb->BeginTransaction();
        WriteMinedCommitments();
        transaction->Commit();
    }
    BOOST_CHECK_EQUAL(JudgeWithoutCommitment(), "valid");
    BOOST_CHECK_EQUAL(LookUp(), llmq::GetEnabledQuorumParams(next.pprev).size());
}

// The same in the other direction: a lookup made while a block is being connected sees the commitment, and the
// block then turns out to be invalid and is rolled back.
BOOST_FIXTURE_TEST_CASE(a_lookup_during_a_block_that_is_rolled_back_does_not_judge_the_next_block, MiningWindowSetup)
{
    LOCK(::cs_main);
    {
        auto transaction = m_node.evodb->BeginTransaction();
        WriteMinedCommitments();
        BOOST_CHECK_EQUAL(LookUp(), llmq::GetEnabledQuorumParams(next.pprev).size());
        transaction->Rollback();
    }
    BOOST_CHECK_EQUAL(LookUp(), 0U);
    BOOST_CHECK_EQUAL(JudgeWithoutCommitment(), "bad-qc-missing");
}

// A scan may start from a block that is not on the active chain, for example when the notification of a tip is handled
// after a reorg. What it reads are the commitments mined on the active chain, so once the block's own branch is active,
// a scan from it must look again. The scan's answer was kept under the block's hash before, and nothing removed it.
BOOST_FIXTURE_TEST_CASE(a_scan_from_another_branch_is_repeated_once_that_branch_is_active, MiningWindowSetup)
{
    // The block at the start of the mining window, on the active chain
    CreateAndProcessBlock({}, coinbaseKey);
    const auto params = *Assert(Params().GetLLMQ(Consensus::LLMQType::LLMQ_TEST));
    const auto& qman = *Assert(m_node.llmq_ctx)->qman;
    LOCK(::cs_main);
    CChain& chain = m_node.chainman->ActiveChain();
    CBlockIndex* const tip = chain.Tip();
    const int mined_height{CYCLE_START + params.dkgMiningWindowStart};
    BOOST_REQUIRE_EQUAL(tip->nHeight, mined_height);

    // The records of a commitment mined at a height, as ProcessCommitment writes them
    const auto mined_key = [&](int height) {
        return std::make_tuple(std::string{"q_mcih"}, params.type, htobe32(std::numeric_limits<uint32_t>::max() - height));
    };
    const auto commitment_key = [&](const uint256& quorum_hash) {
        return std::make_pair(std::string{"q_mc"}, std::make_pair(params.type, quorum_hash));
    };
    const auto write = [&](int base_height, int height) {
        const uint256 quorum_hash{chain[base_height]->GetBlockHash()};
        m_node.evodb->Write(commitment_key(quorum_hash), std::make_pair(llmq::CFinalCommitment{params, quorum_hash}, chain[height]->GetBlockHash()));
        m_node.evodb->Write(mined_key(height), base_height);
        return quorum_hash;
    };
    const uint256 previous{write(CYCLE_START - params.dkgInterval, mined_height - params.dkgInterval)};
    const uint256 newest{write(CYCLE_START, mined_height)};

    // Another block at the same height, which does not mine the newest quorum's commitment
    CBlockIndex* const fork = m_node.chainman->m_blockman.InsertBlockIndex(uint256::ONE);
    fork->pprev = tip->pprev;
    fork->nHeight = tip->nHeight;
    const auto scan = [&](const CBlockIndex* from) {
        std::vector<uint256> hashes;
        for (const auto& quorum : qman.ScanQuorums(params.type, from, 2)) hashes.push_back(quorum->qc->quorumHash);
        return hashes;
    };
    const std::vector<uint256> both{newest, previous}, only_previous{previous};
    BOOST_CHECK(scan(tip) == both);
    (void)scan(fork);

    // The reorg to that block
    m_node.evodb->Erase(commitment_key(newest));
    m_node.evodb->Erase(mined_key(mined_height));
    chain.SetTip(fork);
    const bool scanned_again{scan(fork) == only_previous};
    BOOST_CHECK(scanned_again);

    chain.SetTip(tip);
}

BOOST_AUTO_TEST_SUITE_END()
