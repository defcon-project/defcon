// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// F151 (c): a mixing queue (DSQUEUE) of a denomination that does not exist is dropped by a mixing client and by a mixing
// masternode, however well it is signed: it takes no place in the list, does not count as its masternode's queue, and
// the peer that passed it on, which may be an older masternode, gets no penalty (after dash#7955).

#if defined(HAVE_CONFIG_H)
#include <config/bitcoin-config.h>
#endif

#include <arith_uint256.h>
#include <bls/bls.h>
#include <chain.h>
#include <coinjoin/client.h>
#include <coinjoin/coinjoin.h>
#include <coinjoin/common.h>
#include <coinjoin/context.h>
#include <coinjoin/server.h>
#include <evo/deterministicmns.h>
#include <evo/dmnstate.h>
#include <evo/evodb.h>
#include <key.h>
#include <llmq/context.h>
#include <masternode/meta.h>
#include <masternode/node.h>
#include <masternode/sync.h>
#include <net.h>
#include <netfulfilledman.h>
#include <protocol.h>
#include <script/standard.h>
#include <streams.h>
#include <test/util/mining.h>
#include <test/util/setup_common.h>
#include <timedata.h>
#include <util/check.h>
#include <validation.h>
#include <validationinterface.h>
#include <version.h>

#include <boost/test/unit_test.hpp>

#include <functional>
#include <memory>
#include <utility>

namespace {
struct QueueSetup : RegTestingSetup {
    const uint256 protx{ArithToUint256(arith_uint256{1})};
    CBLSSecretKey operator_key;
    std::unique_ptr<CDeterministicMNManager> dmnman;
    CNode peer{/*id=*/0,
               /*sock=*/nullptr,
               CAddress{CService{}, NODE_NETWORK},
               /*nKeyedNetGroupIn=*/0,
               /*nLocalHostNonceIn=*/0,
               CAddress{},
               /*addrNameIn=*/"",
               ConnectionType::INBOUND,
               /*inbound_onion=*/false};

    QueueSetup() : RegTestingSetup{{"-dip3params=2:2"}}
    {
        operator_key.MakeNewKey();
        CKey key;
        key.MakeNewKey(true);
        const CScript script{GetScriptForDestination(PKHash(key.GetPubKey()))};
        for (int i{0}; i < 5; ++i) MineBlock(m_node, script);
        SyncWithValidationInterfaceQueue();
        BOOST_REQUIRE(m_node.mn_metaman->LoadCache(/*load_cache=*/false));
        BOOST_REQUIRE(m_node.netfulfilledman->LoadCache(/*load_cache=*/false));
        while (!m_node.mn_sync->IsBlockchainSynced()) m_node.mn_sync->SwitchToNextAsset();

        // A list of one masternode at the tip, read by a manager of the test's own (as in coinjoin_dstx_relay_tests)
        const CBlockIndex* tip{WITH_LOCK(cs_main, return m_node.chainman->ActiveChain().Tip())};
        CDeterministicMNList list{tip->GetBlockHash(), tip->nHeight, 1};
        auto mn = std::make_shared<CDeterministicMN>(0);
        mn->proTxHash = protx;
        mn->collateralOutpoint = COutPoint{protx, 0};
        auto state = std::make_shared<CDeterministicMNState>();
        state->nRegisteredHeight = 1;
        state->keyIDOwner = key.GetPubKey().GetID();
        state->pubKeyOperator.Set(operator_key.GetPublicKey(), /*specificLegacyScheme=*/false);
        mn->pdmnState = state;
        list.AddMN(mn);
        m_node.evodb->Write(std::make_pair(CDeterministicMNManager::ListSnapshotDbKey(), tip->GetBlockHash()), list);
        dmnman = std::make_unique<CDeterministicMNManager>(m_node.chainman->ActiveChainstate(), *m_node.evodb);
        dmnman->UpdatedBlockTip(tip);
        BOOST_REQUIRE(dmnman->GetListAtChainTip().GetValidMN(protx));
    }

    // A queue message as the masternode of the list signs it
    CDataStream MakeQueue(int denom, bool ready = false, int64_t age = 0) const
    {
        CCoinJoinQueue dsq{denom, COutPoint{}, protx, GetAdjustedTime() - age, ready};
        dsq.vchSig = operator_key.Sign(dsq.GetSignatureHash(), /*specificLegacyScheme=*/false).ToByteVector(false);
        BOOST_REQUIRE(dsq.CheckSignature(operator_key.GetPublicKey()));
        CDataStream stream{SER_NETWORK, PROTOCOL_VERSION};
        stream << dsq;
        return stream;
    }

    void Check(const CCoinJoinBaseManager& manager, const std::function<PeerMsgRet(CDataStream&)>& process)
    {
        const int64_t queues{m_node.mn_metaman->GetDsqCount()};
        // none, a bit past the last denomination, two denominations at once, and a negative number
        for (const int denom : {0, 1 << 8, (1 << 0) | (1 << 1), -1}) {
            BOOST_TEST_CONTEXT("denomination " << denom)
            {
                BOOST_REQUIRE(!CoinJoin::IsValidDenomination(denom));
                CDataStream stream{MakeQueue(denom)};
                BOOST_CHECK(process(stream).has_value());
                BOOST_CHECK_EQUAL(manager.GetQueueSize(), 0);
                BOOST_CHECK_EQUAL(m_node.mn_metaman->GetDsqCount(), queues);
            }
        }
        // the same masternode's queue of a denomination that exists is taken
        CDataStream stream{MakeQueue(CoinJoin::AmountToDenomination(CoinJoin::GetSmallestDenomination()))};
        BOOST_CHECK(process(stream).has_value());
        BOOST_CHECK_EQUAL(manager.GetQueueSize(), 1);
        BOOST_CHECK_EQUAL(m_node.mn_metaman->GetDsqCount(), queues + 1);
    }
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(coinjoin_queue_tests, QueueSetup)

BOOST_AUTO_TEST_CASE(server_drops_queue_of_unknown_denomination)
{
    CActiveMasternodeManager mn_activeman{operator_key, *Assert(m_node.connman), dmnman};
    CCoinJoinServer server{*Assert(m_node.chainman), *m_node.connman, *dmnman, *Assert(m_node.cj_ctx)->dstxman,
                           *m_node.mn_metaman, *Assert(m_node.mempool), &mn_activeman, *m_node.mn_sync,
                           *Assert(m_node.llmq_ctx)->isman, m_node.peerman};
    Check(server, [&](CDataStream& stream) { return server.ProcessMessage(peer, NetMsgType::DSQUEUE, stream); });
}

#ifdef ENABLE_WALLET
BOOST_AUTO_TEST_CASE(client_drops_queue_of_unknown_denomination)
{
    CCoinJoinClientQueueManager client{*Assert(m_node.cj_ctx)->walletman, *dmnman, *m_node.mn_metaman, *m_node.mn_sync,
                                       /*is_masternode=*/false};
    Check(client, [&](CDataStream& stream) {
        return client.ProcessMessage(peer, *Assert(m_node.connman), *Assert(m_node.peerman), NetMsgType::DSQUEUE, stream);
    });
}

// A wallet with nothing of its own to mix helps a queue only until it hears from the masternode that it is ready: it takes nobody more then, and would open a new queue
// for a request that comes after the mix. The next queue of the masternode is one to help again, also if the message about the one before comes only then. What a wallet
// mixes of its own goes by the list as before.
BOOST_AUTO_TEST_CASE(client_does_not_help_a_queue_that_is_full)
{
    struct RestoreTime {
        ~RestoreTime() { SetMockTime(0); }
    } restore_time;
    const int denom{CoinJoin::AmountToDenomination(CoinJoin::GetSmallestDenomination())};
    const int other_denom{denom << 1};
    BOOST_REQUIRE(CoinJoin::IsValidDenomination(other_denom));
    int64_t now{GetTime()};
    struct Queues : CCoinJoinClientQueueManager {
        using CCoinJoinClientQueueManager::CCoinJoinClientQueueManager;
        using CCoinJoinBaseManager::CheckQueue; // drops the old ones
    } client{*Assert(m_node.cj_ctx)->walletman, *dmnman, *m_node.mn_metaman, *m_node.mn_sync, /*is_masternode=*/false};
    const auto hear = [&](int amount, bool ready, int64_t age = 0) {
        SetMockTime(now);
        CDataStream stream{MakeQueue(amount, ready, age)};
        BOOST_CHECK(client.ProcessMessage(peer, *Assert(m_node.connman), *Assert(m_node.peerman), NetMsgType::DSQUEUE, stream).has_value());
    };
    const auto wait = [&](int64_t seconds) {
        SetMockTime(now += seconds);
        client.CheckQueue();
        return client.GetQueueSize();
    };
    for (const bool full : {true, false}) {
        hear(denom, /*ready=*/false);
        const auto open{client.GetQueuesToHelp(denom, COINJOIN_QUEUE_TIMEOUT)};
        BOOST_REQUIRE_EQUAL(open.size(), 1U);
        now += 5;
        if (full) hear(denom, /*ready=*/true);
        BOOST_CHECK_EQUAL(client.GetQueuesToHelp(denom, COINJOIN_QUEUE_TIMEOUT).size(), full ? 0U : 1U);
        BOOST_CHECK_EQUAL(client.TryQueue(open.front()), !full);
        CCoinJoinQueue own;
        BOOST_CHECK_EQUAL(client.GetQueueItemAndTry(own) && own == open.front(), full); // it is not marked as tried
        BOOST_CHECK_EQUAL(client.TryQueue(open.front(), /*again=*/true), !full);        // tried by the wallet's own walk
        BOOST_REQUIRE_EQUAL(wait(2 * COINJOIN_QUEUE_TIMEOUT), 0);
    }
    // The message was made at the end of the queue before, and comes three seconds later. The next queue can have been opened in that same second.
    for (const auto& [next_denom, next_age] : {std::make_pair(denom, 1), std::make_pair(denom, 3), std::make_pair(other_denom, 3)}) {
        hear(denom, /*ready=*/false);
        BOOST_REQUIRE_EQUAL(wait(COINJOIN_QUEUE_TIMEOUT + 3), 0);
        hear(next_denom, /*ready=*/false, next_age);
        hear(denom, /*ready=*/true, /*age=*/3);
        BOOST_REQUIRE_EQUAL(client.GetQueueSize(), 2);
        BOOST_CHECK_EQUAL(client.GetQueuesToHelp(next_denom, COINJOIN_QUEUE_TIMEOUT).size(), 1U);
        BOOST_REQUIRE_EQUAL(wait(2 * COINJOIN_QUEUE_TIMEOUT), 0);
    }
    // So one that is ready within its first second stays open, too: the messages do not say to which queue they belong.
    hear(denom, /*ready=*/false);
    hear(denom, /*ready=*/true);
    BOOST_CHECK_EQUAL(client.GetQueuesToHelp(denom, COINJOIN_QUEUE_TIMEOUT).size(), 1U);
}
#endif // ENABLE_WALLET

BOOST_AUTO_TEST_SUITE_END()
