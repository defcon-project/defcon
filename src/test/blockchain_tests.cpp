// Copyright (c) 2017-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <boost/test/unit_test.hpp>

#include <stdlib.h>

#include <chain.h>
#include <consensus/amount.h>
#include <primitives/block.h>
#include <rpc/blockchain.h>
#include <script/script.h>
#include <sync.h>
#include <test/util/setup_common.h>
#include <util/string.h>
#include <validation.h>

/* Equality between doubles is imprecise. Comparison should be done
 * with a small threshold of tolerance, rather than exact equality.
 */
static bool DoubleEquals(double a, double b, double epsilon)
{
    return std::abs(a - b) < epsilon;
}

static CBlockIndex* CreateBlockIndexWithNbits(uint32_t nbits)
{
    CBlockIndex* block_index = new CBlockIndex();
    block_index->nHeight = 46367;
    block_index->nTime = 1269211443;
    block_index->nBits = nbits;
    return block_index;
}

static void RejectDifficultyMismatch(double difficulty, double expected_difficulty) {
     BOOST_CHECK_MESSAGE(
        DoubleEquals(difficulty, expected_difficulty, 0.00001),
        "Difficulty was " + ToString(difficulty)
            + " but was expected to be " + ToString(expected_difficulty));
}

/* Given a BlockIndex with the provided nbits,
 * verify that the expected difficulty results.
 */
static void TestDifficulty(uint32_t nbits, double expected_difficulty)
{
    CBlockIndex* block_index = CreateBlockIndexWithNbits(nbits);
    double difficulty = GetDifficulty(block_index);
    delete block_index;

    RejectDifficultyMismatch(difficulty, expected_difficulty);
}

BOOST_FIXTURE_TEST_SUITE(blockchain_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(get_difficulty_for_very_low_target)
{
    TestDifficulty(0x1f111111, 0.000001);
}

BOOST_AUTO_TEST_CASE(get_difficulty_for_low_target)
{
    TestDifficulty(0x1ef88f6f, 0.000016);
}

BOOST_AUTO_TEST_CASE(get_difficulty_for_mid_target)
{
    TestDifficulty(0x1df88f6f, 0.004023);
}

BOOST_AUTO_TEST_CASE(get_difficulty_for_high_target)
{
    TestDifficulty(0x1cf88f6f, 1.029916);
}

BOOST_AUTO_TEST_CASE(get_difficulty_for_very_high_target)
{
    TestDifficulty(0x12345678, 5913134931067755359633408.0);
}

BOOST_AUTO_TEST_CASE(chainlock_age)
{
    // Blocks 0-4 make the chain; the other block at height 3 branches off block 2.
    std::vector<CBlockIndex> blocks(5);
    for (int i = 0; i < 5; ++i) {
        blocks[i].nHeight = i;
        blocks[i].pprev = i > 0 ? &blocks[i - 1] : nullptr;
        blocks[i].BuildSkip();
    }
    CBlockIndex branch;
    branch.nHeight = 3;
    branch.pprev = &blocks[2];
    branch.BuildSkip();

    CChain chain;
    chain.SetTip(&blocks[4]);
    BOOST_CHECK_EQUAL(ChainLockAge(chain, blocks[4]), 0); // the tip itself is locked
    BOOST_CHECK_EQUAL(ChainLockAge(chain, blocks[1]), 3); // blocks 2-4 lie above the lock
    BOOST_CHECK_EQUAL(ChainLockAge(chain, branch), 2);    // the lock covers blocks 0-2 here, not 3 and 4

    chain.SetTip(&blocks[2]);
    BOOST_CHECK_EQUAL(ChainLockAge(chain, blocks[4]), 0); // a lock above the tip covers all of the chain
}

// The supply read without the coinstatsindex is of one block: the block the cursor was opened at, also when another
// block is connected and the chain state is flushed while the outputs are read (as another call's flush would do).
BOOST_FIXTURE_TEST_CASE(unspent_supply_is_of_one_block, TestChain100Setup)
{
    CChainState& chainstate{m_node.chainman->ActiveChainstate()};
    const CScript script{CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG};
    const CBlockIndex* const tip{WITH_LOCK(::cs_main, return chainstate.m_chain.Tip())};
    const auto before{ReadUnspentSupply(chainstate, [] {})};
    BOOST_CHECK(before.first == tip);
    BOOST_CHECK_GT(before.second, 0);

    // the interruption point runs before each output is read: at the first one a block is connected and flushed
    int calls{0};
    CAmount created{0};
    const auto during{ReadUnspentSupply(chainstate, [&] {
        if (calls++ != 0) return;
        const CBlock block{CreateAndProcessBlock({}, script)};
        for (const CTxOut& out : block.vtx.at(0)->vout) {
            if (!out.scriptPubKey.IsUnspendable()) created += out.nValue;
        }
        chainstate.ForceFlushStateToDisk();
    })};
    BOOST_CHECK_GT(calls, 1);
    const CBlockIndex* const next{WITH_LOCK(::cs_main, return chainstate.m_chain.Tip())};
    BOOST_REQUIRE(next->pprev == tip);
    BOOST_CHECK_EQUAL(WITH_LOCK(::cs_main, return chainstate.CoinsDB().GetBestBlock()), next->GetBlockHash());
    BOOST_REQUIRE(during.first != nullptr);
    BOOST_CHECK_MESSAGE(during.first == tip, "the supply read while a block was connected is given as of height "
                                                 << during.first->nHeight << ", it began at " << tip->nHeight);
    BOOST_CHECK_EQUAL(during.second, before.second);

    // read again, it is of the new block, with what that block created
    BOOST_CHECK_GT(created, 0);
    const auto after{ReadUnspentSupply(chainstate, [] {})};
    BOOST_CHECK(after.first == next);
    BOOST_CHECK_EQUAL(after.second, before.second + created);
}

BOOST_AUTO_TEST_SUITE_END()
