// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <bls/bls.h>
#include <evo/deterministicmns.h>
#include <evo/dmnstate.h>
#include <governance/governance.h>
#include <primitives/transaction.h>
#include <pubkey.h>
#include <uint256.h>

#include <test/util/setup_common.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace {
CKeyID KeyId(uint8_t n)
{
    std::array<unsigned char, 20> bytes{};
    bytes[0] = n;
    return CKeyID{uint160{bytes}};
}

COutPoint Collateral(uint8_t tag) { return COutPoint{uint256{tag}, 0}; }

//! A masternode entry: its registration hash, collateral and owner key follow `tag`, its voting key `voting`; its
//! operator key is `operator_key` if that is valid, the empty one otherwise.
CDeterministicMNCPtr MakeMN(uint64_t internal_id, uint8_t tag, uint8_t voting, const CBLSPublicKey& operator_key = CBLSPublicKey())
{
    auto dmn = std::make_shared<CDeterministicMN>(internal_id);
    dmn->proTxHash = uint256{tag};
    dmn->collateralOutpoint = Collateral(tag);
    auto state = std::make_shared<CDeterministicMNState>();
    state->keyIDOwner = KeyId(tag);
    state->keyIDVoting = KeyId(voting);
    if (operator_key.IsValid()) {
        state->pubKeyOperator.Set(operator_key, /*specificLegacyScheme=*/false);
    }
    dmn->pdmnState = state;
    return dmn;
}

CDeterministicMNList MakeList(const std::vector<CDeterministicMNCPtr>& mns)
{
    CDeterministicMNList list{uint256{}, /*_height=*/1, /*_totalRegisteredCount=*/0};
    for (const auto& dmn : mns) {
        list.AddMN(dmn);
    }
    return list;
}

CBLSPublicKey NewOperatorKey()
{
    CBLSSecretKey key;
    key.MakeNewKey();
    return key.GetPublicKey();
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(governance_vote_keys_tests, BasicTestingSetup)

// Internal ids follow the registration order. A reorg that mines two registrations in the other order swaps their
// ids: the masternode whose voting key changed is found by its registration hash, not by the id it had before.
BOOST_AUTO_TEST_CASE(a_reorg_that_swaps_internal_ids)
{
    const auto old_list = MakeList({MakeMN(/*internal_id=*/0, /*tag=*/1, /*voting=*/11), MakeMN(1, 2, 12)});
    // The second masternode now has id 0 and another voting key; the first one, unchanged, has id 1.
    const auto new_list = MakeList({MakeMN(0, 2, 22), MakeMN(1, 1, 11)});
    const auto changed = GetMasternodesWithChangedVoteKeys(old_list, new_list);
    BOOST_REQUIRE_EQUAL(changed.size(), 1U);
    BOOST_CHECK(changed[0] == Collateral(2));
}

// A registration that the reorg mines first takes an id, so a masternode may get an id the old list never had.
BOOST_AUTO_TEST_CASE(an_internal_id_the_old_list_does_not_have)
{
    const auto old_list = MakeList({MakeMN(0, 1, 11), MakeMN(1, 2, 12)});
    const auto new_list = MakeList({MakeMN(0, 1, 11), MakeMN(1, 3, 13), MakeMN(2, 2, 22)});
    const auto changed = GetMasternodesWithChangedVoteKeys(old_list, new_list);
    BOOST_REQUIRE_EQUAL(changed.size(), 1U);
    BOOST_CHECK(changed[0] == Collateral(2));
}

// Without a reorg: a changed operator key and a removed masternode count, an unchanged masternode does not.
BOOST_AUTO_TEST_CASE(changed_operator_key_and_removed_masternode)
{
    const auto old_list = MakeList({MakeMN(0, 1, 11, NewOperatorKey()), MakeMN(1, 2, 12), MakeMN(2, 3, 13)});
    const auto new_list = MakeList({MakeMN(0, 1, 11, NewOperatorKey()), MakeMN(1, 2, 12)});
    auto changed = GetMasternodesWithChangedVoteKeys(old_list, new_list);
    std::sort(changed.begin(), changed.end());
    BOOST_REQUIRE_EQUAL(changed.size(), 2U);
    BOOST_CHECK(changed[0] == Collateral(1));
    BOOST_CHECK(changed[1] == Collateral(3));

    BOOST_CHECK(GetMasternodesWithChangedVoteKeys(new_list, new_list).empty());
}

BOOST_AUTO_TEST_SUITE_END()
