// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <bls/bls_worker.h>
#include <chainparams.h>
#include <crypto/common.h>
#include <llmq/commitment.h>
#include <llmq/context.h>
#include <llmq/quorums.h>
#include <llmq/signing_shares.h>
#include <streams.h>
#include <uint256.h>
#include <util/time.h>
#include <validation.h>
#include <version.h>

#include <test/util/setup_common.h>

#include <boost/test/unit_test.hpp>

#include <set>
#include <unordered_map>
#include <vector>

namespace llmq {
// The manager's own bookkeeping, without a masternode or a mined quorum
struct SigSharesManagerTest {
    static void Track(CSigSharesManager& manager, const uint256& sign_hash)
    {
        LOCK(manager.cs);
        manager.timeSeenForSessions[sign_hash] = GetTime<std::chrono::seconds>().count();
    }
    static bool Tracked(CSigSharesManager& manager, const uint256& sign_hash)
    {
        LOCK(manager.cs);
        return manager.timeSeenForSessions.count(sign_hash) != 0;
    }
    static void Cleanup(CSigSharesManager& manager, const CConnman& connman)
    {
        manager.lastCleanupTime = 0;
        manager.Cleanup(connman);
    }
};
} // namespace llmq

using namespace llmq;

namespace {

uint256 GetTestQuorumHash(uint32_t n)
{
    uint256 h;
    WriteLE32(h.begin(), n);
    return h;
}

CSigSesAnn MakeSigSesAnn(uint32_t session_id, uint32_t nonce, Consensus::LLMQType llmq_type = Consensus::LLMQType::LLMQ_50_60)
{
    return CSigSesAnn{session_id, llmq_type, GetTestQuorumHash(1), GetTestQuorumHash(2), GetTestQuorumHash(nonce)};
}

CSigShare MakeSigShare(uint32_t nonce, Consensus::LLMQType llmq_type = Consensus::LLMQType::LLMQ_50_60)
{
    CSigShare sig_share{llmq_type, GetTestQuorumHash(1), GetTestQuorumHash(2), GetTestQuorumHash(nonce), 1, CBLSLazySignature{}};
    sig_share.UpdateKey();
    return sig_share;
}

// The share of quorum member 1 for the session of MakeSigShare(nonce), signed with sk
CSigShare MakeSignedSigShare(uint32_t nonce, const CBLSSecretKey& sk)
{
    CSigShare sig_share{MakeSigShare(nonce)};
    const bool legacy{bls::bls_legacy_scheme.load()};
    sig_share.sigShare.Set(sk.Sign(sig_share.GetSignHash(), legacy), legacy);
    return sig_share;
}

bool SkipNone(const CSigShare&) { return false; }

// one and minus one among the secret keys (minus one is the order of the group, less one); a new key each call, as
// in bls_tests.cpp, so that no key outlives the BLS allocator
CBLSSecretKey SecretOne()
{
    return CBLSSecretKey{ParseHex("0000000000000000000000000000000000000000000000000000000000000001")};
}
CBLSSecretKey SecretMinusOne()
{
    return CBLSSecretKey{ParseHex("73eda753299d7d483339d80809a1d80553bda402fffe5bfeffffffff00000000")};
}

// The share with its signature moved by `times` times the signature of one on another share's sign hash: a wrong
// signature, which one moved the other way makes up for in a sum
CSigShare Moved(CSigShare sig_share, const uint256& other_hash, int times)
{
    const bool legacy{bls::bls_legacy_scheme.load()};
    CBLSSignature sig{sig_share.sigShare.Get()};
    const CBLSSecretKey unit{times > 0 ? SecretOne() : SecretMinusOne()};
    for (int i = 0; i < (times > 0 ? times : -times); ++i) {
        sig.AggregateInsecure(unit.Sign(other_hash, legacy));
    }
    sig_share.sigShare.Set(sig, legacy);
    return sig_share;
}

CBLSSignature Sum(const std::vector<CSigShare>& sig_shares)
{
    CBLSSignature sum{sig_shares.at(0).sigShare.Get()};
    for (size_t i = 1; i < sig_shares.size(); ++i) sum.AggregateInsecure(sig_shares[i].sigShare.Get());
    return sum;
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(llmq_signing_shares_tests, BasicTestingSetup)

// dash#7351, adapted: announcements are bounded per peer, but a refresh of an
// already-announced session must stay allowed, or an honest peer re-announcing
// with a new session id would wedge at the cap.
BOOST_AUTO_TEST_CASE(sig_ses_ann_respects_session_limit_but_allows_refresh)
{
    CSigSharesNodeState node_state;

    const CSigSesAnn ann1{MakeSigSesAnn(1, 1)};
    const CSigSesAnn ann2{MakeSigSesAnn(2, 2)};
    const CSigSesAnn ann3{MakeSigSesAnn(3, 3)};
    constexpr size_t max_sessions{2};

    BOOST_CHECK(node_state.CanCreateSessionFromAnn(ann1, max_sessions));
    node_state.GetOrCreateSessionFromAnn(ann1);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(), 1U);
    BOOST_CHECK_EQUAL(node_state.GetAnnouncementSessionCount(Consensus::LLMQType::LLMQ_50_60), 1U);

    BOOST_CHECK(node_state.CanCreateSessionFromAnn(ann2, max_sessions));
    node_state.GetOrCreateSessionFromAnn(ann2);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(), max_sessions);
    BOOST_CHECK_EQUAL(node_state.GetAnnouncementSessionCount(Consensus::LLMQType::LLMQ_50_60), max_sessions);

    BOOST_CHECK(!node_state.CanCreateSessionFromAnn(ann3, max_sessions));

    const CSigSesAnn ann1_refresh{4, Consensus::LLMQType::LLMQ_50_60, ann1.getQuorumHash(), ann1.getId(), ann1.getMsgHash()};
    BOOST_CHECK(node_state.CanCreateSessionFromAnn(ann1_refresh, max_sessions));
    node_state.GetOrCreateSessionFromAnn(ann1_refresh);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(), max_sessions);
    BOOST_CHECK_EQUAL(node_state.GetAnnouncementSessionCount(Consensus::LLMQType::LLMQ_50_60), max_sessions);
}

// A session the peer only knows because we sent it shares carries no announcement,
// so it must not consume the peer's announcement budget.
BOOST_AUTO_TEST_CASE(sig_ses_ann_limit_ignores_send_only_sessions)
{
    CSigSharesNodeState node_state;

    constexpr size_t max_sessions{1};
    const CSigShare sig_share{MakeSigShare(1)};
    const CSigSesAnn ann{MakeSigSesAnn(1, 2)};

    node_state.GetOrCreateSessionFromShare(sig_share);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(Consensus::LLMQType::LLMQ_50_60), 1U);
    BOOST_CHECK_EQUAL(node_state.GetAnnouncementSessionCount(Consensus::LLMQType::LLMQ_50_60), 0U);

    BOOST_CHECK(node_state.CanCreateSessionFromAnn(ann, max_sessions));
    node_state.GetOrCreateSessionFromAnn(ann);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(Consensus::LLMQType::LLMQ_50_60), 2U);
    BOOST_CHECK_EQUAL(node_state.GetAnnouncementSessionCount(Consensus::LLMQType::LLMQ_50_60), 1U);
}

BOOST_AUTO_TEST_CASE(sig_ses_ann_limit_is_per_llmq_type)
{
    CSigSharesNodeState node_state;

    constexpr size_t max_sessions{1};
    const CSigSesAnn ann1{MakeSigSesAnn(1, 1)};
    const CSigSesAnn ann2{MakeSigSesAnn(2, 2)};
    const CSigSesAnn other_type_ann{MakeSigSesAnn(3, 3, Consensus::LLMQType::LLMQ_400_60)};

    BOOST_CHECK(node_state.CanCreateSessionFromAnn(ann1, max_sessions));
    node_state.GetOrCreateSessionFromAnn(ann1);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(), 1U);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(Consensus::LLMQType::LLMQ_50_60), 1U);

    BOOST_CHECK(!node_state.CanCreateSessionFromAnn(ann2, max_sessions));
    BOOST_CHECK(node_state.CanCreateSessionFromAnn(other_type_ann, max_sessions));
    node_state.GetOrCreateSessionFromAnn(other_type_ann);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(), 2U);
    BOOST_CHECK_EQUAL(node_state.GetSessionCount(Consensus::LLMQType::LLMQ_400_60), 1U);
}

// dash#7415, adapted: the intake caps consult SigShareMap::Size() on every share,
// so the running count must track every mutating method exactly.
BOOST_AUTO_TEST_CASE(sig_share_map_size_tracks_mutations)
{
    SigShareMap<CSigShare> sig_share_map;
    const CSigShare sig_share1{MakeSigShare(1)};
    const CSigShare sig_share2{MakeSigShare(2)};

    BOOST_CHECK(sig_share_map.Add(sig_share1.GetKey(), sig_share1));
    BOOST_CHECK(!sig_share_map.Add(sig_share1.GetKey(), sig_share1));
    BOOST_CHECK(sig_share_map.Add(sig_share2.GetKey(), sig_share2));
    BOOST_CHECK_EQUAL(sig_share_map.Size(), 2U);

    sig_share_map.Erase(sig_share1.GetKey());
    sig_share_map.Erase(sig_share1.GetKey());
    BOOST_CHECK_EQUAL(sig_share_map.Size(), 1U);

    sig_share_map.EraseAllForSignHash(sig_share2.GetSignHash());
    sig_share_map.EraseAllForSignHash(sig_share2.GetSignHash());
    BOOST_CHECK_EQUAL(sig_share_map.Size(), 0U);
    BOOST_CHECK(sig_share_map.Empty());

    BOOST_CHECK(sig_share_map.Add(sig_share1.GetKey(), sig_share1));
    BOOST_CHECK(sig_share_map.Add(sig_share2.GetKey(), sig_share2));
    sig_share_map.EraseIf([&](const SigShareKey& k, const CSigShare&) { return k == sig_share1.GetKey(); });
    BOOST_CHECK_EQUAL(sig_share_map.Size(), 1U);

    sig_share_map.Clear();
    BOOST_CHECK_EQUAL(sig_share_map.Size(), 0U);
}

BOOST_AUTO_TEST_CASE(sig_share_map_bucket_erase_updates_size)
{
    SigShareMap<CSigShare> sig_share_map;
    const auto sign_hash = MakeSigShare(1).GetSignHash();

    for (uint16_t member = 0; member < 5; ++member) {
        CSigShare s{Consensus::LLMQType::LLMQ_50_60, GetTestQuorumHash(1), GetTestQuorumHash(2), GetTestQuorumHash(1),
                    member, CBLSLazySignature{}};
        s.UpdateKey();
        BOOST_CHECK_EQUAL(s.GetSignHash(), sign_hash);
        BOOST_CHECK(sig_share_map.Add(s.GetKey(), s));
    }
    BOOST_CHECK_EQUAL(sig_share_map.Size(), 5U);

    sig_share_map.EraseAllForSignHash(sign_hash);
    BOOST_CHECK(sig_share_map.Empty());
}

BOOST_AUTO_TEST_CASE(pending_sig_shares_session_removal_updates_count)
{
    CSigSharesNodeState node_state;
    const CSigShare sig_share1{MakeSigShare(1)};
    const CSigShare sig_share2{MakeSigShare(2)};

    BOOST_CHECK(node_state.pendingIncomingSigShares.Add(sig_share1.GetKey(), sig_share1));
    BOOST_CHECK(node_state.pendingIncomingSigShares.Add(sig_share2.GetKey(), sig_share2));
    BOOST_CHECK_EQUAL(node_state.pendingIncomingSigShares.Size(), 2U);

    node_state.RemoveSession(sig_share1.GetSignHash());
    BOOST_CHECK_EQUAL(node_state.pendingIncomingSigShares.Size(), 1U);
    BOOST_CHECK(!node_state.pendingIncomingSigShares.Has(sig_share1.GetKey()));
    BOOST_CHECK(node_state.pendingIncomingSigShares.Has(sig_share2.GetKey()));

    // Removing the same session twice, or a session with no pending shares, is a no-op.
    node_state.RemoveSession(sig_share1.GetSignHash());
    node_state.RemoveSession(MakeSigShare(3).GetSignHash());
    BOOST_CHECK_EQUAL(node_state.pendingIncomingSigShares.Size(), 1U);
}

namespace {

CBatchedSigShares MakeBatch(uint32_t session_id, size_t share_count)
{
    CBatchedSigShares batch;
    batch.sessionId = session_id;
    batch.sigShares.resize(share_count); // default pairs are enough to exercise the count invariant
    return batch;
}

} // namespace

// dash#7418, adapted: exercise the production QBSIGSHARES decoder directly. The
// outer batch count is bounded regardless of the inner contents; every batch here
// is empty, so only the outer-count guard can reject the stream, which keeps this
// a genuine test of that guard rather than an end-of-stream artifact.
BOOST_AUTO_TEST_CASE(qbsigshares_rejects_oversized_batch_count)
{
    std::vector<CBatchedSigShares> msgs(CSigSharesManager::MAX_MSGS_TOTAL_BATCHED_SIGS + 1);

    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    stream << msgs;

    BOOST_CHECK_THROW(CSigSharesManager::UnserializeBatchedSigShares(stream), std::ios_base::failure);
}

// The regression this targets: each batch is individually within the cap, but the
// running aggregate exceeds MAX_MSGS_TOTAL_BATCHED_SIGS, so the decoder must abort
// mid-stream rather than accept the cross product of the per-batch limits.
BOOST_AUTO_TEST_CASE(qbsigshares_rejects_oversized_aggregate_total)
{
    std::vector<CBatchedSigShares> msgs;
    msgs.push_back(MakeBatch(1, 300));
    msgs.push_back(MakeBatch(2, 200)); // 300 + 200 = 500 > 400, though each batch is <= the cap

    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    stream << msgs;

    BOOST_CHECK_THROW(CSigSharesManager::UnserializeBatchedSigShares(stream), std::ios_base::failure);
}

// A single batch over the cap must be rejected by the running total as well.
BOOST_AUTO_TEST_CASE(qbsigshares_rejects_oversized_single_batch)
{
    std::vector<CBatchedSigShares> msgs;
    msgs.push_back(MakeBatch(1, CSigSharesManager::MAX_MSGS_TOTAL_BATCHED_SIGS + 1));

    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    stream << msgs;

    BOOST_CHECK_THROW(CSigSharesManager::UnserializeBatchedSigShares(stream), std::ios_base::failure);
}

// Batches whose aggregate is exactly at the cap must be accepted and decoded intact.
BOOST_AUTO_TEST_CASE(qbsigshares_accepts_aggregate_at_cap)
{
    std::vector<CBatchedSigShares> msgs;
    msgs.push_back(MakeBatch(1, 200));
    msgs.push_back(MakeBatch(2, CSigSharesManager::MAX_MSGS_TOTAL_BATCHED_SIGS - 200));

    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    stream << msgs;

    std::vector<CBatchedSigShares> decoded;
    BOOST_CHECK_NO_THROW(decoded = CSigSharesManager::UnserializeBatchedSigShares(stream));
    BOOST_CHECK_EQUAL(decoded.size(), 2U);
    BOOST_CHECK_EQUAL(decoded[0].sigShares.size(), 200U);
    BOOST_CHECK_EQUAL(decoded[1].sigShares.size(), CSigSharesManager::MAX_MSGS_TOTAL_BATCHED_SIGS - 200);
}

// dash 34264586, adapted: a QSIGSHARESINV/QGETSIGSHARES inventory carries one bit
// per quorum member, so a declared size above the largest quorum must be rejected
// before the bitset is allocated. Without the bound these few bytes decode into a
// MAX_SIZE-bit inventory.
BOOST_AUTO_TEST_CASE(sig_shares_inv_rejects_oversized_declared_size)
{
    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    stream << VARINT(uint32_t{1}) << COMPACTSIZE(uint64_t{MAX_SIZE}) << uint8_t{1} << VARINT(uint32_t{0});

    CSigSharesInv inv;
    BOOST_CHECK_EXCEPTION(stream >> inv, std::ios_base::failure, HasReason("CSigSharesInv::inv size too large"));
    BOOST_CHECK(inv.inv.empty());
}

// The same inventory path must reject a varint offset that used to wrap the
// signed bitset index negative (dash ad43e1ea).
BOOST_AUTO_TEST_CASE(sig_shares_inv_rejects_wrapping_offset)
{
    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    stream << VARINT(uint32_t{1}) << COMPACTSIZE(uint64_t{Consensus::MAX_LLMQ_SIZE}) << uint8_t{1}
           << VARINT(uint32_t{0x80000001}) << VARINT(uint32_t{0});

    CSigSharesInv inv;
    BOOST_CHECK_EXCEPTION(stream >> inv, std::ios_base::failure, HasReason("out of bounds index"));
}

// An inventory for the largest quorum must still round-trip in both bitset
// encodings: sparse (varint offsets) and dense (fixed bitmap).
BOOST_AUTO_TEST_CASE(sig_shares_inv_accepts_max_quorum_size)
{
    for (const bool dense : {false, true}) {
        CSigSharesInv original;
        original.sessionId = 7;
        original.Init(Consensus::MAX_LLMQ_SIZE);
        original.Set(0, true);
        original.Set(Consensus::MAX_LLMQ_SIZE - 1, true);
        if (dense) original.SetAll(true);

        CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
        stream << original;

        CSigSharesInv decoded;
        stream >> decoded;
        BOOST_CHECK_EQUAL(decoded.sessionId, original.sessionId);
        BOOST_CHECK(decoded.inv == original.inv);
        BOOST_CHECK(stream.empty());
    }
}

// The cases below that speak of wrong signatures adding up right in a batch were written when the batch checked the
// plain sum. It now weighs each share by a secret number of its own (CBLSBatchVerifier), so such shares pass it, in
// whatever group they are verified, only by a chance of at most about 2^-128; the cases hold as they are, and they pin
// which nodes are named for the ban. The last case is the one for the weights.

// Two nodes send the same share (one session, one member) with different signatures in one batch: each signature is
// verified as its node sent it. The node whose signature is wrong is a bad source, and the share processed is the other
// node's, with the right signature. Every way round: either node sends the wrong one, and the map is filled in either
// order (the order of its walk follows from that, and is not set).
BOOST_AUTO_TEST_CASE(same_share_from_two_nodes_is_verified_for_each)
{
    CBLSSecretKey sk_member, sk_other;
    sk_member.MakeNewKey();
    sk_other.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare right{MakeSignedSigShare(3, sk_member)};
    const CSigShare wrong{MakeSignedSigShare(3, sk_other)}; // it decodes, but it is not member 1's signature
    BOOST_REQUIRE(right.GetKey() == wrong.GetKey());
    BOOST_REQUIRE(wrong.sigShare.Get().IsValid());

    for (const NodeId bad : {NodeId{1}, NodeId{2}}) {
        for (const bool good_first : {true, false}) {
            const NodeId good{bad == 1 ? 2 : 1};
            std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
            if (good_first) {
                by_node[good].push_back(right);
                by_node[bad].push_back(wrong);
            } else {
                by_node[bad].push_back(wrong);
                by_node[good].push_back(right);
            }
            std::set<NodeId> bad_sources;
            size_t verify_count{0};
            const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                                    bad_sources, verify_count)};
            BOOST_CHECK_EQUAL(verify_count, 2U);
            BOOST_CHECK(bad_sources == std::set<NodeId>{bad});
            BOOST_REQUIRE_EQUAL(verified.size(), 1U);
            BOOST_REQUIRE_EQUAL(verified.count(good), 1U);
            BOOST_REQUIRE_EQUAL(verified.at(good).size(), 1U);
            BOOST_CHECK(verified.at(good)[0].sigShare.Get() == right.sigShare.Get());
        }
    }
}

// Two nodes send the same share with two different wrong signatures that add up to twice the right one, the sum of two
// right copies: the batch, which checks that sum only, would take both, and the first one processed would be stored.
// A share that came more than once is verified on its own, once for each different signature: both nodes are bad
// sources, and neither copy is processed.
BOOST_AUTO_TEST_CASE(wrong_signatures_of_one_share_that_add_up_are_not_processed)
{
    CBLSSecretKey sk_member;
    sk_member.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CBLSSecretKey one{SecretOne()};
    const CBLSSecretKey minus_one{SecretMinusOne()};
    BOOST_REQUIRE(one.IsValid() && minus_one.IsValid());
    CBLSSecretKey sk_up{sk_member};
    CBLSSecretKey sk_down{sk_member};
    sk_up.AggregateInsecure(one);
    sk_down.AggregateInsecure(minus_one);
    const CSigShare up{MakeSignedSigShare(9, sk_up)};
    const CSigShare down{MakeSignedSigShare(9, sk_down)};
    const CSigShare right{MakeSignedSigShare(9, sk_member)};
    BOOST_REQUIRE(up.GetKey() == down.GetKey());
    BOOST_REQUIRE(!up.sigShare.Get().VerifyInsecure(pk_member, up.GetSignHash()));
    BOOST_REQUIRE(!down.sigShare.Get().VerifyInsecure(pk_member, down.GetSignHash()));
    CBLSSignature sum{up.sigShare.Get()};
    sum.AggregateInsecure(down.sigShare.Get());
    CBLSSignature twice{right.sigShare.Get()};
    twice.AggregateInsecure(right.sigShare.Get());
    BOOST_REQUIRE(sum == twice);

    std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
    by_node[1].push_back(up);
    by_node[2].push_back(down);
    std::set<NodeId> bad_sources;
    size_t verify_count{0};
    const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                            bad_sources, verify_count)};
    BOOST_CHECK_EQUAL(verify_count, 2U);
    BOOST_CHECK(bad_sources == (std::set<NodeId>{1, 2}));
    BOOST_CHECK(verified.empty());
}

// A share that is left out of the verification, because its request has a recovered signature already, is not
// processed either: the recovered signature may be gone by the time the shares are processed. Its wrong signature does
// not make the node a bad source, and the node's other share is processed.
BOOST_AUTO_TEST_CASE(share_left_out_of_the_verification_is_not_processed)
{
    CBLSSecretKey sk_member, sk_other;
    sk_member.MakeNewKey();
    sk_other.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare skipped{MakeSignedSigShare(4, sk_other)};
    const CSigShare kept{MakeSignedSigShare(5, sk_member)};

    std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
    by_node[1].push_back(skipped);
    by_node[1].push_back(kept);
    std::set<NodeId> bad_sources;
    size_t verify_count{0};
    const auto verified{VerifySigShareBatch(
        by_node, [&](const CSigShare& sig_share) { return sig_share.GetKey() == skipped.GetKey(); },
        [&](const CSigShare&) { return pk_member; }, bad_sources, verify_count)};
    BOOST_CHECK_EQUAL(verify_count, 1U);
    BOOST_CHECK(bad_sources.empty());
    BOOST_REQUIRE_EQUAL(verified.count(1), 1U);
    BOOST_REQUIRE_EQUAL(verified.at(1).size(), 1U);
    BOOST_CHECK(verified.at(1)[0].GetKey() == kept.GetKey());
}

// A share that does not decode makes its node a bad source: none of its shares are processed, the one before it
// included, while the share of another node is.
BOOST_AUTO_TEST_CASE(undecodable_share_drops_its_node_from_the_batch)
{
    CBLSSecretKey sk_member;
    sk_member.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare before{MakeSignedSigShare(6, sk_member)};
    CSigShare undecodable{MakeSigShare(7)};
    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    const std::vector<uint8_t> junk(CBLSSignature::SerSize, 0xff);
    stream.write(MakeByteSpan(junk));
    stream >> undecodable.sigShare;
    BOOST_REQUIRE(!undecodable.sigShare.Get().IsValid());
    const CSigShare other{MakeSignedSigShare(8, sk_member)};

    std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
    by_node[1].push_back(before);
    by_node[1].push_back(undecodable);
    by_node[2].push_back(other);
    std::set<NodeId> bad_sources;
    size_t verify_count{0};
    const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                            bad_sources, verify_count)};
    BOOST_CHECK_EQUAL(verify_count, 1U);
    BOOST_CHECK(bad_sources == std::set<NodeId>{1});
    BOOST_REQUIRE_EQUAL(verified.size(), 1U);
    BOOST_REQUIRE_EQUAL(verified.count(2), 1U);
    BOOST_REQUIRE_EQUAL(verified.at(2).size(), 1U);
    BOOST_CHECK(verified.at(2)[0].GetKey() == other.GetKey());
}

// Two nodes send the same wrong signature for one share, and one of them a second share whose wrong signature makes
// up for both copies in a sum: counted twice, the copies would take the batch, and the wrong share would be stored. A
// share that came more than once is verified on its own, once for its signature, before anything goes into the batch:
// both nodes are bad sources, and nothing is processed.
BOOST_AUTO_TEST_CASE(copies_of_a_share_do_not_weigh_more_in_the_batch)
{
    CBLSSecretKey sk_member;
    sk_member.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare a_right{MakeSignedSigShare(10, sk_member)};
    const CSigShare c_right{MakeSignedSigShare(11, sk_member)};
    const CSigShare a_wrong{Moved(a_right, a_right.GetSignHash(), 1)};
    const CSigShare c_wrong{Moved(c_right, a_right.GetSignHash(), -2)};
    BOOST_REQUIRE(!a_wrong.sigShare.Get().VerifyInsecure(pk_member, a_wrong.GetSignHash()));
    BOOST_REQUIRE(!c_wrong.sigShare.Get().VerifyInsecure(pk_member, c_wrong.GetSignHash()));
    BOOST_REQUIRE(Sum({a_wrong, a_wrong, c_wrong}) == Sum({a_right, a_right, c_right}));

    std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
    by_node[1].push_back(a_wrong);
    by_node[1].push_back(c_wrong);
    by_node[2].push_back(a_wrong);
    std::set<NodeId> bad_sources;
    size_t verify_count{0};
    const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                            bad_sources, verify_count)};
    BOOST_CHECK_EQUAL(verify_count, 1U);
    BOOST_CHECK(bad_sources == (std::set<NodeId>{1, 2}));
    BOOST_CHECK(verified.empty());
}

// A node sends a share whose wrong signature another node's wrong share makes up for in a sum, and, after it, a wrong
// signature for a share that a third node sends right. That node is a bad source before anything goes into the batch,
// so its first share is not in the batch either: the other node's wrong share is verified alone there and fails. Only
// the third node's share is processed.
BOOST_AUTO_TEST_CASE(share_of_a_bad_source_is_not_left_in_the_batch)
{
    CBLSSecretKey sk_member, sk_other;
    sk_member.MakeNewKey();
    sk_other.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare a_right{MakeSignedSigShare(12, sk_member)};
    const CSigShare c_right{MakeSignedSigShare(13, sk_member)};
    const CSigShare a_wrong{Moved(a_right, a_right.GetSignHash(), 1)};
    const CSigShare c_wrong{Moved(c_right, a_right.GetSignHash(), -1)};
    BOOST_REQUIRE(Sum({a_wrong, c_wrong}) == Sum({a_right, c_right}));
    const CSigShare b_right{MakeSignedSigShare(14, sk_member)};
    const CSigShare b_wrong{MakeSignedSigShare(14, sk_other)};

    std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
    by_node[1].push_back(a_wrong);
    by_node[1].push_back(b_wrong);
    by_node[2].push_back(c_wrong);
    by_node[3].push_back(b_right);
    std::set<NodeId> bad_sources;
    size_t verify_count{0};
    const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                            bad_sources, verify_count)};
    BOOST_CHECK_EQUAL(verify_count, 3U);
    BOOST_CHECK(bad_sources == (std::set<NodeId>{1, 2}));
    BOOST_REQUIRE_EQUAL(verified.size(), 1U);
    BOOST_REQUIRE_EQUAL(verified.count(3), 1U);
    BOOST_REQUIRE_EQUAL(verified.at(3).size(), 1U);
    BOOST_CHECK(verified.at(3)[0].sigShare.Get() == b_right.sigShare.Get());
}

// Two nodes each send a share with a wrong signature, the two making up for each other in a sum, and two other nodes
// send the same wrong signature for a third share. The copies are found wrong on their own, and their nodes are bad
// sources. Without them the two wrong shares would add up right in the batch; a batch with them would fail and verify
// each node's shares on its own. So, once a node is found bad, the rest is verified node by node: the two nodes are bad
// sources too, and only a fifth node's right share is processed.
BOOST_AUTO_TEST_CASE(wrong_shares_of_two_nodes_that_add_up_fail_once_another_node_is_bad)
{
    CBLSSecretKey sk_member, sk_other;
    sk_member.MakeNewKey();
    sk_other.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare a_right{MakeSignedSigShare(15, sk_member)};
    const CSigShare c_right{MakeSignedSigShare(16, sk_member)};
    const CSigShare a_wrong{Moved(a_right, a_right.GetSignHash(), 1)};
    const CSigShare c_wrong{Moved(c_right, a_right.GetSignHash(), -1)};
    BOOST_REQUIRE(!a_wrong.sigShare.Get().VerifyInsecure(pk_member, a_wrong.GetSignHash()));
    BOOST_REQUIRE(!c_wrong.sigShare.Get().VerifyInsecure(pk_member, c_wrong.GetSignHash()));
    BOOST_REQUIRE(Sum({a_wrong, c_wrong}) == Sum({a_right, c_right}));
    const CSigShare b_wrong{MakeSignedSigShare(17, sk_other)};
    const CSigShare d_right{MakeSignedSigShare(18, sk_member)};

    std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
    by_node[1].push_back(a_wrong);
    by_node[2].push_back(c_wrong);
    by_node[3].push_back(b_wrong);
    by_node[4].push_back(b_wrong);
    by_node[5].push_back(d_right);
    std::set<NodeId> bad_sources;
    size_t verify_count{0};
    const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                            bad_sources, verify_count)};
    BOOST_CHECK_EQUAL(verify_count, 4U);
    BOOST_CHECK(bad_sources == (std::set<NodeId>{1, 2, 3, 4}));
    BOOST_REQUIRE_EQUAL(verified.size(), 1U);
    BOOST_REQUIRE_EQUAL(verified.count(5), 1U);
    BOOST_REQUIRE_EQUAL(verified.at(5).size(), 1U);
    BOOST_CHECK(verified.at(5)[0].sigShare.Get() == d_right.sigShare.Get());
}

// A node sends a share and one that does not decode, in either order: the node is dropped. Another node sends the same
// share with a wrong signature, and a second share whose wrong signature makes up for it in a sum. The share came
// twice, also with the dropped node's copy counted (sent after the share that does not decode, too), so the other
// node's copy is verified on its own and fails: that node is a bad source too, and nothing is processed. Counted without
// the dropped node's copy, the two wrong shares would add up right in that node's own batch.
BOOST_AUTO_TEST_CASE(share_of_a_dropped_node_counts_as_a_copy)
{
    CBLSSecretKey sk_member;
    sk_member.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare a_right{MakeSignedSigShare(19, sk_member)};
    const CSigShare c_right{MakeSignedSigShare(20, sk_member)};
    const CSigShare a_wrong{Moved(a_right, a_right.GetSignHash(), 1)};
    const CSigShare c_wrong{Moved(c_right, a_right.GetSignHash(), -1)};
    BOOST_REQUIRE(Sum({a_wrong, c_wrong}) == Sum({a_right, c_right}));
    CSigShare undecodable{MakeSigShare(21)};
    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    const std::vector<uint8_t> junk(CBLSSignature::SerSize, 0xff);
    stream.write(MakeByteSpan(junk));
    stream >> undecodable.sigShare;
    BOOST_REQUIRE(!undecodable.sigShare.Get().IsValid());

    for (const bool undecodable_first : {false, true}) {
        std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
        if (undecodable_first) by_node[1].push_back(undecodable);
        by_node[1].push_back(a_right);
        if (!undecodable_first) by_node[1].push_back(undecodable);
        by_node[2].push_back(a_wrong);
        by_node[2].push_back(c_wrong);
        std::set<NodeId> bad_sources;
        size_t verify_count{0};
        const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                                bad_sources, verify_count)};
        BOOST_CHECK_EQUAL(verify_count, 1U);
        BOOST_CHECK(bad_sources == (std::set<NodeId>{1, 2}));
        BOOST_CHECK(verified.empty());
    }
}

// A node sends a share with a wrong signature, and another node sends it right, with two more shares whose wrong
// signatures make up for each other in a sum; a third node sends a share right. The first node is found bad before the
// batch, by its copy, or by a share that does not decode after it (its copy is not verified then). Had the copies gone
// into the batch, a wrong copy pushed first would have stood for the share under both nodes, and the second node's
// batch would have failed with it. The second node's other shares are verified one by one instead, whichever copy came
// first, and fail: both nodes are bad sources, and only the third node's share is processed. Verified in one batch of
// that node, its two wrong shares would add up right. Every way round: the map is filled in either order.
BOOST_AUTO_TEST_CASE(right_copy_does_not_let_wrong_shares_of_its_node_add_up)
{
    CBLSSecretKey sk_member, sk_other;
    sk_member.MakeNewKey();
    sk_other.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare k_right{MakeSignedSigShare(22, sk_member)};
    const CSigShare k_wrong{MakeSignedSigShare(22, sk_other)};
    const CSigShare x_right{MakeSignedSigShare(23, sk_member)};
    const CSigShare y_right{MakeSignedSigShare(24, sk_member)};
    const CSigShare x_wrong{Moved(x_right, x_right.GetSignHash(), 1)};
    const CSigShare y_wrong{Moved(y_right, x_right.GetSignHash(), -1)};
    BOOST_REQUIRE(x_wrong.GetSignHash() != y_wrong.GetSignHash());
    BOOST_REQUIRE(!x_wrong.sigShare.Get().VerifyInsecure(pk_member, x_wrong.GetSignHash()));
    BOOST_REQUIRE(!y_wrong.sigShare.Get().VerifyInsecure(pk_member, y_wrong.GetSignHash()));
    BOOST_REQUIRE(Sum({x_wrong, y_wrong}) == Sum({x_right, y_right}));
    const CSigShare d_right{MakeSignedSigShare(25, sk_member)};
    CSigShare undecodable{MakeSigShare(26)};
    CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
    const std::vector<uint8_t> junk(CBLSSignature::SerSize, 0xff);
    stream.write(MakeByteSpan(junk));
    stream >> undecodable.sigShare;
    BOOST_REQUIRE(!undecodable.sigShare.Get().IsValid());

    for (const bool dropped : {false, true}) {
        for (const bool bad_first : {true, false}) {
            std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
            const auto fill_bad{[&] {
                by_node[1].push_back(k_wrong);
                if (dropped) by_node[1].push_back(undecodable);
            }};
            if (bad_first) fill_bad();
            by_node[2].push_back(k_right);
            by_node[2].push_back(x_wrong);
            by_node[2].push_back(y_wrong);
            if (!bad_first) fill_bad();
            by_node[3].push_back(d_right);
            std::set<NodeId> bad_sources;
            size_t verify_count{0};
            const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                                    bad_sources, verify_count)};
            // the copies (two signatures, or the second node's alone), the first of the second node's wrong shares,
            // and the third node's share
            BOOST_CHECK_EQUAL(verify_count, dropped ? 3U : 4U);
            BOOST_CHECK(bad_sources == (std::set<NodeId>{1, 2}));
            BOOST_REQUIRE_EQUAL(verified.size(), 1U);
            BOOST_REQUIRE_EQUAL(verified.count(3), 1U);
            BOOST_REQUIRE_EQUAL(verified.at(3).size(), 1U);
            BOOST_CHECK(verified.at(3)[0].sigShare.Get() == d_right.sigShare.Get());
        }
    }
}

// A node sends two shares whose wrong signatures cancel out in a sum. The batch weighs each share by a secret number of
// its own, so the sum hides them only by a chance of about 2^-128: neither share is processed. A node without the
// weights takes both and sends them on, so their sender is not named for the ban. The sender of a share that is wrong
// by itself is, and the right share of a third node is processed, with the pair's node alone and with both.
BOOST_AUTO_TEST_CASE(wrong_shares_of_one_node_that_add_up_are_dropped_without_a_ban)
{
    CBLSSecretKey sk_member, sk_other;
    sk_member.MakeNewKey();
    sk_other.MakeNewKey();
    const CBLSPublicKey pk_member{sk_member.GetPublicKey()};
    const CSigShare a_right{MakeSignedSigShare(27, sk_member)};
    const CSigShare c_right{MakeSignedSigShare(28, sk_member)};
    const CSigShare a_wrong{Moved(a_right, a_right.GetSignHash(), 1)};
    const CSigShare c_wrong{Moved(c_right, a_right.GetSignHash(), -1)};
    BOOST_REQUIRE(a_wrong.GetSignHash() != c_wrong.GetSignHash());
    BOOST_REQUIRE(!a_wrong.sigShare.Get().VerifyInsecure(pk_member, a_wrong.GetSignHash()));
    BOOST_REQUIRE(!c_wrong.sigShare.Get().VerifyInsecure(pk_member, c_wrong.GetSignHash()));
    BOOST_REQUIRE(Sum({a_wrong, c_wrong}) == Sum({a_right, c_right}));
    const CSigShare d_right{MakeSignedSigShare(29, sk_member)};
    const CSigShare e_wrong{MakeSignedSigShare(30, sk_other)};

    for (const bool with_wrong_node : {false, true}) {
        std::unordered_map<NodeId, std::vector<CSigShare>> by_node;
        by_node[1].push_back(a_wrong);
        by_node[1].push_back(c_wrong);
        by_node[2].push_back(d_right);
        if (with_wrong_node) by_node[3].push_back(e_wrong);
        std::set<NodeId> bad_sources;
        size_t verify_count{0};
        const auto verified{VerifySigShareBatch(by_node, SkipNone, [&](const CSigShare&) { return pk_member; },
                                                bad_sources, verify_count)};
        BOOST_CHECK_EQUAL(verify_count, with_wrong_node ? 4U : 3U);
        BOOST_CHECK(bad_sources == (with_wrong_node ? std::set<NodeId>{3} : std::set<NodeId>{}));
        BOOST_REQUIRE_EQUAL(verified.size(), 1U);
        BOOST_REQUIRE_EQUAL(verified.count(2), 1U);
        BOOST_REQUIRE_EQUAL(verified.at(2).size(), 1U);
        BOOST_CHECK(verified.at(2)[0].sigShare.Get() == d_right.sigShare.Get());
    }
}

// Signing again restarts the timeout of a session that is still tracked, so that the next Cleanup does not drop it
// before its shares are sent again. It does not start the tracking of another session.
BOOST_FIXTURE_TEST_CASE(session_signed_again_restarts_its_timeout, TestingSetup)
{
    auto& manager = *m_node.llmq_ctx->shareman;
    const auto llmq_params = Params().GetLLMQ(Consensus::LLMQType::LLMQ_50_60);
    BOOST_REQUIRE(llmq_params.has_value());
    auto commitment = std::make_unique<CFinalCommitment>();
    commitment->llmqType = llmq_params->type;
    commitment->quorumHash = GetTestQuorumHash(1);
    const auto quorum = std::make_shared<CQuorum>(*llmq_params, *m_node.llmq_ctx->bls_worker);
    quorum->Init(std::move(commitment), WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Tip()), uint256::ONE, {});

    const CSigShare signed_again{MakeSigShare(1)}, left_alone{MakeSigShare(2)}, untracked{MakeSigShare(3)};
    const int64_t start{GetTime()};
    SetMockTime(start);
    SigSharesManagerTest::Track(manager, signed_again.GetSignHash());
    SigSharesManagerTest::Track(manager, left_alone.GetSignHash());

    // Past SESSION_NEW_SHARES_TIMEOUT
    SetMockTime(start + 601);
    for (const CSigShare& share : {signed_again, untracked}) {
        manager.ForceReAnnouncement(quorum, share.getLlmqType(), share.getId(), share.getMsgHash());
    }
    SigSharesManagerTest::Cleanup(manager, *m_node.connman);
    const bool kept{SigSharesManagerTest::Tracked(manager, signed_again.GetSignHash())};
    BOOST_CHECK(kept);
    BOOST_CHECK(!SigSharesManagerTest::Tracked(manager, left_alone.GetSignHash()));
    BOOST_CHECK(!SigSharesManagerTest::Tracked(manager, untracked.GetSignHash()));
}

BOOST_AUTO_TEST_SUITE_END()
