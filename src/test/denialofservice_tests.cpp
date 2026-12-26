// Copyright (c) 2011-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// Unit tests for denial-of-service detection/prevention code

#include <banman.h>
#include <chainparams.h>
#include <evo/simplifiedmns.h>
#include <llmq/context.h>
#include <net.h>
#include <net_processing.h>
#include <netbase.h>
#include <pubkey.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/standard.h>
#include <test/util/net.h>
#include <test/util/setup_common.h>
#include <timedata.h>
#include <util/sock.h>
#include <util/string.h>
#include <util/system.h>
#include <util/time.h>
#include <validation.h>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <stdint.h>

#include <boost/test/unit_test.hpp>


static CService ip(uint32_t i)
{
    struct in_addr s;
    s.s_addr = i;
    return CService(CNetAddr(s), Params().GetDefaultPort());
}

BOOST_FIXTURE_TEST_SUITE(denialofservice_tests, TestingSetup)

// Test eviction of an outbound peer whose chain never advances
// Mock a node connection, and use mocktime to simulate a peer
// which never sends any headers messages.  PeerLogic should
// decide to evict that outbound peer, after the appropriate timeouts.
// Note that we protect 4 outbound nodes from being subject to
// this logic; this test takes advantage of that protection only
// being applied to nodes which send headers with sufficient
// work.
BOOST_AUTO_TEST_CASE(outbound_slow_chain_eviction)
{
    LOCK(NetEventsInterface::g_msgproc_mutex);

    ConnmanTestMsg& connman = static_cast<ConnmanTestMsg&>(*m_node.connman);
    // Disable inactivity checks for this test to avoid interference
    connman.SetPeerConnectTimeout(99999s);
    PeerManager& peerman = *m_node.peerman;

    // Mock an outbound peer
    CAddress addr1(ip(0xa0b0c001), NODE_NONE);
    NodeId id{0};
    CNode dummyNode1{id++,
                     /*sock=*/nullptr,
                     addr1,
                     /*nKeyedNetGroupIn=*/0,
                     /*nLocalHostNonceIn=*/0,
                     CAddress(),
                     /*addrNameIn=*/"",
                     ConnectionType::OUTBOUND_FULL_RELAY,
                     /*inbound_onion=*/false};

    connman.Handshake(
        /*node=*/dummyNode1,
        /*successfully_connected=*/true,
        /*remote_services=*/ServiceFlags(NODE_NETWORK),
        /*local_services=*/ServiceFlags(NODE_NETWORK),
        /*version=*/PROTOCOL_VERSION,
        /*relay_txs=*/true);
    TestOnlyResetTimeData();

    // This test requires that we have a chain with non-zero work.
    {
        LOCK(cs_main);
        BOOST_CHECK(m_node.chainman->ActiveChain().Tip() != nullptr);
        BOOST_CHECK(m_node.chainman->ActiveChain().Tip()->nChainWork > 0);
    }

    // Test starts here
    BOOST_CHECK(peerman.SendMessages(&dummyNode1)); // should result in getheaders

    {
        LOCK(dummyNode1.cs_vSend);
        BOOST_CHECK(dummyNode1.vSendMsg.size() > 0);
    }
    connman.FlushSendBuffer(dummyNode1);
    {
        LOCK(dummyNode1.cs_vSend);
        BOOST_CHECK(dummyNode1.vSendMsg.empty());
    }

    int64_t nStartTime = GetTime();
    // Wait 21 minutes
    SetMockTime(nStartTime+21*60);
    BOOST_CHECK(peerman.SendMessages(&dummyNode1)); // should result in getheaders
    {
        LOCK(dummyNode1.cs_vSend);
        BOOST_CHECK(dummyNode1.vSendMsg.size() > 0);
    }
    // Wait 3 more minutes
    SetMockTime(nStartTime+24*60);
    BOOST_CHECK(peerman.SendMessages(&dummyNode1)); // should result in disconnect
    BOOST_CHECK(dummyNode1.fDisconnect == true);

    peerman.FinalizeNode(dummyNode1);
}

static void AddRandomOutboundPeer(NodeId& id, std::vector<CNode*>& vNodes, PeerManager& peerLogic, ConnmanTestMsg& connman, ConnectionType connType, bool onion_peer = false)
{
    CAddress addr;

    if (onion_peer) {
        auto tor_addr{g_insecure_rand_ctx.randbytes(ADDR_TORV3_SIZE)};
        BOOST_REQUIRE(addr.SetSpecial(OnionToString(tor_addr)));
    }

    while (!addr.IsRoutable()) {
        addr = CAddress(ip(g_insecure_rand_ctx.randbits(32)), NODE_NONE);
    }

    vNodes.emplace_back(new CNode{id++,
                                  /*sock=*/nullptr,
                                  addr,
                                  /*nKeyedNetGroupIn=*/0,
                                  /*nLocalHostNonceIn=*/0,
                                  CAddress(),
                                  /*addrNameIn=*/"",
                                  connType,
                                  /*inbound_onion=*/false});
    CNode &node = *vNodes.back();
    node.SetCommonVersion(PROTOCOL_VERSION);

    peerLogic.InitializeNode(node, ServiceFlags(NODE_NETWORK));
    node.fSuccessfullyConnected = true;

    connman.AddTestNode(node);
}

BOOST_AUTO_TEST_CASE(stale_tip_peer_management)
{
    NodeId id{0};
    const CChainParams& chainparams = Params();
    auto connman = std::make_unique<ConnmanTestMsg>(0x1337, 0x1337, *m_node.addrman, *m_node.netgroupman);
    auto peerLogic = PeerManager::make(chainparams, *connman, *m_node.addrman, nullptr,
                                       *m_node.chainman, *m_node.mempool, *m_node.mn_metaman, *m_node.mn_sync,
                                       *m_node.govman, *m_node.sporkman, /* mn_activeman = */ nullptr, m_node.dmnman,
                                       m_node.cj_ctx, m_node.llmq_ctx, m_node.dslman, /* ignore_incoming_txs = */ false);

    constexpr int max_outbound_full_relay = MAX_OUTBOUND_FULL_RELAY_CONNECTIONS;
    CConnman::Options options;
    options.nMaxConnections = DEFAULT_MAX_PEER_CONNECTIONS;
    options.m_max_outbound_full_relay = max_outbound_full_relay;
    options.nMaxFeeler = MAX_FEELER_CONNECTIONS;

    const auto time_init{GetTime<std::chrono::seconds>()};
    SetMockTime(time_init);
    const auto time_later{time_init + 3 * std::chrono::seconds{chainparams.GetConsensus().nPowTargetSpacing} + 1s};
    connman->Init(options);
    std::vector<CNode *> vNodes;

    // Mock some outbound peers
    for (int i = 0; i < max_outbound_full_relay; ++i) {
        AddRandomOutboundPeer(id, vNodes, *peerLogic, *connman, ConnectionType::OUTBOUND_FULL_RELAY);
    }

    peerLogic->CheckForStaleTipAndEvictPeers();

    // No nodes should be marked for disconnection while we have no extra peers
    for (const CNode *node : vNodes) {
        BOOST_CHECK(node->fDisconnect == false);
    }

    SetMockTime(time_later);

    // Now tip should definitely be stale, and we should look for an extra
    // outbound peer
    peerLogic->CheckForStaleTipAndEvictPeers();
    BOOST_CHECK(connman->GetTryNewOutboundPeer());

    // Still no peers should be marked for disconnection
    for (const CNode *node : vNodes) {
        BOOST_CHECK(node->fDisconnect == false);
    }

    // If we add one more peer, something should get marked for eviction
    // on the next check (since we're mocking the time to be in the future, the
    // required time connected check should be satisfied).
    SetMockTime(time_init);
    AddRandomOutboundPeer(id, vNodes, *peerLogic, *connman, ConnectionType::OUTBOUND_FULL_RELAY);
    SetMockTime(time_later);

    peerLogic->CheckForStaleTipAndEvictPeers();
    for (int i = 0; i < max_outbound_full_relay; ++i) {
        BOOST_CHECK(vNodes[i]->fDisconnect == false);
    }
    // Last added node should get marked for eviction
    BOOST_CHECK(vNodes.back()->fDisconnect == true);

    vNodes.back()->fDisconnect = false;

    // Update the last announced block time for the last
    // peer, and check that the next newest node gets evicted.
    peerLogic->UpdateLastBlockAnnounceTime(vNodes.back()->GetId(), GetTime());

    peerLogic->CheckForStaleTipAndEvictPeers();
    for (int i = 0; i < max_outbound_full_relay - 1; ++i) {
        BOOST_CHECK(vNodes[i]->fDisconnect == false);
    }
    BOOST_CHECK(vNodes[max_outbound_full_relay-1]->fDisconnect == true);
    BOOST_CHECK(vNodes.back()->fDisconnect == false);

    vNodes[max_outbound_full_relay - 1]->fDisconnect = false;

    // Add an onion peer, that will be protected because it is the only one for
    // its network, so another peer gets disconnected instead.
    SetMockTime(time_init);
    AddRandomOutboundPeer(id, vNodes, *peerLogic, *connman, ConnectionType::OUTBOUND_FULL_RELAY, /*onion_peer=*/true);
    SetMockTime(time_later);
    peerLogic->CheckForStaleTipAndEvictPeers();

    for (int i = 0; i < max_outbound_full_relay - 2; ++i) {
        BOOST_CHECK(vNodes[i]->fDisconnect == false);
    }
    BOOST_CHECK(vNodes[max_outbound_full_relay - 2]->fDisconnect == false);
    BOOST_CHECK(vNodes[max_outbound_full_relay - 1]->fDisconnect == true);
    BOOST_CHECK(vNodes[max_outbound_full_relay]->fDisconnect == false);

    // Add a second onion peer which won't be protected
    SetMockTime(time_init);
    AddRandomOutboundPeer(id, vNodes, *peerLogic, *connman, ConnectionType::OUTBOUND_FULL_RELAY, /*onion_peer=*/true);
    SetMockTime(time_later);
    peerLogic->CheckForStaleTipAndEvictPeers();

    BOOST_CHECK(vNodes.back()->fDisconnect == true);

    for (const CNode *node : vNodes) {
        peerLogic->FinalizeNode(*node);
    }

    connman->ClearTestNodes();
}

BOOST_AUTO_TEST_CASE(block_relay_only_eviction)
{
    NodeId id{0};
    const CChainParams& chainparams = Params();
    auto connman = std::make_unique<ConnmanTestMsg>(0x1337, 0x1337, *m_node.addrman, *m_node.netgroupman);
    auto peerLogic = PeerManager::make(chainparams, *connman, *m_node.addrman, nullptr,
                                       *m_node.chainman, *m_node.mempool, *m_node.mn_metaman, *m_node.mn_sync,
                                       *m_node.govman, *m_node.sporkman, /* mn_activeman = */ nullptr, m_node.dmnman,
                                       m_node.cj_ctx, m_node.llmq_ctx, m_node.dslman, /* ignore_incoming_txs = */ false);

    constexpr int max_outbound_block_relay{MAX_BLOCK_RELAY_ONLY_CONNECTIONS};
    constexpr int64_t MINIMUM_CONNECT_TIME{30};
    CConnman::Options options;
    options.nMaxConnections = DEFAULT_MAX_PEER_CONNECTIONS;
    options.m_max_outbound_full_relay = MAX_OUTBOUND_FULL_RELAY_CONNECTIONS;
    options.m_max_outbound_block_relay = max_outbound_block_relay;

    connman->Init(options);
    std::vector<CNode*> vNodes;

    // Add block-relay-only peers up to the limit
    for (int i = 0; i < max_outbound_block_relay; ++i) {
        AddRandomOutboundPeer(id, vNodes, *peerLogic, *connman, ConnectionType::BLOCK_RELAY);
    }
    peerLogic->CheckForStaleTipAndEvictPeers();

    for (int i = 0; i < max_outbound_block_relay; ++i) {
        BOOST_CHECK(vNodes[i]->fDisconnect == false);
    }

    // Add an extra block-relay-only peer breaking the limit (mocks logic in ThreadOpenConnections)
    AddRandomOutboundPeer(id, vNodes, *peerLogic, *connman, ConnectionType::BLOCK_RELAY);
    peerLogic->CheckForStaleTipAndEvictPeers();

    // The extra peer should only get marked for eviction after MINIMUM_CONNECT_TIME
    for (int i = 0; i < max_outbound_block_relay; ++i) {
        BOOST_CHECK(vNodes[i]->fDisconnect == false);
    }
    BOOST_CHECK(vNodes.back()->fDisconnect == false);

    SetMockTime(GetTime() + MINIMUM_CONNECT_TIME + 1);
    peerLogic->CheckForStaleTipAndEvictPeers();
    for (int i = 0; i < max_outbound_block_relay; ++i) {
        BOOST_CHECK(vNodes[i]->fDisconnect == false);
    }
    BOOST_CHECK(vNodes.back()->fDisconnect == true);

    // Update the last block time for the extra peer,
    // and check that the next youngest peer gets evicted.
    vNodes.back()->fDisconnect = false;
    vNodes.back()->m_last_block_time = GetTime<std::chrono::seconds>();

    peerLogic->CheckForStaleTipAndEvictPeers();
    for (int i = 0; i < max_outbound_block_relay - 1; ++i) {
        BOOST_CHECK(vNodes[i]->fDisconnect == false);
    }
    BOOST_CHECK(vNodes[max_outbound_block_relay - 1]->fDisconnect == true);
    BOOST_CHECK(vNodes.back()->fDisconnect == false);

    for (const CNode* node : vNodes) {
        peerLogic->FinalizeNode(*node);
    }
    connman->ClearTestNodes();
}

BOOST_AUTO_TEST_CASE(peer_discouragement)
{
    LOCK(NetEventsInterface::g_msgproc_mutex);

    const CChainParams& chainparams = Params();
    auto banman = std::make_unique<BanMan>(m_args.GetDataDirBase() / "banlist", nullptr, DEFAULT_MISBEHAVING_BANTIME);
    auto connman = std::make_unique<ConnmanTestMsg>(0x1337, 0x1337, *m_node.addrman, *m_node.netgroupman);
    auto peerLogic = PeerManager::make(chainparams, *connman, *m_node.addrman, banman.get(),
                                       *m_node.chainman, *m_node.mempool, *m_node.mn_metaman, *m_node.mn_sync,
                                       *m_node.govman, *m_node.sporkman, /* mn_activeman = */ nullptr, m_node.dmnman,
                                       m_node.cj_ctx, m_node.llmq_ctx, m_node.dslman, /* ignore_incoming_txs = */ false);

    CNetAddr tor_netaddr;
    BOOST_REQUIRE(
        tor_netaddr.SetSpecial("pg6mmjiyjmcrsslvykfwnntlaru7p5svn6y2ymmju6nubxndf4pscryd.onion"));
    const CService tor_service{tor_netaddr, Params().GetDefaultPort()};

    const std::array<CAddress, 3> addr{CAddress{ip(0xa0b0c001), NODE_NONE},
                                       CAddress{ip(0xa0b0c002), NODE_NONE},
                                       CAddress{tor_service, NODE_NONE}};

    const CNetAddr other_addr{ip(0xa0b0ff01)}; // Not any of addr[].

    std::array<CNode*, 5> nodes;
    // Each node gets the version its handshake would have given it: SendMessages disconnects a peer below the
    // protocol floor, and a node left at version 0 was disconnected for that rather than for its misbehavior score.

    banman->ClearBanned();
    NodeId id{0};
    nodes[0] = new CNode{id++,
                         /*sock=*/nullptr,
                         addr[0],
                         /*nKeyedNetGroupIn=*/0,
                         /*nLocalHostNonceIn=*/0,
                         CAddress(),
                         /*addrNameIn=*/"",
                         ConnectionType::INBOUND,
                         /*inbound_onion=*/false};
    nodes[0]->SetCommonVersion(PROTOCOL_VERSION);
    nodes[0]->nVersion = PROTOCOL_VERSION;
    peerLogic->InitializeNode(*nodes[0], NODE_NETWORK);
    nodes[0]->fSuccessfullyConnected = true;
    connman->AddTestNode(*nodes[0]);
    peerLogic->Misbehaving(nodes[0]->GetId(), DISCOURAGEMENT_THRESHOLD); // Should be discouraged
    BOOST_CHECK(peerLogic->SendMessages(nodes[0]));
    BOOST_CHECK(banman->IsDiscouraged(addr[0]));
    BOOST_CHECK(nodes[0]->fDisconnect);
    BOOST_CHECK(!banman->IsDiscouraged(other_addr)); // Different address, not discouraged

    nodes[1] = new CNode{id++,
                         /*sock=*/nullptr,
                         addr[1],
                         /*nKeyedNetGroupIn=*/1,
                         /*nLocalHostNonceIn=*/1,
                         CAddress(),
                         /*addrNameIn=*/"",
                         ConnectionType::INBOUND,
                         /*inbound_onion=*/false};
    nodes[1]->SetCommonVersion(PROTOCOL_VERSION);
    nodes[1]->nVersion = PROTOCOL_VERSION;
    peerLogic->InitializeNode(*nodes[1], NODE_NETWORK);
    nodes[1]->fSuccessfullyConnected = true;
    connman->AddTestNode(*nodes[1]);
    peerLogic->Misbehaving(nodes[1]->GetId(), DISCOURAGEMENT_THRESHOLD - 1);
    BOOST_CHECK(peerLogic->SendMessages(nodes[1]));
    // [0] is still discouraged/disconnected.
    BOOST_CHECK(banman->IsDiscouraged(addr[0]));
    BOOST_CHECK(nodes[0]->fDisconnect);
    // [1] is not discouraged/disconnected yet.
    BOOST_CHECK(!banman->IsDiscouraged(addr[1]));
    BOOST_CHECK(!nodes[1]->fDisconnect);
    peerLogic->Misbehaving(nodes[1]->GetId(), 1); // [1] reaches discouragement threshold
    BOOST_CHECK(peerLogic->SendMessages(nodes[1]));
    // Expect both [0] and [1] to be discouraged/disconnected now.
    BOOST_CHECK(banman->IsDiscouraged(addr[0]));
    BOOST_CHECK(nodes[0]->fDisconnect);
    BOOST_CHECK(banman->IsDiscouraged(addr[1]));
    BOOST_CHECK(nodes[1]->fDisconnect);

    // Make sure non-IP peers are discouraged and disconnected properly.

    nodes[2] = new CNode{id++,
                         /*sock=*/nullptr,
                         addr[2],
                         /*nKeyedNetGroupIn=*/1,
                         /*nLocalHostNonceIn=*/1,
                         CAddress(),
                         /*addrNameIn=*/"",
                         ConnectionType::OUTBOUND_FULL_RELAY,
                         /*inbound_onion=*/false};
    nodes[2]->SetCommonVersion(PROTOCOL_VERSION);
    nodes[2]->nVersion = PROTOCOL_VERSION;
    peerLogic->InitializeNode(*nodes[2], NODE_NETWORK);
    nodes[2]->fSuccessfullyConnected = true;
    connman->AddTestNode(*nodes[2]);
    peerLogic->Misbehaving(nodes[2]->GetId(), DISCOURAGEMENT_THRESHOLD, /* message */ "");
    BOOST_CHECK(peerLogic->SendMessages(nodes[2]));
    BOOST_CHECK(banman->IsDiscouraged(addr[0]));
    BOOST_CHECK(banman->IsDiscouraged(addr[1]));
    BOOST_CHECK(banman->IsDiscouraged(addr[2]));
    BOOST_CHECK(nodes[0]->fDisconnect);
    BOOST_CHECK(nodes[1]->fDisconnect);
    BOOST_CHECK(nodes[2]->fDisconnect);

    // Two inbound peers behind one address, as those that reach us through one Tor exit: the one that misbehaves is
    // disconnected and the address discouraged, and the other stays connected.
    const CAddress shared_addr{ip(0xa0b0c003), NODE_NONE};
    for (const size_t i : {3, 4}) {
        nodes[i] = new CNode{id++,
                             /*sock=*/nullptr,
                             shared_addr,
                             /*nKeyedNetGroupIn=*/2,
                             /*nLocalHostNonceIn=*/i,
                             CAddress(),
                             /*addrNameIn=*/"",
                             ConnectionType::INBOUND,
                             /*inbound_onion=*/false};
        nodes[i]->SetCommonVersion(PROTOCOL_VERSION);
        nodes[i]->nVersion = PROTOCOL_VERSION;
        peerLogic->InitializeNode(*nodes[i], NODE_NETWORK);
        nodes[i]->fSuccessfullyConnected = true;
        connman->AddTestNode(*nodes[i]);
    }
    peerLogic->Misbehaving(nodes[3]->GetId(), DISCOURAGEMENT_THRESHOLD);
    BOOST_CHECK(peerLogic->SendMessages(nodes[3]));
    BOOST_CHECK(banman->IsDiscouraged(shared_addr));
    BOOST_CHECK(nodes[3]->fDisconnect);
    BOOST_CHECK(!nodes[4]->fDisconnect);
    BOOST_CHECK(peerLogic->SendMessages(nodes[4]));
    BOOST_CHECK(!nodes[4]->fDisconnect);

    for (CNode* node : nodes) {
        peerLogic->FinalizeNode(*node);
    }
    connman->ClearTestNodes();
}

// A masternode connection leaves the node for a discouraged address too, on any port: the masternodes that share the address
// with a peer that misbehaved are still reached. It does not leave for a banned address. A full relay connection to an
// address leaves for neither.
BOOST_AUTO_TEST_CASE(masternode_connection_to_a_discouraged_address)
{
    auto banman = std::make_unique<BanMan>(m_args.GetDataDirBase() / "banlist", nullptr, DEFAULT_MISBEHAVING_BANTIME);
    auto connman = std::make_unique<ConnmanTestMsg>(0x1337, 0x1337, *m_node.addrman, *m_node.netgroupman);
    CConnman::Options options;
    options.m_banman = banman.get();
    connman->Init(options);

    // An attempt that leaves the node asks for a socket. It gets none, so nothing is connected.
    struct RestoreCreateSock {
        const decltype(CreateSock) original{CreateSock};
        ~RestoreCreateSock() { CreateSock = original; }
    } restore_create_sock;
    int attempts{0};
    CreateSock = [&attempts](const CService&) {
        ++attempts;
        return std::unique_ptr<Sock>{};
    };

    const CNetAddr discouraged{ip(0xa0b0c011)};
    const CNetAddr banned{ip(0xa0b0c012)};
    const CNetAddr other{ip(0xa0b0c013)};
    banman->Discourage(discouraged);
    banman->Ban(banned);

    for (const uint16_t port : {uint16_t{20001}, uint16_t{20002}}) {
        const auto leaves = [&](const CNetAddr& host, std::optional<CConnman::MasternodeProbeConn> masternode) {
            const CAddress addr{CService{host, port}, NODE_NETWORK};
            attempts = 0;
            if (masternode) {
                connman->OpenMasternodeConnection(addr, /*use_v2transport=*/false, *masternode);
            } else {
                connman->OpenNetworkConnection(addr, /*fCountFailure=*/false, /*grant_outbound=*/{}, /*strDest=*/nullptr,
                                               ConnectionType::OUTBOUND_FULL_RELAY, /*use_v2transport=*/false);
            }
            return attempts == 1;
        };
        for (const auto probe : {CConnman::MasternodeProbeConn::IsNotConnection, CConnman::MasternodeProbeConn::IsConnection}) {
            BOOST_CHECK(leaves(other, probe));
            BOOST_CHECK(leaves(discouraged, probe));
            BOOST_CHECK(!leaves(banned, probe));
        }
        BOOST_CHECK(leaves(other, std::nullopt));
        BOOST_CHECK(!leaves(discouraged, std::nullopt));
        BOOST_CHECK(!leaves(banned, std::nullopt));
    }
}

BOOST_AUTO_TEST_CASE(DoS_bantime)
{
    LOCK(NetEventsInterface::g_msgproc_mutex);

    const CChainParams& chainparams = Params();
    auto banman = std::make_unique<BanMan>(m_args.GetDataDirBase() / "banlist", nullptr, DEFAULT_MISBEHAVING_BANTIME);
    auto connman = std::make_unique<CConnman>(0x1337, 0x1337, *m_node.addrman, *m_node.netgroupman);
    auto peerLogic = PeerManager::make(chainparams, *connman, *m_node.addrman, banman.get(),
                                       *m_node.chainman, *m_node.mempool, *m_node.mn_metaman, *m_node.mn_sync,
                                       *m_node.govman, *m_node.sporkman, /* mn_activeman = */ nullptr, m_node.dmnman,
                                       m_node.cj_ctx, m_node.llmq_ctx, m_node.dslman, /* ignore_incoming_txs = */ false);

    banman->ClearBanned();
    int64_t nStartTime = GetTime();
    SetMockTime(nStartTime); // Overrides future calls to GetTime()

    CAddress addr(ip(0xa0b0c001), NODE_NONE);
    NodeId id{0};
    CNode dummyNode{id++,
                    /*sock=*/nullptr,
                    addr,
                    /*nKeyedNetGroupIn=*/4,
                    /*nLocalHostNonceIn=*/4,
                    CAddress(),
                    /*addrNameIn=*/"",
                    ConnectionType::INBOUND,
                    /*inbound_onion=*/false};
    dummyNode.SetCommonVersion(PROTOCOL_VERSION);
    peerLogic->InitializeNode(dummyNode, NODE_NETWORK);
    dummyNode.fSuccessfullyConnected = true;

    peerLogic->Misbehaving(dummyNode.GetId(), DISCOURAGEMENT_THRESHOLD);
    BOOST_CHECK(peerLogic->SendMessages(&dummyNode));
    BOOST_CHECK(banman->IsDiscouraged(addr));
    banman->ClearDiscouraged();
    BOOST_CHECK(!banman->IsDiscouraged(addr));

    peerLogic->FinalizeNode(dummyNode);
}

// The masternode list diff cases keep the fixture they were written with, a 100-block chain; the suite's own fixture
// has only the genesis block
BOOST_FIXTURE_TEST_CASE(local_read_failure_does_not_score_requester, TestChain100Setup)
{
    LOCK(NetEventsInterface::g_msgproc_mutex);
    auto& connman = static_cast<ConnmanTestMsg&>(*m_node.connman);
    auto& peerman = *m_node.peerman;
    auto& chainman = *m_node.chainman;
    auto& llmq_ctx = *m_node.llmq_ctx;
    CBlockIndex* tip{WITH_LOCK(cs_main, return chainman.ActiveChain().Tip())};
    const auto genesis_hash = Params().GenesisBlock().GetHash();
    const auto tip_hash = tip->GetBlockHash();

    const auto build = [&](const uint256& base, const uint256& target, bool& invalid, std::string& error) {
        LOCK(cs_main);
        CSimplifiedMNListDiff diff;
        return BuildSimplifiedMNListDiff(*m_node.dmnman, chainman, *llmq_ctx.quorum_block_processor,
                                          *llmq_ctx.qman, base, target, diff, error, false, &invalid);
    };
    bool invalid{true};
    std::string error;
    BOOST_REQUIRE(build(uint256{}, tip_hash, invalid, error));
    BOOST_CHECK(!invalid);

    CNode peer{/*id=*/0, /*sock=*/nullptr, CAddress(ip(0xa0b0c001), NODE_NETWORK),
               /*nKeyedNetGroupIn=*/0, /*nLocalHostNonceIn=*/0, CAddress(), /*addrNameIn=*/"",
               ConnectionType::INBOUND, /*inbound_onion=*/false};
    connman.Handshake(peer, true, NODE_NETWORK, NODE_NETWORK, PROTOCOL_VERSION, true);
    const std::atomic<bool> interrupt{false};
    const auto request = [&](const uint256& base, const uint256& target) {
        // Each request waits out the refill of the token it takes, so the per-peer rate limit
        // (getmnlistdiff_is_rate_limited_per_peer) never drops one of the requests counted here.
        SetMockTime(GetTime<std::chrono::seconds>() + 10s);
        CGetSimplifiedMNListDiff cmd;
        cmd.baseBlockHash = base;
        cmd.blockHash = target;
        CDataStream recv(SER_NETWORK, PROTOCOL_VERSION);
        recv << cmd;
        peerman.ProcessMessage(peer, NetMsgType::GETMNLISTDIFF, recv,
                               GetTime<std::chrono::microseconds>(), interrupt);
    };
    const auto score = [&]() {
        CNodeStateStats stats;
        BOOST_CHECK(peerman.GetNodeStateStats(peer.GetId(), stats));
        return stats.m_misbehavior_score;
    };

    // Invalid target, invalid base and reversed order retain the one-point policy.
    request(uint256{}, uint256::ONE);
    request(uint256::ONE, tip_hash);
    request(tip_hash, genesis_hash);
    BOOST_CHECK_EQUAL(score(), 3);

    {
        // Redirect only this disposable fixture's read to an absent block file.
        struct RestoreFile {
            CBlockIndex& index;
            int saved;
            ~RestoreFile() { LOCK(cs_main); index.nFile = saved; }
        } restore{*tip, WITH_LOCK(cs_main, return tip->nFile)};
        WITH_LOCK(cs_main, tip->nFile = std::numeric_limits<int>::max());
        invalid = true;
        BOOST_CHECK(!build(uint256{}, tip_hash, invalid, error));
        BOOST_CHECK(!invalid);
        BOOST_CHECK_EQUAL(error, strprintf("failed to read block %s from disk", tip_hash.ToString()));
        for (int i = 0; i <= DISCOURAGEMENT_THRESHOLD; ++i) request(uint256{}, tip_hash);
        BOOST_CHECK_EQUAL(score(), 3);
        BOOST_CHECK(!peer.fDisconnect);
    }

    invalid = true;
    BOOST_CHECK(build(uint256{}, tip_hash, invalid, error));
    BOOST_CHECK(!invalid);
    request(uint256{}, tip_hash);
    BOOST_CHECK_EQUAL(score(), 3);
    BOOST_CHECK(!peer.fDisconnect);

    // Local failures must not consume any of the requester's discouragement budget.
    for (int i = 3; i < DISCOURAGEMENT_THRESHOLD; ++i) request(uint256{}, uint256::ONE);
    BOOST_CHECK_EQUAL(score(), DISCOURAGEMENT_THRESHOLD);
    peerman.FinalizeNode(peer);
}

BOOST_FIXTURE_TEST_CASE(getmnlistdiff_is_rate_limited_per_peer, TestChain100Setup)
{
    LOCK(NetEventsInterface::g_msgproc_mutex);
    // A connman and a peer manager of the case's own: the fixture's connman is a plain CConnman, not a ConnmanTestMsg.
    auto test_connman = std::make_unique<ConnmanTestMsg>(0x1337, 0x1337, *m_node.addrman, *m_node.netgroupman);
    auto test_peerman = PeerManager::make(Params(), *test_connman, *m_node.addrman, /*banman=*/nullptr,
                                          *m_node.chainman, *m_node.mempool, *m_node.mn_metaman, *m_node.mn_sync,
                                          *m_node.govman, *m_node.sporkman, /*mn_activeman=*/nullptr, m_node.dmnman,
                                          m_node.cj_ctx, m_node.llmq_ctx, m_node.dslman, /*ignore_incoming_txs=*/false);
    CConnman::Options options;
    options.m_msgproc = test_peerman.get();
    test_connman->Init(options);
    auto& connman = *test_connman;
    auto& peerman = *test_peerman;
    const uint256 tip_hash{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip()->GetBlockHash())};
    const std::atomic<bool> interrupt{false};
    // The limit's capacity and refill (MAX_MNLIST_REQUEST_TOKEN_BUCKET, MAX_MNLIST_REQUEST_RATE_PER_SECOND).
    constexpr int burst{100};
    constexpr auto refill{10s};
    constexpr auto block_interval{150s};

    const auto make_peer = [&](NodeId id, NetPermissionFlags permissions) {
        auto peer = std::make_unique<CNode>(id, /*sock=*/nullptr, CAddress(ip(static_cast<uint32_t>(0xa0b0c001 + id)), NODE_NETWORK),
                                            /*nKeyedNetGroupIn=*/0, /*nLocalHostNonceIn=*/0, CAddress(), /*addrNameIn=*/"",
                                            ConnectionType::INBOUND, /*inbound_onion=*/false,
                                            CNodeOptions{.permission_flags = permissions});
        connman.Handshake(*peer, true, NODE_NETWORK, NODE_NETWORK, PROTOCOL_VERSION, true);
        return peer;
    };
    // Returns whether the request was answered with a list diff.
    const auto request = [&](CNode& peer) {
        connman.FlushSendBuffer(peer);
        CGetSimplifiedMNListDiff cmd;
        cmd.baseBlockHash = uint256{};
        cmd.blockHash = tip_hash;
        CDataStream recv(SER_NETWORK, PROTOCOL_VERSION);
        recv << cmd;
        peerman.ProcessMessage(peer, NetMsgType::GETMNLISTDIFF, recv, GetTime<std::chrono::microseconds>(), interrupt);
        LOCK(peer.cs_vSend);
        return std::any_of(peer.vSendMsg.begin(), peer.vSendMsg.end(),
                           [](const CSerializedNetMsg& msg) { return msg.m_type == NetMsgType::MNLISTDIFF; });
    };
    const auto answered = [&](CNode& peer, int count) {
        int n{0};
        for (int i = 0; i < count; ++i) n += request(peer) ? 1 : 0;
        return n;
    };
    const auto score = [&](const CNode& peer) {
        CNodeStateStats stats;
        BOOST_REQUIRE(peerman.GetNodeStateStats(peer.GetId(), stats));
        return stats.m_misbehavior_score;
    };

    // A burst of 100 requests is answered in full (a light client back after a day offline asks for about 93 diffs
    // on 2.5 minute blocks). The request past the burst is dropped: no reply, no score, no disconnect.
    auto client = make_peer(1, NetPermissionFlags::None);
    BOOST_CHECK_EQUAL(answered(*client, burst), burst);
    BOOST_CHECK(!request(*client));
    BOOST_CHECK_EQUAL(score(*client), 0);
    BOOST_CHECK(!client->fDisconnect);

    // One request is answered again for each refill period.
    SetMockTime(GetTime<std::chrono::seconds>() + refill);
    BOOST_CHECK(request(*client));
    BOOST_CHECK(!request(*client));

    // A synced client asks about one diff per block: every one of them is answered, right after the burst.
    for (int block = 0; block < 20; ++block) {
        SetMockTime(GetTime<std::chrono::seconds>() + block_interval);
        BOOST_CHECK(request(*client));
    }

    // The limit is per peer: another connection is answered while the first one's bucket is empty.
    for (int i = 0; i <= burst && request(*client); ++i) {}
    auto other = make_peer(2, NetPermissionFlags::None);
    BOOST_CHECK(!request(*client));
    BOOST_CHECK(request(*other));

    // A peer with the noban permission is not limited.
    auto noban = make_peer(3, NetPermissionFlags::NoBan);
    BOOST_CHECK_EQUAL(answered(*noban, burst + 50), burst + 50);

    for (CNode* peer : {client.get(), other.get(), noban.get()}) peerman.FinalizeNode(*peer);
}

BOOST_AUTO_TEST_SUITE_END()
