// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <bls/bls.h>
#include <evo/deterministicmns.h>
#include <evo/dmnstate.h>
#include <masternode/node.h>
#include <primitives/transaction.h>
#include <test/util/setup_common.h>
#include <uint256.h>

#include <boost/test/unit_test.hpp>

#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using MasternodeState = CActiveMasternodeManager::MasternodeState;

namespace {
const std::string REMOVED_STATUS{"No masternode on the list has this operator key: it was removed, or its operator key was changed or revoked"};

CBLSPublicKey NewKey()
{
    CBLSSecretKey key;
    key.MakeNewKey();
    return key.GetPublicKey();
}

//! A list at block_hash with one masternode for each operator key, the key under the given scheme (true: legacy); each
//! masternode PoSe-banned there if banned, else as one that is not (or was revived).
CDeterministicMNList ListWith(const uint256& block_hash, const std::vector<std::pair<CBLSPublicKey, bool>>& keys, bool banned = false)
{
    CDeterministicMNList list(block_hash, /*_height=*/600, /*_totalRegisteredCount=*/0);
    uint8_t n{0};
    for (const auto& [key, legacy] : keys) {
        ++n;
        auto dmn = std::make_shared<CDeterministicMN>(/*_internalId=*/n);
        dmn->proTxHash = uint256{n};
        dmn->collateralOutpoint = COutPoint(uint256{n}, 0);
        auto state = std::make_shared<CDeterministicMNState>();
        // A non-null owner key: AddMN rejects a default-valued unique property.
        CKeyID owner;
        std::memset(owner.begin(), n, owner.size());
        state->keyIDOwner = owner;
        state->pubKeyOperator.Set(key, legacy);
        if (banned) state->BanIfNotBanned(/*height=*/590);
        dmn->pdmnState = state;
        list.AddMN(dmn);
    }
    return list;
}

CActiveMasternodeManager::StatusSnapshot Snapshot(MasternodeState state, const CBLSPublicKey& key, const std::string& error = "")
{
    return {state, error, key};
}

void CheckShown(const MasternodeStatusText& shown, const std::string& state, const std::string& status)
{
    BOOST_CHECK_EQUAL(shown.state, state);
    BOOST_CHECK_EQUAL(shown.status, status);
}

const uint256 TIP{uint256S("0e")};
const uint256 OTHER_TIP{uint256S("0f")};
} // namespace

BOOST_FIXTURE_TEST_SUITE(masternode_status_tests, BasicTestingSetup)

// A daemon in POSE_BANNED, as the daemon of a banned masternode stays when its key leaves the list (while its start at
// each block gets as far as the search for the key). Shown from the tip's list: as before while the key is on it,
// under either scheme, the masternode banned there or not; REMOVED once it is not.
BOOST_AUTO_TEST_CASE(a_banned_masternode_whose_key_left_the_list_is_shown_as_removed)
{
    // A key whose bytes in the legacy scheme the basic scheme reads as a key too (the check 2 below): it does when their
    // first bit, the basic scheme's compression flag, is set, about every second key.
    CBLSPublicKey key;
    CBLSPublicKey same_bytes;
    std::vector<uint8_t> legacy_bytes;
    for (int tries{0}; tries < 64 && !same_bytes.IsValid(); ++tries) {
        key = NewKey();
        legacy_bytes = key.ToByteVector(/*specificLegacyScheme=*/true);
        same_bytes.SetBytes(legacy_bytes, /*specificLegacyScheme=*/false);
    }
    const auto banned{Snapshot(MasternodeState::POSE_BANNED, key)};

    // 1. On the list, under each scheme, the masternode banned there or not
    for (const bool legacy : {true, false}) {
        for (const bool banned_there : {true, false}) {
            BOOST_TEST_CONTEXT((legacy ? "legacy" : "basic") << (banned_there ? ", banned there" : ", not banned there"))
            {
                CheckShown(DeriveMasternodeStatus(banned, ListWith(TIP, {{key, legacy}}, banned_there), TIP), "POSE_BANNED", "Masternode was PoSe banned");
            }
        }
    }

    // 2. Another masternode's key is the same bytes in the other scheme (the key in the legacy scheme, that one in the
    // basic): the search finds it, and what is shown is as before.
    BOOST_REQUIRE(same_bytes.IsValid());
    BOOST_REQUIRE(!(same_bytes == key));
    BOOST_REQUIRE(same_bytes.ToByteVector(/*specificLegacyScheme=*/false) == legacy_bytes);
    for (const bool banned_there : {true, false}) {
        BOOST_TEST_CONTEXT((banned_there ? "banned there" : "not banned there"))
        {
            CheckShown(DeriveMasternodeStatus(banned, ListWith(TIP, {{same_bytes, false}}, banned_there), TIP), "POSE_BANNED", "Masternode was PoSe banned");
        }
    }

    // 3. A list without masternodes, the tip's
    CheckShown(DeriveMasternodeStatus(banned, ListWith(TIP, {}), TIP), "REMOVED", REMOVED_STATUS);

    // 4. A list with another key, the tip's
    CheckShown(DeriveMasternodeStatus(banned, ListWith(TIP, {{NewKey(), false}, {NewKey(), true}}), TIP), "REMOVED", REMOVED_STATUS);

    // 5. A list without the key that is not the tip's: older than the state, or the tip's list after a start that did
    // not finish
    CheckShown(DeriveMasternodeStatus(banned, ListWith(TIP, {}), OTHER_TIP), "POSE_BANNED", "Masternode was PoSe banned");

    // 6. No tip, also with a list whose block hash is null
    CheckShown(DeriveMasternodeStatus(banned, ListWith(TIP, {}), uint256{}), "POSE_BANNED", "Masternode was PoSe banned");
    CheckShown(DeriveMasternodeStatus(banned, ListWith(uint256{}, {}), uint256{}), "POSE_BANNED", "Masternode was PoSe banned");
}

// Every other state is shown as before, with either list; the REMOVED of the state machine keeps its own text.
BOOST_AUTO_TEST_CASE(other_states_are_shown_as_before)
{
    const CBLSPublicKey key{NewKey()};
    const std::vector<std::pair<MasternodeState, std::pair<std::string, std::string>>> states{
        {MasternodeState::WAITING_FOR_PROTX, {"WAITING_FOR_PROTX", "Waiting for ProTx to appear on-chain"}},
        {MasternodeState::REMOVED, {"REMOVED", "Masternode removed from list"}},
        {MasternodeState::OPERATOR_KEY_CHANGED, {"OPERATOR_KEY_CHANGED", "Operator key changed or revoked"}},
        {MasternodeState::PROTX_IP_CHANGED, {"PROTX_IP_CHANGED", "IP address specified in ProTx changed"}},
        {MasternodeState::READY, {"READY", "Ready"}},
        {MasternodeState::SOME_ERROR, {"ERROR", "Error. "}},
    };
    for (const auto& [state, texts] : states) {
        BOOST_TEST_CONTEXT(texts.first)
        {
            CheckShown(DeriveMasternodeStatus(Snapshot(state, key), ListWith(TIP, {{key, false}}), TIP), texts.first, texts.second);
            CheckShown(DeriveMasternodeStatus(Snapshot(state, key), ListWith(TIP, {}), TIP), texts.first, texts.second);
        }
    }

    // An error is shown with its own text
    const CDeterministicMNList list{ListWith(TIP, {})};
    CheckShown(DeriveMasternodeStatus(Snapshot(MasternodeState::SOME_ERROR, key, "Local address does not match the address from ProTx"), list, TIP),
               "ERROR", "Error. Local address does not match the address from ProTx");
    CheckShown(DeriveMasternodeStatus(Snapshot(MasternodeState::SOME_ERROR, key, "Can't detect valid external address."), list, TIP),
               "ERROR", "Error. Can't detect valid external address.");
}

// The key goes and comes back (the owner gives the masternode another key, then this one again): what is shown follows
// the tip's list.
BOOST_AUTO_TEST_CASE(a_key_that_comes_back_is_shown_as_before)
{
    const CBLSPublicKey key{NewKey()};
    const auto banned{Snapshot(MasternodeState::POSE_BANNED, key)};
    CheckShown(DeriveMasternodeStatus(banned, ListWith(uint256S("01"), {{key, false}}), uint256S("01")), "POSE_BANNED", "Masternode was PoSe banned");
    CheckShown(DeriveMasternodeStatus(banned, ListWith(uint256S("02"), {{NewKey(), false}}), uint256S("02")), "REMOVED", REMOVED_STATUS);
    CheckShown(DeriveMasternodeStatus(banned, ListWith(uint256S("03"), {{key, false}}), uint256S("03")), "POSE_BANNED", "Masternode was PoSe banned");
}

// The tip is read after the daemon's state: the list is then said to be the tip's only if it is at that point.
BOOST_AUTO_TEST_CASE(the_tip_is_read_after_the_state)
{
    const CBLSPublicKey key{NewKey()};
    bool snapshot_read{false};
    bool read_before_tip{false};
    const MasternodeStatusText shown{MasternodeStatusAtTip(
        ListWith(TIP, {}),
        [&] {
            const auto snapshot{Snapshot(MasternodeState::POSE_BANNED, key)};
            snapshot_read = true;
            return snapshot;
        },
        [&] {
            read_before_tip = snapshot_read;
            return TIP;
        })};
    BOOST_CHECK(read_before_tip);
    CheckShown(shown, "REMOVED", REMOVED_STATUS);
}

BOOST_AUTO_TEST_SUITE_END()
