// Copyright (c) 2025 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/util/llmq_chainlocks.h>
#include <test/util/setup_common.h>

#include <bls/bls.h>
#include <chain.h>
#include <chainparams.h>
#include <compat/endian.h>
#include <consensus/validation.h>
#include <dbwrapper.h>
#include <deploymentstatus.h>
#include <evo/cbtx.h>
#include <evo/chainhelper.h>
#include <evo/creditpool.h>
#include <evo/deterministicmns.h>
#include <evo/evodb.h>
#include <evo/mnhftx.h>
#include <evo/specialtx.h>
#include <evo/specialtxman.h>
#include <llmq/blockprocessor.h>
#include <llmq/chainlocks.h>
#include <llmq/commitment.h>
#include <llmq/context.h>
#include <llmq/options.h>
#include <llmq/quorums.h>
#include <llmq/utils.h>
#include <node/blockstorage.h>
#include <pow.h>
#include <primitives/block.h>
#include <primitives/transaction.h>
#include <random.h>
#include <shutdown.h>
#include <streams.h>
#include <util/check.h>
#include <util/translation.h>
#include <validation.h>
#include <warnings.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <tuple>

struct QuorumHistoryReadSetup : RegTestingSetup {
    QuorumHistoryReadSetup() : RegTestingSetup({"-testactivationheight=v20@1"}) {}
};

// A chain whose next block carries a coinbase payload with a quorum merkle root (DIP0003 from height 432 on regtest).
struct QuorumRootChainSetup : TestChainSetup {
    QuorumRootChainSetup() : TestChainSetup(430) { CreateAndProcessBlock({}, coinbaseKey); }
};

// The two records the quorum block processor keeps for a mined commitment (llmq/blockprocessor.cpp): the index
// entry by mined height, which lists the active quorums and holds the quorum's height, and the commitment record
// itself, by quorum hash.
static auto MinedCommitmentIndexKey(Consensus::LLMQType type, int mined_height)
{
    return std::make_tuple(std::string{"q_mcih"}, type,
                           htobe32(std::numeric_limits<uint32_t>::max() - static_cast<uint32_t>(mined_height)));
}

static auto MinedCommitmentKey(Consensus::LLMQType type, const uint256& quorum_hash)
{
    return std::make_pair(std::string{"q_mc"}, std::make_pair(type, quorum_hash));
}

static bool AbortNamesTheWayOut()
{
    return GetWarnings(/*verbose=*/true).original.find("-reindex") != std::string::npos;
}

BOOST_FIXTURE_TEST_SUITE(evo_cbtx_tests, TestChain100Setup)

static CBlock BlockWithCbTx(const CCbTx& cbtx)
{
    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_COINBASE;
    tx.vin.emplace_back();
    tx.vout.emplace_back(0, CScript() << OP_RETURN);
    SetTxPayload(tx, cbtx);

    CBlock block;
    block.vtx.push_back(MakeTransactionRef(tx));
    return block;
}

// An attacker-supplied bestCLHeightDiff used to be subtracted from the block
// height without a range check; a diff at or above the height yields a
// negative chainlock height, GetAncestor() returns nullptr for it, and the
// unchecked dereference crashed the node on a crafted block. (dash#7363)
BOOST_AUTO_TEST_CASE(bestclheightdiff_out_of_range_is_rejected)
{
    const auto& clhandler = *Assert(m_node.llmq_ctx)->clhandler;

    // A fake index detached from any chain: pprev == nullptr means the
    // previous coinbase carries no chainlock, which is the path that reaches
    // the range check.
    CBlockIndex index;
    index.nHeight = 5;

    CBLSSecretKey sk;
    sk.MakeNewKey();

    CCbTx cbtx;
    cbtx.nVersion = CCbTx::Version::CLSIG_AND_BALANCE;
    cbtx.nHeight = index.nHeight;
    cbtx.bestCLSignature = sk.Sign(uint256::ONE, false);
    BOOST_REQUIRE(cbtx.bestCLSignature.IsValid());

    // diff == nHeight points one block before genesis
    cbtx.bestCLHeightDiff = index.nHeight;
    {
        BlockValidationState state;
        BOOST_CHECK(!CheckCbTxBestChainlock(BlockWithCbTx(cbtx), &index, clhandler, state));
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-cbtx-cldiff");
    }

    // The crafted-block extreme: bestCLHeightDiff travels as a CompactSize, so
    // MAX_SIZE is the largest value that deserializes at all
    cbtx.bestCLHeightDiff = MAX_SIZE;
    {
        BlockValidationState state;
        BOOST_CHECK(!CheckCbTxBestChainlock(BlockWithCbTx(cbtx), &index, clhandler, state));
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-cbtx-cldiff");
    }
}

BOOST_AUTO_TEST_CASE(null_clsig_rules_unchanged)
{
    const auto& clhandler = *Assert(m_node.llmq_ctx)->clhandler;

    CBlockIndex index;
    index.nHeight = 5;

    CCbTx cbtx;
    cbtx.nVersion = CCbTx::Version::CLSIG_AND_BALANCE;
    cbtx.nHeight = index.nHeight;

    // A null signature with a zero diff is the legitimate "no chainlock yet" form
    {
        BlockValidationState state;
        BOOST_CHECK(CheckCbTxBestChainlock(BlockWithCbTx(cbtx), &index, clhandler, state));
    }

    // A null signature with a non-zero diff stays rejected
    cbtx.bestCLHeightDiff = 1;
    {
        BlockValidationState state;
        BOOST_CHECK(!CheckCbTxBestChainlock(BlockWithCbTx(cbtx), &index, clhandler, state));
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-cbtx-cldiff");
    }
}

BOOST_AUTO_TEST_CASE(historical_chainlock_read_failure_is_local_error)
{
    const auto& clhandler = *Assert(m_node.llmq_ctx)->clhandler;
    LOCK(cs_main);
    CBlock previous;
    BOOST_REQUIRE(ReadBlockFromDisk(previous, m_node.chainman->ActiveChain().Tip(), Params().GetConsensus()));
    const uint256 previous_hash = previous.GetHash();
    CBlockIndex previous_index;
    previous_index.phashBlock = &previous_hash;
    previous_index.nHeight = Params().GetConsensus().DIP0003Height;
    previous_index.nFile = 999;
    previous_index.nDataPos = 0;
    previous_index.nStatus = BLOCK_HAVE_DATA;

    CBLSSecretKey sk;
    sk.MakeNewKey();
    CCbTx previous_cbtx;
    previous_cbtx.nVersion = CCbTx::Version::CLSIG_AND_BALANCE;
    previous_cbtx.bestCLSignature = sk.Sign(uint256::ONE, false);
    previous_cbtx.bestCLHeightDiff = 3;
    previous.vtx[0] = BlockWithCbTx(previous_cbtx).vtx[0];
    const auto write_previous = [&] {
        // A helper-level fixture: retain a mined header, vary only its historical payload.
        // This is not a claim that the synthetic block passes full block validation.
        CAutoFile file(OpenBlockFile(FlatFilePos{999, 0}), SER_DISK, CLIENT_VERSION);
        BOOST_REQUIRE(!file.IsNull());
        file << previous;
    };
    write_previous();
    BOOST_REQUIRE(GetNonNullCoinbaseChainlock(&previous_index).has_value());

    CBlockIndex current_index;
    current_index.nHeight = previous_index.nHeight + 1;
    current_index.pprev = &previous_index;
    CCbTx current_cbtx;
    current_cbtx.nVersion = CCbTx::Version::CLSIG_AND_BALANCE;
    current_cbtx.nHeight = current_index.nHeight;
    {
        BlockValidationState state;
        BOOST_CHECK(!CheckCbTxBestChainlock(BlockWithCbTx(current_cbtx), &current_index, clhandler, state));
        BOOST_CHECK(state.IsInvalid());
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-cbtx-null-clsig");
    }

    // Inject an unreadable historical position, without altering a real fixture blockfile.
    previous_index.nFile = 998;
    BOOST_CHECK_THROW(GetNonNullCoinbaseChainlock(&previous_index), CoinbaseChainlockReadError);
    {
        BlockValidationState state;
        BOOST_CHECK(!CheckCbTxBestChainlock(BlockWithCbTx(current_cbtx), &current_index, clhandler, state));
        BOOST_CHECK(state.IsError());
        BOOST_CHECK(!state.IsInvalid());
    }
    uint32_t diff{42};
    CBLSSignature sig;
    BOOST_CHECK_THROW(CalcCbTxBestChainlock(clhandler, &previous_index, diff, sig), CoinbaseChainlockReadError);

    // The same null candidate remains valid when historical absence is genuine.
    previous_index.nFile = 999;
    previous_cbtx.bestCLSignature.Reset();
    previous.vtx[0] = BlockWithCbTx(previous_cbtx).vtx[0];
    write_previous();
    {
        BlockValidationState state;
        BOOST_CHECK(CheckCbTxBestChainlock(BlockWithCbTx(current_cbtx), &current_index, clhandler, state));
    }
    previous_cbtx.nVersion = CCbTx::Version::MERKLE_ROOT_QUORUMS;
    previous.vtx[0] = BlockWithCbTx(previous_cbtx).vtx[0];
    write_previous();
    BOOST_CHECK(!GetNonNullCoinbaseChainlock(&previous_index).has_value());
    previous_index.nHeight = Params().GetConsensus().DIP0003Height - 1;
    previous_index.nFile = 998;
    BOOST_CHECK(!GetNonNullCoinbaseChainlock(&previous_index).has_value());
    BOOST_CHECK(!GetNonNullCoinbaseChainlock(nullptr).has_value());
}

BOOST_AUTO_TEST_CASE(malformed_historical_chainlock_is_not_absence)
{
    LOCK(cs_main);
    CBlock previous;
    BOOST_REQUIRE(ReadBlockFromDisk(previous, m_node.chainman->ActiveChain().Tip(), Params().GetConsensus()));
    const uint256 previous_hash = previous.GetHash();
    CBlockIndex index;
    index.phashBlock = &previous_hash;
    index.nHeight = Params().GetConsensus().DIP0003Height;
    index.nFile = 999;
    index.nStatus = BLOCK_HAVE_DATA;
    // At DIP3 this ordinary historical coinbase cannot be interpreted as an absent v3 signature.
    {
        CAutoFile file(OpenBlockFile(FlatFilePos{999, 0}), SER_DISK, CLIENT_VERSION);
        BOOST_REQUIRE(!file.IsNull());
        file << previous;
    }
    BOOST_CHECK_THROW(GetNonNullCoinbaseChainlock(&index), CoinbaseChainlockReadError);
    CMutableTransaction malformed(*previous.vtx[0]);
    malformed.nType = TRANSACTION_COINBASE;
    malformed.vExtraPayload = {0xff};
    previous.vtx[0] = MakeTransactionRef(malformed);
    {
        CAutoFile file(OpenBlockFile(FlatFilePos{999, 0}), SER_DISK, CLIENT_VERSION);
        BOOST_REQUIRE(!file.IsNull());
        file << previous;
    }
    BOOST_CHECK_THROW(GetNonNullCoinbaseChainlock(&index), CoinbaseChainlockReadError);
}

// Only a ChainLock on the new block's own chain goes into its coinbase. One above the parent, its block not
// connected yet, made bestCLHeightDiff wrap, and the template failed its own validity check; one on another branch
// does not verify against this chain (after dash#8095). Either way the previous coinbase's lock goes in, here null.
BOOST_AUTO_TEST_CASE(a_coinbase_takes_only_a_chainlock_on_its_own_chain)
{
    auto& clhandler = *Assert(m_node.llmq_ctx)->clhandler;
    LOCK(cs_main);
    CBlock previous;
    BOOST_REQUIRE(ReadBlockFromDisk(previous, m_node.chainman->ActiveChain().Tip(), Params().GetConsensus()));
    const uint256 parent_hash = previous.GetHash();
    CCbTx previous_cbtx;
    previous_cbtx.nVersion = CCbTx::Version::CLSIG_AND_BALANCE;
    previous.vtx[0] = BlockWithCbTx(previous_cbtx).vtx[0];
    {
        CAutoFile file(OpenBlockFile(FlatFilePos{999, 0}), SER_DISK, CLIENT_VERSION);
        BOOST_REQUIRE(!file.IsNull());
        file << previous;
    }
    const uint256 grandparent_hash{uint256::ONE};
    CBlockIndex grandparent;
    grandparent.phashBlock = &grandparent_hash;
    grandparent.nHeight = Params().GetConsensus().DIP0003Height - 1;
    CBlockIndex parent;
    parent.phashBlock = &parent_hash;
    parent.pprev = &grandparent;
    parent.nHeight = grandparent.nHeight + 1;
    parent.nFile = 999;
    parent.nStatus = BLOCK_HAVE_DATA;
    BOOST_REQUIRE(!GetNonNullCoinbaseChainlock(&parent).has_value());

    CBLSSecretKey sk;
    sk.MakeNewKey();
    const CBLSSignature lock_sig{sk.Sign(parent_hash, false)};
    const auto take = [&](int height, const uint256& block_hash) {
        const llmq::CChainLockSig best{height, block_hash, lock_sig};
        llmq::ChainLocksTestAccess::SetBest(clhandler, best, ::SerializeHash(best));
        uint32_t diff{42};
        CBLSSignature sig{sk.Sign(uint256::ONE, false)};
        const bool found{CalcCbTxBestChainlock(clhandler, &parent, diff, sig)};
        return std::make_tuple(found, diff, sig);
    };

    {
        const auto [found, diff, sig] = take(parent.nHeight + 1, uint256::ONE);
        BOOST_CHECK_MESSAGE(!found && diff == 0 && !sig.IsValid(), "a ChainLock above the parent goes into the coinbase, diff " << diff);
    }
    {
        const auto [found, diff, sig] = take(grandparent.nHeight, parent_hash);
        BOOST_CHECK_MESSAGE(!found && diff == 0 && !sig.IsValid(), "a ChainLock on another branch goes into the coinbase");
    }
    {
        const auto [found, diff, sig] = take(parent.nHeight, parent_hash);
        BOOST_CHECK(found && diff == 0 && sig == lock_sig);
    }
    {
        const auto [found, diff, sig] = take(grandparent.nHeight, grandparent_hash);
        BOOST_CHECK(found && diff == 1 && sig == lock_sig);
    }
}

BOOST_FIXTURE_TEST_CASE(storage_failure_is_not_a_consensus_rejection, QuorumHistoryReadSetup)
{
    LOCK(cs_main);
    const auto& consensus = Params().GetConsensus();
    auto& ctx = *Assert(m_node.llmq_ctx);
    CBlockIndex* previous = m_node.chainman->m_blockman.LookupBlockIndex(m_node.chainman->ActiveTip()->GetBlockHash());
    // The synthetic ancestry only reaches the snapshot-read gates. No block or
    // transaction-validity claim is made for this isolated failure fixture.
    for (int height = 1; height <= 576; ++height) {
        auto* index = m_node.chainman->m_blockman.InsertBlockIndex(GetRandHash());
        index->pprev = previous;
        index->nHeight = height;
        index->BuildSkip();
        previous = index;
    }
    CBlockIndex current;
    current.nHeight = previous->nHeight + 1;
    current.pprev = previous;
    BOOST_REQUIRE(DeploymentActiveAt(current, consensus, Consensus::DEPLOYMENT_DIP0003));
    BOOST_REQUIRE(DeploymentActiveAt(current, consensus, Consensus::DEPLOYMENT_DIP0008));
    BOOST_REQUIRE(DeploymentActiveAt(current, consensus, Consensus::DEPLOYMENT_V20));
    const auto snapshot_key = std::make_pair(std::string{"cpm_S"}, previous->GetBlockHash());
    const auto backend_dir = m_args.GetDataDirBase() / "damaged-creditpool";
    fs::create_directories(backend_dir);
    const std::string original_datadir = gArgs.GetArg("-datadir", "");
    fs::path backend_path;
    const auto make_backend = [&](bool wipe) {
        // Construction alone resolves the path. Restore global arguments even
        // on failure, before using the independent database and live fixture.
        gArgs.ForceSetArg("-datadir", fs::PathToString(backend_dir));
        gArgs.ClearPathCache();
        const auto restore = [&] {
            gArgs.ForceSetArg("-datadir", original_datadir);
            gArgs.ClearPathCache();
        };
        try {
            backend_path = gArgs.GetDataDirNet() / "evodb";
            auto db = std::make_unique<CEvoDB>(1 << 20, false, wipe);
            restore();
            return db;
        } catch (...) {
            restore();
            throw;
        }
    };
    {
        auto seed = make_backend(true);
        BOOST_REQUIRE(seed->GetRawDB().Write(snapshot_key, CCreditPool{}));
        seed->GetRawDB().CompactFull();
    }
    size_t tables{0};
    for (const auto& entry : fs::directory_iterator(backend_path)) {
        const auto extension = entry.path().extension();
        if (extension == ".ldb" || extension == ".sst") {
            std::ofstream file(entry.path(), std::ios::binary | std::ios::trunc);
            BOOST_REQUIRE(file.good());
            file.put('x');
            ++tables;
        }
    }
    BOOST_REQUIRE(tables > 0);
    auto damaged = make_backend(false);
    CCreditPoolManager pool(*damaged);
    // Use the real LevelDB read error type emitted by failed scans too.
    BOOST_CHECK_THROW(pool.GetCreditPool(previous, consensus), dbwrapper_error);
    CSpecialTxProcessor processor(pool, *m_node.dmnman, *m_node.mnhf_manager,
        *ctx.quorum_block_processor, *m_node.chainman, consensus, *ctx.clhandler, *ctx.qman);
    const auto& view = m_node.chainman->ActiveChainstate().CoinsTip();
    CBlock block;
    std::optional<MNListUpdates> updates;
    BlockValidationState process_state;
    BOOST_CHECK(!processor.ProcessSpecialTxsInBlock(block, &current, view, true, false, process_state, updates));
    BOOST_CHECK(process_state.IsError());
    BOOST_CHECK(!process_state.IsInvalid());
    BOOST_CHECK(process_state.GetRejectReason().find("Fatal LevelDB error:") == 0);
    BlockValidationState diff_state;
    BOOST_CHECK(!processor.CheckCreditPoolDiffForBlock(block, &current, 0, diff_state));
    BOOST_CHECK(diff_state.IsError());
    BOOST_CHECK(!diff_state.IsInvalid());
    BOOST_CHECK_EQUAL(diff_state.GetRejectReason(), process_state.GetRejectReason());

    // The same empty candidate remains consensus-invalid without a storage error.
    m_node.evodb->Write(snapshot_key, CCreditPool{});
    BlockValidationState healthy;
    BOOST_CHECK(!m_node.chain_helper->special_tx->CheckCreditPoolDiffForBlock(block, &current, 0, healthy));
    BOOST_CHECK(healthy.IsInvalid());
    BOOST_CHECK_EQUAL(healthy.GetRejectReason(), "bad-missing-cbtx");
}

BOOST_FIXTURE_TEST_CASE(quorum_history_read_failure_is_local_block_error, QuorumHistoryReadSetup)
{
    LOCK(cs_main);
    const auto& consensus = Params().GetConsensus();
    auto& ctx = *Assert(m_node.llmq_ctx);
    const auto params = *Assert(Params().GetLLMQ(consensus.llmqTypeChainLocks));
    // Synthetic indexed history isolates the membership read; this does not claim
    // that the synthetic chain or the candidate passes full block validation.
    CBlockIndex* previous = m_node.chainman->m_blockman.LookupBlockIndex(m_node.chainman->ActiveTip()->GetBlockHash());
    for (int height = 1; height <= 576; ++height) {
        CBlockIndex* index = m_node.chainman->m_blockman.InsertBlockIndex(GetRandHash());
        index->pprev = previous;
        index->nHeight = height;
        index->nStatus = BLOCK_HAVE_DATA;
        index->nFile = 998; // No such file in the disposable test datadir.
        index->BuildSkip();
        previous = index;
    }
    BOOST_REQUIRE_EQUAL(previous->nHeight % params.dkgInterval, 0);
    BOOST_REQUIRE(DeploymentActiveAfter(previous->GetAncestor(568), consensus, Consensus::DEPLOYMENT_V20));
    // Supply the unrelated credit-pool prerequisite through its persisted snapshot
    // format (height 576). The history error must arise inside the tx loop, not
    // while reconstructing the credit pool before that loop.
    m_node.evodb->Write(std::make_pair(std::string{"cpm_S"}, previous->GetBlockHash()), CCreditPool{});
    BOOST_REQUIRE_EQUAL(m_node.cpoolman->GetCreditPool(previous, consensus).locked, 0);

    llmq::CFinalCommitment qc(params, previous->GetBlockHash());
    qc.nVersion = llmq::CFinalCommitment::GetVersion(/*is_rotation_enabled=*/false,
        DeploymentActiveAfter(previous, consensus, Consensus::DEPLOYMENT_V19));
    std::fill(qc.signers.begin(), qc.signers.end(), true);
    std::fill(qc.validMembers.begin(), qc.validMembers.end(), true);
    CBLSSecretKey key;
    key.MakeNewKey();
    qc.quorumPublicKey = key.GetPublicKey();
    qc.quorumVvecHash = GetRandHash();
    qc.membersSig = key.Sign(GetRandHash(), bls::bls_legacy_scheme.load());
    qc.quorumSig = key.Sign(GetRandHash(), bls::bls_legacy_scheme.load());
    // A failed lookup must not cache an empty membership or call the commitment invalid.
    BOOST_CHECK_THROW(llmq::utils::GetAllQuorumMembers(params.type, *m_node.dmnman, previous), CoinbaseChainlockReadError);
    BOOST_CHECK_THROW(qc.Verify(*m_node.dmnman, previous, false), CoinbaseChainlockReadError);

    llmq::CFinalCommitmentTxPayload payload;
    payload.nHeight = previous->nHeight + 1;
    payload.commitment = qc;
    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_QUORUM_COMMITMENT;
    SetTxPayload(tx, payload);
    const auto& view = m_node.chainman->ActiveChainstate().CoinsTip();
    auto& processor = *m_node.chain_helper->special_tx;
    TxValidationState tx_state;
    BOOST_CHECK(!processor.CheckSpecialTx(CTransaction(tx), previous, view, false, tx_state));
    BOOST_REQUIRE(tx_state.IsError());
    BOOST_CHECK(!tx_state.IsInvalid());

    CBlock block;
    block.vtx.push_back(MakeTransactionRef(tx));
    CBlockIndex index;
    index.nHeight = previous->nHeight + 1;
    index.pprev = previous;
    BlockValidationState state;
    std::optional<MNListUpdates> updates;
    BOOST_CHECK(!processor.ProcessSpecialTxsInBlock(block, &index, view, true, false, state, updates));
    BOOST_CHECK(state.IsError());
    BOOST_CHECK(!state.IsInvalid());
    BOOST_CHECK_EQUAL(state.GetRejectReason(), tx_state.GetRejectReason());
}

BOOST_FIXTURE_TEST_CASE(mnhf_replay_preserves_local_chainlock_error, QuorumHistoryReadSetup)
{
    LOCK(cs_main);
    const auto& consensus = Params().GetConsensus();
    auto& qman = *Assert(m_node.llmq_ctx)->qman;
    auto& manager = *m_node.mnhf_manager;
    CBlock history;
    BOOST_REQUIRE(ReadBlockFromDisk(history, m_node.chainman->ActiveTip(), consensus));
    CBlockIndex* previous = m_node.chainman->m_blockman.LookupBlockIndex(m_node.chainman->ActiveTip()->GetBlockHash());
    for (int height = 1; height <= 576; ++height) {
        CBlockIndex* index = m_node.chainman->m_blockman.InsertBlockIndex(GetRandHash());
        index->pprev = previous;
        index->nHeight = height;
        index->nStatus = BLOCK_HAVE_DATA;
        index->nFile = 998;
        index->BuildSkip();
        previous = index;
    }
    const auto params = *Assert(Params().GetLLMQ(consensus.llmqTypeMnhf));
    BOOST_REQUIRE_EQUAL(previous->nHeight % params.dkgInterval, 0);
    llmq::CFinalCommitment qc(params, previous->GetBlockHash());
    // Persisted prerequisites make GetQuorum reconstruct this quorum on a cache miss.
    // The error must come from its unavailable work block, before signature verification.
    m_node.evodb->Write(std::make_pair(std::string{"q_mc"}, std::make_pair(params.type, qc.quorumHash)),
                       std::make_pair(qc, previous->GetBlockHash()));
    m_node.evodb->Write(std::make_pair(std::string{"mnhf_s2"}, previous->GetBlockHash()), CMNHFManager::Signals{});
    BOOST_CHECK_THROW(qman.GetQuorum(params.type, qc.quorumHash), CoinbaseChainlockReadError);

    MNHFTxPayload payload;
    payload.signal.versionBit = 27;
    payload.signal.quorumHash = qc.quorumHash;
    BOOST_REQUIRE(Params().IsValidMNActivation(payload.signal.versionBit, previous->GetMedianTimePast()));
    history.vtx.resize(1);
    history.vtx.push_back(MakeTransactionRef(payload.PrepareTx()));
    // Retain a valid PoW header, choose a fresh hash to avoid real history/cache keys.
    // The modified body is only an MNHF replay fixture, not a fully valid block.
    do { ++history.nNonce; } while (!CheckProofOfWork(history.GetHash(), history.nBits, consensus));
    CBlockIndex* ancestor = m_node.chainman->m_blockman.InsertBlockIndex(history.GetHash());
    ancestor->pprev = previous;
    ancestor->nHeight = previous->nHeight + 1;
    ancestor->nFile = 999;
    ancestor->nDataPos = 0;
    ancestor->nStatus = BLOCK_HAVE_DATA;
    ancestor->BuildSkip();
    {
        CAutoFile file(OpenBlockFile(FlatFilePos{999, 0}), SER_DISK, CLIENT_VERSION);
        BOOST_REQUIRE(!file.IsNull());
        file << history;
    }

    BlockValidationState direct;
    BOOST_CHECK(!manager.ProcessBlock(history, ancestor, true, direct).has_value());
    BOOST_REQUIRE(direct.IsError());
    BOOST_CHECK(!direct.IsInvalid());
    BOOST_CHECK_THROW(manager.GetSignalsStage(ancestor), CoinbaseChainlockReadError);
    // A current candidate with no MNHF tx still needs to replay its missing ancestor.
    CBlockIndex current;
    current.pprev = ancestor;
    current.nHeight = ancestor->nHeight + 1;
    BlockValidationState replay;
    BOOST_CHECK(!manager.ProcessBlock(CBlock{}, &current, true, replay).has_value());
    BOOST_CHECK(replay.IsError());
    BOOST_CHECK(!replay.IsInvalid());
    BOOST_CHECK_EQUAL(replay.GetRejectReason(), direct.GetRejectReason());
}

// A block of the MNHF replay that cannot be read back is damaged local storage (dbwrapper_error). ProcessBlock
// must let it through as itself: not a consensus rejection (its generic handler would have made it one) and not
// a local ChainLock error, so that the validation path reports a local error and a background boundary stops
// the node in order.
BOOST_FIXTURE_TEST_CASE(mnhf_replay_storage_error_passes_through, QuorumHistoryReadSetup)
{
    LOCK(cs_main);
    auto& manager = *m_node.mnhf_manager;
    CBlockIndex* tip = m_node.chainman->ActiveTip();
    // The replay starts above the last block with known signals.
    m_node.evodb->Write(std::make_pair(std::string{"mnhf_s2"}, tip->GetBlockHash()), CMNHFManager::Signals{});
    // An ancestor marked as having its data, in a block file that does not exist.
    CBlockIndex* unreadable = m_node.chainman->m_blockman.InsertBlockIndex(GetRandHash());
    unreadable->pprev = tip;
    unreadable->nHeight = tip->nHeight + 1;
    unreadable->nStatus = BLOCK_HAVE_DATA;
    unreadable->nFile = 998;
    unreadable->nDataPos = 0;
    unreadable->BuildSkip();
    BOOST_CHECK_THROW(manager.GetSignalsStage(unreadable), dbwrapper_error);

    // A candidate above it, with no MNHF transaction of its own, replays the ancestor.
    CBlockIndex current;
    current.pprev = unreadable;
    current.nHeight = unreadable->nHeight + 1;
    BlockValidationState state;
    BOOST_CHECK_THROW(manager.ProcessBlock(CBlock{}, &current, true, state), dbwrapper_error);
    BOOST_CHECK(!state.IsInvalid());
    BOOST_CHECK(!state.IsError());
}

// The quorum merkle root of the coinbase payload lists the active quorums from the index of mined commitments and
// reads each one's commitment record. A record the index points to and the database does not hold, or holds in a
// form that does not decode, is damage to this node's own database, not something a block did. It was reported as
// a consensus failure of the block ("commitment-not-found"); it has to be a local error that stops the node in
// order and names the way out.
BOOST_AUTO_TEST_CASE(a_missing_quorum_commitment_record_is_a_local_error)
{
    auto& evodb = *Assert(m_node.evodb);
    const auto& qblockman = *Assert(Assert(m_node.llmq_ctx)->quorum_block_processor);
    const auto params = *Assert(Params().GetLLMQ(Params().GetConsensus().llmqTypeChainLocks));
    // The abort requests a shutdown, which writes to the shutdown pipe.
    BOOST_REQUIRE(InitShutdownState());
    LOCK(cs_main);
    const CBlockIndex* tip = m_node.chainman->ActiveTip();
    const CBlockIndex* quorum_base = tip->GetAncestor(tip->nHeight - 4);
    const auto index_key = MinedCommitmentIndexKey(params.type, tip->nHeight);
    const auto record_key = MinedCommitmentKey(params.type, quorum_base->GetBlockHash());
    // The damage goes into the database itself, below the evodb transactions, as a restart finds it.
    BOOST_REQUIRE(evodb.CommitRootTransaction());
    auto& db = evodb.GetRawDB();
    BOOST_REQUIRE(!db.Exists(index_key));
    BOOST_REQUIRE(!db.Exists(record_key));
    const CBlock block = BlockWithCbTx(CCbTx{});
    uint256 root;
    {
        // No quorum mined yet.
        BlockValidationState state;
        BOOST_REQUIRE(CalcCbTxMerkleRootQuorums(block, tip, qblockman, root, state));
        BOOST_CHECK(root.IsNull());
    }

    BOOST_REQUIRE(db.Write(index_key, quorum_base->nHeight));
    for (const bool missing : {true, false}) {
        const std::string damage{missing ? "missing record" : "undecodable record"};
        if (!missing) BOOST_REQUIRE(db.Write(record_key, uint8_t{0xfd}));
        BlockValidationState state;
        BOOST_CHECK(!CalcCbTxMerkleRootQuorums(block, tip, qblockman, root, state));
        BOOST_CHECK_MESSAGE(state.IsError() && !state.IsInvalid(), damage << ": not a local error: " << state.ToString());
        BOOST_CHECK_MESSAGE(ShutdownRequested(), damage << ": the node kept running on the damaged database");
        BOOST_CHECK_MESSAGE(AbortNamesTheWayOut(), damage << ": the abort does not name -reindex: " << GetWarnings(true).original);
        AbortShutdown();
        SetMiscWarning(Untranslated(""));
    }

    // With its record whole the same index entry is a quorum like any other, and its commitment is the root.
    const llmq::CFinalCommitment qc(params, quorum_base->GetBlockHash());
    BOOST_REQUIRE(db.Write(record_key, std::make_pair(qc, tip->GetBlockHash())));
    {
        BlockValidationState state;
        BOOST_CHECK(CalcCbTxMerkleRootQuorums(block, tip, qblockman, root, state));
        BOOST_CHECK(state.IsValid());
        BOOST_CHECK_EQUAL(root, ::SerializeHash(qc));
        BOOST_CHECK(!ShutdownRequested());
    }
    BOOST_REQUIRE(db.Erase(index_key));
    BOOST_REQUIRE(db.Erase(record_key));
}

// The same damage where it decides something: a good block arrives. It was marked invalid for good, so the node
// stayed off the chain even after the database was rebuilt. The block has to stay as it was, the node stop, and the
// same block connect once the database is whole again. The miner meets the damage the same way.
BOOST_FIXTURE_TEST_CASE(a_good_block_is_not_rejected_for_a_missing_local_commitment_record, QuorumRootChainSetup)
{
    auto& chainman = *Assert(m_node.chainman);
    auto& evodb = *Assert(m_node.evodb);
    const auto params = *Assert(Params().GetLLMQ(Params().GetConsensus().llmqTypeChainLocks));
    BOOST_REQUIRE(InitShutdownState());

    // A good block, made while the database is whole.
    const auto block = std::make_shared<const CBlock>(CreateBlock({}, coinbaseKey, chainman.ActiveChainstate()));
    const auto cbtx = GetTxPayload<CCbTx>(*block->vtx[0]);
    BOOST_REQUIRE(cbtx.has_value());
    BOOST_REQUIRE(cbtx->nVersion >= CCbTx::Version::MERKLE_ROOT_QUORUMS);
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return chainman.ActiveTip());
    BOOST_REQUIRE_EQUAL(block->hashPrevBlock, tip->GetBlockHash());

    // An index entry without its record, written below the evodb transaction the block's connection opens and
    // rolls back on failure.
    const auto index_key = MinedCommitmentIndexKey(params.type, tip->nHeight);
    BOOST_REQUIRE(evodb.CommitRootTransaction());
    BOOST_REQUIRE(!evodb.GetRawDB().Exists(index_key));
    BOOST_REQUIRE(evodb.GetRawDB().Write(index_key, tip->nHeight - 4));

    chainman.ProcessNewBlock(Params(), block, /*force_processing=*/true, /*new_block=*/nullptr);
    {
        LOCK(cs_main);
        BOOST_CHECK_EQUAL(chainman.ActiveTip()->GetBlockHash(), tip->GetBlockHash());
        const CBlockIndex* index = chainman.m_blockman.LookupBlockIndex(block->GetHash());
        BOOST_REQUIRE(index != nullptr);
        BOOST_CHECK_MESSAGE((index->nStatus & BLOCK_FAILED_MASK) == 0, "the good block was marked invalid");
    }
    BOOST_CHECK_MESSAGE(ShutdownRequested(), "the node kept running on the damaged database");
    BOOST_CHECK_MESSAGE(AbortNamesTheWayOut(), "the abort does not name -reindex: " << GetWarnings(true).original);
    AbortShutdown();
    SetMiscWarning(Untranslated(""));

    // A block template on the damaged database fails as before, and now stops the node as well.
    BOOST_CHECK_THROW(CreateBlock({}, coinbaseKey, chainman.ActiveChainstate()), std::runtime_error);
    BOOST_CHECK_MESSAGE(ShutdownRequested(), "the miner kept running on the damaged database");
    AbortShutdown();
    SetMiscWarning(Untranslated(""));

    // Once the database is whole again, the same block connects.
    BOOST_REQUIRE(evodb.GetRawDB().Erase(index_key));
    BlockValidationState state;
    BOOST_CHECK(chainman.ActiveChainstate().ActivateBestChain(state, block));
    BOOST_CHECK(state.IsValid());
    BOOST_CHECK_EQUAL(WITH_LOCK(::cs_main, return chainman.ActiveTip()->GetBlockHash()), block->GetHash());
    BOOST_CHECK(!ShutdownRequested());
}

BOOST_AUTO_TEST_SUITE_END()
