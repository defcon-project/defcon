// Copyright (c) 2026 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <evo/deterministicmns.h>
#include <governance/common.h>
#include <governance/governance.h>
#include <governance/object.h>
#include <governance/vote.h>
#include <governance/votedb.h>
#include <primitives/transaction.h>
#include <serialize.h>
#include <streams.h>
#include <uint256.h>
#include <version.h>

#include <test/util/setup_common.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <ios>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

struct GovernanceOrphanTest {
    static constexpr size_t MAX_REQUESTS{CGovernanceManager::MAX_ORPHAN_OBJECT_REQUESTS};
    //! A vote for an object the node does not have
    static void Add(CGovernanceManager& manager, const uint256& parent)
    {
        LOCK(manager.cs);
        const CGovernanceVote vote{COutPoint{uint256::ONE, 0}, parent, VOTE_SIGNAL_FUNDING, VOTE_OUTCOME_YES};
        manager.cmmapOrphanVotes.Insert(parent, vote_time_pair_t{vote, std::numeric_limits<int64_t>::max()});
    }
    static std::vector<uint256> ToRequest(CGovernanceManager& manager) { return manager.OrphanObjectsToRequest(); }
};

BOOST_FIXTURE_TEST_SUITE(governance_vote_wire_tests, BasicTestingSetup)

namespace {
void WriteVoteHeader(CDataStream& ss)
{
    ss << COutPoint{uint256::ONE, 0} << uint256::ONE
       << int{1} /*outcome*/ << int{1} /*signal*/ << int64_t{1'700'000'000};
}

CDataStream MakeVoteWire(size_t sig_len)
{
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    WriteVoteHeader(ss);
    ss << std::vector<unsigned char>(sig_len, 0xAA);
    return ss;
}
} // namespace

// Reject invalid signature lengths, including a maximal CompactSize prefix.
BOOST_AUTO_TEST_CASE(rejects_invalid_sizes)
{
    for (size_t bad : {size_t{0}, size_t{64}, size_t{66}, size_t{95}, size_t{97}, size_t{128}}) {
        CDataStream ss = MakeVoteWire(bad);
        CGovernanceVote vote;
        BOOST_CHECK_THROW(ss >> vote, std::ios_base::failure);
    }

    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    WriteVoteHeader(ss);
    WriteCompactSize(ss, std::numeric_limits<uint64_t>::max());
    CGovernanceVote vote;
    BOOST_CHECK_THROW(ss >> vote, std::ios_base::failure);
}

// Truncated element bytes must surface as ios_base::failure so the govobjvote
// handler scores the peer.
BOOST_AUTO_TEST_CASE(truncated_signature_throws_ios_failure)
{
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    WriteVoteHeader(ss);
    ss << uint8_t{CGovernanceVote::BLS_SIG_SIZE};
    ss.write(MakeByteSpan(std::vector<unsigned char>(10, 0xBB)));

    CGovernanceVote vote;
    BOOST_CHECK_THROW(ss >> vote, std::ios_base::failure);
}

// 65-byte ECDSA and 96-byte BLS round-trip cleanly over the network.
BOOST_AUTO_TEST_CASE(accepts_legitimate_boundary_sizes)
{
    for (size_t sig_len : {CGovernanceVote::COMPACT_SIG_SIZE, CGovernanceVote::BLS_SIG_SIZE}) {
        CDataStream ss = MakeVoteWire(sig_len);
        const size_t wire_bytes = ss.size();

        CGovernanceVote vote;
        BOOST_REQUIRE_NO_THROW(ss >> vote);
        BOOST_CHECK_EQUAL(ss.size(), 0U);

        CDataStream out(SER_NETWORK, PROTOCOL_VERSION);
        out << vote;
        BOOST_CHECK_EQUAL(out.size(), wire_bytes);
    }
}

// SER_DISK reads stay unbounded — existing on-disk data must load unchanged.
BOOST_AUTO_TEST_CASE(ser_disk_deserialization_unaffected)
{
    CDataStream ss(SER_DISK, PROTOCOL_VERSION);
    WriteVoteHeader(ss);
    ss << std::vector<unsigned char>(128, 0xCD);

    CGovernanceVote vote;
    BOOST_REQUIRE_NO_THROW(ss >> vote);
    BOOST_CHECK_EQUAL(ss.size(), 0U);
}

// A peer can send an object with a signature of at most the size of a BLS one: before, it could be of any size. A longer
// one can still be read from governance.dat, see the next case.
BOOST_AUTO_TEST_CASE(object_signature_size_limit)
{
    for (const int type : {SER_NETWORK, SER_DISK}) {
        for (const size_t size : {size_t{0}, size_t{65}, size_t{96}, size_t{97}, size_t{100000}}) {
            Governance::Object object;
            CDataStream ss{type, PROTOCOL_VERSION};
            ss << object.hashParent << object.revision << object.time << object.collateralHash << object.vchData
               << object.type << object.masternodeOutpoint << std::vector<unsigned char>(size, 0xAA);
            bool read{true};
            try {
                ss >> object;
            } catch (const std::ios_base::failure&) {
                read = false;
            }
            BOOST_CHECK_EQUAL(read, type == SER_DISK || size <= 96);
            if (read) BOOST_CHECK_EQUAL(object.vchSig.size(), size);
        }
    }
}

namespace {
struct TestGovernanceStore : public GovernanceStore {
    using GovernanceStore::cmmapOrphanVotes;
    using GovernanceStore::mapErasedGovernanceObjects;
    using GovernanceStore::mapObjects;
    using GovernanceStore::vote_cmm_t;
};
} // namespace

// The governance.dat of an older version, written here field by field: all of it is kept (the objects with their votes,
// the votes that wait for an object, the objects deleted for good), except for an object with a longer signature.
BOOST_AUTO_TEST_CASE(older_governance_cache_is_kept_without_long_signatures)
{
    const COutPoint masternode{uint256::ONE, 0};
    std::map<uint256, Governance::Object> objects;
    std::map<size_t, uint256> hash_by_size;
    for (const size_t size : {size_t{0}, size_t{96}, size_t{97}, size_t{100000}}) {
        Governance::Object object{uint256{}, 1, 1'700'000'000, uint256::ONE, "7b7d"};
        object.vchSig.assign(size, 0xAA);
        hash_by_size[size] = object.GetHash();
        objects.emplace(object.GetHash(), object);
    }
    BOOST_REQUIRE_EQUAL(objects.size(), 4U);

    const auto signed_vote = [&](const uint256& parent) {
        CGovernanceVote vote{masternode, parent, VOTE_SIGNAL_FUNDING, VOTE_OUTCOME_YES};
        vote.SetSignature(std::vector<unsigned char>(65, 0xBB));
        return vote;
    };
    const uint256 missing{uint256S("0a")}, erased{uint256S("0b")};
    const std::map<uint256, int64_t> erased_objects{{erased, std::numeric_limits<int64_t>::max()}};
    TestGovernanceStore::vote_cmm_t orphan_votes{1000000};
    orphan_votes.Insert(missing, vote_time_pair_t{signed_vote(missing), 1'700'000'600});

    // One vote for each object
    std::map<uint256, CGovernanceVote> votes;
    for (const auto& [hash, object] : objects) votes.emplace(hash, signed_vote(hash));

    const auto file = [&](const std::set<uint256>& hashes) {
        CDataStream ss{SER_DISK, PROTOCOL_VERSION};
        ss << std::string{"CGovernanceManager-Version-16"} << erased_objects;
        // The former cache of invalid votes: its limit, and no vote
        ss << uint32_t{1000000};
        WriteCompactSize(ss, 0);
        ss << orphan_votes;
        WriteCompactSize(ss, hashes.size());
        for (const uint256& hash : hashes) {
            CGovernanceObject::vote_m_t current_votes;
            current_votes[masternode].mapInstances.emplace(int{VOTE_SIGNAL_FUNDING},
                                                           vote_instance_t{VOTE_OUTCOME_YES, 1'700'000'000, 1'700'000'001});
            CGovernanceObjectVoteFile vote_file;
            vote_file.AddVote(votes.at(hash));
            // Deletion time, expired
            ss << hash << objects.at(hash) << int64_t{0} << false << current_votes << vote_file;
        }
        // No last object of a masternode
        WriteCompactSize(ss, 0);
        ss << CDeterministicMNList{};
        return ss;
    };

    TestGovernanceStore store;
    CDataStream older{file({hash_by_size[0], hash_by_size[96], hash_by_size[97], hash_by_size[100000]})};
    older >> store;
    BOOST_CHECK(older.empty());
    {
        LOCK(store.cs);
        BOOST_CHECK_EQUAL(store.mapObjects.size(), 2U);
        for (const size_t size : {size_t{0}, size_t{96}}) {
            const uint256& hash{hash_by_size[size]};
            const auto it = store.mapObjects.find(hash);
            BOOST_REQUIRE(it != store.mapObjects.end());
            BOOST_CHECK_EQUAL(it->second.Object().vchSig.size(), size);
            BOOST_CHECK(it->second.GetVoteFile().HasVote(votes.at(hash).GetHash()));
        }
        BOOST_CHECK(store.cmmapOrphanVotes.HasKey(missing));
        BOOST_CHECK(store.mapErasedGovernanceObjects == erased_objects);
    }
    // It is written in the same format, so that an older version can read it
    CDataStream written{SER_DISK, PROTOCOL_VERSION};
    written << store;
    const bool same_file{written.str() == file({hash_by_size[0], hash_by_size[96]}).str()};
    BOOST_CHECK(same_file);
}

// Votes for objects that do not exist make the node ask every peer for a limited number of objects in one round.
BOOST_FIXTURE_TEST_CASE(orphan_object_requests_are_limited, TestingSetup)
{
    auto& manager = *Assert(m_node.govman);
    std::set<uint256> parents;
    const auto add = [&](size_t count) {
        for (size_t n{0}; n < count; ++n) {
            const uint256 parent{InsecureRand256()};
            parents.insert(parent);
            GovernanceOrphanTest::Add(manager, parent);
        }
    };
    const auto to_request = [&] {
        const auto hashes = GovernanceOrphanTest::ToRequest(manager);
        const std::set<uint256> unique{hashes.begin(), hashes.end()};
        BOOST_CHECK_EQUAL(unique.size(), hashes.size());
        return unique;
    };
    add(GovernanceOrphanTest::MAX_REQUESTS);
    BOOST_CHECK(to_request() == parents);

    add(9 * GovernanceOrphanTest::MAX_REQUESTS);
    const auto first = to_request();
    const size_t limited{first.size()};
    BOOST_CHECK_EQUAL(limited, 100U);
    BOOST_CHECK(std::includes(parents.begin(), parents.end(), first.begin(), first.end()));
    // Another round asks for others: the same hundred of a thousand twice is not going to happen by chance
    const bool same_ones_again{to_request() == first};
    BOOST_CHECK(!same_ones_again);
}

BOOST_AUTO_TEST_SUITE_END()
