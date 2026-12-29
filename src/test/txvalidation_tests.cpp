// Copyright (c) 2017-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <chainparams.h>
#include <consensus/validation.h>
#include <evo/evodb.h>
#include <interfaces/handler.h>
#include <key_io.h>
#include <node/blockstorage.h>
#include <node/interface_ui.h>
#include <node/miner.h>
#include <policy/packages.h>
#include <policy/policy.h>
#include <primitives/transaction.h>
#include <script/script.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/standard.h>
#include <shutdown.h>
#include <streams.h>
#include <test/util/setup_common.h>
#include <txmempool.h>
#include <util/strencodings.h>
#include <validation.h>

#include <boost/signals2/connection.hpp>
#include <boost/test/unit_test.hpp>


struct TestChain100NoDIP0001Setup : public TestChain100Setup {
    TestChain100NoDIP0001Setup()
        : TestChain100Setup{{"-testactivationheight=dip0001@2000"}} {}
};

struct TestChain100DIP3Setup : public TestChain100Setup {
    TestChain100DIP3Setup()
        : TestChain100Setup{{"-dip3params=101:500"}} {}
};


BOOST_AUTO_TEST_SUITE(txvalidation_tests)

/**
 * Ensure that the mempool won't accept coinbase transactions.
 */
BOOST_FIXTURE_TEST_CASE(tx_mempool_reject_coinbase, TestChain100Setup)
{
    CScript scriptPubKey = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    CMutableTransaction coinbaseTx;

    coinbaseTx.nVersion = 1;
    coinbaseTx.vin.resize(1);
    coinbaseTx.vout.resize(1);
    coinbaseTx.vin[0].scriptSig = CScript() << OP_11 << OP_EQUAL;
    coinbaseTx.vout[0].nValue = 1 * CENT;
    coinbaseTx.vout[0].scriptPubKey = scriptPubKey;

    BOOST_CHECK(CTransaction(coinbaseTx).IsCoinBase());

    LOCK(cs_main);

    unsigned int initialPoolSize = m_node.mempool->size();
    const MempoolAcceptResult result = m_node.chainman->ProcessTransaction(MakeTransactionRef(coinbaseTx));

    BOOST_CHECK(result.m_result_type == MempoolAcceptResult::ResultType::INVALID);

    // Check that the transaction hasn't been added to mempool.
    BOOST_CHECK_EQUAL(m_node.mempool->size(), initialPoolSize);

    // Check that the validation state reflects the unsuccessful attempt.
    BOOST_CHECK(result.m_state.IsInvalid());
    BOOST_CHECK_EQUAL(result.m_state.GetRejectReason(), "coinbase");
    BOOST_CHECK(result.m_state.GetResult() == TxValidationResult::TX_CONSENSUS);
}

/**
 * Ensure that a negative nVersion is refused by the mempool and in a block once DIP3 is active.
 */
BOOST_FIXTURE_TEST_CASE(tx_reject_negative_version, TestChain100DIP3Setup)
{
    const CScript scriptPubKey = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    CMutableTransaction tx;
    tx.nVersion = -1;
    tx.vin.emplace_back(COutPoint{m_coinbase_txns[0]->GetHash(), 0});
    tx.vout.emplace_back(1 * COIN, scriptPubKey);
    FillableSigningProvider keystore;
    keystore.AddKey(coinbaseKey);
    BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], tx, 0, SIGHASH_ALL));

    {
        LOCK(cs_main);
        const MempoolAcceptResult result = m_node.chainman->ProcessTransaction(MakeTransactionRef(tx));
        BOOST_CHECK(result.m_result_type == MempoolAcceptResult::ResultType::INVALID);
        BOOST_CHECK_EQUAL(result.m_state.GetRejectReason(), "bad-txns-version");
    }

    const int height{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height())};
    const auto block = std::make_shared<CBlock>(CreateBlock({tx}, scriptPubKey, m_node.chainman->ActiveChainstate()));
    BOOST_CHECK(!m_node.chainman->ProcessNewBlock(Params(), block, /*force_processing=*/true, /*new_block=*/nullptr));
    BOOST_CHECK_EQUAL(WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height()), height);

    // the same transaction with a version of 1 is taken in a block, so the block above was refused for the version
    tx.nVersion = 1;
    BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], tx, 0, SIGHASH_ALL));
    const auto good = std::make_shared<CBlock>(CreateBlock({tx}, scriptPubKey, m_node.chainman->ActiveChainstate()));
    BOOST_CHECK(m_node.chainman->ProcessNewBlock(Params(), good, /*force_processing=*/true, /*new_block=*/nullptr));
    BOOST_CHECK_EQUAL(WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height()), height + 1);
}

namespace {
//! ConnectBlock() on the tip for a block that is not indexed, as TestBlockValidity() calls it, without the contextual
//! checks before it: the way a block an earlier release stored is connected (an indexed side branch, a reindex of the
//! chainstate)
bool ConnectOnTip(NodeContext& node, const CBlock& block, BlockValidationState& state)
{
    LOCK(cs_main);
    CChainState& chainstate{node.chainman->ActiveChainstate()};
    CCoinsViewCache view{&chainstate.CoinsTip()};
    const uint256 hash{block.GetHash()};
    CBlockIndex index{block};
    index.pprev = chainstate.m_chain.Tip();
    index.nHeight = chainstate.m_chain.Height() + 1;
    index.phashBlock = &hash;
    auto db_tx{node.evodb->BeginTransaction()};
    return chainstate.ConnectBlock(block, state, &index, view, /*fJustCheck=*/true);
}
} // namespace

/**
 * An earlier release stored a transaction with a negative nVersion sign-extended, as nType 0xffff: the txid that the
 * merkle root of its block has. Connecting such a block skips ContextualCheckBlock() (an indexed side branch,
 * -reindex-chainstate), so ConnectBlock() refuses the version too, once DIP3 is active. The same block with the
 * version 1 connects.
 */
BOOST_FIXTURE_TEST_CASE(tx_negative_version_stored_by_an_earlier_release_is_refused_on_connect, TestChain100DIP3Setup)
{
    const CScript scriptPubKey = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    FillableSigningProvider keystore;
    keystore.AddKey(coinbaseKey);
    CMutableTransaction tx;
    tx.nVersion = -1;
    tx.nType = 0xffff; // the stored form
    tx.vin.emplace_back(COutPoint{m_coinbase_txns[0]->GetHash(), 0});
    tx.vout.emplace_back(1 * COIN, scriptPubKey);
    BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], tx, 0, SIGHASH_ALL));
    {
        CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
        stream << tx;
        BOOST_REQUIRE_EQUAL(HexStr(stream).substr(0, 8), "ffffffff");
    }

    const CBlock stored{CreateBlock({tx}, scriptPubKey, m_node.chainman->ActiveChainstate())};
    BlockValidationState state;
    BOOST_CHECK(!ConnectOnTip(m_node, stored, state));
    BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-txns-version");

    tx.nVersion = 1;
    tx.nType = 0;
    BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], tx, 0, SIGHASH_ALL));
    const CBlock good{CreateBlock({tx}, scriptPubKey, m_node.chainman->ActiveChainstate())};
    BlockValidationState good_state;
    BOOST_CHECK_MESSAGE(ConnectOnTip(m_node, good, good_state), good_state.ToString());
}

struct TestChain100DIP3At102Setup : public TestChain100Setup {
    TestChain100DIP3At102Setup()
        : TestChain100Setup{{"-dip3params=102:500"}} {}
};

/**
 * Where non-standard transactions are taken, one with a negative nVersion can enter the mempool before DIP3, and
 * nothing removes it when DIP3 activates. From then on the block template leaves it out (it would fail the template
 * as a whole), and the template is made.
 */
BOOST_FIXTURE_TEST_CASE(mempool_entry_with_negative_version_is_left_out_once_dip3_is_active, TestChain100DIP3At102Setup)
{
    // put back on every way out of the test, an early one of BOOST_REQUIRE included
    struct PutBack {
        const bool require_standard{fRequireStandard};
        ~PutBack() { fRequireStandard = require_standard; }
    } put_back;
    fRequireStandard = false;
    const CScript scriptPubKey = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    CMutableTransaction tx;
    tx.nVersion = -1;
    tx.vin.emplace_back(COutPoint{m_coinbase_txns[0]->GetHash(), 0});
    tx.vout.emplace_back(1 * COIN, scriptPubKey);
    FillableSigningProvider keystore;
    keystore.AddKey(coinbaseKey);
    BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], tx, 0, SIGHASH_ALL));
    {
        LOCK(cs_main);
        const MempoolAcceptResult result = m_node.chainman->ProcessTransaction(MakeTransactionRef(tx));
        BOOST_CHECK_MESSAGE(result.m_result_type == MempoolAcceptResult::ResultType::VALID, result.m_state.ToString());
    }
    fRequireStandard = put_back.require_standard;

    // the block at 101 (made without the mempool), then the template for 102, the first block with DIP3
    CreateAndProcessBlock({}, scriptPubKey);
    BOOST_REQUIRE_EQUAL(WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Height()), 101);
    BOOST_REQUIRE(m_node.mempool->exists(tx.GetHash()));
    const auto tmpl{BlockAssembler(m_node.chainman->ActiveChainstate(), m_node, *m_node.mempool, Params()).CreateNewBlock(scriptPubKey)};
    BOOST_REQUIRE(tmpl);
    for (const auto& block_tx : tmpl->block.vtx) {
        BOOST_CHECK(block_tx->GetHash() != tx.GetHash());
    }
}

namespace {
//! Moves the DIP3 height of the chain's parameters for as long as it lives. A block connected below the moved height
//! is connected without the rule against a negative version, as an earlier release, which had no such rule, connected
//! it, and without the mark that the rule was checked.
class DIP3HeightMoved
{
    Consensus::Params& m_params;
    const int m_height;

public:
    explicit DIP3HeightMoved(int height)
        : m_params{const_cast<Consensus::Params&>(Params().GetConsensus())}, m_height{m_params.DIP0003Height}
    {
        m_params.DIP0003Height = height;
    }
    ~DIP3HeightMoved() { m_params.DIP0003Height = m_height; }
};

/**
 * A block from the DIP3 height on with a transaction of a negative version, which an earlier release connected: the
 * chain is loaded with its stored tip, so the block is found then (NeedsTxVersionRevalidation()), as ConnectBlock()
 * refuses it when it is connected again (-reindex-chainstate). Neither way is the chain built on it. The transaction
 * has the type given: 0 as this version writes it, or 0xffff as an earlier release wrote it back (its first four bytes
 * ffffffff).
 */
struct StoredNegativeVersionSetup : public TestChain100DIP3Setup {
    void CheckFoundWhenLoaded(uint16_t type);
};

void StoredNegativeVersionSetup::CheckFoundWhenLoaded(uint16_t type)
{
    const CScript scriptPubKey = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    FillableSigningProvider keystore;
    keystore.AddKey(coinbaseKey);
    CMutableTransaction tx;
    tx.nVersion = -1;
    tx.nType = type;
    tx.vin.emplace_back(COutPoint{m_coinbase_txns[0]->GetHash(), 0});
    tx.vout.emplace_back(1 * COIN, scriptPubKey);
    BOOST_REQUIRE(SignSignature(keystore, *m_coinbase_txns[0], tx, 0, SIGHASH_ALL));

    std::shared_ptr<CBlock> stored;
    {
        DIP3HeightMoved without_the_rule{500};
        stored = std::make_shared<CBlock>(CreateBlock({tx}, scriptPubKey, m_node.chainman->ActiveChainstate()));
    }

    // connected again, as -reindex-chainstate connects it, the block is refused
    BlockValidationState state;
    BOOST_CHECK(!ConnectOnTip(m_node, *stored, state));
    BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-txns-version");

    // an earlier release connected it at 101
    {
        DIP3HeightMoved without_the_rule{500};
        BOOST_REQUIRE(m_node.chainman->ProcessNewBlock(Params(), stored, /*force_processing=*/true, /*new_block=*/nullptr));
    }
    LOCK(cs_main);
    CChainState& chainstate{m_node.chainman->ActiveChainstate()};
    BOOST_REQUIRE_EQUAL(chainstate.m_chain.Height(), 101);
    BOOST_REQUIRE(chainstate.m_chain.Tip()->GetBlockHash() == stored->GetHash());
    BOOST_CHECK(!(chainstate.m_chain.Tip()->nStatus & BLOCK_TX_VERSION_CHECKED));

    // loaded with it as the tip, the chain is not taken
    BOOST_CHECK(chainstate.NeedsTxVersionRevalidation());
    BOOST_CHECK(!(chainstate.m_chain.Tip()->nStatus & BLOCK_TX_VERSION_CHECKED));
}
} // namespace

BOOST_FIXTURE_TEST_CASE(block_with_negative_version_connected_by_an_earlier_release_is_found_when_the_chain_is_loaded,
                        StoredNegativeVersionSetup)
{
    CheckFoundWhenLoaded(/*type=*/0);
}

BOOST_FIXTURE_TEST_CASE(block_as_an_earlier_release_wrote_it_is_found_when_the_chain_is_loaded, StoredNegativeVersionSetup)
{
    // the form the test of ConnectBlock() stores too
    CheckFoundWhenLoaded(/*type=*/0xffff);
}

/**
 * NeedsTxVersionRevalidation() reads from disk only the blocks from the DIP3 height on that have no mark that the rule
 * was checked, and marks each that passes. A block this node connected there has the mark already. A block without
 * the mark does not pass if it cannot be read, or if the transactions read do not give the merkle root of its header.
 */
BOOST_FIXTURE_TEST_CASE(stored_blocks_are_read_once_for_the_version_rule, TestChain100DIP3Setup)
{
    const CScript scriptPubKey = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
    CreateAndProcessBlock({}, scriptPubKey);
    CreateAndProcessBlock({}, scriptPubKey);

    LOCK(cs_main);
    CChainState& chainstate{m_node.chainman->ActiveChainstate()};
    BOOST_REQUIRE_EQUAL(chainstate.m_chain.Height(), 102);
    CBlockIndex* const below{chainstate.m_chain[100]};
    CBlockIndex* const first{chainstate.m_chain[101]};
    CBlockIndex* const second{chainstate.m_chain[102]};
    BOOST_CHECK(!(below->nStatus & BLOCK_TX_VERSION_CHECKED));
    BOOST_CHECK(first->nStatus & BLOCK_TX_VERSION_CHECKED);
    BOOST_CHECK(second->nStatus & BLOCK_TX_VERSION_CHECKED);
    BOOST_CHECK(!chainstate.NeedsTxVersionRevalidation());

    // as an earlier release left them: read and marked
    first->nStatus &= ~BLOCK_TX_VERSION_CHECKED;
    second->nStatus &= ~BLOCK_TX_VERSION_CHECKED;
    BOOST_CHECK(!chainstate.NeedsTxVersionRevalidation());
    BOOST_CHECK(!(below->nStatus & BLOCK_TX_VERSION_CHECKED));
    BOOST_CHECK(first->nStatus & BLOCK_TX_VERSION_CHECKED);
    BOOST_CHECK(second->nStatus & BLOCK_TX_VERSION_CHECKED);

    // a stored copy of the block with its header and other transactions: ReadBlockFromDisk() compares the header
    // alone, so the copy is read, and it does not pass. The block itself passes again.
    {
        CBlock copy;
        BOOST_REQUIRE(ReadBlockFromDisk(copy, second, Params().GetConsensus()));
        CMutableTransaction coinbase{*copy.vtx[0]};
        coinbase.vout[0].nValue -= 1;
        copy.vtx[0] = MakeTransactionRef(coinbase);
        const FlatFilePos pos{chainstate.m_blockman.SaveBlockToDisk(copy, second->nHeight, chainstate.m_chain, Params(), nullptr)};
        BOOST_REQUIRE(!pos.IsNull());
        const int file{second->nFile};
        const unsigned int data_pos{second->nDataPos};
        second->nFile = pos.nFile;
        second->nDataPos = pos.nPos;
        second->nStatus &= ~BLOCK_TX_VERSION_CHECKED;
        BOOST_CHECK_MESSAGE(chainstate.NeedsTxVersionRevalidation(), "the copy with other transactions passed");
        BOOST_CHECK(!(second->nStatus & BLOCK_TX_VERSION_CHECKED));
        second->nFile = file;
        second->nDataPos = data_pos;
        BOOST_CHECK(!chainstate.NeedsTxVersionRevalidation());
        BOOST_CHECK(second->nStatus & BLOCK_TX_VERSION_CHECKED);
    }

    // a block read with another number of transactions than the node counted when it took it does not pass (a merkle
    // root alone does not fix the depth of its tree). With its count it passes again.
    {
        const unsigned int count{second->nTx};
        second->nTx = count + 1;
        second->nStatus &= ~BLOCK_TX_VERSION_CHECKED;
        BOOST_CHECK_MESSAGE(chainstate.NeedsTxVersionRevalidation(), "the block counted with another number of transactions passed");
        BOOST_CHECK(!(second->nStatus & BLOCK_TX_VERSION_CHECKED));
        second->nTx = count;
        BOOST_CHECK(!chainstate.NeedsTxVersionRevalidation());
        BOOST_CHECK(second->nStatus & BLOCK_TX_VERSION_CHECKED);
    }

    // a marked block is not read: without its data it passes
    second->nStatus &= ~BLOCK_HAVE_DATA;
    BOOST_CHECK(!chainstate.NeedsTxVersionRevalidation());
    // without the mark it cannot be read, and does not pass
    second->nStatus &= ~BLOCK_TX_VERSION_CHECKED;
    BOOST_CHECK(chainstate.NeedsTxVersionRevalidation());
    BOOST_CHECK(!(second->nStatus & BLOCK_TX_VERSION_CHECKED));
    second->nStatus |= BLOCK_HAVE_DATA;

    // a shutdown leaves the rest for the next start
    first->nStatus &= ~BLOCK_TX_VERSION_CHECKED;
    BOOST_REQUIRE(InitShutdownState());
    StartShutdown();
    BOOST_CHECK(!chainstate.NeedsTxVersionRevalidation());
    BOOST_CHECK(!(first->nStatus & BLOCK_TX_VERSION_CHECKED) && !(second->nStatus & BLOCK_TX_VERSION_CHECKED));
    AbortShutdown();
    int last{-1};
    const auto shows{interfaces::MakeHandler(uiInterface.ShowProgress_connect([&last](const std::string&, int percent, bool resume_possible) {
        BOOST_CHECK(percent > last);
        BOOST_CHECK_EQUAL(resume_possible, percent < 100);
        last = percent;
    }))};
    BOOST_CHECK(!chainstate.NeedsTxVersionRevalidation());
    BOOST_CHECK((first->nStatus & BLOCK_TX_VERSION_CHECKED) && (second->nStatus & BLOCK_TX_VERSION_CHECKED));
    BOOST_CHECK_EQUAL(last, 100);
}

BOOST_AUTO_TEST_SUITE_END()
