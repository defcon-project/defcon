// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// The phase handler thread replaces a DKG session while the network threads serve its messages
// (CDKGSessionManager::GetContribution and the like, under the handler's cs_phase_qhash). The
// replacement used to free the old session without that lock, so a request served at that moment
// used a destroyed session and its mutex. These cases check that a session is published under the
// lock on every path, that the previous one is not served afterwards, and that publishing waits for
// a request in progress.
//
// DEFCON_DKG_UNLOCKED_CONTROL=1 (for a sanitizer run only): the coordinated and the stress case also
// replace the session the way it used to be done, without the lock, and are expected to fail
// (coordinated) or to be reported by ThreadSanitizer (stress).

#include <bls/bls.h>
#include <bls/bls_ies.h>
#include <chainparams.h>
#include <evo/mnauth.h>
#include <hash.h>
#include <llmq/context.h>
#include <llmq/options.h>
#include <llmq/dkgsession.h>
#include <llmq/dkgsessionhandler.h>
#include <llmq/dkgsessionmgr.h>
#include <masternode/meta.h>
#include <masternode/node.h>
#include <masternode/sync.h>
#include <net_processing.h>
#include <spork.h>
#include <streams.h>
#include <test/util/net.h>
#include <test/util/setup_common.h>
#include <validation.h>

#include <boost/test/unit_test.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>

using llmq::CDKGSession;
using llmq::CDKGSessionHandler;
using llmq::CDKGSessionManager;

struct DKGSessionHandlerTestAccess {
    static CDKGSessionHandler& FirstHandler(CDKGSessionManager& manager)
    {
        BOOST_REQUIRE(!manager.dkgSessionHandlers.empty());
        return manager.dkgSessionHandlers.begin()->second;
    }
    static void SetPhase(CDKGSessionHandler& handler, llmq::QuorumPhase phase) EXCLUSIVE_LOCKS_REQUIRED(!handler.cs_phase_qhash)
    {
        LOCK(handler.cs_phase_qhash);
        handler.phase = phase;
    }
    static std::unique_ptr<CDKGSession> FreshSession(const CDKGSessionHandler& handler)
    {
        return std::make_unique<CDKGSession>(nullptr, handler.params, handler.blsWorker, handler.m_dmnman,
                                             handler.dkgManager, handler.dkgDebugManager, handler.m_mn_metaman,
                                             handler.m_mn_activeman, handler.m_sporkman);
    }
    static void AddContribution(CDKGSession& session, const uint256& hash)
    {
        LOCK(session.invCs);
        session.contributions.emplace(hash, llmq::CDKGContribution{});
    }
    static const CDKGSession* Current(const CDKGSessionHandler& handler) { return handler.curSession.get(); }
    static CDKGSession& CurrentRef(CDKGSessionHandler& handler) { return *handler.curSession; }
    static bool Publish(CDKGSessionHandler& handler, std::unique_ptr<CDKGSession> session,
                        const std::function<bool(CDKGSession&)>& prepare) EXCLUSIVE_LOCKS_REQUIRED(!handler.cs_phase_qhash)
    {
        return handler.PublishSession(std::move(session), prepare);
    }
    //! The replacement as it used to be done: no lock, the old session freed at once.
    static void ReplaceUnlocked(CDKGSessionHandler& handler, std::unique_ptr<CDKGSession> session)
    {
        handler.curSession = std::move(session);
    }
    static Mutex& PhaseLock(CDKGSessionHandler& handler) LOCK_RETURNED(handler.cs_phase_qhash) { return handler.cs_phase_qhash; }
    static bool ServeLocked(const CDKGSessionHandler& handler, const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(handler.cs_phase_qhash)
    {
        llmq::CDKGContribution ret;
        return handler.GetContribution(hash, ret);
    }
};

using Access = DKGSessionHandlerTestAccess;

namespace {
bool UnlockedControl()
{
    const char* v = std::getenv("DEFCON_DKG_UNLOCKED_CONTROL");
    return v != nullptr && std::string{v} == "1";
}

struct DKGHandlerSetup : public TestingSetup {
    CDKGSessionManager& manager;
    CDKGSessionHandler& handler;

    DKGHandlerSetup() :
        manager{*Assert(Assert(m_node.llmq_ctx)->qdkgsman)},
        handler{Access::FirstHandler(manager)}
    {
        // The manager serves nothing while the DKG spork is off. The fixture runs on the main network's parameters,
        // where every spork is fixed and this one is on (CSporkManager::GetSporkValue).
        BOOST_REQUIRE(Assert(m_node.sporkman.get())->IsSporkActive(SPORK_17_QUORUM_DKG_ENABLED));
        // The phase in which GetContribution serves and the phase thread replaces the session.
        Access::SetPhase(handler, llmq::QuorumPhase::Initialized);
    }

    bool Served(const uint256& hash)
    {
        llmq::CDKGContribution ret;
        return manager.GetContribution(hash, ret);
    }
};

//! A whole message of a member for a quorum, as it is sent
CDataStream Contribution(const Consensus::LLMQParams& params, const uint256& quorum_hash)
{
    CBLSSecretKey key;
    key.MakeNewKey();
    llmq::CDKGContribution contribution;
    contribution.llmqType = params.type;
    contribution.quorumHash = quorum_hash;
    contribution.proTxHash = uint256::ONE;
    contribution.vvec = std::make_shared<std::vector<CBLSPublicKey>>(params.threshold, key.GetPublicKey());
    contribution.contributions = std::make_shared<CBLSIESMultiRecipientObjects<CBLSSecretKey>>();
    contribution.contributions->InitEncrypt(params.size);
    for (int i{0}; i < params.size; ++i) BOOST_REQUIRE(contribution.contributions->Encrypt(i, key.GetPublicKey(), key, PROTOCOL_VERSION));
    contribution.sig = key.Sign(contribution.GetSignHash(), /*specificLegacyScheme=*/false);
    CDataStream message{SER_NETWORK, PROTOCOL_VERSION};
    message << contribution;
    BOOST_REQUIRE(llmq::CheckDKGMessageWireStructure(NetMsgType::QCONTRIB, message, params));
    return message;
}

//! A clock that the test sets, for the times of the requests
struct MockClock {
    std::chrono::seconds now{GetTime<std::chrono::seconds>()};
    MockClock() { SetMockTime(now); }
    ~MockClock() { SetMockTime(0s); }
    void Pass(std::chrono::seconds time) { SetMockTime(now += time); }
};

//! As after the peer's announcement: it is asked at the next SendMessages, or 60 seconds after another one was.
void Request(PeerManager& peerman, const CNode& peer, const CInv& inv)
{
    WITH_LOCK(::cs_main, peerman.RequestObject(peer.GetId(), inv, GetTime<std::chrono::microseconds>(), /*is_masternode=*/true));
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(llmq_dkgsession_handler_tests, DKGHandlerSetup)

BOOST_AUTO_TEST_CASE(a_contribution_of_the_current_session_is_served)
{
    const uint256 hash{uint256S("a1")};
    BOOST_CHECK(!Served(hash));
    Access::AddContribution(Access::CurrentRef(handler), hash);
    BOOST_CHECK(Served(hash));
}

BOOST_AUTO_TEST_CASE(a_session_that_fails_to_prepare_still_replaces_the_old_one)
{
    const uint256 hash{uint256S("b1")};
    Access::AddContribution(Access::CurrentRef(handler), hash);
    BOOST_REQUIRE(Served(hash));
    const CDKGSession* old{Access::Current(handler)};
    BOOST_CHECK(!Access::Publish(handler, Access::FreshSession(handler), [](CDKGSession&) { return false; }));
    BOOST_CHECK(Access::Current(handler) != old);
    BOOST_CHECK(!Served(hash));
}

BOOST_AUTO_TEST_CASE(a_session_whose_preparation_throws_still_replaces_the_old_one)
{
    const uint256 hash{uint256S("c1")};
    Access::AddContribution(Access::CurrentRef(handler), hash);
    BOOST_REQUIRE(Served(hash));
    const CDKGSession* old{Access::Current(handler)};
    // The same exception reaches the caller (the phase thread's handler), after the swap.
    BOOST_CHECK_THROW(Access::Publish(handler, Access::FreshSession(handler),
                                      [](CDKGSession&) -> bool { throw std::runtime_error("history unavailable"); }),
                      std::runtime_error);
    BOOST_CHECK(Access::Current(handler) != old);
    BOOST_CHECK(!Served(hash));
}

// A node asks for DKG messages only if it uses them, and only a peer that has proved to be a masternode, or whose proof it still holds: any other answer
// would be punished.
BOOST_FIXTURE_TEST_CASE(dkg_messages_are_asked_only_where_they_are_of_use, RegTestingSetup)
{
    LOCK(NetEventsInterface::g_msgproc_mutex);
    BOOST_REQUIRE(m_node.mn_metaman->LoadCache(/*load_cache=*/false)); // the handler of MNAUTH requires it
    // The initial download ends when the tip is recent. The masternode sync has not: a proof is held.
    MockClock clock;
    clock.Pass(std::chrono::seconds{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Tip()->GetBlockTime())} - clock.now);
    BOOST_REQUIRE(!m_node.chainman->ActiveChainstate().IsInitialBlockDownload() && !m_node.mn_sync->IsBlockchainSynced());
    CBLSSecretKey operator_key;
    operator_key.MakeNewKey();
    CActiveMasternodeManager mn_activeman{operator_key, *m_node.connman, m_node.dmnman};
    const auto masternode{PeerManager::make(Params(), *m_node.connman, *m_node.addrman, m_node.banman.get(), *m_node.chainman, *m_node.mempool,
                                            *m_node.mn_metaman, *m_node.mn_sync, *m_node.govman, *m_node.sporkman, &mn_activeman, m_node.dmnman,
                                            m_node.cj_ctx, m_node.llmq_ctx, m_node.dslman, /*ignore_incoming_txs=*/false)};
    enum class Proof { NONE, HELD, VERIFIED };
    NodeId id{0};
    for (auto* const node : {masternode.get(), m_node.peerman.get()}) {
        for (const Proof proof : {Proof::NONE, Proof::HELD, Proof::VERIFIED}) {
            const auto peer{MakeTestPeer(id++)};
            node->InitializeNode(*peer, NODE_NETWORK);
            if (proof == Proof::VERIFIED) peer->SetVerifiedProRegTxHash(uint256::ONE);
            if (proof == Proof::HELD) {
                CMNAuth auth;
                auth.proRegTxHash = uint256::ONE;
                auth.sig = operator_key.Sign(uint256::TWO, /*specificLegacyScheme=*/false);
                CDataStream message{SER_NETWORK, PROTOCOL_VERSION};
                message << auth;
                SendMessage(*node, *peer, NetMsgType::MNAUTH, std::move(message));
                BOOST_REQUIRE(peer->GetVerifiedProRegTxHash().IsNull());
            }
            const auto asked = [&] { return WITH_LOCK(::cs_main, return node->GetRequestedObjectCount(peer->GetId())); };
            uint8_t n{0};
            for (const auto type : {MSG_QUORUM_CONTRIB, MSG_QUORUM_COMPLAINT, MSG_QUORUM_JUSTIFICATION, MSG_QUORUM_PREMATURE_COMMITMENT}) {
                AnnounceInv(*node, *peer, CInv(type, uint256(++n)));
            }
            // A node that is no masternode uses them if it watches the quorums, as by default. The program reads that setting once.
            const bool uses{node == masternode.get() || llmq::IsWatchQuorumsEnabled()};
            const size_t dkg_messages{uses && proof != Proof::NONE ? 4U : 0U};
            BOOST_CHECK_EQUAL(asked(), dkg_messages);
            AnnounceInv(*node, *peer, CInv(MSG_CLSIG, uint256(++n)));
            BOOST_CHECK_EQUAL(asked(), dkg_messages + 1);
            node->FinalizeNode(*peer);
        }
    }
}

// A node that is behind does not know the quorum of a message yet. It gives no points to a peer that it has asked for the message, once for each request, and
// asks the next one that has announced it, before that answer or after it, when a minute has passed.
BOOST_AUTO_TEST_CASE(an_answer_for_an_unknown_quorum_is_not_punished)
{
    LOCK(NetEventsInterface::g_msgproc_mutex);
    MockClock clock;
    std::vector<std::unique_ptr<CNode>> peers;
    for (NodeId id{0}; id < 3; ++id) {
        peers.push_back(MakeTestPeer(id));
        m_node.peerman->InitializeNode(*peers.back(), NODE_NETWORK);
        peers.back()->SetVerifiedProRegTxHash(uint256(uint8_t(id + 1)));
    }
    const CDataStream payload{Contribution(Params().GetConsensus().llmqs.front(), uint256S("f1"))};
    const CInv inv{MSG_QUORUM_CONTRIB, Hash(payload)};
    const auto points = [&](size_t peer) {
        CDataStream message{payload};
        const PeerMsgRet ret{manager.ProcessMessage(*peers.at(peer), *m_node.peerman, /*is_masternode=*/true, NetMsgType::QCONTRIB, message)};
        return ret ? 0 : ret.error().score;
    };
    const auto send = [&]() EXCLUSIVE_LOCKS_REQUIRED(NetEventsInterface::g_msgproc_mutex) {
        for (const auto& peer : peers) m_node.peerman->SendMessages(peer.get());
    };

    BOOST_CHECK_EQUAL(points(0), 10); // nobody has asked for it
    Request(*m_node.peerman, *peers[0], inv);
    Request(*m_node.peerman, *peers[1], inv);
    BOOST_CHECK_EQUAL(points(0), 10); // nor by now
    send(); // asks the first one
    BOOST_CHECK_EQUAL(points(1), 10);
    BOOST_CHECK_EQUAL(points(0), 0);
    BOOST_CHECK_EQUAL(points(0), 10);
    clock.Pass(1s);
    Request(*m_node.peerman, *peers[2], inv);
    clock.Pass(58s);
    send();
    BOOST_CHECK_EQUAL(points(1), 10);
    BOOST_CHECK_EQUAL(points(2), 10);
    clock.Pass(2s);
    send(); // the second one, and the third one a minute later
    BOOST_CHECK_EQUAL(points(2), 10);
    BOOST_CHECK_EQUAL(points(1), 0);
    BOOST_CHECK_EQUAL(points(1), 10);
    clock.Pass(61s);
    send();
    BOOST_CHECK_EQUAL(points(2), 0);
    BOOST_CHECK_EQUAL(points(2), 10);
    // Another message than the one that was asked for, and one that is larger than any can be, which is not even looked at
    Request(*m_node.peerman, *peers[0], CInv{MSG_QUORUM_CONTRIB, uint256::ONE});
    CDataStream large{payload};
    large.resize(llmq::MaxDKGMessageSize(NetMsgType::QCONTRIB, Params().GetConsensus().llmqs.front()) + 1);
    Request(*m_node.peerman, *peers[0], CInv{MSG_QUORUM_CONTRIB, Hash(large)});
    send();
    BOOST_CHECK_EQUAL(points(0), 10);
    BOOST_CHECK_EQUAL(manager.ProcessMessage(*peers[0], *m_node.peerman, /*is_masternode=*/true, NetMsgType::QCONTRIB, large).error().score, 10);
    for (const auto& peer : peers) m_node.peerman->FinalizeNode(*peer);
}

// A peer whose proof is still held is not verified yet when it answers: no points for what it was asked for, once for each request.
BOOST_AUTO_TEST_CASE(an_answer_before_the_proof_is_looked_at_is_not_punished)
{
    LOCK(NetEventsInterface::g_msgproc_mutex);
    const MockClock clock;
    const auto peer{MakeTestPeer(/*id=*/0)};
    m_node.peerman->InitializeNode(*peer, NODE_NETWORK);
    const CDataStream payload{Contribution(Params().GetConsensus().llmqs.front(), uint256S("f2"))};
    const auto points = [&] {
        CDataStream message{payload};
        const int before{MisbehaviorScore(*m_node.peerman, *peer)};
        handler.ProcessMessage(*peer, *m_node.peerman, NetMsgType::QCONTRIB, message);
        return MisbehaviorScore(*m_node.peerman, *peer) - before;
    };
    BOOST_CHECK_EQUAL(points(), 10);
    Request(*m_node.peerman, *peer, CInv{MSG_QUORUM_CONTRIB, Hash(payload)});
    m_node.peerman->SendMessages(peer.get());
    BOOST_CHECK_EQUAL(points(), 0);
    BOOST_CHECK_EQUAL(points(), 10);
    m_node.peerman->FinalizeNode(*peer);
}

BOOST_AUTO_TEST_CASE(publishing_waits_for_a_request_in_progress)
{
    const bool control{UnlockedControl()};
    const uint256 hash{uint256S("d1")};
    Access::AddContribution(Access::CurrentRef(handler), hash);
    BOOST_REQUIRE(Served(hash));
    const CDKGSession* old{Access::Current(handler)};

    std::promise<void> prepared;
    std::future<void> prepared_future{prepared.get_future()};
    std::thread publisher;
    bool replaced_under_the_lock{false};
    {
        // A request in progress: the manager holds this lock while it serves.
        LOCK(Access::PhaseLock(handler));
        publisher = std::thread([&] {
            auto fresh{Access::FreshSession(handler)};
            if (control) {
                prepared.set_value();
                Access::ReplaceUnlocked(handler, std::move(fresh));
                return;
            }
            Access::Publish(handler, std::move(fresh), [&](CDKGSession&) {
                prepared.set_value();
                return true;
            });
        });
        prepared_future.wait();
        std::this_thread::sleep_for(std::chrono::milliseconds{200});
        replaced_under_the_lock = Access::Current(handler) != old;
        BOOST_CHECK_MESSAGE(!replaced_under_the_lock, "the session was replaced while a request held the lock");
        // Still served, from the old session, which is alive (the getter itself: this thread holds the lock).
        if (!replaced_under_the_lock) BOOST_CHECK(Access::ServeLocked(handler, hash));
    }
    publisher.join();
    BOOST_CHECK(Access::Current(handler) != old);
    BOOST_CHECK(!Served(hash));
}

BOOST_AUTO_TEST_CASE(publishing_and_serving_at_once)
{
    // Proves nothing alone; under ThreadSanitizer it is the run that would report the race.
    const bool control{UnlockedControl()};
    const uint256 hash{uint256S("e1")};
    constexpr int rounds{500};
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load()) {
            Served(hash);
        }
    });
    for (int i = 0; i < rounds; ++i) {
        auto fresh{Access::FreshSession(handler)};
        Access::AddContribution(*fresh, hash);
        if (control) {
            Access::ReplaceUnlocked(handler, std::move(fresh));
        } else {
            Access::Publish(handler, std::move(fresh), [](CDKGSession&) { return true; });
        }
    }
    stop = true;
    reader.join();
    BOOST_CHECK(Served(hash));
}

BOOST_AUTO_TEST_SUITE_END()
