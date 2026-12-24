// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <bls/bls.h>
#include <cachemultimap.h>
#include <chainparams.h>
#include <consensus/amount.h>
#include <evo/deterministicmns.h>
#include <evo/dmn_types.h>
#include <evo/dmnstate.h>
#include <evo/providertx.h>
#include <evo/specialtx.h>
#include <governance/classes.h>
#include <governance/exceptions.h>
#include <governance/governance.h>
#include <governance/object.h>
#include <governance/vote.h>
#include <key.h>
#include <masternode/meta.h>
#include <masternode/sync.h>
#include <messagesigner.h>
#include <net.h>
#include <net_processing.h>
#include <netbase.h>
#include <netfulfilledman.h>
#include <policy/policy.h>
#include <primitives/transaction.h>
#include <protocol.h>
#include <pubkey.h>
#include <script/interpreter.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/standard.h>
#include <streams.h>
#include <sync.h>
#include <test/util/net.h>
#include <test/util/setup_common.h>
#include <uint256.h>
#include <util/time.h>
#include <validation.h>
#include <version.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr int64_t NOW{1'700'000'000};
const uint256 PARENT{uint256S("0a")};

struct Masternode {
    CKey voting;
    CBLSSecretKey operator_key;
    COutPoint collateral;
    CDeterministicMNCPtr dmn;
};

Masternode MakeMasternode(uint8_t tag)
{
    Masternode mn;
    mn.voting.MakeNewKey(/*fCompressed=*/true);
    mn.operator_key.MakeNewKey();
    mn.collateral = COutPoint{uint256{tag}, 0};
    auto dmn = std::make_shared<CDeterministicMN>(/*_internalId=*/uint64_t{tag});
    dmn->proTxHash = uint256{tag};
    dmn->collateralOutpoint = mn.collateral;
    auto state = std::make_shared<CDeterministicMNState>();
    state->keyIDOwner = mn.voting.GetPubKey().GetID();
    state->keyIDVoting = mn.voting.GetPubKey().GetID();
    state->pubKeyOperator.Set(mn.operator_key.GetPublicKey(), /*specificLegacyScheme=*/false);
    dmn->pdmnState = state;
    mn.dmn = dmn;
    return mn;
}

CDeterministicMNList MakeList(const std::vector<Masternode>& mns)
{
    CDeterministicMNList list{uint256{}, /*_height=*/1, /*_totalRegisteredCount=*/0};
    for (const auto& mn : mns) list.AddMN(mn.dmn);
    return list;
}

CGovernanceVote VotingKeyVote(const Masternode& mn, int64_t time, vote_outcome_enum_t outcome = VOTE_OUTCOME_YES)
{
    CGovernanceVote vote{mn.collateral, PARENT, VOTE_SIGNAL_FUNDING, outcome};
    vote.SetTime(time);
    std::vector<unsigned char> signature;
    BOOST_REQUIRE(CMessageSigner::SignMessage(vote.GetSignatureString(), signature, mn.voting));
    vote.SetSignature(signature);
    return vote;
}

CGovernanceVote OperatorVote(const COutPoint& collateral, const CBLSSecretKey& key, const uint256& parent, int64_t time)
{
    CGovernanceVote vote{collateral, parent, VOTE_SIGNAL_FUNDING, VOTE_OUTCOME_YES};
    vote.SetTime(time);
    vote.SetSignature(key.Sign(vote.GetSignatureHash(), /*specificLegacyScheme=*/false).ToByteVector(false));
    return vote;
}

using OrphanVotes = CacheMultiMap<uint256, vote_time_pair_t>;

vote_time_pair_t Waiting(const CGovernanceVote& vote) { return {vote, NOW + GOVERNANCE_ORPHAN_EXPIRATION_TIME}; }

std::vector<uint256> Hashes(OrphanVotes& cache)
{
    std::vector<vote_time_pair_t> votes;
    cache.GetAll(PARENT, votes);
    std::vector<uint256> hashes;
    for (const auto& vote : votes) hashes.push_back(vote.first.GetHash());
    return hashes;
}

struct VoteSetup : public RegTestingSetup {
    VoteSetup() { SetMockTime(NOW); }
    ~VoteSetup() { SetMockTime(0); }
};

// A chain with one registered masternode, whose keys the test has. Superblocks from height 110 on, so that a trigger
// can be made for the next one.
struct VoteChainSetup : public TestChainSetup {
    CKey owner_key;
    CBLSSecretKey operator_key;
    COutPoint collateral;

    VoteChainSetup() : TestChainSetup{430, {"-budgetparams=240:1000:110"}}
    {
        // The special transactions are allowed from the block after the next
        CreateAndProcessBlock({}, coinbaseKey);
        const CMutableTransaction tx{RegisterMasternode()};
        CreateAndProcessBlock({tx}, coinbaseKey);
        const CBlockIndex* tip{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Tip())};
        m_node.dmnman->UpdatedBlockTip(tip);
        collateral = COutPoint{tx.GetHash(), 0};
        BOOST_REQUIRE(m_node.dmnman->GetListAtChainTip().GetMNByCollateral(collateral));

        BOOST_REQUIRE(m_node.mn_metaman->LoadCache(/*load_cache=*/false));
        BOOST_REQUIRE(m_node.govman->LoadCache(/*load_cache=*/false));
        m_node.govman->UpdatedBlockTip(tip, *m_node.connman, *m_node.peerman, /*mn_activeman=*/nullptr);
    }

    CMutableTransaction RegisterMasternode()
    {
        owner_key.MakeNewKey(/*fCompressed=*/true);
        operator_key.MakeNewKey();
        const CScript script{GetScriptForDestination(PKHash{coinbaseKey.GetPubKey()})};

        CProRegTx protx;
        protx.nVersion = CProRegTx::GetVersion(!bls::bls_legacy_scheme);
        protx.collateralOutpoint.n = 0;
        protx.addr = LookupNumeric("127.0.0.1", 1);
        protx.keyIDOwner = owner_key.GetPubKey().GetID();
        protx.pubKeyOperator.Set(operator_key.GetPublicKey(), bls::bls_legacy_scheme.load());
        protx.keyIDVoting = owner_key.GetPubKey().GetID();
        CKey payout_key;
        payout_key.MakeNewKey(/*fCompressed=*/true);
        protx.scriptPayout = GetScriptForDestination(PKHash{payout_key.GetPubKey()});

        CMutableTransaction tx;
        tx.nVersion = 3;
        tx.nType = TRANSACTION_PROVIDER_REGISTER;
        const CAmount amount{dmn_types::BuildMnStruct(MnType::Regular).collat_amount};
        CAmount in{0};
        std::vector<CTransactionRef> spent;
        for (const auto& coinbase : m_coinbase_txns) {
            if (in >= amount) break;
            spent.push_back(coinbase);
            tx.vin.emplace_back(COutPoint{coinbase->GetHash(), 0});
            in += coinbase->vout[0].nValue;
        }
        BOOST_REQUIRE_GE(in, amount);
        tx.vout.emplace_back(amount, script);
        if (in > amount) tx.vout.emplace_back(in - amount, script);
        protx.inputsHash = CalcTxInputsHash(CTransaction{tx});
        SetTxPayload(tx, protx);

        FillableSigningProvider keystore;
        keystore.AddKeyPubKey(coinbaseKey, coinbaseKey.GetPubKey());
        for (size_t i{0}; i < tx.vin.size(); ++i) {
            BOOST_REQUIRE(SignSignature(keystore, *spent[i], tx, i, SIGHASH_ALL));
        }
        return tx;
    }

    // The node takes and relays governance objects, and checks the rate of a masternode's triggers
    void Sync()
    {
        BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
        m_node.mn_sync->SwitchToNextAsset();
        m_node.mn_sync->SwitchToNextAsset();
        BOOST_REQUIRE(m_node.mn_sync->IsSynced());
        BOOST_REQUIRE(!WITH_LOCK(::cs_main, return m_node.chainman->ActiveChainstate().IsInitialBlockDownload()));
    }

    // A trigger for the next superblock
    CGovernanceObject MakeTrigger() const { return MakeTrigger(GetTime()); }
    CGovernanceObject MakeTrigger(int64_t time) const
    {
        int last{0}, next{0};
        CSuperblock::GetNearestSuperblocksHeights(m_node.govman->GetCachedBlockHeight(), last, next);
        const CGovernancePayment payment{PKHash{owner_key.GetPubKey()}, COIN, uint256::ONE};
        return SignedTrigger(time, CSuperblock{next, {payment}}.GetHexStrData());
    }

    // A trigger that names no superblock: it is valid by itself, and AddNewTrigger refuses it once it is stored
    CGovernanceObject MakeRefusedTrigger(int64_t time) const
    {
        return SignedTrigger(time, "7b2274797065223a327d"); // {"type":2}
    }

    // Signed by the masternode, as it comes from a peer
    CGovernanceObject SignedTrigger(int64_t time, const std::string& data_hex) const
    {
        CGovernanceObject trigger{uint256{}, 1, time, uint256{}, data_hex};
        trigger.SetMasternodeOutpoint(collateral);
        Governance::Object data{trigger.Object()};
        data.vchSig = operator_key.Sign(trigger.GetSignatureHash(), /*specificLegacyScheme=*/false).ToByteVector(false);
        CDataStream ss{SER_NETWORK, PROTOCOL_VERSION};
        ss << data;
        CGovernanceObject received;
        ss >> received;
        return received;
    }
};

// How often the messages queued for the peer announce the object
size_t CountAnnouncements(CNode& peer, const uint256& hash)
{
    LOCK(peer.cs_vSend);
    size_t count{0};
    for (const auto& msg : peer.vSendMsg) {
        if (msg.m_type != NetMsgType::INV) continue;
        CDataStream stream{msg.data, SER_NETWORK, PROTOCOL_VERSION};
        std::vector<CInv> invs;
        stream >> invs;
        count += std::count_if(invs.begin(), invs.end(),
                               [&](const CInv& inv) { return inv.type == MSG_GOVERNANCE_OBJECT && inv.hash == hash; });
    }
    return count;
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(governance_vote_processing_tests, VoteSetup)

// A vote arrives, then the object it is for: the stored object has the vote, and the node can send it to a peer.
BOOST_FIXTURE_TEST_CASE(orphan_vote_reaches_the_stored_object, VoteChainSetup)
{
    auto& manager = *Assert(m_node.govman);
    CGovernanceObject trigger{MakeTrigger()};
    const uint256 hash{trigger.GetHash()};
    const CGovernanceVote vote{OperatorVote(collateral, operator_key, hash, GetTime())};
    BOOST_REQUIRE(vote.IsValid(m_node.dmnman->GetListAtChainTip(), /*useVotingKey=*/false));

    CGovernanceException exception;
    BOOST_CHECK(!manager.ProcessVoteAndRelay(vote, exception, *m_node.connman, *m_node.peerman));
    BOOST_CHECK_EQUAL(exception.GetType(), GOVERNANCE_EXCEPTION_WARNING);
    BOOST_CHECK_EQUAL(exception.GetNodePenalty(), 0);
    BOOST_CHECK(!manager.HaveVoteForHash(vote.GetHash()));

    manager.AddGovernanceObject(trigger, *m_node.peerman);
    BOOST_REQUIRE(manager.HaveObjectForHash(hash));
    const bool stored_has_vote{
        WITH_LOCK(manager.cs, return manager.FindConstGovernanceObject(hash)->GetVoteFile().HasVote(vote.GetHash()))};
    BOOST_CHECK(stored_has_vote);
    BOOST_CHECK_EQUAL(manager.GetCurrentVotes(hash, collateral).size(), 1U);

    CDataStream ss{SER_NETWORK, PROTOCOL_VERSION};
    const bool can_serve_vote{manager.HaveVoteForHash(vote.GetHash()) && manager.SerializeVoteForHash(vote.GetHash(), ss)};
    BOOST_CHECK(can_serve_vote);
}

// Votes of several masternodes wait for the same object. Of a masternode one waits for each outcome and signing key,
// the newest.
BOOST_AUTO_TEST_CASE(one_orphan_vote_is_kept_of_each_kind)
{
    const Masternode first{MakeMasternode(1)}, second{MakeMasternode(2)};
    const CDeterministicMNList list{MakeList({first, second})};
    OrphanVotes cache{100};

    for (const auto& [offset, added] : std::vector<std::pair<int, bool>>{{1, true}, {5, true}, {4, false}, {5, false}, {2, false}}) {
        BOOST_CHECK_EQUAL(InsertOrphanVote(cache, list, Waiting(VotingKeyVote(first, NOW + offset))), added);
        BOOST_CHECK_EQUAL(cache.GetSize(), 1U);
    }
    BOOST_CHECK(Hashes(cache) == std::vector<uint256>{VotingKeyVote(first, NOW + 5).GetHash()});

    BOOST_CHECK(InsertOrphanVote(cache, list, Waiting(VotingKeyVote(second, NOW + 1))));
    BOOST_CHECK(InsertOrphanVote(cache, list, Waiting(VotingKeyVote(first, NOW + 1, VOTE_OUTCOME_NO))));
    BOOST_CHECK(InsertOrphanVote(cache, list, Waiting(OperatorVote(first.collateral, first.operator_key, PARENT, NOW + 9))));
    BOOST_CHECK_EQUAL(cache.GetSize(), 4U);
    BOOST_CHECK_EQUAL(Hashes(cache).size(), 4U);
}

// The voting key changes while a vote waits: a vote by the new key is taken, even an older one.
BOOST_AUTO_TEST_CASE(orphan_vote_by_an_old_key_does_not_hold_back_another)
{
    const Masternode before{MakeMasternode(1)};
    Masternode after{MakeMasternode(1)};
    OrphanVotes cache{100};
    BOOST_REQUIRE(InsertOrphanVote(cache, MakeList({before}), Waiting(VotingKeyVote(before, NOW + 30))));

    const CGovernanceVote vote{VotingKeyVote(after, NOW + 1)};
    const bool added{InsertOrphanVote(cache, MakeList({after}), Waiting(vote))};
    BOOST_CHECK(added);
    BOOST_CHECK(Hashes(cache) == std::vector<uint256>{vote.GetHash()});
}

BOOST_AUTO_TEST_CASE(expired_orphan_vote_does_not_hold_back_another)
{
    const Masternode mn{MakeMasternode(1)};
    const CDeterministicMNList list{MakeList({mn})};
    OrphanVotes cache{100};
    BOOST_REQUIRE(InsertOrphanVote(cache, list, {VotingKeyVote(mn, NOW + 30), NOW - 1}));
    const CGovernanceVote vote{VotingKeyVote(mn, NOW + 1)};
    BOOST_CHECK(InsertOrphanVote(cache, list, Waiting(vote)));
    BOOST_CHECK(Hashes(cache) == std::vector<uint256>{vote.GetHash()});
}

// A vote that is rejected leaves nothing behind in the object; one that is accepted does.
BOOST_AUTO_TEST_CASE(rejected_vote_leaves_no_record)
{
    BOOST_REQUIRE(m_node.mn_metaman->LoadCache(/*load_cache=*/false));
    const Masternode mn{MakeMasternode(1)};
    const CDeterministicMNList list{MakeList({mn})};
    CGovernanceObject object{uint256{}, 1, NOW, uint256{}, "7b2274797065223a317d"}; // {"type":1}, a proposal
    BOOST_REQUIRE(object.GetObjectType() == GovernanceObject::PROPOSAL);

    CGovernanceVote wrong{VotingKeyVote(mn, NOW)};
    wrong.SetSignature(std::vector<unsigned char>(CGovernanceVote::COMPACT_SIG_SIZE, 0));
    CGovernanceException exception;
    BOOST_CHECK(!object.ProcessVote(*m_node.mn_metaman, *m_node.govman, list, wrong, exception));
    vote_rec_t record;
    const bool no_record{!object.GetCurrentMNVotes(mn.collateral, record)};
    BOOST_CHECK(no_record);

    BOOST_CHECK(object.ProcessVote(*m_node.mn_metaman, *m_node.govman, list, VotingKeyVote(mn, NOW), exception));
    BOOST_REQUIRE(object.GetCurrentMNVotes(mn.collateral, record));
    BOOST_CHECK_EQUAL(record.mapInstances.at(VOTE_SIGNAL_FUNDING).nCreationTime, NOW);
}

// A trigger that is refused after it was stored counts in the rate of its masternode, as one that is kept does. Before
// (dash#7521), a masternode with no trigger that was kept had no rate, and the node checked and stored every one.
BOOST_FIXTURE_TEST_CASE(refused_triggers_count_in_the_masternodes_rate, VoteChainSetup)
{
    Sync();
    LOCK(NetEventsInterface::g_msgproc_mutex);
    auto& manager = *Assert(m_node.govman);
    const auto peer{MakeTestPeer(31)};
    m_node.peerman->InitializeNode(*peer, NODE_NETWORK);
    const int64_t now{GetTime()};
    int stored{0};
    for (int i{0}; i < 3 * RATE_BUFFER_SIZE; ++i) {
        const CGovernanceObject trigger{MakeRefusedTrigger(now + i)};
        const uint256 hash{trigger.GetHash()};
        AnnounceInv(*m_node.peerman, *peer, CInv{MSG_GOVERNANCE_OBJECT, hash});
        CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
        stream << trigger;
        SendMessage(*m_node.peerman, *peer, NetMsgType::MNGOVERNANCEOBJECT, std::move(stream));
        if (!manager.HaveObjectForHash(hash)) continue;
        ++stored;
        const bool marked_for_deletion{
            WITH_LOCK(manager.cs, return manager.FindConstGovernanceObject(hash)->IsSetCachedDelete())};
        BOOST_CHECK(marked_for_deletion);
    }
    // There is a rate once the buffer is full, and one trigger a second is far above the limit
    BOOST_CHECK_EQUAL(stored, RATE_BUFFER_SIZE - 1);
    BOOST_CHECK_EQUAL(MisbehaviorScore(*m_node.peerman, *peer), 0);
    m_node.peerman->FinalizeNode(*peer);
}

// A trigger created almost an hour ahead is announced once more when it is older. A refused one is not, although it
// counts in the rate.
BOOST_FIXTURE_TEST_CASE(a_refused_trigger_is_not_announced_later, VoteChainSetup)
{
    Sync();
    auto& manager = *Assert(m_node.govman);
    const int64_t now{GetTime()};
    CGovernanceObject kept{MakeTrigger(now + 3550)};
    CGovernanceObject refused{MakeRefusedTrigger(now + 3550)};
    manager.AddGovernanceObject(kept, *m_node.peerman);
    manager.AddGovernanceObject(refused, *m_node.peerman);
    BOOST_REQUIRE(manager.HaveObjectForHash(kept.GetHash()));
    BOOST_REQUIRE(manager.HaveObjectForHash(refused.GetHash()));

    // A peer that connects after the first announcement
    const auto peer{MakeTestPeer(32)};
    m_node.peerman->InitializeNode(*peer, NODE_NETWORK);
    struct Connection {
        CConnman& connman;
        CNode& node;
        Connection(CConnman& connman_in, CNode& node_in) : connman(connman_in), node(node_in) { ConnmanTestMsg::AddNodeTo(connman, node); }
        ~Connection() { ConnmanTestMsg::RemoveNodeFrom(connman, node); }
    };
    const Connection connection{*m_node.connman, *peer};
    const auto announced = [&](const CGovernanceObject& trigger) {
        LOCK(NetEventsInterface::g_msgproc_mutex);
        manager.CheckPostponedObjects(*m_node.peerman);
        m_node.peerman->SendMessages(peer.get());
        return CountAnnouncements(*peer, trigger.GetHash());
    };
    BOOST_CHECK_EQUAL(announced(kept), 0U);
    SetMockTime(now + 120);
    BOOST_CHECK_EQUAL(announced(kept), 1U);
    BOOST_CHECK_EQUAL(announced(refused), 0U);
    m_node.peerman->FinalizeNode(*peer);
}

BOOST_AUTO_TEST_SUITE_END()
