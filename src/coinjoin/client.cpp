// Copyright (c) 2014-2025 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <coinjoin/client.h>

#include <chainparams.h>
#include <coinjoin/largecoins.h>
#include <coinjoin/options.h>
#include <consensus/validation.h>
#include <core_io.h>
#include <evo/deterministicmns.h>
#include <evo/dmn_types.h>
#include <masternode/meta.h>
#include <masternode/sync.h>
#include <net.h>
#include <net_processing.h>
#include <netmessagemaker.h>
#include <shutdown.h>
#include <util/check.h>
#include <util/irange.h>
#include <util/moneystr.h>
#include <util/ranges.h>
#include <util/system.h>
#include <util/translation.h>
#include <validation.h>
#include <version.h>
#include <wallet/coincontrol.h>
#include <wallet/fees.h>
#include <walletinitinterface.h>

#include <memory>
#include <numeric>
#include <univalue.h>

PeerMsgRet CCoinJoinClientQueueManager::ProcessMessage(const CNode& peer, CConnman& connman, PeerManager& peerman,
                                                       std::string_view msg_type, CDataStream& vRecv)
{
    if (m_is_masternode) return {};
    if (!m_mn_sync.IsBlockchainSynced()) return {};

    if (msg_type == NetMsgType::DSQUEUE) {
        return CCoinJoinClientQueueManager::ProcessDSQueue(peer, connman, peerman, vRecv);
    }
    return {};
}

PeerMsgRet CCoinJoinClientQueueManager::ProcessDSQueue(const CNode& peer, CConnman& connman, PeerManager& peerman,
                                                       CDataStream& vRecv)
{
    assert(m_mn_metaman.IsValid());

    CCoinJoinQueue dsq;
    vRecv >> dsq;

    {
        LOCK(cs_main);
        peerman.EraseObjectRequest(peer.GetId(), CInv(MSG_DSQ, dsq.GetHash()));
    }

    // No session can use it. No penalty: a masternode of an older version passes on such a queue of another one.
    if (!CoinJoin::IsValidDenomination(dsq.nDenom)) {
        LogPrint(BCLog::COINJOIN, "DSQUEUE -- invalid denomination %d from peer %s\n", dsq.nDenom, peer.GetLogString());
        return {};
    }

    if (dsq.masternodeOutpoint.IsNull() && dsq.m_protxHash.IsNull()) {
        return tl::unexpected{100};
    }

    const auto tip_mn_list = m_dmnman.GetListAtChainTip();
    if (dsq.masternodeOutpoint.IsNull()) {
        if (auto dmn = tip_mn_list.GetValidMN(dsq.m_protxHash)) {
            dsq.masternodeOutpoint = dmn->collateralOutpoint;
        } else {
            return tl::unexpected{10};
        }
    }

    {
        LOCK(cs_ProcessDSQueue);

        {
            LOCK(cs_vecqueue);
            // process every dsq only once
            for (const auto &q: vecCoinJoinQueue) {
                if (q == dsq) {
                    return {};
                }
                if (q.fReady == dsq.fReady && q.masternodeOutpoint == dsq.masternodeOutpoint) {
                    // no way the same mn can send another dsq with the same readiness this soon
                    LogPrint(BCLog::COINJOIN, /* Continued */
                             "DSQUEUE -- Peer %s is sending WAY too many dsq messages for a masternode with collateral %s\n",
                             peer.GetLogString(), dsq.masternodeOutpoint.ToStringShort());
                    return {};
                }
            }
        } // cs_vecqueue

        LogPrint(BCLog::COINJOIN, "DSQUEUE -- %s new\n", dsq.ToString());

        if (dsq.IsTimeOutOfBounds()) return {};

        auto dmn = tip_mn_list.GetValidMNByCollateral(dsq.masternodeOutpoint);
        if (!dmn) return {};

        if (dsq.m_protxHash.IsNull()) {
            dsq.m_protxHash = dmn->proTxHash;
        }

        if (!dsq.CheckSignature(dmn->pdmnState->pubKeyOperator.Get())) {
            return tl::unexpected{10};
        }

        if (dsq.fReady) {
            {
                // Nobody begins to help the queue from here on: for a request that comes after its mix the masternode would open a new one. The message can be late,
                // and the next queue there open by now: it is about one that was announced in an earlier second, for the same amount.
                LOCK(cs_vecqueue);
                for (auto& queue : vecCoinJoinQueue) {
                    if (!queue.fReady && queue.masternodeOutpoint == dsq.masternodeOutpoint && queue.nDenom == dsq.nDenom && queue.nTime < dsq.nTime) queue.fFull = true;
                }
            }
            // Only one of the sessions there submits below, but the wait is over for each: also for one that has begun just before the mark.
            m_walletman.ForEachCJClientMan([&dmn](auto& clientman) { clientman->QueueReady(dmn->proTxHash); });
        }

        // if the queue is ready, submit if we can
        if (dsq.fReady &&
            m_walletman.ForAnyCJClientMan([this, &connman, &dmn](std::unique_ptr<CCoinJoinClientManager>& clientman) {
                return clientman->TrySubmitDenominate(dmn->pdmnState->addr, connman);
            })) {
            LogPrint(BCLog::COINJOIN, "DSQUEUE -- CoinJoin queue (%s) is ready on masternode %s\n", dsq.ToString(),
                     dmn->pdmnState->addr.ToStringAddrPort());
            return {};
        } else {
            int64_t nLastDsq = m_mn_metaman.GetMetaInfo(dmn->proTxHash)->GetLastDsq();
            int64_t nDsqThreshold = m_mn_metaman.GetDsqThreshold(dmn->proTxHash, tip_mn_list.GetValidMNsCount());
            LogPrint(BCLog::COINJOIN, "DSQUEUE -- nLastDsq: %d  nDsqThreshold: %d  nDsqCount: %d\n", nLastDsq,
                     nDsqThreshold, m_mn_metaman.GetDsqCount());
            // don't allow a few nodes to dominate the queuing process
            if (nLastDsq != 0 && nDsqThreshold > m_mn_metaman.GetDsqCount()) {
                LogPrint(BCLog::COINJOIN, "DSQUEUE -- Masternode %s is sending too many dsq messages\n",
                         dmn->proTxHash.ToString());
                return {};
            }

            m_mn_metaman.AllowMixing(dmn->proTxHash);

            LogPrint(BCLog::COINJOIN, "DSQUEUE -- new CoinJoin queue (%s) from masternode %s\n", dsq.ToString(),
                     dmn->pdmnState->addr.ToStringAddrPort());

            m_walletman.ForAnyCJClientMan([&dsq](const std::unique_ptr<CCoinJoinClientManager>& clientman) {
                return clientman->MarkAlreadyJoinedQueueAsTried(dsq);
            });

            WITH_LOCK(cs_vecqueue, vecCoinJoinQueue.push_back(dsq));
        }
    } // cs_ProcessDSQueue
    peerman.RelayDSQ(dsq);
    return {};
}

void CCoinJoinClientManager::ProcessMessage(CNode& peer, CChainState& active_chainstate, CConnman& connman, const CTxMemPool& mempool, std::string_view msg_type, CDataStream& vRecv)
{
    if (m_is_masternode) return;
    if (!CCoinJoinClientOptions::IsEnabled()) return;
    if (!m_mn_sync.IsBlockchainSynced()) return;

    if (!CheckDiskSpace(gArgs.GetDataDirNet())) {
        ResetPool();
        StopMixing();
        WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::ProcessMessage -- Not enough disk space, disabling CoinJoin.\n");
        return;
    }

    if (msg_type == NetMsgType::DSSTATUSUPDATE ||
               msg_type == NetMsgType::DSFINALTX ||
               msg_type == NetMsgType::DSCOMPLETE) {
        AssertLockNotHeld(cs_deqsessions);
        LOCK(cs_deqsessions);
        for (auto& session : deqSessions) {
            session.ProcessMessage(peer, active_chainstate, connman, mempool, msg_type, vRecv);
        }
    }
}

CCoinJoinClientSession::CCoinJoinClientSession(const std::shared_ptr<CWallet>& wallet, CoinJoinWalletManager& walletman,
                                               CCoinJoinClientManager& clientman, CDeterministicMNManager& dmnman,
                                               CMasternodeMetaMan& mn_metaman, const CMasternodeSync& mn_sync,
                                               const llmq::CInstantSendManager& isman,
                                               const std::unique_ptr<CCoinJoinClientQueueManager>& queueman,
                                               bool is_masternode) :
    m_wallet(wallet),
    m_walletman(walletman),
    m_clientman(clientman),
    m_dmnman(dmnman),
    m_mn_metaman(mn_metaman),
    m_mn_sync(mn_sync),
    m_isman{isman},
    m_queueman(queueman),
    m_is_masternode{is_masternode}
{}

void CCoinJoinClientSession::ProcessMessage(CNode& peer, CChainState& active_chainstate, CConnman& connman, const CTxMemPool& mempool, std::string_view msg_type, CDataStream& vRecv)
{
    if (m_is_masternode) return;
    if (!CCoinJoinClientOptions::IsEnabled()) return;
    if (!m_mn_sync.IsBlockchainSynced()) return;

    if (msg_type == NetMsgType::DSSTATUSUPDATE) {
        if (!mixingMasternode) return;
        if (mixingMasternode->pdmnState->addr != peer.addr) {
            return;
        }

        CCoinJoinStatusUpdate psssup;
        vRecv >> psssup;

        ProcessPoolStateUpdate(psssup);

    } else if (msg_type == NetMsgType::DSFINALTX) {
        if (!mixingMasternode) return;
        if (mixingMasternode->pdmnState->addr != peer.addr) {
            return;
        }

        int nMsgSessionID;
        vRecv >> nMsgSessionID;
        CTransaction txNew(deserialize, vRecv);

        if (nSessionID != nMsgSessionID) {
            WalletCJLogPrint(m_wallet, "DSFINALTX -- message doesn't match current CoinJoin session: nSessionID: %d  nMsgSessionID: %d\n", nSessionID.load(), nMsgSessionID);
            return;
        }

        WalletCJLogPrint(m_wallet, "DSFINALTX -- txNew %s", txNew.ToString()); /* Continued */

        // check to see if input is spent already? (and probably not confirmed)
        SignFinalTransaction(peer, active_chainstate, connman, mempool, txNew);

    } else if (msg_type == NetMsgType::DSCOMPLETE) {
        if (!mixingMasternode) return;
        if (mixingMasternode->pdmnState->addr != peer.addr) {
            WalletCJLogPrint(m_wallet, "DSCOMPLETE -- message doesn't match current Masternode: infoMixingMasternode=%s  addr=%s\n",
                             mixingMasternode->pdmnState->addr.ToStringAddrPort(), peer.addr.ToStringAddrPort());
            return;
        }

        int nMsgSessionID;
        PoolMessage nMsgMessageID;
        vRecv >> nMsgSessionID >> nMsgMessageID;

        if (nMsgMessageID < MSG_POOL_MIN || nMsgMessageID > MSG_POOL_MAX) {
            WalletCJLogPrint(m_wallet, "DSCOMPLETE -- nMsgMessageID is out of bounds: %d\n", nMsgMessageID);
            return;
        }

        if (nSessionID != nMsgSessionID) {
            WalletCJLogPrint(m_wallet, "DSCOMPLETE -- message doesn't match current CoinJoin session: nSessionID: %d  nMsgSessionID: %d\n", nSessionID.load(), nMsgSessionID);
            return;
        }

        WalletCJLogPrint(m_wallet, "DSCOMPLETE -- nMsgSessionID %d  nMsgMessageID %d (%s)\n", nMsgSessionID, nMsgMessageID, CoinJoin::GetMessageByID(nMsgMessageID).translated);

        CompletedTransaction(nMsgMessageID);
    }
}

using interfaces::CoinJoin::Activity;

bool CCoinJoinClientManager::StartMixing() {
    if (IsMixing()) return false;
    // Before mixing is on, so that nobody reads what an earlier start left
    m_wallet->m_no_mix_since = GetTime();
    m_attempt_end = Activity::SEARCHING;
    m_wallet->m_mixing_activity = Activity::NONE;
    return m_wallet->StartMixing();
}

void CCoinJoinClientManager::StopMixing() {
    m_wallet->StopMixing();
}

bool CCoinJoinClientManager::IsMixing() const
{
    return m_wallet->IsMixing();
}

void CCoinJoinClientManager::UpdateActivity()
{
    {
        TRY_LOCK(m_wallet->cs_wallet, wallet_lock);
        if (wallet_lock) m_seen_locked = m_wallet->IsLocked(/*fForMixing=*/true);
    }
    Activity activity{m_attempt_end};
    std::optional<COutPoint> helps_with;
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (const auto& session : deqSessions) {
        const int state{session.GetState()};
        if (state == POOL_STATE_IDLE) continue;
        if (session.HelpsOthers()) {
            if (state != POOL_STATE_ERROR) helps_with = session.HeldHelpCoin(m_seen_help);
            continue;
        }
        if (state == POOL_STATE_ACCEPTING_ENTRIES || state == POOL_STATE_SIGNING) {
            activity = Activity::MIXING;
            break;
        }
        if (session.WaitsForOthers()) {
            activity = Activity::WAITING;
        } else if (activity != Activity::WAITING) {
            activity = Activity::SEARCHING;
        }
    }
    m_seen_help = helps_with;
    // What the wallet's own coins do comes first: that it helps is said where there is nothing to say about them.
    if (helps_with && (activity == Activity::TARGET_REACHED || activity == Activity::NO_FUNDS)) activity = Activity::HELPING;
    m_wallet->m_mixing_activity = m_seen_locked ? Activity::LOCKED : activity;
}

void CCoinJoinClientSession::ResetPool()
{
    txMyCollateral = CMutableTransaction();
    UnlockCoins();
    WITH_LOCK(m_wallet->cs_wallet, keyHolderStorage.ReturnAll());
    WITH_LOCK(cs_coinjoin, SetNull());
}

void CCoinJoinClientManager::ResetPool()
{
    nCachedLastSuccessBlock = 0;
    vecMasternodesUsed.clear();
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (auto& session : deqSessions) {
        session.ResetPool();
    }
    deqSessions.clear();
}

void CCoinJoinClientSession::SetNull()
{
    AssertLockHeld(cs_coinjoin);
    // Client side
    mixingMasternode = nullptr;
    pendingDsaRequest = CPendingDsaRequest();
    m_session_budget = 0;
    if (m_helps_others) m_clientman.HelpEnds();
    m_helps_others = m_began_as_help = false;
    m_help_coin.reset();
    m_help_held = false;

    CCoinJoinBaseSession::SetNull();
}

//
// Unlock coins after mixing fails or succeeds
//
void CCoinJoinClientSession::UnlockCoins()
{
    // Also when CoinJoin was turned off in the meantime: no other session would release them.
    while (true) {
        TRY_LOCK(m_wallet->cs_wallet, lockWallet);
        if (!lockWallet) {
            UninterruptibleSleep(std::chrono::milliseconds{50});
            continue;
        }
        for (const auto& [outpoint, id] : m_locked_coins)
            m_wallet->UnlockCoinForMixing(outpoint, id);
        m_help_held = false;
        break;
    }

    m_locked_coins.clear();
}

bool CCoinJoinClientSession::LockCoin(const COutPoint& outpoint)
{
    AssertLockHeld(m_wallet->cs_wallet);
    const auto id{m_wallet->LockCoinForMixing(outpoint)};
    if (id) m_locked_coins.emplace_back(outpoint, *id);
    return id.has_value();
}

bool CCoinJoinClientSession::HoldsCoin(const COutPoint& outpoint) const
{
    AssertLockHeld(m_wallet->cs_wallet);
    return std::any_of(m_locked_coins.begin(), m_locked_coins.end(), [&](const auto& locked) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
        return locked.first == outpoint && m_wallet->IsLockedForMixing(locked.first, locked.second);
    });
}

bool CCoinJoinClientSession::CanPutIn(const COutPoint& outpoint) const
{
    AssertLockHeld(m_wallet->cs_wallet);
    if (!HoldsCoin(outpoint) || m_wallet->IsPromised(outpoint) || m_wallet->IsSpent(outpoint.hash, outpoint.n) ||
        m_wallet->GetWalletTx(outpoint.hash) == nullptr) return false;
    std::map<COutPoint, bool> usable{{outpoint, false}};
    m_wallet->chain().findMixingInputs(usable);
    return usable.at(outpoint);
}

std::optional<COutPoint> CCoinJoinClientSession::HeldHelpCoin(const std::optional<COutPoint>& seen) const
{
    const auto coin{WITH_LOCK(cs_coinjoin, return m_help_coin)};
    if (!coin || !m_help_held) return std::nullopt;
    TRY_LOCK(m_wallet->cs_wallet, wallet_lock);
    if (wallet_lock ? HoldsCoin(coin->prevout) : seen == coin->prevout) return coin->prevout;
    return std::nullopt;
}

bool CCoinJoinClientSession::HoldsCollateral() const
{
    AssertLockHeld(m_wallet->cs_wallet);
    return std::all_of(txMyCollateral.vin.begin(), txMyCollateral.vin.end(), [&](const CTxIn& txin) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
        return !m_wallet->IsSpent(txin.prevout.hash, txin.prevout.n) && HoldsCoin(txin.prevout);
    });
}

bilingual_str CCoinJoinClientSession::GetStatus(bool fWaitForBlock) const
{
    static int nStatusMessageProgress = 0;
    nStatusMessageProgress += 10;
    std::string strSuffix;

    if (fWaitForBlock || !m_mn_sync.IsBlockchainSynced()) {
        return strAutoDenomResult;
    }

    switch (nState) {
    case POOL_STATE_IDLE:
        return strprintf(_("%s is idle."), gCoinJoinName);
    case POOL_STATE_QUEUE:
        if (nStatusMessageProgress % 70 <= 30)
            strSuffix = ".";
        else if (nStatusMessageProgress % 70 <= 50)
            strSuffix = "..";
        else
            strSuffix = "...";
        return strprintf(_("Submitted to masternode, waiting in queue %s"), strSuffix);
    case POOL_STATE_ACCEPTING_ENTRIES:
        return strAutoDenomResult;
    case POOL_STATE_SIGNING:
        if (nStatusMessageProgress % 70 <= 40)
            return _("Found enough users, signing…");
        else if (nStatusMessageProgress % 70 <= 50)
            strSuffix = ".";
        else if (nStatusMessageProgress % 70 <= 60)
            strSuffix = "..";
        else
            strSuffix = "...";
        return strprintf(_("Found enough users, signing ( waiting %s )"), strSuffix);
    case POOL_STATE_ERROR:
        return strprintf(_("%s request incomplete:"), gCoinJoinName) + strLastMessage + Untranslated(" ") + _("Will retry…");
    default:
        return strprintf(_("Unknown state: id = %u"), nState);
    }
}

bilingual_str CCoinJoinClientManager::GetStatuses()
{
    bilingual_str strStatus;
    bool fWaitForBlock = WaitForAnotherBlock();

    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (const auto& session : deqSessions) {
        strStatus = strStatus + session.GetStatus(fWaitForBlock) + Untranslated("; ");
    }
    return strStatus;
}

std::string CCoinJoinClientManager::GetSessionDenoms()
{
    std::string strSessionDenoms;

    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (const auto& session : deqSessions) {
        strSessionDenoms += CoinJoin::DenominationToString(session.nSessionDenom);
        strSessionDenoms += "; ";
    }
    return strSessionDenoms.empty() ? "N/A" : strSessionDenoms;
}

bool CCoinJoinClientSession::GetMixingMasternodeInfo(CDeterministicMNCPtr& ret) const
{
    ret = mixingMasternode;
    return ret != nullptr;
}

bool CCoinJoinClientManager::GetMixingMasternodesInfo(std::vector<CDeterministicMNCPtr>& vecDmnsRet) const
{
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (const auto& session : deqSessions) {
        CDeterministicMNCPtr dmn;
        if (session.GetMixingMasternodeInfo(dmn)) {
            vecDmnsRet.push_back(dmn);
        }
    }
    return !vecDmnsRet.empty();
}

//
// Check session timeouts
//
bool CCoinJoinClientSession::CheckTimeout()
{
    if (m_is_masternode) return false;

    if (nState == POOL_STATE_IDLE) return false;

    if (nState == POOL_STATE_ERROR) {
        if (GetTime() - nTimeLastSuccessfulStep >= 10) {
            // reset after being in POOL_STATE_ERROR for 10 or more seconds
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- resetting session %d\n", __func__, nSessionID.load());
            WITH_LOCK(cs_coinjoin, SetNull());
        }
        return false;
    }

    int nLagTime = 10; // give the server a few extra seconds before resetting.
    int nTimeout = (nState == POOL_STATE_SIGNING) ? COINJOIN_SIGNING_TIMEOUT : COINJOIN_QUEUE_TIMEOUT;
    bool fTimeout = GetTime() - nTimeLastSuccessfulStep >= nTimeout + nLagTime;

    if (!fTimeout) return false;

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- %s %d timed out (%ds)\n", __func__,
        (nState == POOL_STATE_SIGNING) ? "Signing at session" : "Session", nSessionID.load(), nTimeout);

    SetState(POOL_STATE_ERROR);
    UnlockCoins();
    WITH_LOCK(m_wallet->cs_wallet, keyHolderStorage.ReturnAll());
    nTimeLastSuccessfulStep = GetTime();
    strLastMessage = CoinJoin::GetMessageByID(ERR_SESSION);

    return true;
}

//
// Check all queues and sessions for timeouts
//
void CCoinJoinClientManager::CheckTimeout(bool help)
{
    AssertLockNotHeld(cs_deqsessions);
    if (m_is_masternode) return;

    // A session that helps others holds a mixed coin, which the user may want to spend: its time goes on whatever else has stopped.
    if (help ? !IsHelping() : (!CCoinJoinClientOptions::IsEnabled() || !IsMixing())) return;

    LOCK(cs_deqsessions);
    for (auto& session : deqSessions) {
        if (session.HelpsOthers() != help) continue;
        if (help && !HelpGoesOn() && session.DropRequest()) continue; // also if CoinJoin is on again when the masternode is connected
        if (session.CheckTimeout()) {
            strAutoDenomResult = _("Session timed out.");
        }
    }
}

//
// Execute a mixing denomination via a Masternode.
// This is only ran from clients
//
bool CCoinJoinClientSession::SendDenominate(const std::vector<std::pair<CTxDSIn, CTxOut> >& vecPSInOutPairsIn, CConnman& connman)
{
    if (m_is_masternode) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SendDenominate -- CoinJoin from a Masternode is not supported currently.\n");
        return false;
    }

    if (CTransaction(txMyCollateral).IsNull()) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClient:SendDenominate -- CoinJoin collateral not set\n");
        return false;
    }

    // we should already be connected to a Masternode
    if (!nSessionID) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SendDenominate -- No Masternode has been selected yet.\n");
        UnlockCoins();
        keyHolderStorage.ReturnAll();
        WITH_LOCK(cs_coinjoin, SetNull());
        return false;
    }

    if (!CheckDiskSpace(gArgs.GetDataDirNet())) {
        UnlockCoins();
        keyHolderStorage.ReturnAll();
        WITH_LOCK(cs_coinjoin, SetNull());
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SendDenominate -- Not enough disk space.\n");
        return false;
    }

    SetState(POOL_STATE_ACCEPTING_ENTRIES);
    strLastMessage = Untranslated("");

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SendDenominate -- Added transaction to pool.\n");

    CMutableTransaction tx; // for debug purposes only
    std::vector<CTxDSIn> vecTxDSInTmp;
    std::vector<CTxOut> vecTxOutTmp;

    for (const auto& [txDsIn, txOut] : vecPSInOutPairsIn) {
        vecTxDSInTmp.emplace_back(txDsIn);
        vecTxOutTmp.emplace_back(txOut);
        tx.vin.emplace_back(txDsIn);
        tx.vout.emplace_back(txOut);
    }

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SendDenominate -- Submitting partial tx %s", tx.ToString()); /* Continued */

    // store our entry for later use
    LOCK(cs_coinjoin);
    vecEntries.emplace_back(vecTxDSInTmp, vecTxOutTmp, CTransaction(txMyCollateral));
    RelayIn(vecEntries.back(), connman);
    nTimeLastSuccessfulStep = GetTime();

    return true;
}

// Process incoming messages from Masternode updating the progress of mixing
void CCoinJoinClientSession::ProcessPoolStateUpdate(CCoinJoinStatusUpdate psssup)
{
    if (m_is_masternode) return;

    // do not update state when mixing client state is one of these
    if (nState == POOL_STATE_IDLE || nState == POOL_STATE_ERROR) return;

    if (psssup.nState < POOL_STATE_MIN || psssup.nState > POOL_STATE_MAX) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- psssup.nState is out of bounds: %d\n", __func__, psssup.nState);
        return;
    }

    if (psssup.nMessageID < MSG_POOL_MIN || psssup.nMessageID > MSG_POOL_MAX) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- psssup.nMessageID is out of bounds: %d\n", __func__, psssup.nMessageID);
        return;
    }

    bilingual_str strMessageTmp = CoinJoin::GetMessageByID(psssup.nMessageID);
    strAutoDenomResult = _("Masternode:") + Untranslated(" ") + strMessageTmp;

    switch (psssup.nStatusUpdate) {
        case STATUS_REJECTED: {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- rejected by Masternode: %s\n", __func__, strMessageTmp.translated);
            SetState(POOL_STATE_ERROR);
            UnlockCoins();
            WITH_LOCK(m_wallet->cs_wallet, keyHolderStorage.ReturnAll());
            nTimeLastSuccessfulStep = GetTime();
            strLastMessage = strMessageTmp;
            break;
        }
        case STATUS_ACCEPTED: {
            if (nState == psssup.nState && psssup.nState == POOL_STATE_QUEUE && nSessionID == 0 && psssup.nSessionID != 0) {
                // new session id should be set only in POOL_STATE_QUEUE state
                nSessionID = psssup.nSessionID;
                nTimeLastSuccessfulStep = GetTime();
                strMessageTmp = strMessageTmp + strprintf(Untranslated(" Set nSessionID to %d."), nSessionID);
            }
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- accepted by Masternode: %s\n", __func__, strMessageTmp.translated);
            break;
        }
        default: {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- psssup.nStatusUpdate is out of bounds: %d\n", __func__, psssup.nStatusUpdate);
            break;
        }
    }
}

//
// After we receive the finalized transaction from the Masternode, we must
// check it to make sure it's what we want, then sign it if we agree.
// If we refuse to sign, it's possible we'll be charged collateral
//
bool CCoinJoinClientSession::SignFinalTransaction(CNode& peer, CChainState& active_chainstate, CConnman& connman, const CTxMemPool& mempool, const CTransaction& finalTransactionNew)
{
    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    if (m_is_masternode) return false;
    if (!mixingMasternode) return false;

    LOCK(m_wallet->cs_wallet);
    LOCK(cs_coinjoin);

    finalMutableTransaction = CMutableTransaction{finalTransactionNew};
    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- finalMutableTransaction=%s", __func__, finalMutableTransaction.ToString()); /* Continued */

    // STEP 1: check final transaction general rules

    // Make sure it's BIP69 compliant
    sort(finalMutableTransaction.vin.begin(), finalMutableTransaction.vin.end(), CompareInputBIP69());
    sort(finalMutableTransaction.vout.begin(), finalMutableTransaction.vout.end(), CompareOutputBIP69());

    if (finalMutableTransaction.GetHash() != finalTransactionNew.GetHash()) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- ERROR! Masternode %s is not BIP69 compliant!\n", __func__, mixingMasternode->proTxHash.ToString());
        UnlockCoins();
        keyHolderStorage.ReturnAll();
        SetNull();
        return false;
    }

    // Make sure all inputs/outputs are valid
    PoolMessage nMessageID{MSG_NOERR};
    if (!IsValidInOuts(active_chainstate, m_isman, mempool, finalMutableTransaction.vin, finalMutableTransaction.vout,
                       nMessageID, nullptr)) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- ERROR! IsValidInOuts() failed: %s\n", __func__, CoinJoin::GetMessageByID(nMessageID).translated);
        UnlockCoins();
        keyHolderStorage.ReturnAll();
        SetNull();
        return false;
    }

    // STEP 2: make sure our own inputs/outputs are present, otherwise refuse to sign

    std::map<COutPoint, Coin> coins;

    for (const auto &entry: vecEntries) {
        // Check that the final transaction has all our outputs
        for (const auto &txout: entry.vecTxOut) {
            bool fFound = ranges::any_of(finalMutableTransaction.vout, [&txout](const auto& txoutFinal){
                return txoutFinal == txout;
            });
            if (!fFound) {
                // Something went wrong and we'll refuse to sign. It's possible we'll be charged collateral. But that's
                // better than signing if the transaction doesn't look like what we wanted.
                WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- an output is missing, refusing to sign! txout=%s\n", __func__, txout.ToString());
                UnlockCoins();
                keyHolderStorage.ReturnAll();
                SetNull();
                return false;
            }
        }

        for (const auto& txdsin : entry.vecTxDSIn) {
            /* Sign my transaction and all outputs */
            int nMyInputIndex = -1;
            CScript prevPubKey = CScript();

            for (const auto i : irange::range(finalMutableTransaction.vin.size())) {
                // cppcheck-suppress useStlAlgorithm
                if (finalMutableTransaction.vin[i] == txdsin) {
                    nMyInputIndex = i;
                    prevPubKey = txdsin.prevPubKey;
                    break;
                }
            }

            if (nMyInputIndex == -1) {
                // Can't find one of my own inputs, refuse to sign. It's possible we'll be charged collateral. But that's
                // better than signing if the transaction doesn't look like what we wanted.
                WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- missing input! txdsin=%s\n", __func__, txdsin.ToString());
                UnlockCoins();
                keyHolderStorage.ReturnAll();
                SetNull();
                return false;
            }

            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- found my input %i\n", __func__, nMyInputIndex);
            // add a pair with an empty value
            coins[finalMutableTransaction.vin.at(nMyInputIndex).prevout];
        }
    }

    // fill values for found outpoints
    m_wallet->chain().findCoins(coins);
    std::map<int, bilingual_str> signing_errors;
    m_wallet->SignTransaction(finalMutableTransaction, coins, SIGHASH_ALL | SIGHASH_ANYONECANPAY, signing_errors);

    for (const auto& [input_index, error_string] : signing_errors) {
        // NOTE: this is a partial signing so it's expected for SignTransaction to return
        // "Input not found or already spent" errors for inputs that aren't ours
        if (error_string.original != "Input not found or already spent") {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- signing input %d failed: %s!\n", __func__, input_index, error_string.original);
            UnlockCoins();
            keyHolderStorage.ReturnAll();
            SetNull();
            return false;
        }
    }

    std::vector<CTxIn> signed_inputs;
    for (const auto& txin : finalMutableTransaction.vin) {
        if (coins.find(txin.prevout) != coins.end()) {
            signed_inputs.push_back(txin);
        }
    }

    if (signed_inputs.empty()) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- can't sign anything!\n", __func__);
        UnlockCoins();
        keyHolderStorage.ReturnAll();
        SetNull();
        return false;
    }

    // push all of our signatures to the Masternode
    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- pushing signed inputs to the masternode, finalMutableTransaction=%s", __func__, finalMutableTransaction.ToString()); /* Continued */
    CNetMsgMaker msgMaker(peer.GetCommonVersion());
    connman.PushMessage(&peer, msgMaker.Make(NetMsgType::DSSIGNFINALTX, signed_inputs));
    SetState(POOL_STATE_SIGNING);
    nTimeLastSuccessfulStep = GetTime();

    return true;
}

// mixing transaction was completed (failed or successful)
void CCoinJoinClientSession::CompletedTransaction(PoolMessage nMessageID)
{
    if (m_is_masternode) return;

    if (nMessageID == MSG_SUCCESS) {
        if (!HelpsOthers()) { // a help counts as no mix of the wallet's own coins
            m_clientman.UpdatedSuccessBlock();
            m_wallet->m_no_mix_since = GetTime();
        }
        HandOverSpentInputs();
        keyHolderStorage.KeepAll();
        WalletCJLogPrint(m_wallet, "CompletedTransaction -- success\n");
    } else {
        WITH_LOCK(m_wallet->cs_wallet, keyHolderStorage.ReturnAll());
        WalletCJLogPrint(m_wallet, "CompletedTransaction -- error\n");
    }
    UnlockCoins();
    WITH_LOCK(cs_coinjoin, SetNull());
    strLastMessage = CoinJoin::GetMessageByID(nMessageID);
}

// The masternode sends the success itself, and only announces the transaction: the message can come first. With the
// inputs unlocked by then, another session of the wallet that gets ready in between could pick and sign them once more.
// Only a session that has signed has a final transaction; without the signatures nothing can spend its inputs.
void CCoinJoinClientSession::HandOverSpentInputs()
{
    std::vector<std::pair<COutPoint, uint64_t>> inputs;
    {
        LOCK(cs_coinjoin);
        const auto end_of_others{std::stable_partition(m_locked_coins.begin(), m_locked_coins.end(), [&](const auto& locked) EXCLUSIVE_LOCKS_REQUIRED(cs_coinjoin) {
            return !ranges::any_of(finalMutableTransaction.vin, [&](const auto& txin) { return txin.prevout == locked.first; });
        })};
        inputs.assign(end_of_others, m_locked_coins.end());
        m_locked_coins.erase(end_of_others, m_locked_coins.end());
    }
    m_clientman.HoldSpentInputs(inputs);
}

void CCoinJoinClientManager::HoldSpentInputs(const std::vector<std::pair<COutPoint, uint64_t>>& inputs)
{
    const int64_t check_at{GetTime() + COINJOIN_SPENT_INPUTS_TIMEOUT};
    LOCK(m_spent_inputs_mutex);
    for (const auto& [outpoint, lock_id] : inputs) m_spent_inputs.push_back({outpoint, lock_id, check_at});
}

void CCoinJoinClientManager::ReleaseUnspentInputs()
{
    const int64_t now{GetTime()};
    std::vector<SpentInput> due;
    {
        LOCK(m_spent_inputs_mutex);
        const auto end_of_waiting{std::stable_partition(m_spent_inputs.begin(), m_spent_inputs.end(),
                                                        [now](const auto& input) { return now < input.check_at; })};
        due.assign(end_of_waiting, m_spent_inputs.end());
        m_spent_inputs.erase(end_of_waiting, m_spent_inputs.end());
    }
    if (due.empty()) return;

    // Whether the node takes each as a mixing input now: it knows of a spend that the wallet has not seen yet. While the node
    // is behind, the spend can be in a later block.
    std::map<COutPoint, bool> usable;
    for (const auto& input : due) usable.emplace(input.outpoint, false);
    if (m_mn_sync.IsBlockchainSynced()) m_wallet->chain().findMixingInputs(usable);

    std::vector<SpentInput> still_locked;
    {
        LOCK(m_wallet->cs_wallet);
        for (const auto& input : due) {
            // The usual case: the wallet has seen the spend, which ended the lock. Or somebody else unlocked or locked the coin.
            if (!m_wallet->IsLockedForMixing(input.outpoint, input.lock_id)) continue;
            // A spend by a transaction that the wallet had before, an abandoned one that came back, does not end the lock.
            if (usable.at(input.outpoint) || m_wallet->IsSpent(input.outpoint.hash, input.outpoint.n)) {
                WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::%s -- unlocking %s\n", __func__, input.outpoint.ToStringShort());
                m_wallet->UnlockCoinForMixing(input.outpoint, input.lock_id);
            } else {
                still_locked.push_back({input.outpoint, input.lock_id, now + COINJOIN_SPENT_INPUTS_TIMEOUT});
            }
        }
    }
    LOCK(m_spent_inputs_mutex);
    m_spent_inputs.insert(m_spent_inputs.end(), still_locked.begin(), still_locked.end());
}

bool CCoinJoinClientManager::MayHelp()
{
    if (!m_alone) return false; // the wallets of a node share the queues, and another one may need them for its own coins
    const auto now{GetTime<std::chrono::seconds>()};
    LOCK(m_help_mutex);
    while (!m_helped_at.empty() && now - m_helped_at.front() >= std::chrono::hours{24}) m_helped_at.pop_front();
    return !m_helping && m_helped_at.size() < MAX_HELPS_PER_DAY && m_own_session_at && now - *m_own_session_at < HELP_AFTER_OWN;
}

bool CCoinJoinClientManager::HelpGoesOn() const
{
    return CCoinJoinClientOptions::IsEnabled() && IsMixing() && m_wallet->MixingStops() == m_stops_at_help && !m_company_since_help && m_alone;
}

void CCoinJoinClientManager::HelpBegins(uint64_t stops)
{
    m_stops_at_help = stops;
    m_company_since_help = false;
    if (!m_alone) m_company_since_help = true; // one that was loaded just now
    LOCK(m_help_mutex);
    m_helping = true;
    m_helped_at.push_back(GetTime<std::chrono::seconds>());
}

void CCoinJoinClientManager::HelpEnds() { WITH_LOCK(m_help_mutex, m_helping = false); }
void CCoinJoinClientManager::OwnSessionBegins() { WITH_LOCK(m_help_mutex, m_own_session_at = GetTime<std::chrono::seconds>()); }

void CCoinJoinClientManager::UpdatedSuccessBlock()
{
    if (m_is_masternode) return;
    nCachedLastSuccessBlock = nCachedBlockHeight;
}

bool CCoinJoinClientManager::WaitForAnotherBlock() const
{
    if (!m_mn_sync.IsBlockchainSynced()) return true;

    if (CCoinJoinClientOptions::IsMultiSessionEnabled()) return false;

    return nCachedBlockHeight - nCachedLastSuccessBlock < nMinBlocksToWait;
}

bool CCoinJoinClientManager::HasSavedKeysFor(int outputs) const
{
    return !m_saved_keys_only || !m_wallet->IsLegacy() || m_wallet->nKeysLeftSinceAutoBackup - outputs >= COINJOIN_KEYS_THRESHOLD_WARNING;
}

bool CCoinJoinClientManager::CheckAutomaticBackup()
{
    if (!CCoinJoinClientOptions::IsEnabled() || !IsMixing()) return false;

    // We don't need auto-backups for descriptor wallets
    if (!m_wallet->IsLegacy()) return true;

    switch (nWalletBackups) {
    case 0:
        strAutoDenomResult = _("Automatic backups disabled") + Untranslated(", ") + _("no mixing available.");
        WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- %s\n", strAutoDenomResult.original);
        StopMixing();
        m_wallet->nKeysLeftSinceAutoBackup = 0; // no backup, no "keys since last backup"
        return false;
    case -1:
        // Automatic backup failed, nothing else we can do until user fixes the issue manually.
        // There is no way to bring user attention in daemon mode, so we just update status and
        // keep spamming if debug is on.
        strAutoDenomResult = _("ERROR! Failed to create automatic backup") + Untranslated(", ") + _("see debug.log for details.");
        WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- %s\n", strAutoDenomResult.original);
        return false;
    case -2:
        // We were able to create automatic backup but keypool was not replenished because wallet is locked.
        // There is no way to bring user attention in daemon mode, so we just update status and
        // keep spamming if debug is on.
        strAutoDenomResult = _("WARNING! Failed to replenish keypool, please unlock your wallet to do so.") + Untranslated(", ") + _("see debug.log for details.");
        WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- %s\n", strAutoDenomResult.original);
        return false;
    }

    if (m_wallet->nKeysLeftSinceAutoBackup < COINJOIN_KEYS_THRESHOLD_STOP) {
        // We should never get here via mixing itself but probably something else is still actively using keypool
        strAutoDenomResult = strprintf(_("Very low number of keys left: %d") + Untranslated(", ") +
                                           _("no mixing available."),
                                       m_wallet->nKeysLeftSinceAutoBackup.load());
        WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- %s\n", strAutoDenomResult.original);
        // It's getting really dangerous, stop mixing
        StopMixing();
        return false;
    } else if (m_wallet->nKeysLeftSinceAutoBackup < COINJOIN_KEYS_THRESHOLD_WARNING) {
        // Low number of keys left, but it's still more or less safe to continue
        strAutoDenomResult = strprintf(_("Very low number of keys left: %d"), m_wallet->nKeysLeftSinceAutoBackup.load());
        WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- %s\n", strAutoDenomResult.original);

        if (fCreateAutoBackups) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- Trying to create new backup.\n");
            bilingual_str errorString;
            std::vector<bilingual_str> warnings;

            bool made{false};
            bool in_use{false};
            if (!m_wallet->AutoBackupWallet("", errorString, warnings, &made, &in_use)) {
                // A rescan, for example, uses the database. This attempt ends, and the next one tries again.
                if (in_use) return false;
                if (!warnings.empty()) {
                    // There were some issues saving backup but yet more or less safe to continue
                    WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- WARNING! Something went wrong on automatic backup: %s\n", Join(warnings, Untranslated("\n")).translated);
                }
                if (!errorString.original.empty()) {
                    // Things are really broken
                    strAutoDenomResult = _("ERROR! Failed to create automatic backup") + Untranslated(": ") + errorString;
                    WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- %s\n", strAutoDenomResult.original);
                    return false;
                }
                if (!made) {
                    // This attempt must not use keys that are in no backup, whatever nWalletBackups says by now.
                    strAutoDenomResult = _("ERROR! Failed to create automatic backup") + Untranslated(", ") + _("see debug.log for details.");
                    WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- %s\n", strAutoDenomResult.original);
                    return false;
                }
            }
        } else {
            // Wait for something else (e.g. GUI action) to create automatic backup for us
            return false;
        }
    } else if (m_wallet->nKeysLeftSinceAutoBackup < COINJOIN_KEYS_THRESHOLD_EARLY && gArgs.GetArg("-keypool", DEFAULT_KEYPOOL_SIZE) >= COINJOIN_KEYS_THRESHOLD_EARLY &&
               WITH_LOCK(m_wallet->cs_wallet, return m_wallet->KeypoolCountExternalKeys()) >= COINJOIN_KEYS_THRESHOLD_EARLY) {
        // One more transaction that makes denominations could take all the keys that are left, and mixing would stop for good. A new backup has
        // enough of them, and so will the later ones, unless the key pool is set to be smaller. This makes it with the GUI, too, which asks the
        // user when few are left. While the database is in use, by a rescan for example, mixing goes on, but for such transactions.
        m_saved_keys_only = true;
        bilingual_str error;
        std::vector<bilingual_str> warnings;
        bool in_use{false};
        m_wallet->AutoBackupWallet("", error, warnings, /*made=*/nullptr, &in_use, /*early=*/true);
        if (!warnings.empty() || !error.empty()) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- WARNING! Something went wrong on automatic backup: %s %s\n", Join(warnings, Untranslated("\n")).original, error.original);
        }
        // It failed, or the user has stopped mixing meanwhile.
        if (nWalletBackups <= 0 || !IsMixing()) return false;
    }

    WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::CheckAutomaticBackup -- Keys left since latest backup: %d\n",
                     m_wallet->nKeysLeftSinceAutoBackup.load());

    return true;
}

//
// Passively run mixing in the background to mix funds based on the given configuration.
//
bool CCoinJoinClientSession::DoAutomaticDenominating(ChainstateManager& chainman, CConnman& connman,
                                                     const CTxMemPool& mempool, bool fDryRun)
{
    if (m_is_masternode) return false; // no client-side mixing on masternodes
    if (nState != POOL_STATE_IDLE) return false;

    if (!m_mn_sync.IsBlockchainSynced()) {
        strAutoDenomResult = _("Can't mix while sync in progress.");
        return false;
    }

    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    // From U the attempt may be the DFCN-scale attempt (CJ4-B2b3): the height is read once per attempt, with H set only.
    const Consensus::Params& consensus{Params().GetConsensus()};
    bool fDfcnOpen{false};
    if (consensus.nV231ActivationHeight != std::numeric_limits<int>::max()) {
        LOCK(::cs_main);
        const CBlockIndex* tip{chainman.ActiveChain().Tip()};
        fDfcnOpen = tip != nullptr && CoinJoin::DfcnScaleMixingOpenAt(consensus.nV231ActivationHeight,
                                                                     consensus.nDfcnScaleMixingHeightOverride, tip->nHeight);
    }
    return DoAttempt(chainman, connman, mempool, fDryRun, fDfcnOpen, [] { return GetRandInt(2) == 0; });
}

std::optional<bool> CCoinJoinClientSession::ChooseAndPrepareAttempt(ChainstateManager& chainman,
                                                                    const CTxMemPool& mempool, bool fDryRun,
                                                                    bool fDfcnOpen, const std::function<bool()>& toss,
                                                                    CAmount& nBalanceNeedsAnonymized,
                                                                    std::optional<std::array<CAmount, 3>>& dfcn_work, bool& nothing_to_mix)
{
    {
        LOCK(m_wallet->cs_wallet);

        if (!fDryRun && m_wallet->IsLocked(true)) {
            strAutoDenomResult = _("Wallet is locked.");
            return false;
        }

        if (GetEntriesCount() > 0) {
            strAutoDenomResult = _("Mixing in progress…");
            return false;
        }

        TRY_LOCK(cs_coinjoin, lockDS);
        if (!lockDS) {
            strAutoDenomResult = _("Lock is already in place.");
            return false;
        }

        if (m_dmnman.GetListAtChainTip().GetValidMNsCount() == 0 &&
            Params().NetworkIDString() != CBaseChainParams::REGTEST) {
            strAutoDenomResult = _("No Masternodes detected.");
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- %s\n", strAutoDenomResult.original);
            return false;
        }

        if (!fDryRun) m_clientman.SetAttemptEnd(Activity::SEARCHING);
        const auto bal = m_wallet->GetBalance();

        // Whether this attempt is the DFCN-scale attempt (CJ4-B2b3), asked where the old path stops or goes on: the work
        // is read from U only, and once.
        const auto dfcn_scale_attempt = [&](bool old_would_stop) {
            if (!fDfcnOpen) return false;
            const auto work{m_wallet->GetDfcnScaleMixingWork()};
            const bool has_work{std::any_of(work.begin(), work.end(), [](CAmount amount) { return amount > 0; })};
            if (!CoinJoin::ChooseDfcnScaleAttempt(fDfcnOpen, has_work, old_would_stop, toss)) return false;
            dfcn_work = work;
            // An earlier attempt's stop status ("Not enough funds to mix.") no longer holds; the DFCN-scale attempt
            // writes its own where v23.0.0's attempt does.
            strAutoDenomResult = bilingual_str{};
            return true;
        };

        // From U, coins of the large amounts make up most of a target that is large enough. They are made first; the five small
        // amounts have the rest of it, and all that follows about those goes by that rest, read once.
        const CWallet::MixingTarget mixing_target{m_wallet->GetMixingTarget()};
        const CAmount target{mixing_target.target};
        const bool large_coins{fDfcnOpen && target >= CoinJoin::LARGE_COINS_TARGET};
        const CAmount small_coins{bal.m_denominated_trusted + bal.m_denominated_untrusted_pending};
        CAmount small_target{large_coins ? CoinJoin::GetSmallTarget(target, small_coins) : target};
        if (large_coins && !fDryRun && CreateLargeCoins(mixing_target, small_target, small_coins)) return true;
        // An automatic target can have been larger when large coins were made: the small amounts have only what these leave of it.
        CAmount large_part{0};
        if (fDfcnOpen && mixing_target.automatic) {
            const CoinJoin::LargeCoins have{m_wallet->CountDfcnScaleCoins(mixing_target)};
            large_part = CoinJoin::GetLargePart(have);
            small_target = CoinJoin::GetAutomaticSmallTarget(target, small_coins, have);
        }

        // check if there is anything left to do
        CAmount nBalanceAnonymized = bal.m_anonymized;
        nBalanceNeedsAnonymized = small_target - nBalanceAnonymized;

        if (nBalanceNeedsAnonymized < 0) {
            if (dfcn_scale_attempt(/*old_would_stop=*/true)) {
                if (fDryRun) return true;
                return PrepareAttempt(chainman, mempool, bal.m_denominated_untrusted_pending, /*fOrdinaryCollateralOnly=*/true);
            }
            // The coins that were made for the target are mixed to the last one, although the mixed ones make up the target already: the small
            // ones left behind would be too few for others to find partners for theirs. Nothing is made for these, no small coin and no collateral.
            // The mixing ends here where there are more of them than the target and one of the largest, as after the user has set the target lower,
            // and where no new queue could be started with what is there now: a coin that is locked, or that a mix cannot take now, gives none.
            // It ends here, too, where another wallet is loaded, which may still need the queues and masternodes that they share, and with
            // descriptors, whose new addresses need not be such as a mix takes.
            std::set<CAmount> amounts;
            if (!m_clientman.IsAlone() || !m_wallet->IsLegacy() || !m_wallet->HasCollateralInputs() ||
                small_coins > small_target + CoinJoin::GetStandardDenominations().front() ||
                !m_wallet->SelectDenominatedAmounts(/*nValueMax=*/MAX_MONEY, amounts)) {
                WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- Nothing to do\n");
                // nothing to do, just keep it in idle mode
                if (!fDryRun) m_clientman.SetAttemptEnd(Activity::TARGET_REACHED);
                nothing_to_mix = true;
                return false;
            }
            nBalanceNeedsAnonymized = MAX_MONEY; // all of them, those too that become coins to mix while the queues are looked at
            if (fDryRun) return true;
            // Not beside a session at work: a coin is not locked before its entry is sent, so both would queue for the same one, each with a collateral.
            if (m_clientman.IsSessionAtWork()) {
                WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- another session is at work, waiting\n");
                return false;
            }
            return PrepareAttempt(chainman, mempool, bal.m_denominated_untrusted_pending, /*fOrdinaryCollateralOnly=*/true, /*past_target=*/true);
        }

        CAmount nValueMin = CoinJoin::GetSmallestDenomination();

        // if there are no confirmed DS collateral inputs yet
        if (!m_wallet->HasCollateralInputs()) {
            // should have some additional amount for them
            nValueMin += CoinJoin::GetMaxCollateralAmount();
        }

        // including denoms but applying some restrictions
        CAmount nBalanceAnonymizable = m_wallet->GetAnonymizableBalance();

        // mixable balance is way too small
        if (nBalanceAnonymizable < nValueMin) {
            if (dfcn_scale_attempt(/*old_would_stop=*/true)) {
                if (fDryRun) return true;
                return PrepareAttempt(chainman, mempool, bal.m_denominated_untrusted_pending, /*fOrdinaryCollateralOnly=*/true);
            }
            if (!fDryRun) m_clientman.SetAttemptEnd(nBalanceNeedsAnonymized == 0 ? Activity::TARGET_REACHED : Activity::NO_FUNDS);
            nothing_to_mix = true;
            strAutoDenomResult = _("Not enough funds to mix.");
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- %s\n", strAutoDenomResult.original);
            return false;
        }

        // excluding denoms
        CAmount nBalanceAnonimizableNonDenom = m_wallet->GetAnonymizableBalance(true);
        // denoms
        CAmount nBalanceDenominatedConf = bal.m_denominated_trusted;
        CAmount nBalanceDenominatedUnconf = bal.m_denominated_untrusted_pending;
        CAmount nBalanceDenominated = nBalanceDenominatedConf + nBalanceDenominatedUnconf;
        CAmount nBalanceToDenominate = small_target - nBalanceDenominated;

        // adjust nBalanceNeedsAnonymized to consume final denom
        if (nBalanceDenominated - nBalanceAnonymized > nBalanceNeedsAnonymized) {
            auto denoms = CoinJoin::GetStandardDenominations();
            CAmount nAdditionalDenom{0};
            for (const auto& denom : denoms) {
                if (nBalanceNeedsAnonymized < denom) {
                    nAdditionalDenom = denom;
                } else {
                    break;
                }
            }
            nBalanceNeedsAnonymized += nAdditionalDenom;
        }

        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- current stats:\n"
            "    nValueMin: %s\n"
            "    nBalanceAnonymizable: %s\n"
            "    nBalanceAnonymized: %s\n"
            "    nBalanceNeedsAnonymized: %s\n"
            "    nBalanceAnonimizableNonDenom: %s\n"
            "    nBalanceDenominatedConf: %s\n"
            "    nBalanceDenominatedUnconf: %s\n"
            "    nBalanceDenominated: %s\n"
            "    nBalanceToDenominate: %s\n",
            FormatMoney(nValueMin),
            FormatMoney(nBalanceAnonymizable),
            FormatMoney(nBalanceAnonymized),
            FormatMoney(nBalanceNeedsAnonymized),
            FormatMoney(nBalanceAnonimizableNonDenom),
            FormatMoney(nBalanceDenominatedConf),
            FormatMoney(nBalanceDenominatedUnconf),
            FormatMoney(nBalanceDenominated),
            FormatMoney(nBalanceToDenominate)
            );

        if (fDryRun) return true;

        // From U, with DFCN-scale work, a coin toss makes the attempt the DFCN-scale one (CJ4-B2b3).
        if (dfcn_scale_attempt(/*old_would_stop=*/false)) {
            return PrepareAttempt(chainman, mempool, nBalanceDenominatedUnconf, /*fOrdinaryCollateralOnly=*/true);
        }

        // Check if we have should create more denominated inputs i.e.
        // there are funds to denominate and denominated balance does not exceed
        // max amount to mix yet.
        if (nBalanceAnonimizableNonDenom >= nValueMin + CoinJoin::GetCollateralAmount() && nBalanceToDenominate > 0) {
            CreateDenominated(nBalanceToDenominate, /*fSpareStakes=*/large_coins || large_part > 0);
        }

        return PrepareAttempt(chainman, mempool, nBalanceDenominatedUnconf, /*fOrdinaryCollateralOnly=*/false);
    } // LOCK(m_wallet->cs_wallet);
}

std::optional<bool> CCoinJoinClientSession::PrepareAttempt(ChainstateManager& chainman, const CTxMemPool& mempool,
                                                          CAmount nBalanceDenominatedUnconf, bool fOrdinaryCollateralOnly,
                                                          bool past_target)
{
    AssertLockHeld(m_wallet->cs_wallet);
    AssertLockHeld(cs_coinjoin);

    //check if we have the collateral sized inputs
    if (!m_wallet->HasCollateralInputs()) {
        if (past_target) return false; // not even if one was there a moment ago, before the chain's tip changed
        // The DFCN-scale attempt's maker spends ordinary funds only, from groups without an old denomination (CJ4-B2b3).
        return !m_wallet->HasCollateralInputs(false) &&
               (fOrdinaryCollateralOnly ? MakeCollateralAmountsOrdinary() : MakeCollateralAmounts());
    }

    if (nSessionID) {
        strAutoDenomResult = _("Mixing in progress…");
        return false;
    }

    // Initial phase, find a Masternode
    // Clean if there is anything left from previous session
    UnlockCoins();
    keyHolderStorage.ReturnAll();
    SetNull();

    // should be no unconfirmed denoms in non-multi-session mode
    if (!CCoinJoinClientOptions::IsMultiSessionEnabled() && nBalanceDenominatedUnconf > 0) {
        strAutoDenomResult = _("Found unconfirmed denominated outputs, will wait till they confirm to continue.");
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- %s\n", strAutoDenomResult.original);
        return false;
    }

    //check our collateral and create new if needed
    std::string strReason;
    const auto takes = [&](const CTransaction& tx) { return !past_target || CoinJoin::IsCollateralValid(chainman, m_isman, mempool, tx); };
    if (CTransaction(txMyCollateral).IsNull()) {
        if (!CreateCollateralTransaction(txMyCollateral, strReason, takes)) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- create collateral error:%s\n", strReason);
            return false;
        }
    } else {
        // the one kept from an earlier attempt, unless its coin was locked by the user or another session or spent since
        const bool taken{std::any_of(txMyCollateral.vin.begin(), txMyCollateral.vin.end(), [&](const CTxIn& txin) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
            return m_wallet->IsLockedCoin(txin.prevout.hash, txin.prevout.n) || m_wallet->IsSpent(txin.prevout.hash, txin.prevout.n);
        })};
        if (taken || !CoinJoin::IsCollateralValid(chainman, m_isman, mempool, CTransaction(txMyCollateral))) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- invalid collateral, recreating...\n");
            if (!CreateCollateralTransaction(txMyCollateral, strReason, takes)) {
                WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::DoAutomaticDenominating -- create collateral error: %s\n", strReason);
                return false;
            }
        }
    }
    // lock the funds we're going to use for our collateral
    for (const auto& txin : txMyCollateral.vin) {
        if (!LockCoin(txin.prevout)) return false; // not reached: the collateral spends no locked coin
    }
    return std::nullopt;
}

bool CCoinJoinClientSession::DoAttempt(ChainstateManager& chainman, CConnman& connman, const CTxMemPool& mempool,
                                       bool fDryRun, bool fDfcnOpen, const std::function<bool()>& toss)
{
    CAmount nBalanceNeedsAnonymized{0};
    std::optional<std::array<CAmount, 3>> dfcn_work;
    bool nothing_to_mix{false};
    if (const auto result{ChooseAndPrepareAttempt(chainman, mempool, fDryRun, fDfcnOpen, toss, nBalanceNeedsAnonymized,
                                                  dfcn_work, nothing_to_mix)}) {
        // With nothing of its own to mix the wallet can still be the partner that others lack.
        if (nothing_to_mix && !fDryRun && HelpOthers(chainman, mempool, connman, /*of_others=*/{}, /*large=*/fDfcnOpen, /*prepared=*/false)) return true;
        return *result;
    }

    if (dfcn_work) {
        // The DFCN-scale attempt: a queue of a bit it has work for, else a new one for such a bit (CJ4-B2b3).
        if (JoinExistingDfcnScaleQueue(*dfcn_work, connman) || StartNewDfcnScaleQueue(*dfcn_work, connman)) {
            m_clientman.OwnSessionBegins();
            return true;
        }
    } else {
        // Always attempt to join an existing queue
        std::vector<CCoinJoinQueue> of_others;
        if (JoinExistingQueue(nBalanceNeedsAnonymized, connman, of_others)) {
            m_clientman.OwnSessionBegins();
            return true;
        }

        // Where others wait for a partner with an amount that this wallet has none of to mix, a mixed coin will do, before it lets others wait, too.
        if (HelpOthers(chainman, mempool, connman, of_others, /*large=*/fDfcnOpen, /*prepared=*/true)) return true;

        // If we were unable to find/join an existing queue then start a new one.
        if (StartNewQueue(nBalanceNeedsAnonymized, connman)) {
            m_clientman.OwnSessionBegins();
            return true;
        }
    }

    // no session: the collateral is free for the next attempt
    UnlockCoins();
    strAutoDenomResult = _("No compatible Masternode found.");
    return false;
}

bool CCoinJoinClientManager::DoAutomaticDenominating(ChainstateManager& chainman, CConnman& connman,
                                                     const CTxMemPool& mempool, bool fDryRun)
{
    if (m_is_masternode) return false; // no client-side mixing on masternodes
    if (!CCoinJoinClientOptions::IsEnabled() || !IsMixing()) return false;
    // What an earlier attempt found is over, wherever this one ends. But while a session helps others there is no other attempt (below).
    if (!fDryRun && !IsHelping()) m_attempt_end = Activity::SEARCHING;

    if (!m_mn_sync.IsBlockchainSynced()) {
        strAutoDenomResult = _("Can't mix while sync in progress.");
        return false;
    }

    if (!fDryRun && m_wallet->IsLocked(true)) {
        strAutoDenomResult = _("Wallet is locked.");
        return false;
    }

    if (!fDryRun && WaitsForReturned()) {
        strAutoDenomResult = Untranslated("Waiting for a block with the coins that were turned back into ordinary money.");
        return false;
    }

    int nMnCountEnabled = m_dmnman.GetListAtChainTip().GetValidMNsCount();

    // If we've used 90% of the Masternode list then drop the oldest first ~30%
    int nThreshold_high = nMnCountEnabled * 0.9;
    int nThreshold_low = nThreshold_high * 0.7;
    WalletCJLogPrint(m_wallet, "Checking vecMasternodesUsed: size: %d, threshold: %d\n", (int)vecMasternodesUsed.size(), nThreshold_high);

    if ((int)vecMasternodesUsed.size() > nThreshold_high) {
        vecMasternodesUsed.erase(vecMasternodesUsed.begin(), vecMasternodesUsed.begin() + vecMasternodesUsed.size() - nThreshold_low);
        WalletCJLogPrint(m_wallet, "  vecMasternodesUsed: new size: %d, threshold: %d\n", (int)vecMasternodesUsed.size(), nThreshold_high);
    }

    bool fResult = true;
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    if (int(deqSessions.size()) < CCoinJoinClientOptions::GetSessions()) {
        deqSessions.emplace_back(m_wallet, m_walletman, *this, m_dmnman, m_mn_metaman, m_mn_sync, m_isman, m_queueman,
                                 m_is_masternode);
    }
    for (auto& session : deqSessions) {
        if (!CheckAutomaticBackup()) {
            if (!fDryRun) m_attempt_end = Activity::NO_BACKUP;
            return false;
        }

        // The session that helps others can hold the only collateral. It is free again soon, so none is made for the rest of the sessions, which could break
        // up a mixed coin: they wait.
        if (!fDryRun && IsHelping()) break;

        if (WaitForAnotherBlock()) {
            strAutoDenomResult = _("Last successful action was too recent.");
            WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::DoAutomaticDenominating -- %s\n", strAutoDenomResult.original);
            return false;
        }

        // Only an idle session makes an attempt, so this is about the other ones, those that began in this round, too. One that has ended with an
        // error holds nothing any more.
        const auto at_work = [](const auto& s) { return s.GetState() != POOL_STATE_IDLE && s.GetState() != POOL_STATE_ERROR; };
        m_session_at_work = std::any_of(deqSessions.begin(), deqSessions.end(), at_work);
        m_denoms_at_work = std::accumulate(deqSessions.begin(), deqSessions.end(), 0, [&](int bits, const auto& s) { return at_work(s) ? bits | s.nSessionDenom : bits; });
        fResult &= session.DoAutomaticDenominating(chainman, connman, mempool, fDryRun);
    }

    return fResult;
}

void CCoinJoinClientManager::AddUsedMasternode(const COutPoint& outpointMn)
{
    vecMasternodesUsed.push_back(outpointMn);
}

static int WinnersToSkip()
{
    return 1;
}

namespace CoinJoin {
bool ChooseDfcnScaleAttempt(bool open, bool has_work, bool old_would_stop, const std::function<bool()>& toss)
{
    return open && has_work && (old_would_stop || toss());
}

int DfcnScaleWorkBits(const std::array<CAmount, 3>& work)
{
    int bits{0};
    for (size_t i = 0; i < work.size(); ++i) {
        if (work[i] > 0) bits |= 1 << (5 + i);
    }
    return bits;
}

int RandomDfcnScaleWorkBit(const std::array<CAmount, 3>& work)
{
    std::vector<int> bits;
    for (size_t i = 0; i < work.size(); ++i) {
        if (work[i] > 0) bits.push_back(1 << (5 + i));
    }
    return bits.empty() ? 0 : bits[GetRand(bits.size())];
}
} // namespace CoinJoin

// The index of a DFCN-scale bit (5-7) in CWallet::GetDfcnScaleMixingWork's array.
static size_t DfcnScaleWorkIndex(int nDenom)
{
    assert(CoinJoin::IsDfcnScaleDenomination(nDenom));
    size_t i{0};
    while (nDenom != 1 << (5 + i)) ++i;
    return i;
}

bool CCoinJoinClientSession::HelpOthers(ChainstateManager& chainman, const CTxMemPool& mempool, CConnman& connman,
                                        const std::vector<CCoinJoinQueue>& of_others, bool large, bool prepared)
{
    // The request must not come when the queue has ended: it would start a new one then.
    static constexpr int64_t MAX_AGE{10}, LAST_REQUEST{25};
    static_assert(MAX_AGE < LAST_REQUEST && LAST_REQUEST < COINJOIN_QUEUE_TIMEOUT);

    // A help takes two keys, for the collateral's change and for the mixed coin. There have to be so many since the last backup that no backup is due either
    // when all the sessions that a wallet can have at once have taken theirs, each for the coins of an entry and the change of a collateral.
    static constexpr int KEYS{COINJOIN_KEYS_THRESHOLD_WARNING + MAX_COINJOIN_SESSIONS * (static_cast<int>(COINJOIN_ENTRY_MAX_SIZE) + 1)};

    // Mixing can be stopped and started again at any time, also by a new key pool. None of its keys is in a backup then: this comes before the look at those.
    const uint64_t stops{m_wallet->MixingStops()};
    if (!CCoinJoinClientOptions::IsEnabled() || m_queueman == nullptr || m_queueman->GetQueueSize() == 0 || !m_clientman.MayHelp()) return false;
    // The five small amounts, and the three others. Not those of the sessions at work: one may still need the coin, if the user has changed the rounds since.
    const int asked{(((1 << 5) - 1) | (large ? CoinJoin::DfcnScaleWorkBits({1, 1, 1}) : 0)) & ~m_clientman.DenomsAtWork()};
    const auto coins{m_wallet->SelectCoinsToHelpWith(asked, CCoinJoinClientOptions::GetRounds())};
    int bits{0};
    for (const auto& [denom, _] : coins) bits |= denom;
    if (bits == 0) return false;

    // Those that the walk for its own coins has tried and passed in this attempt, then the others
    std::vector<CCoinJoinQueue> queues;
    std::copy_if(of_others.begin(), of_others.end(), std::back_inserter(queues), [&](const CCoinJoinQueue& dsq) {
        return coins.count(dsq.nDenom) > 0 && !dsq.fFull && !dsq.fReady && GetAdjustedTime() <= dsq.nTime + MAX_AGE;
    });
    const size_t tried{queues.size()};
    const auto untried{m_queueman->GetQueuesToHelp(bits, MAX_AGE)};
    queues.insert(queues.end(), untried.begin(), untried.end());

    // As JoinExistingQueue: at a masternode of the list that is not one of the next payments' winners
    const auto mnList = m_dmnman.GetListAtChainTip();
    const int nWeightedMnCount = mnList.GetValidPaymentWeightedMNsCount();
    CDeterministicMNCPtr dmn;
    const auto it{std::find_if(queues.begin(), queues.end(), [&](const CCoinJoinQueue& dsq) {
        dmn = mnList.GetValidMNByCollateral(dsq.masternodeOutpoint);
        return dmn && dmn->pdmnState->nLastPaidHeight + nWeightedMnCount >= mnList.GetHeight() + WinnersToSkip();
    })};
    if (it == queues.end()) return false;
    const CCoinJoinQueue dsq{*it};

    {
        LOCK2(m_wallet->cs_wallet, cs_coinjoin);
        if (m_wallet->nKeysLeftSinceAutoBackup < KEYS || m_wallet->IsCollateralPromised()) return false; // the masternode could spend what is in a payment
        // A masternode can charge the collateral, so there has to be one more: else the wallet's own mixing could end for want of one, or a mixed coin be
        // broken up for a new one. A session that is prepared has locked its own already. For the others none is taken, and no key, before this is known.
        CCoinControl coin_control;
        coin_control.nCoinType = CoinType::ONLY_COINJOIN_COLLATERAL;
        coin_control.m_min_depth = 1;
        std::vector<COutput> collaterals;
        m_wallet->AvailableCoins(collaterals, &coin_control);
        if (collaterals.size() < (prepared ? 1 : 2)) return false;
        if (!prepared && PrepareAttempt(chainman, mempool, m_wallet->GetBalance().m_denominated_untrusted_pending, /*fOrdinaryCollateralOnly=*/true,
                                        /*past_target=*/true)) return false;
    }
    if (!m_queueman->TryQueue(dsq, /*again=*/static_cast<size_t>(it - queues.begin()) < tried)) {
        if (!prepared) UnlockCoins();
        return false;
    }
    m_clientman.HelpBegins(stops);
    m_clientman.AddUsedMasternode(dsq.masternodeOutpoint);
    {
        LOCK(cs_coinjoin);
        m_helps_others = m_began_as_help = true;
        m_help_until = dsq.nTime + LAST_REQUEST;
    }

    nSessionDenom = dsq.nDenom;
    m_session_budget = 0;
    mixingMasternode = dmn;
    pendingDsaRequest = CPendingDsaRequest(dmn->pdmnState->addr, CCoinJoinAccept(nSessionDenom, txMyCollateral));
    connman.AddPendingMasternode(dmn->proTxHash);
    SetState(POOL_STATE_QUEUE);
    nTimeLastSuccessfulStep = GetTime();
    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::HelpOthers -- pending connection, to help others with a mixed coin: nSessionDenom: %d (%s), addr=%s\n",
                     nSessionDenom, CoinJoin::DenominationToString(nSessionDenom), dmn->pdmnState->addr.ToStringAddrPort());
    strAutoDenomResult = _("Trying to connect…");
    return true;
}

bool CCoinJoinClientSession::JoinExistingQueue(CAmount nBalanceNeedsAnonymized, CConnman& connman, std::vector<CCoinJoinQueue>& of_others)
{
    if (!CCoinJoinClientOptions::IsEnabled()) return false;
    if (m_queueman == nullptr) return false;

    const auto mnList = m_dmnman.GetListAtChainTip();
    const int nWeightedMnCount = mnList.GetValidPaymentWeightedMNsCount();

    // Look through the queues and see if anything matches
    CCoinJoinQueue dsq;
    while (m_queueman->GetQueueItemAndTry(dsq)) {
        auto dmn = mnList.GetValidMNByCollateral(dsq.masternodeOutpoint);

        if (!dmn) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::JoinExistingQueue -- dsq masternode is not in masternode list, masternode=%s\n", dsq.masternodeOutpoint.ToStringShort());
            continue;
        }

        // skip next mn payments winners
        if (dmn->pdmnState->nLastPaidHeight + nWeightedMnCount < mnList.GetHeight() + WinnersToSkip()) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::JoinExistingQueue -- skipping winner, masternode=%s\n", dmn->proTxHash.ToString());
            continue;
        }

        // mixing rate limit i.e. nLastDsq check should already pass in DSQUEUE ProcessMessage
        // in order for dsq to get into vecCoinJoinQueue, so we should be safe to mix already,
        // no need for additional verification here

        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::JoinExistingQueue -- trying queue: %s\n", dsq.ToString());

        std::vector<CTxDSIn> vecTxDSInTmp;

        // Try to match their denominations if possible, select exact number of denominations
        if (!m_wallet->SelectTxDSInsByDenomination(dsq.nDenom, nBalanceNeedsAnonymized, vecTxDSInTmp)) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::JoinExistingQueue -- Couldn't match denomination %d (%s)\n", dsq.nDenom, CoinJoin::DenominationToString(dsq.nDenom));
            of_others.push_back(dsq);
            continue;
        }

        m_clientman.AddUsedMasternode(dsq.masternodeOutpoint);

        nSessionDenom = dsq.nDenom;
        m_session_budget = nBalanceNeedsAnonymized;
        mixingMasternode = dmn;
        pendingDsaRequest = CPendingDsaRequest(dmn->pdmnState->addr, CCoinJoinAccept(nSessionDenom, txMyCollateral));
        connman.AddPendingMasternode(dmn->proTxHash);
        SetState(POOL_STATE_QUEUE);
        nTimeLastSuccessfulStep = GetTime();
        WalletCJLogPrint(m_wallet, /* Continued */
                         "CCoinJoinClientSession::JoinExistingQueue -- pending connection (from queue): nSessionDenom: "
                         "%d (%s), addr=%s\n",
                         nSessionDenom, CoinJoin::DenominationToString(nSessionDenom),
                         dmn->pdmnState->addr.ToStringAddrPort());
        strAutoDenomResult = _("Trying to connect…");
        return true;
    }
    strAutoDenomResult = _("Failed to find mixing queue to join");
    return false;
}

// JoinExistingQueue for the DFCN-scale attempt (CJ4-B2b3): the walk returns only a queue of a bit with work, whose work is
// the budget the session selects and keeps (the ready step caps it at GetMaxPoolAmount, B1b).
bool CCoinJoinClientSession::JoinExistingDfcnScaleQueue(const std::array<CAmount, 3>& work, CConnman& connman)
{
    if (!CCoinJoinClientOptions::IsEnabled()) return false;
    if (m_queueman == nullptr) return false;
    const int nBits{CoinJoin::DfcnScaleWorkBits(work)};
    if (nBits == 0) return false; // the walk's 0 is the old walk

    const auto mnList = m_dmnman.GetListAtChainTip();
    const int nWeightedMnCount = mnList.GetValidPaymentWeightedMNsCount();

    // Look through the queues and see if anything matches
    CCoinJoinQueue dsq;
    while (m_queueman->GetQueueItemAndTry(dsq, nBits)) {
        auto dmn = mnList.GetValidMNByCollateral(dsq.masternodeOutpoint);

        if (!dmn) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::JoinExistingDfcnScaleQueue -- dsq masternode is not in masternode list, masternode=%s\n", dsq.masternodeOutpoint.ToStringShort());
            continue;
        }

        // skip next mn payments winners
        if (dmn->pdmnState->nLastPaidHeight + nWeightedMnCount < mnList.GetHeight() + WinnersToSkip()) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::JoinExistingDfcnScaleQueue -- skipping winner, masternode=%s\n", dmn->proTxHash.ToString());
            continue;
        }

        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::JoinExistingDfcnScaleQueue -- trying queue: %s\n", dsq.ToString());

        const CAmount nBudget{work[DfcnScaleWorkIndex(dsq.nDenom)]};
        std::vector<CTxDSIn> vecTxDSInTmp;

        // Try to match their denomination, within the bit's work
        if (!m_wallet->SelectTxDSInsByDenomination(dsq.nDenom, nBudget, vecTxDSInTmp)) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::JoinExistingDfcnScaleQueue -- Couldn't match denomination %d (%s)\n", dsq.nDenom, CoinJoin::DenominationToString(dsq.nDenom));
            continue;
        }

        m_clientman.AddUsedMasternode(dsq.masternodeOutpoint);

        nSessionDenom = dsq.nDenom;
        m_session_budget = nBudget;
        mixingMasternode = dmn;
        pendingDsaRequest = CPendingDsaRequest(dmn->pdmnState->addr, CCoinJoinAccept(nSessionDenom, txMyCollateral));
        connman.AddPendingMasternode(dmn->proTxHash);
        SetState(POOL_STATE_QUEUE);
        nTimeLastSuccessfulStep = GetTime();
        WalletCJLogPrint(m_wallet, /* Continued */
                         "CCoinJoinClientSession::JoinExistingDfcnScaleQueue -- pending connection (from queue): "
                         "nSessionDenom: %d (%s), addr=%s\n",
                         nSessionDenom, CoinJoin::DenominationToString(nSessionDenom),
                         dmn->pdmnState->addr.ToStringAddrPort());
        strAutoDenomResult = _("Trying to connect…");
        return true;
    }
    strAutoDenomResult = _("Failed to find mixing queue to join");
    return false;
}

bool CCoinJoinClientSession::StartNewQueue(CAmount nBalanceNeedsAnonymized, CConnman& connman)
{
    assert(m_mn_metaman.IsValid());

    if (!CCoinJoinClientOptions::IsEnabled()) return false;
    if (nBalanceNeedsAnonymized <= 0) return false;

    int nTries = 0;
    const auto mnList = m_dmnman.GetListAtChainTip();
    const int nMnCount = mnList.GetValidMNsCount();
    const int nWeightedMnCount = mnList.GetValidPaymentWeightedMNsCount();

    // find available denominated amounts
    std::set<CAmount> setAmounts;
    if (!m_wallet->SelectDenominatedAmounts(nBalanceNeedsAnonymized, setAmounts)) {
        // this should never happen
        strAutoDenomResult = _("Can't mix: no compatible inputs found!");
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::StartNewQueue -- %s\n", strAutoDenomResult.original);
        return false;
    }

    // otherwise, try one randomly
    while (nTries < 10) {
        auto dmn = m_clientman.GetRandomUsedMasternode();
        if (!dmn) {
            strAutoDenomResult = _("Can't find random Masternode.");
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::StartNewQueue -- %s\n", strAutoDenomResult.original);
            return false;
        }

        m_clientman.AddUsedMasternode(dmn->collateralOutpoint);

        // skip next mn payments winners
        if (dmn->pdmnState->nLastPaidHeight + nWeightedMnCount < mnList.GetHeight() + WinnersToSkip()) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::StartNewQueue -- skipping winner, masternode=%s\n", dmn->proTxHash.ToString());
            nTries++;
            continue;
        }

        int64_t nLastDsq = m_mn_metaman.GetMetaInfo(dmn->proTxHash)->GetLastDsq();
        int64_t nDsqThreshold = m_mn_metaman.GetDsqThreshold(dmn->proTxHash, nMnCount);
        if (nLastDsq != 0 && nDsqThreshold > m_mn_metaman.GetDsqCount()) {
            WalletCJLogPrint(m_wallet, /* Continued */
                             "CCoinJoinClientSession::StartNewQueue -- Too early to mix on this masternode!" /* Continued */
                             " masternode=%s  addr=%s  nLastDsq=%d  nDsqThreshold=%d  nDsqCount=%d\n",
                             dmn->proTxHash.ToString(), dmn->pdmnState->addr.ToStringAddrPort(), nLastDsq,
                             nDsqThreshold, m_mn_metaman.GetDsqCount());
            nTries++;
            continue;
        }

        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::StartNewQueue -- attempt %d connection to Masternode %s\n",
                         nTries, dmn->pdmnState->addr.ToStringAddrPort());

        // try to get a single random denom out of setAmounts
        while (nSessionDenom == 0) {
            for (auto it = setAmounts.rbegin(); it != setAmounts.rend(); ++it) {
                if (setAmounts.size() > 1 && GetRandInt(2)) continue;
                nSessionDenom = CoinJoin::AmountToDenomination(*it);
                break;
            }
        }

        m_session_budget = nBalanceNeedsAnonymized;
        mixingMasternode = dmn;
        connman.AddPendingMasternode(dmn->proTxHash);
        pendingDsaRequest = CPendingDsaRequest(dmn->pdmnState->addr, CCoinJoinAccept(nSessionDenom, txMyCollateral));
        SetState(POOL_STATE_QUEUE);
        nTimeLastSuccessfulStep = GetTime();
        WalletCJLogPrint( /* Continued */
            m_wallet, "CCoinJoinClientSession::StartNewQueue -- pending connection, nSessionDenom: %d (%s), addr=%s\n",
            nSessionDenom, CoinJoin::DenominationToString(nSessionDenom), dmn->pdmnState->addr.ToStringAddrPort());
        strAutoDenomResult = _("Trying to connect…");
        return true;
    }
    strAutoDenomResult = _("Failed to start a new mixing queue");
    return false;
}

// StartNewQueue for the DFCN-scale attempt (CJ4-B2b3): a random bit with work, whose work is the session's budget (the
// ready step caps it at GetMaxPoolAmount, B1b).
bool CCoinJoinClientSession::StartNewDfcnScaleQueue(const std::array<CAmount, 3>& work, CConnman& connman)
{
    assert(m_mn_metaman.IsValid());

    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    // The bits the wallet can still fill now, as the old start asks SelectDenominatedAmounts: the work was read under an
    // earlier lock, and the user may have locked or spent a coin since.
    std::array<CAmount, 3> ready{};
    for (size_t i = 0; i < work.size(); ++i) {
        std::vector<CTxDSIn> vecTxDSInTmp;
        if (work[i] > 0 && m_wallet->SelectTxDSInsByDenomination(1 << (5 + i), work[i], vecTxDSInTmp)) ready[i] = work[i];
    }
    if (CoinJoin::DfcnScaleWorkBits(ready) == 0) {
        strAutoDenomResult = _("Can't mix: no compatible inputs found!");
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::StartNewDfcnScaleQueue -- %s\n", strAutoDenomResult.original);
        return false;
    }

    int nTries = 0;
    const auto mnList = m_dmnman.GetListAtChainTip();
    const int nMnCount = mnList.GetValidMNsCount();
    const int nWeightedMnCount = mnList.GetValidPaymentWeightedMNsCount();

    // try one randomly
    while (nTries < 10) {
        auto dmn = m_clientman.GetRandomUsedMasternode();
        if (!dmn) {
            strAutoDenomResult = _("Can't find random Masternode.");
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::StartNewDfcnScaleQueue -- %s\n", strAutoDenomResult.original);
            return false;
        }

        m_clientman.AddUsedMasternode(dmn->collateralOutpoint);

        // skip next mn payments winners
        if (dmn->pdmnState->nLastPaidHeight + nWeightedMnCount < mnList.GetHeight() + WinnersToSkip()) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::StartNewDfcnScaleQueue -- skipping winner, masternode=%s\n", dmn->proTxHash.ToString());
            nTries++;
            continue;
        }

        int64_t nLastDsq = m_mn_metaman.GetMetaInfo(dmn->proTxHash)->GetLastDsq();
        int64_t nDsqThreshold = m_mn_metaman.GetDsqThreshold(dmn->proTxHash, nMnCount);
        if (nLastDsq != 0 && nDsqThreshold > m_mn_metaman.GetDsqCount()) {
            WalletCJLogPrint(m_wallet, /* Continued */
                             "CCoinJoinClientSession::StartNewDfcnScaleQueue -- Too early to mix on this masternode!" /* Continued */
                             " masternode=%s  addr=%s  nLastDsq=%d  nDsqThreshold=%d  nDsqCount=%d\n",
                             dmn->proTxHash.ToString(), dmn->pdmnState->addr.ToStringAddrPort(), nLastDsq,
                             nDsqThreshold, m_mn_metaman.GetDsqCount());
            nTries++;
            continue;
        }

        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::StartNewDfcnScaleQueue -- attempt %d connection to Masternode %s\n",
                         nTries, dmn->pdmnState->addr.ToStringAddrPort());

        nSessionDenom = CoinJoin::RandomDfcnScaleWorkBit(ready);
        m_session_budget = ready[DfcnScaleWorkIndex(nSessionDenom)];
        mixingMasternode = dmn;
        connman.AddPendingMasternode(dmn->proTxHash);
        pendingDsaRequest = CPendingDsaRequest(dmn->pdmnState->addr, CCoinJoinAccept(nSessionDenom, txMyCollateral));
        SetState(POOL_STATE_QUEUE);
        nTimeLastSuccessfulStep = GetTime();
        WalletCJLogPrint( /* Continued */
            m_wallet, "CCoinJoinClientSession::StartNewDfcnScaleQueue -- pending connection, nSessionDenom: %d (%s), addr=%s\n",
            nSessionDenom, CoinJoin::DenominationToString(nSessionDenom), dmn->pdmnState->addr.ToStringAddrPort());
        strAutoDenomResult = _("Trying to connect…");
        return true;
    }
    strAutoDenomResult = _("Failed to start a new mixing queue");
    return false;
}

bool CCoinJoinClientSession::DropRequest()
{
    if (!pendingDsaRequest) return false;
    UnlockCoins();
    WITH_LOCK(cs_coinjoin, SetNull());
    return true;
}

bool CCoinJoinClientSession::ProcessPendingDsaRequest(CConnman& connman)
{
    if (!pendingDsaRequest) return false;

    // The wallet is held from the look at the collateral's coin until the request is sent, so nobody takes the coin in
    // between. While it is busy the request waits for the next round of the maintenance.
    TRY_LOCK(m_wallet->cs_wallet, lockWallet);
    if (!lockWallet) return false;
    // A wallet that would only help asks for that no more once the mixing was stopped, when the queue can have ended, or if it has no coin for that any more:
    // the user can have changed the rounds, the wallet's flags and what it watches since the queue was chosen.
    const bool helps{HelpsOthers()};
    const int rounds{CCoinJoinClientOptions::GetRounds()};
    std::optional<CTxDSIn> help_coin;
    if (helps) {
        const auto coins{m_wallet->SelectCoinsToHelpWith(nSessionDenom, rounds)}; // first, as it can take time
        if (!coins.empty() && !m_queue_ready && m_clientman.HelpGoesOn() && !m_wallet->IsCollateralPromised() && !pendingDsaRequest.IsExpired() &&
            GetAdjustedTime() <= WITH_LOCK(cs_coinjoin, return m_help_until)) {
            help_coin = coins.begin()->second;
        }
    }
    const bool no_help{helps && !help_coin};
    if (no_help || !HoldsCollateral()) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- %s, the request to %s is dropped\n", __func__,
                         no_help ? "it cannot help any more" : "the coin of the collateral was taken", pendingDsaRequest.GetAddr().ToStringAddrPort());
        UnlockCoins();
        WITH_LOCK(cs_coinjoin, SetNull());
        return false;
    }

    bool fDone = connman.ForNode(pendingDsaRequest.GetAddr(), [&](CNode* pnode) {
        // The rounds are set without the wallet's lock: from this look on nobody sets others until the request is on its way.
        std::unique_lock<std::mutex> same_rounds;
        if (help_coin) {
            same_rounds = CCoinJoinClientOptions::HoldTarget();
            if (CCoinJoinClientOptions::GetRounds() != rounds) return false; // the coin is chosen anew the next time
        }
        WalletCJLogPrint(m_wallet, "-- processing dsa queue for addr=%s\n", pnode->addr.ToStringAddrPort());
        nTimeLastSuccessfulStep = GetTime();
        CNetMsgMaker msgMaker(pnode->GetCommonVersion());
        connman.PushMessage(pnode, msgMaker.Make(NetMsgType::DSACCEPT, pendingDsaRequest.GetDSA()));
        return true;
    });

    if (fDone) {
        pendingDsaRequest = CPendingDsaRequest();
        // From now on the masternode can wait for an entry, and charge the collateral if none comes. So the coin is set aside for that, still under the
        // lock of the look at it: it goes in whatever settings the user changes meanwhile, and nothing else takes it.
        if (help_coin && LockCoin(help_coin->prevout)) WITH_LOCK(cs_coinjoin, m_help_coin = help_coin; m_help_held = true);
    } else if (pendingDsaRequest.IsExpired()) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- failed to connect to %s\n", __func__,
                         pendingDsaRequest.GetAddr().ToStringAddrPort());
        // the session ends here, before its own timeout: its collateral is free for the next attempt
        UnlockCoins();
        WITH_LOCK(cs_coinjoin, SetNull());
    }

    return fDone;
}

void CCoinJoinClientManager::ProcessPendingDsaRequest(CConnman& connman)
{
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (auto& session : deqSessions) {
        if (session.ProcessPendingDsaRequest(connman)) {
            strAutoDenomResult = _("Mixing in progress…");
        }
    }
}

bool CCoinJoinClientManager::TrySubmitDenominate(const CService& mnAddr, CConnman& connman)
{
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (auto& session : deqSessions) {
        CDeterministicMNCPtr mnMixing;
        if (session.GetMixingMasternodeInfo(mnMixing) && mnMixing->pdmnState->addr == mnAddr && session.GetState() == POOL_STATE_QUEUE) {
            session.SubmitDenominate(connman);
            return true;
        }
    }
    return false;
}

void CCoinJoinClientManager::QueueReady(const uint256& protx_hash)
{
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (auto& session : deqSessions) {
        CDeterministicMNCPtr masternode;
        if (session.GetMixingMasternodeInfo(masternode) && masternode->proTxHash == protx_hash) session.SetQueueReady();
    }
}

bool CCoinJoinClientManager::MarkAlreadyJoinedQueueAsTried(CCoinJoinQueue& dsq) const
{
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (const auto& session : deqSessions) {
        CDeterministicMNCPtr mnMixing;
        if (session.GetMixingMasternodeInfo(mnMixing) && mnMixing->collateralOutpoint == dsq.masternodeOutpoint) {
            dsq.fTried = true;
            return true;
        }
    }
    return false;
}

bool CCoinJoinClientSession::SubmitDenominate(CConnman& connman)
{
    LOCK(m_wallet->cs_wallet);

    std::string strError;
    std::vector<CTxDSIn> vecTxDSIn;
    std::vector<std::pair<CTxDSIn, CTxOut> > vecPSInOutPairsTmp;

    if (!SelectDenominate(strError, vecTxDSIn)) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SubmitDenominate -- SelectDenominate failed, error: %s\n", strError);
        return false;
    }

    if (HelpsOthers()) {
        // one coin, with more rounds than those that are gone through below
        const int rounds{vecTxDSIn.front().nRounds};
        return PrepareDenominate(rounds, rounds, strError, vecTxDSIn, vecPSInOutPairsTmp) && SendDenominate(vecPSInOutPairsTmp, connman);
    }

    std::vector<std::pair<int, size_t> > vecInputsByRounds;

    for (const auto i : irange::range(CCoinJoinClientOptions::GetRounds() + CCoinJoinClientOptions::GetRandomRounds())) {
        if (PrepareDenominate(i, i, strError, vecTxDSIn, vecPSInOutPairsTmp, true)) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SubmitDenominate -- Running CoinJoin denominate for %d rounds, success\n", i);
            vecInputsByRounds.emplace_back(i, vecPSInOutPairsTmp.size());
        } else {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SubmitDenominate -- Running CoinJoin denominate for %d rounds, error: %s\n", i, strError);
        }
    }

    // more inputs first, for equal input count prefer the one with fewer rounds
    std::sort(vecInputsByRounds.begin(), vecInputsByRounds.end(), [](const auto& a, const auto& b) {
        return a.second > b.second || (a.second == b.second && a.first < b.first);
    });

    WalletCJLogPrint(m_wallet, "vecInputsByRounds for denom %d\n", nSessionDenom);
    for (const auto& pair : vecInputsByRounds) {
        WalletCJLogPrint(m_wallet, "vecInputsByRounds: rounds: %d, inputs: %d\n", pair.first, pair.second);
    }

    // No round count could build an entry (the selected inputs' round counts lie outside the configured range, which
    // the options can change between the selection and here): there is nothing to submit.
    if (vecInputsByRounds.empty()) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SubmitDenominate -- no round count has an input\n");
        strAutoDenomResult = Untranslated("Can't prepare current denominated outputs");
        return false;
    }

    int nRounds = vecInputsByRounds.begin()->first;
    if (PrepareDenominate(nRounds, nRounds, strError, vecTxDSIn, vecPSInOutPairsTmp)) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SubmitDenominate -- Running CoinJoin denominate for %d rounds, success\n", nRounds);
        return SendDenominate(vecPSInOutPairsTmp, connman);
    }

    // We failed? That's strange but let's just make final attempt and try to mix everything
    if (PrepareDenominate(0, CCoinJoinClientOptions::GetRounds() - 1, strError, vecTxDSIn, vecPSInOutPairsTmp)) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SubmitDenominate -- Running CoinJoin denominate for all rounds, success\n");
        return SendDenominate(vecPSInOutPairsTmp, connman);
    }

    // Should never actually get here but just in case
    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SubmitDenominate -- Running CoinJoin denominate for all rounds, error: %s\n", strError);
    strAutoDenomResult = Untranslated(strError);
    return false;
}

bool CCoinJoinClientSession::SelectDenominate(std::string& strErrorRet, std::vector<CTxDSIn>& vecTxDSInRet)
{
    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    if (m_wallet->IsLocked(true)) {
        strErrorRet = "Wallet locked, unable to create transaction!";
        return false;
    }

    if (GetEntriesCount() > 0) {
        strErrorRet = "Already have pending entries in the CoinJoin pool";
        return false;
    }

    vecTxDSInRet.clear();

    const bool helps{HelpsOthers()};
    if (helps) {
        const auto coin{WITH_LOCK(cs_coinjoin, return m_help_coin)};
        if (!coin) {
            strErrorRet = "No coin was set aside to help others with";
            return false;
        }
        if (CanPutIn(coin->prevout)) { // it was set aside with the request
            vecTxDSInRet.push_back(*coin);
            return true;
        }
        // The user has unlocked it, a payment was made of it, the wallet has lost it, or the node does not take it any more, as after a reorganization. It is
        // left for the user then.
        // Without an entry the masternode could charge the collateral. So it is one coin of those that the wallet mixes itself, if there is any of that amount
        // by now that no payment was made of.
        m_wallet->PromiseCoin(coin->prevout, CoinJoin::DenominationToAmount(nSessionDenom));
        for (const auto& [outpoint, id] : m_locked_coins) {
            if (outpoint == coin->prevout) m_wallet->UnlockCoinForMixing(outpoint, id);
        }
        m_help_held = false;
        m_session_budget = CoinJoin::DenominationToAmount(nSessionDenom);
    }

    // The budget the session chose its queue with (JoinExistingQueue, StartNewQueue), at most what one session of its
    // bit mixes: the ready step does not take more than the queue was joined or started for (none without a budget).
    const CAmount nBudget{std::min<CAmount>(m_session_budget, CoinJoin::GetMaxPoolAmount(nSessionDenom))};
    bool fSelected = m_wallet->SelectTxDSInsByDenomination(nSessionDenom, nBudget, vecTxDSInRet, /*promised=*/!WITH_LOCK(cs_coinjoin, return m_began_as_help));
    if (!fSelected) {
        strErrorRet = "Can't select current denominated inputs";
        return false;
    }

    if (helps) { // from here on it is a session for a coin of the wallet's own, but still for none that a payment was made of
        WITH_LOCK(cs_coinjoin, m_helps_others = false; m_help_coin.reset());
        m_clientman.HelpEnds();
        m_clientman.OwnSessionBegins();
    }
    return true;
}

bool CCoinJoinClientSession::PrepareDenominate(int nMinRounds, int nMaxRounds, std::string& strErrorRet, const std::vector<CTxDSIn>& vecTxDSIn, std::vector<std::pair<CTxDSIn, CTxOut> >& vecPSInOutPairsRet, bool fDryRun)
{
    AssertLockHeld(m_wallet->cs_wallet);

    if (!CoinJoin::IsValidDenomination(nSessionDenom)) {
        strErrorRet = "Incorrect session denom";
        return false;
    }
    CAmount nDenomAmount = CoinJoin::DenominationToAmount(nSessionDenom);

    // NOTE: No need to randomize order of inputs because they were
    // initially shuffled in CWallet::SelectTxDSInsByDenomination already.
    size_t nSteps{0};
    vecPSInOutPairsRet.clear();
    // Within an entry a script appears once: the masternode refuses a second one and charges the collateral. The
    // selector keeps scripts apart per round count only, so a range of round counts can meet one script twice.
    std::set<CScript> setScripts;

    // Try to add up to COINJOIN_ENTRY_MAX_SIZE of every needed denomination
    for (const auto& entry : vecTxDSIn) {
        if (nSteps >= COINJOIN_ENTRY_MAX_SIZE) break;
        if (entry.nRounds < nMinRounds || entry.nRounds > nMaxRounds) continue;
        if (!setScripts.insert(entry.prevPubKey).second) continue;

        CScript scriptDenom;
        if (fDryRun) {
            scriptDenom = CScript();
        } else {
            // randomly skip some inputs when we have at least one of the same denom already
            // TODO: make it adjustable via options/cmd-line params
            if (nSteps >= 1 && GetRandInt(5) == 0) {
                // still count it as a step to randomize number of inputs
                // if we have more than (or exactly) COINJOIN_ENTRY_MAX_SIZE of them
                ++nSteps;
                continue;
            }
            scriptDenom = keyHolderStorage.AddKey(m_wallet.get());
        }
        vecPSInOutPairsRet.emplace_back(entry, CTxOut(nDenomAmount, scriptDenom));
        // step is complete
        ++nSteps;
    }

    if (vecPSInOutPairsRet.empty()) {
        keyHolderStorage.ReturnAll();
        strErrorRet = "Can't prepare current denominated outputs";
        return false;
    }

    if (fDryRun) {
        return true;
    }

    for (const auto& [txDsIn, txDsOut] : vecPSInOutPairsRet) {
        LockCoin(txDsIn.prevout);
    }

    return true;
}

// Create collaterals by looping through inputs grouped by addresses
bool CCoinJoinClientSession::MakeCollateralAmounts()
{
    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    LOCK(m_wallet->cs_wallet);

    // NOTE: We do not allow txes larger than 100 kB, so we have to limit number of inputs here.
    // We still want to consume a lot of inputs to avoid creating only smaller denoms though.
    // Knowing that each CTxIn is at least 148 B big, 400 inputs should take 400 x ~148 B = ~60 kB.
    // This still leaves more than enough room for another data of typical MakeCollateralAmounts tx.
    std::vector<CompactTallyItem> vecTally = m_wallet->SelectCoinsGroupedByAddresses(false, false, true, 400);

    // Start from the smallest balances first to consume tiny amounts and cleanup UTXO a bit. The balances are v23.0.0's,
    // DFCN-scale candidates counted (CJ4-B2b), so the groups keep v23.0.0's order; a group of candidates only has nothing
    // to spend.
    std::sort(vecTally.begin(), vecTally.end(), [](const CompactTallyItem& a, const CompactTallyItem& b) {
        return a.nRankAmount < b.nRankAmount;
    });
    vecTally.erase(std::remove_if(vecTally.begin(), vecTally.end(),
                                  [](const CompactTallyItem& item) { return item.vecInputCoins.empty(); }),
                   vecTally.end());
    if (vecTally.empty()) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::MakeCollateralAmounts -- SelectCoinsGroupedByAddresses can't find any inputs!\n");
        return false;
    }

    // First try to use only non-denominated funds
    if (ranges::any_of(vecTally, [&](const auto& item) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
            return MakeCollateralAmounts(item, false);
        })) {
        return true;
    }

    // There should be at least some denominated funds we should be able to break in pieces to continue mixing
    if (ranges::any_of(vecTally, [&](const auto& item) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
            return MakeCollateralAmounts(item, true);
        })) {
        return true;
    }

    // If we got here then something is terribly broken actually
    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::MakeCollateralAmounts -- ERROR: Can't make collaterals!\n");
    return false;
}

// The DFCN-scale attempt's collateral maker (CJ4-B2b3, design note § 2): the groups listed and ordered as above, those
// holding a coin of an old amount left out, and the first pass only, so it never breaks an old denomination (a DFCN-scale
// candidate is never in what a group may spend). Without such funds it makes nothing, and the DFCN-scale amounts wait.
bool CCoinJoinClientSession::MakeCollateralAmountsOrdinary()
{
    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    LOCK(m_wallet->cs_wallet);

    std::vector<CompactTallyItem> vecTally = m_wallet->SelectCoinsGroupedByAddresses(false, false, true, 400);
    std::sort(vecTally.begin(), vecTally.end(), [](const CompactTallyItem& a, const CompactTallyItem& b) {
        return a.nRankAmount < b.nRankAmount;
    });
    vecTally.erase(std::remove_if(vecTally.begin(), vecTally.end(),
                                  [](const CompactTallyItem& item) {
                                      return item.vecInputCoins.empty() || item.fHasDenominated;
                                  }),
                   vecTally.end());

    if (ranges::any_of(vecTally, [&](const auto& item) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
            return MakeCollateralAmounts(item, false);
        })) {
        return true;
    }

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::MakeCollateralAmountsOrdinary -- no collateral from ordinary funds without an old denomination\n");
    return false;
}

// Split up large inputs or create fee sized inputs
bool CCoinJoinClientSession::MakeCollateralAmounts(const CompactTallyItem& tallyItem, bool fTryDenominated)
{
    // TODO: consider refactoring to remove duplicated code with CCoinJoinClientSession::CreateDenominated
    AssertLockHeld(m_wallet->cs_wallet);

    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    // Denominated input is always a single one, so we can check its amount directly and return early
    if (!fTryDenominated && tallyItem.vecInputCoins.size() == 1 && CoinJoin::IsDenominatedAmount(tallyItem.nAmount)) {
        return false;
    }

    // Skip single inputs that can be used as collaterals already
    if (tallyItem.vecInputCoins.size() == 1 && CoinJoin::IsCollateralAmount(tallyItem.nAmount)) {
        return false;
    }

    CTransactionBuilder txBuilder(*m_wallet, tallyItem);

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- Start %s\n", __func__, txBuilder.ToString());

    // Skip way too tiny amounts. Smallest we want is minimum collateral amount in a one output tx
    if (!txBuilder.CouldAddOutput(CoinJoin::GetCollateralAmount())) {
        return false;
    }

    int nCase{0}; // Just for debug logs
    if (txBuilder.CouldAddOutputs({CoinJoin::GetMaxCollateralAmount(), CoinJoin::GetCollateralAmount()})) {
        nCase = 1;
        // <case1>, see TransactionRecord::decomposeTransaction
        // Out1 == CoinJoin::GetMaxCollateralAmount()
        // Out2 >= CoinJoin::GetCollateralAmount()

        txBuilder.AddOutput(CoinJoin::GetMaxCollateralAmount());
        // Note, here we first add a zero amount output to get the remainder after all fees and then assign it
        CTransactionBuilderOutput* out = txBuilder.AddOutput();
        CAmount nAmountLeft = txBuilder.GetAmountLeft();
        // If remainder is denominated add one duff to the fee
        out->UpdateAmount(CoinJoin::IsDenominatedAmount(nAmountLeft) ? nAmountLeft - 1 : nAmountLeft);

    } else if (txBuilder.CouldAddOutputs({CoinJoin::GetCollateralAmount(), CoinJoin::GetCollateralAmount()})) {
        nCase = 2;
        // <case2>, see TransactionRecord::decomposeTransaction
        // Out1 CoinJoin::IsCollateralAmount()
        // Out2 CoinJoin::IsCollateralAmount()

        // First add two outputs to get the available value after all fees
        CTransactionBuilderOutput* out1 = txBuilder.AddOutput();
        CTransactionBuilderOutput* out2 = txBuilder.AddOutput();

        // Create two equal outputs from the available value. This adds one duff to the fee if txBuilder.GetAmountLeft() is odd.
        CAmount nAmountOutputs = txBuilder.GetAmountLeft() / 2;

        assert(CoinJoin::IsCollateralAmount(nAmountOutputs));

        out1->UpdateAmount(nAmountOutputs);
        out2->UpdateAmount(nAmountOutputs);

    } else { // still at least possible to add one CoinJoin::GetCollateralAmount() output
        nCase = 3;
        // <case3>, see TransactionRecord::decomposeTransaction
        // Out1 CoinJoin::IsCollateralAmount()
        // Out2 Skipped
        CTransactionBuilderOutput* out = txBuilder.AddOutput();
        out->UpdateAmount(txBuilder.GetAmountLeft());

        // Where the fee rate is so high that a second output costs more than twice the least collateral, the rest can be too much for this one.
        if (!CoinJoin::IsCollateralAmount(out->GetAmount())) {
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- No collateral amount at this fee rate: %s\n", __func__, txBuilder.ToString());
            return false;
        }
    }

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- Done with case %d: %s\n", __func__, nCase, txBuilder.ToString());

    // One duff can be left over. It goes to the fee, unless the rates for dust are set to next to nothing: then it is no dust.
    if (!txBuilder.IsDust(txBuilder.GetAmountLeft())) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- What is left over is no dust at these rates: %s\n", __func__, txBuilder.ToString());
        return false;
    }

    bilingual_str strResult;
    if (!txBuilder.Commit(strResult)) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- Commit failed: %s\n", __func__, strResult.original);
        return false;
    }

    m_clientman.UpdatedSuccessBlock();

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- txid: %s\n", __func__, strResult.original);

    return true;
}

bool CCoinJoinClientSession::CreateCollateralTransaction(CMutableTransaction& txCollateral, std::string& strReason,
                                                         const std::function<bool(const CTransaction&)>& takes)
{
    AssertLockHeld(m_wallet->cs_wallet);

    std::vector<COutput> vCoins;
    CCoinControl coin_control;
    coin_control.nCoinType = CoinType::ONLY_COINJOIN_COLLATERAL;

    m_wallet->AvailableCoins(vCoins, &coin_control);

    if (vCoins.empty()) {
        strReason = strprintf("%s requires a collateral transaction and could not locate an acceptable input!", gCoinJoinName);
        return false;
    }

    const auto& output = vCoins.at(GetRand(vCoins.size()));
    const CTxOut txout = output.tx->tx->vout[output.i];

    CMutableTransaction tx;
    tx.vin.emplace_back(output.tx->GetHash(), output.i);
    // The change's key is kept once the transaction is signed: the coin may be one of an address that is only watched.
    ReserveDestination reserveDest(m_wallet.get());

    // pay collateral charge in fees
    // NOTE: no need for protobump patch here,
    // CoinJoin::IsCollateralAmount in GetCollateralTxDSIn should already take care of this
    if (txout.nValue >= CoinJoin::GetCollateralAmount() * 2) {
        // make our change address
        CScript scriptChange;
        CTxDestination dest;
        // a wallet can have no address of its own for the change (one with imported external descriptors only)
        if (!reserveDest.GetReservedDestination(dest, true)) {
            strReason = "No address for the change of the collateral transaction!";
            return false;
        }
        scriptChange = GetScriptForDestination(dest);
        // return change
        tx.vout.emplace_back(txout.nValue - CoinJoin::GetCollateralAmount(), scriptChange);
    } else { // txout.nValue < CoinJoin::GetCollateralAmount() * 2
        // create dummy data output only and pay everything as a fee
        tx.vout.emplace_back(0, CScript() << OP_RETURN);
    }

    if (!m_wallet->SignTransaction(tx)) {
        strReason = "Unable to sign collateral transaction!";
        return false;
    }
    if (!takes(CTransaction(tx))) {
        strReason = "The collateral transaction is not valid!";
        return false;
    }

    reserveDest.KeepDestination();
    txCollateral = tx;
    return true;
}

//! Whether the coin can stake, by its amount and its address.
static bool CanStake(const CWallet& wallet, const CTxOut& txout) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet)
{
    const auto& range{Params().GetConsensus().stakeValueRange};
    if (txout.nValue < range[0] || txout.nValue > range[1]) return false;
    std::vector<std::vector<unsigned char>> solutions;
    const TxoutType type{Solver(txout.scriptPubKey, solutions)};
    return (type == TxoutType::PUBKEYHASH || type == TxoutType::PUBKEY) && !wallet.IsStakingExcluded(txout.scriptPubKey);
}

namespace {
//! The wallet's ordinary coins that it makes coins to mix of
struct OrdinaryMoney {
    std::vector<CoinJoin::CoinSource> sources;
    std::vector<std::pair<CTxDestination, std::vector<COutput>>> coins; // of each source, the largest first
};

//! By address, and there those that stake apart from the others. The wallet's own change counts before it is confirmed, too, as for the
//! small coins, but no coin with the amount of a masternode's collateral.
OrdinaryMoney GetOrdinaryMoney(const CWallet& wallet) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet)
{
    std::vector<COutput> coins;
    CCoinControl coin_control;
    coin_control.nCoinType = CoinType::ONLY_NONDENOMINATED;
    wallet.AvailableCoins(coins, &coin_control);
    std::map<std::pair<CTxDestination, bool>, std::vector<COutput>> by_address;
    std::set<CTxDestination> spared; // addresses that the maker of the small ones takes last
    for (const COutput& out : coins) {
        const CTxOut& txout{out.tx->tx->vout[out.i]};
        CTxDestination dest;
        if (!out.fSpendable || !out.fSolvable || !ExtractDestination(txout.scriptPubKey, dest)) continue;
        // The change goes to the address, which has to be the wallet's, too, also for a coin that pays to the key itself. And a key's: the
        // builder counts the fee for the change of one.
        if (!std::holds_alternative<PKHash>(dest) || !(wallet.IsMine(dest) & ISMINE_SPENDABLE)) continue;
        const bool staking{CanStake(wallet, txout)}, collateral{dmn_types::IsCollateralAmount(txout.nValue)};
        if (staking || collateral) spared.insert(dest);
        if (!collateral) by_address[{dest, staking}].push_back(out);
    }
    OrdinaryMoney money;
    std::map<CTxDestination, size_t> numbers;
    for (auto& [address, outs] : by_address) {
        const auto amount_of = [](const COutput& out) { return out.tx->tx->vout[out.i].nValue; };
        std::sort(outs.begin(), outs.end(), [&](const COutput& a, const COutput& b) { return amount_of(a) > amount_of(b); });
        CoinJoin::CoinSource source{/*staking=*/address.second, /*spared=*/spared.count(address.first) > 0, {}, numbers.emplace(address.first, numbers.size()).first->second};
        for (const COutput& out : outs) source.coins.push_back(amount_of(out));
        money.sources.push_back(std::move(source));
        money.coins.emplace_back(address.first, std::move(outs));
    }
    return money;
}
} // namespace

namespace {
//! The one address of the wallet that all the money of a transaction came from. None if there were others, or if it came out of the mixing.
std::optional<CTxDestination> GetOrigin(const CWallet& wallet, const CTransaction& tx) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet)
{
    std::optional<CTxDestination> origin;
    for (const CTxIn& txin : tx.vin) {
        const CWalletTx* const from{wallet.GetWalletTx(txin.prevout.hash)};
        if (from == nullptr || txin.prevout.n >= from->tx->vout.size()) return std::nullopt;
        const CTxOut& txout{from->tx->vout[txin.prevout.n]};
        CTxDestination dest;
        if (CoinJoin::IsKnownDenominationAmount(txout.nValue) || !(wallet.IsMine(txout) & ISMINE_SPENDABLE) || !ExtractDestination(txout.scriptPubKey, dest) ||
            !std::holds_alternative<PKHash>(dest) || !(wallet.IsMine(dest) & ISMINE_SPENDABLE) || (origin && !(*origin == dest))) {
            return std::nullopt;
        }
        origin = dest;
    }
    return origin;
}

//! The coins of 10.0001 that were never mixed and are free to go back, by the address that their money came from
std::map<CTxDestination, std::vector<COutPoint>> GetFreeUnmixedCoins(const CWallet& wallet) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet)
{
    std::map<CTxDestination, std::vector<COutPoint>> by_origin;
    if (!wallet.IsDfcnScaleMixingOpen() || wallet.GetMixingTarget().target < CoinJoin::LARGE_COINS_TARGET) return by_origin;
    // Where used addresses are avoided, what came back to one would not be spent any more.
    if (wallet.IsWalletFlagSet(WALLET_FLAG_AVOID_REUSE)) return by_origin;
    std::vector<COutput> coins;
    wallet.AvailableCoins(coins);
    std::map<uint256, std::optional<CTxDestination>> origins;
    for (const COutput& out : coins) {
        const COutPoint coin{out.tx->GetHash(), static_cast<uint32_t>(out.i)};
        if (out.tx->tx->vout[out.i].nValue != CoinJoin::GetStandardDenominations().front() || !out.fSpendable || !out.fSolvable || out.nDepth < 1 ||
            wallet.IsPromised(coin) || wallet.GetRealOutpointCoinJoinRounds(coin) != 0) {
            continue;
        }
        const auto [origin, is_new]{origins.try_emplace(coin.hash)};
        if (is_new) origin->second = GetOrigin(wallet, *out.tx->tx);
        if (origin->second) by_origin[*origin->second].push_back(coin);
    }
    return by_origin;
}

//! Pays these coins to this address, not signed. None if the wallet cannot make it so that nothing else is spent or paid.
CTransactionRef CreateReturn(CWallet& wallet, const CTxDestination& origin, const std::vector<COutPoint>& coins, CAmount amount, CAmount& fee) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet)
{
    const CScript script{GetScriptForDestination(origin)};
    CCoinControl coin_control;
    coin_control.fAllowOtherInputs = false;
    coin_control.fRequireAllInputs = true;
    coin_control.destChange = origin; // there is none, but without this a key would be taken for it
    for (const COutPoint& coin : coins) coin_control.Select(coin);
    CTransactionRef tx;
    int change_pos{-1};
    bilingual_str error;
    FeeCalculation fee_calculation;
    if (!wallet.CreateTransaction({{script, amount, /*fSubtractFeeFromAmount=*/true}}, tx, fee, change_pos, error, coin_control, fee_calculation, /*sign=*/false)) return nullptr;
    // What comes back is nothing that the wallet sets aside.
    if (change_pos != -1 || tx->vin.size() != coins.size() || tx->vout.size() != 1 || tx->vout[0].scriptPubKey != script || tx->vout[0].nValue != amount - fee ||
        CoinJoin::IsKnownDenominationOrCollateralAmount(tx->vout[0].nValue) || dmn_types::IsCollateralAmount(tx->vout[0].nValue)) return nullptr;
    return tx;
}
} // namespace

bool CCoinJoinClientManager::HasSession() const
{
    LOCK(cs_deqsessions);
    return std::any_of(deqSessions.begin(), deqSessions.end(), [](const auto& session) { return session.GetState() != POOL_STATE_IDLE && session.GetState() != POOL_STATE_ERROR; });
}

interfaces::CoinJoin::UnmixedCoins CCoinJoinClientManager::GetUnmixedCoins() const
{
    static constexpr size_t KEPT{50};      // about what a target with larger coins has for this amount
    static constexpr size_t WORTH_IT{100}; // of one address: that much money makes larger coins
    static constexpr size_t MOST{500};     // of a transaction of standard size
    const CAmount amount{CoinJoin::GetStandardDenominations().front()};
    interfaces::CoinJoin::UnmixedCoins plan;
    if (IsMixing() || HasSession() || !m_wallet->GetBroadcastTransactions()) return plan; // with -walletbroadcast=0 nobody would send what it makes
    LOCK(m_wallet->cs_wallet);
    const auto by_origin{GetFreeUnmixedCoins(*m_wallet)};
    std::vector<size_t> counts;
    for (const auto& [origin, coins] : by_origin) counts.push_back(coins.size());
    counts = CoinJoin::ChooseReturned(std::move(counts), KEPT, WORTH_IT);
    auto next{counts.begin()};
    for (const auto& [origin, coins] : by_origin) {
        const size_t count{*next++}, first{coins.size() - count};
        if (count == 0) continue;
        const size_t parts{(count + MOST - 1) / MOST};
        for (size_t part{0}; part < parts; ++part) {
            const std::vector<COutPoint> some(coins.begin() + first + count * part / parts, coins.begin() + first + count * (part + 1) / parts);
            const CAmount sum{static_cast<CAmount>(some.size()) * amount};
            CAmount fee{0};
            CTransactionRef tx{CreateReturn(*m_wallet, origin, some, sum, fee)};
            if (!tx) continue;
            plan.coins += some.size();
            plan.amount += sum;
            plan.fee += fee;
            plan.transactions.push_back(std::move(tx));
        }
    }
    // The other small coins of the wallet can fill the target so that it has no room for larger ones all the same.
    const CWallet::MixingTarget target{m_wallet->GetMixingTarget()};
    const auto balance{m_wallet->GetBalance()};
    const CAmount small_coins{balance.m_denominated_trusted + balance.m_denominated_untrusted_pending - plan.amount};
    const CoinJoin::LargeCoins larger{CoinJoin::PlanLargeCoins(target.target, CoinJoin::GetSmallTarget(target.target, small_coins), /*largest=*/WORTH_IT * 10 * COIN,
                                                               m_wallet->CountDfcnScaleCoins(target))};
    if (CoinJoin::GetLargePart(larger) == 0) return {};
    return plan;
}

bool CCoinJoinClientManager::ReturnUnmixedCoins(const interfaces::CoinJoin::UnmixedCoins& plan, bilingual_str& error)
{
    // No mixing and no session can begin before this returns: a command, an attempt of the wallet itself and a message of a masternode wait for the lock of
    // the managers, which the caller has (CoinJoinWalletManager::DoForClient).
    if (IsMixing() || HasSession()) {
        error = _("Mixing in progress…");
        return false;
    }
    for (const CTransactionRef& planned : plan.transactions) {
        // The wallet is asked anew each time: other threads have it in between, and had it while the user was asked.
        LOCK(m_wallet->cs_wallet);
        if (m_wallet->IsLocked(/*fForMixing=*/true)) {
            error = _("Wallet is locked.");
            return false;
        }
        std::set<COutPoint> free;
        for (const auto& [origin, coins] : GetFreeUnmixedCoins(*m_wallet)) free.insert(coins.begin(), coins.end());
        if (!std::all_of(planned->vin.begin(), planned->vin.end(), [&](const CTxIn& txin) { return free.count(txin.prevout) > 0; })) {
            error = Untranslated("One of the coins is not free any more.");
            return false;
        }
        CMutableTransaction mtx{*planned};
        if (!m_wallet->SignTransaction(mtx)) {
            error = _("Signing transaction failed");
            return false;
        }
        const CTransactionRef tx{MakeTransactionRef(std::move(mtx))};
        if (m_wallet->GetWalletTx(tx->GetHash()) != nullptr) { // one that was abandoned, say
            error = Untranslated("The wallet has this very transaction already.");
            return false;
        }
        const auto result{m_wallet->CommitTransaction(tx, {}, {}, &error)};
        if (result != CWallet::CommitResult::SUBMITTED && result != CWallet::CommitResult::RECORDED) {
            const bool free_again{result == CWallet::CommitResult::REJECTED && m_wallet->AbandonTransaction(tx->GetHash())};
            if (error.empty()) error = Untranslated(free_again ? "The transaction was not accepted. Its coins are free again." : "The transaction was not accepted. It is in the list of transactions.");
            return false;
        }
        {
            LOCK(m_returned_mutex);
            m_returned.push_back(tx->GetHash());
            m_returned_at = GetTime<std::chrono::seconds>();
        }
        WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::%s -- %d coins that were never mixed are ordinary money again: %s\n", __func__, tx->vin.size(), tx->GetHash().ToString());
    }
    return true;
}

bool CCoinJoinClientManager::WaitsForReturned() const
{
    LOCK2(m_wallet->cs_wallet, m_returned_mutex);
    if (GetTime<std::chrono::seconds>() - m_returned_at >= std::chrono::hours{1}) return false;
    return std::any_of(m_returned.begin(), m_returned.end(), [&](const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
        const CWalletTx* const wtx{m_wallet->GetWalletTx(hash)};
        return wtx != nullptr && !wtx->isAbandoned() && wtx->GetDepthInMainChain() == 0;
    });
}

int CCoinJoinClientManager::GetStakeLostPercent() const
{
    LOCK(m_wallet->cs_wallet);
    const auto bal{m_wallet->GetBalance()};
    const OrdinaryMoney money{GetOrdinaryMoney(*m_wallet)};
    std::vector<CoinJoin::CoinSource> sources{money.sources};
    if (bal.m_mine_immature > 0) {
        // What has just staked is there again within about an hour, and mixing goes on until then: it counts like the rest.
        std::map<CTxDestination, size_t> addresses;
        for (size_t i{0}; i < money.coins.size(); ++i) addresses[money.coins[i].first] = money.sources[i].address;
        for (const auto& [hash, wtx] : m_wallet->mapWallet) {
            if (!wtx.IsInMainChain() || wtx.GetBlocksToMaturity() == 0) continue;
            for (uint32_t i{0}; i < wtx.tx->vout.size(); ++i) {
                const CTxOut& txout{wtx.tx->vout[i]};
                CTxDestination dest;
                if (!(m_wallet->IsMine(txout) & ISMINE_SPENDABLE) || !CanStake(*m_wallet, txout) || dmn_types::IsCollateralAmount(txout.nValue) ||
                    m_wallet->IsLockedCoin(hash, i) || !ExtractDestination(txout.scriptPubKey, dest)) continue;
                const size_t address{addresses.emplace(dest, addresses.size()).first->second};
                for (auto& source : sources) source.spared |= source.address == address;
                sources.push_back({/*staking=*/true, /*spared=*/true, {txout.nValue}, address});
            }
        }
    }
    CAmount staking{0};
    for (const auto& source : sources) {
        if (source.staking) staking += std::accumulate(source.coins.begin(), source.coins.end(), CAmount{0});
    }
    if (staking <= 0) return 0;
    // As when an attempt is chosen
    const CWallet::MixingTarget mixing_target{m_wallet->GetMixingTarget()};
    const CAmount target{mixing_target.target};
    const CAmount small_coins{bal.m_denominated_trusted + bal.m_denominated_untrusted_pending};
    const CoinJoin::LargeCoins have{m_wallet->CountDfcnScaleCoins(mixing_target)};
    const bool open{m_wallet->IsDfcnScaleMixingOpen()}, large_coins{open && target >= CoinJoin::LARGE_COINS_TARGET};
    const auto& stakes{Params().GetConsensus().stakeValueRange};
    const CAmount lost{CoinJoin::GetStakeLost(std::move(sources), have, target, small_coins, stakes[0], stakes[1], large_coins,
                                              /*automatic=*/open && mixing_target.automatic)};
    return std::min<CAmount>(100, (lost * 100 + staking - 1) / staking); // rounded up: more than ten is more than a tenth
}

bool CCoinJoinClientSession::CreateLargeCoins(const CWallet::MixingTarget& mixing_target, CAmount& small_target, CAmount small_coins)
{
    AssertLockHeld(m_wallet->cs_wallet);

    if (!CCoinJoinClientOptions::IsEnabled()) return false; // turned off since the attempt began: the balance has no small coins then

    const CAmount target{mixing_target.target};
    const CoinJoin::LargeCoins have{m_wallet->CountDfcnScaleCoins(mixing_target)};
    small_target = CoinJoin::GetSmallTarget(target, small_coins, have); // if none are made here

    const OrdinaryMoney money{GetOrdinaryMoney(*m_wallet)};

    const auto next{CoinJoin::ChooseLargeCoinsTx(money.sources, have, target, small_coins, Params().GetConsensus().stakeValueRange[0], COINJOIN_DENOM_OUTPUTS_THRESHOLD)};
    if (!next) return false;

    CompactTallyItem item;
    item.txdest = money.coins[next->source].first;
    for (size_t i{0}; i < next->inputs; ++i) {
        const COutput& out{money.coins[next->source].second[i]};
        item.vecInputCoins.emplace_back(out.tx->tx, out.i);
        item.nAmount += out.tx->tx->vout[out.i].nValue;
    }
    CTransactionBuilder txBuilder(*m_wallet, item);
    bool mixable{true}; // whether the wallet can mix the coins: not if its new addresses are those of a pk() or an sh() descriptor
    const auto add = [&](CAmount amount) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
        const CTransactionBuilderOutput* const output{txBuilder.AddOutput(amount)};
        if (output == nullptr) return false;
        const CScript script{output->GetScript()};
        mixable &= script.IsPayToPublicKeyHash() && (m_wallet->IsMine(script) & ISMINE_SPENDABLE) != 0;
        return true;
    };
    // As the maker of the small ones, also a collateral if there is none: else it would be made of some other money before these are mixed.
    const bool collateral{!m_wallet->HasCollateralInputs() && add(CoinJoin::GetMaxCollateralAmount())};
    for (size_t i{0}; i < next->made.size(); ++i) {
        for (int64_t n{0}; n < next->made[i] && add(CoinJoin::LARGE_AMOUNTS[i]); ++n) {}
    }
    if (next->for_small > 0) add(next->for_small);
    // The change stays at the address of the coins, as an ordinary one.
    const auto ordinary = [](CAmount amount) {
        return amount >= CoinJoin::LARGE_COINS_REST && !CoinJoin::IsKnownDenominationAmount(amount) && !dmn_types::IsCollateralAmount(amount);
    };
    const int64_t first{collateral ? 1 : 0};
    int64_t outputs{txBuilder.CountOutputs()};
    while (outputs > first && !ordinary(txBuilder.GetChange())) txBuilder.KeepOutputs(--outputs);
    bilingual_str result;
    // Each output takes a key, as in CreateDenominated.
    if (outputs == first || !mixable || !m_clientman.HasSavedKeysFor(outputs) || !txBuilder.Commit(result)) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- nothing made: %s\n", __func__, result.original);
        return false;
    }

    m_clientman.UpdatedSuccessBlock();
    outputs -= first;
    CoinJoin::LargeCoins made{next->made};
    for (int64_t& coins : made) {
        coins = std::min(coins, outputs); // those that were kept
        outputs -= coins;
    }
    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- %d x 10000.1, %d x 1000.01, %d x 100.001, txid: %s\n", __func__, made[0], made[1], made[2], result.original);
    return true;
}

// Create denominations by looping through inputs grouped by addresses
bool CCoinJoinClientSession::CreateDenominated(CAmount nBalanceToDenominate, bool fSpareStakes)
{
    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    LOCK(m_wallet->cs_wallet);

    // NOTE: We do not allow txes larger than 100 kB, so we have to limit number of inputs here.
    // We still want to consume a lot of inputs to avoid creating only smaller denoms though.
    // Knowing that each CTxIn is at least 148 B big, 400 inputs should take 400 x ~148 B = ~60 kB.
    // This still leaves more than enough room for another data of typical CreateDenominated tx.
    std::vector<CompactTallyItem> vecTally = m_wallet->SelectCoinsGroupedByAddresses(true, true, true, 400);

    // Start from the largest balances first to speed things up by creating txes with larger/largest denoms included. The
    // balances are v23.0.0's, DFCN-scale candidates counted (CJ4-B2b), so the groups keep v23.0.0's order; a group left
    // with less than the smallest denomination to spend is one v23.0.0 would not list for the wallet without them.
    std::sort(vecTally.begin(), vecTally.end(), [](const CompactTallyItem& a, const CompactTallyItem& b) {
        return a.nRankAmount > b.nRankAmount;
    });
    vecTally.erase(std::remove_if(vecTally.begin(), vecTally.end(),
                                  [](const CompactTallyItem& item) {
                                      return item.nAmount < CoinJoin::GetSmallestDenomination();
                                  }),
                   vecTally.end());
    if (vecTally.empty()) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::CreateDenominated -- SelectCoinsGroupedByAddresses can't find any inputs!\n");
        return false;
    }

    if (fSpareStakes) {
        // The coins of a group are all spent. So the groups that are enough and have none that stakes, or that has the amount of a masternode's
        // collateral, come before the others.
        const auto spared = [&](const CInputCoin& coin) EXCLUSIVE_LOCKS_REQUIRED(m_wallet->cs_wallet) {
            return CanStake(*m_wallet, coin.txout) || dmn_types::IsCollateralAmount(coin.txout.nValue);
        };
        std::stable_partition(vecTally.begin(), vecTally.end(), [&](const CompactTallyItem& item) {
            return CoinJoin::IsEnoughForSmallCoins(item.nAmount, nBalanceToDenominate) && !ranges::any_of(item.vecInputCoins, spared);
        });
    }

    bool fCreateMixingCollaterals = !m_wallet->HasCollateralInputs();

    for (const auto& item : vecTally) {
        if (!CreateDenominated(nBalanceToDenominate, item, fCreateMixingCollaterals)) continue;
        return true;
    }

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::CreateDenominated -- failed!\n");
    return false;
}

// Create denominations
bool CCoinJoinClientSession::CreateDenominated(CAmount nBalanceToDenominate, const CompactTallyItem& tallyItem, bool fCreateMixingCollaterals)
{
    AssertLockHeld(m_wallet->cs_wallet);

    if (!CCoinJoinClientOptions::IsEnabled()) return false;

    // denominated input is always a single one, so we can check its amount directly and return early
    if (tallyItem.vecInputCoins.size() == 1 && CoinJoin::IsDenominatedAmount(tallyItem.nAmount)) {
        return false;
    }

    CTransactionBuilder txBuilder(*m_wallet, tallyItem);

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- Start %s\n", __func__, txBuilder.ToString());

    // ****** Add an output for mixing collaterals ************ /

    if (fCreateMixingCollaterals && !txBuilder.AddOutput(CoinJoin::GetMaxCollateralAmount())) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- Failed to add collateral output\n", __func__);
        return false;
    }

    // ****** Add outputs for denoms ************ /

    bool fAddFinal = true;
    auto denoms = CoinJoin::GetStandardDenominations();

    std::map<CAmount, int> mapDenomCount;
    for (auto nDenomValue : denoms) {
        mapDenomCount.insert(std::pair<CAmount, int>(nDenomValue, m_wallet->CountInputsWithAmount(nDenomValue)));
    }

    // Will generate outputs for the createdenoms up to coinjoinmaxdenoms per denom

    // This works in the way creating PS denoms has traditionally worked, assuming enough funds,
    // it will start with the smallest denom then create 11 of those, then go up to the next biggest denom create 11
    // and repeat. Previously, once the largest denom was reached, as many would be created were created as possible and
    // then any remaining was put into a change address and denominations were created in the same manner a block later.
    // Now, in this system, so long as we don't reach COINJOIN_DENOM_OUTPUTS_THRESHOLD outputs the process repeats in
    // the same transaction, creating up to nCoinJoinDenomsHardCap per denomination in a single transaction.

    while (txBuilder.CouldAddOutput(CoinJoin::GetSmallestDenomination()) && txBuilder.CountOutputs() < COINJOIN_DENOM_OUTPUTS_THRESHOLD) {
        const int outputs_before{txBuilder.CountOutputs()};
        for (auto it = denoms.rbegin(); it != denoms.rend(); ++it) {
            CAmount nDenomValue = *it;
            auto currentDenomIt = mapDenomCount.find(nDenomValue);

            int nOutputs = 0;

            const auto& strFunc = __func__;
            auto needMoreOutputs = [&]() {
                if (txBuilder.CouldAddOutput(nDenomValue)) {
                    if (fAddFinal && nBalanceToDenominate > 0 && nBalanceToDenominate < nDenomValue) {
                        fAddFinal = false; // add final denom only once, only the smalest possible one
                        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 1 - FINAL - nDenomValue: %f, nBalanceToDenominate: %f, nOutputs: %d, %s\n",
                                                     strFunc, (float) nDenomValue / COIN, (float) nBalanceToDenominate / COIN, nOutputs, txBuilder.ToString());
                        return true;
                    } else if (nBalanceToDenominate >= nDenomValue) {
                        return true;
                    }
                }
                return false;
            };

            // add each output up to 11 times or until it can't be added again or until we reach nCoinJoinDenomsGoal
            while (needMoreOutputs() && nOutputs <= 10 && currentDenomIt->second < CCoinJoinClientOptions::GetDenomsGoal()) {
                // Add output and subtract denomination amount
                if (txBuilder.AddOutput(nDenomValue)) {
                    ++nOutputs;
                    ++currentDenomIt->second;
                    nBalanceToDenominate -= nDenomValue;
                    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 1 - nDenomValue: %f, nBalanceToDenominate: %f, nOutputs: %d, %s\n",
                                                 __func__, (float) nDenomValue / COIN, (float) nBalanceToDenominate / COIN, nOutputs, txBuilder.ToString());
                } else {
                    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 1 - Error: AddOutput failed for nDenomValue: %f, nBalanceToDenominate: %f, nOutputs: %d, %s\n",
                                                 __func__, (float) nDenomValue / COIN, (float) nBalanceToDenominate / COIN, nOutputs, txBuilder.ToString());
                    return false;
                }

            }

            if (txBuilder.GetAmountLeft() == 0 || nBalanceToDenominate <= 0) break;
        }

        bool finished = true;
        for (const auto& [denom, count] : mapDenomCount) {
            // Check if this specific denom could use another loop, check that there aren't nCoinJoinDenomsGoal of this
            // denom and that our nValueLeft/nBalanceToDenominate is enough to create one of these denoms, if so, loop again.
            if (count < CCoinJoinClientOptions::GetDenomsGoal() && txBuilder.CouldAddOutput(denom) && nBalanceToDenominate > 0) {
                finished = false;
                WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 1 - NOT finished - nDenomValue: %f, count: %d, nBalanceToDenominate: %f, %s\n",
                                             __func__, (float) denom / COIN, count, (float) nBalanceToDenominate / COIN, txBuilder.ToString());
                break;
            }
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 1 - FINISHED - nDenomValue: %f, count: %d, nBalanceToDenominate: %f, %s\n",
                                         __func__, (float) denom / COIN, count, (float) nBalanceToDenominate / COIN, txBuilder.ToString());
        }

        // A pass that added nothing is the last one too: what is left to denominate is below every denomination that is
        // still short of the goal, and fAddFinal is used up. Every further pass would find the same.
        if (finished || txBuilder.CountOutputs() == outputs_before) break;
    }

    // Now that nCoinJoinDenomsGoal worth of each denom have been created or the max number of denoms given the value of the input, do something with the remainder.
    if (txBuilder.CouldAddOutput(CoinJoin::GetSmallestDenomination()) && nBalanceToDenominate >= CoinJoin::GetSmallestDenomination() && txBuilder.CountOutputs() < COINJOIN_DENOM_OUTPUTS_THRESHOLD) {
        CAmount nLargestDenomValue = denoms.front();

        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 2 - Process remainder: %s\n", __func__, txBuilder.ToString());

        auto countPossibleOutputs = [&](CAmount nAmount) -> int {
            std::vector<CAmount> vecOutputs;
            while (true) {
                // Create a potential output
                vecOutputs.push_back(nAmount);
                if (!txBuilder.CouldAddOutputs(vecOutputs) || txBuilder.CountOutputs() + vecOutputs.size() > COINJOIN_DENOM_OUTPUTS_THRESHOLD) {
                    // If it's not possible to add it due to insufficient amount left or total number of outputs exceeds
                    // COINJOIN_DENOM_OUTPUTS_THRESHOLD drop the output again and stop trying.
                    vecOutputs.pop_back();
                    break;
                }
            }
            return static_cast<int>(vecOutputs.size());
        };

        // Go big to small
        for (auto nDenomValue : denoms) {
            if (nBalanceToDenominate <= 0) break;
            int nOutputs = 0;

            // Number of denoms we can create given our denom and the amount of funds we have left
            int denomsToCreateValue = countPossibleOutputs(nDenomValue);
            // Prefer overshooting the target balance by larger denoms (hence `+1`) instead of a more
            // accurate approximation by many smaller denoms. This is ok because when we get here we
            // should have nCoinJoinDenomsGoal of each smaller denom already. Also, without `+1`
            // we can end up in a situation when there is already nCoinJoinDenomsHardCap of smaller
            // denoms, yet we can't mix the remaining nBalanceToDenominate because it's smaller than
            // nDenomValue (and thus denomsToCreateBal == 0), so the target would never get reached
            // even when there is enough funds for that.
            const CAmount denomsToCreateBal{(nBalanceToDenominate / nDenomValue) + 1};
            // Use the smaller value. The other one can be more than an int holds, for a small denomination and a large target.
            const int denomsToCreate{static_cast<int>(std::min<CAmount>(denomsToCreateValue, denomsToCreateBal))};
            WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 2 - nBalanceToDenominate: %f, nDenomValue: %f, denomsToCreateValue: %d, denomsToCreateBal: %d\n",
                                         __func__, (float) nBalanceToDenominate / COIN, (float) nDenomValue / COIN, denomsToCreateValue, denomsToCreateBal);
            auto it = mapDenomCount.find(nDenomValue);
            for (const auto i : irange::range(denomsToCreate)) {
                // Never go above the cap unless it's the largest denom
                if (nDenomValue != nLargestDenomValue && it->second >= CCoinJoinClientOptions::GetDenomsHardCap()) break;

                // Increment helpers, add output and subtract denomination amount
                if (txBuilder.AddOutput(nDenomValue)) {
                    nOutputs++;
                    it->second++;
                    nBalanceToDenominate -= nDenomValue;
                } else {
                    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 2 - Error: AddOutput failed at %d/%d, %s\n", __func__, i + 1, denomsToCreate, txBuilder.ToString());
                    break;
                }
                WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 2 - nDenomValue: %f, nBalanceToDenominate: %f, nOutputs: %d, %s\n",
                                             __func__, (float) nDenomValue / COIN, (float) nBalanceToDenominate / COIN, nOutputs, txBuilder.ToString());
                if (txBuilder.CountOutputs() >= COINJOIN_DENOM_OUTPUTS_THRESHOLD) break;
            }
            if (txBuilder.CountOutputs() >= COINJOIN_DENOM_OUTPUTS_THRESHOLD) break;
        }
    }

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 3 - nBalanceToDenominate: %f, %s\n", __func__, (float) nBalanceToDenominate / COIN, txBuilder.ToString());

    for (const auto& [denom, count] : mapDenomCount) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- 3 - DONE - nDenomValue: %f, count: %d\n", __func__, (float) denom / COIN, count);
    }

    // No reasons to create mixing collaterals if we can't create denoms to mix
    if ((fCreateMixingCollaterals && txBuilder.CountOutputs() == 1) || txBuilder.CountOutputs() == 0) {
        return false;
    }

    // What is left at the address is no large coin to mix: that would count for the target, and would not stake.
    if (txBuilder.CountOutputs() > (fCreateMixingCollaterals ? 2 : 1) &&
        CoinJoin::IsDfcnScaleDenomination(CoinJoin::AmountToDenomination(txBuilder.GetChange()))) {
        txBuilder.KeepOutputs(txBuilder.CountOutputs() - 1);
    }

    // Each output takes a key. Without enough of them in the last backup the next attempts make a new one first.
    if (!m_clientman.HasSavedKeysFor(txBuilder.CountOutputs())) {
        strAutoDenomResult = strprintf(_("Very low number of keys left: %d"), m_wallet->nKeysLeftSinceAutoBackup.load());
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- %s, %d needed\n", __func__, strAutoDenomResult.original, txBuilder.CountOutputs());
        return false;
    }

    bilingual_str strResult;
    if (!txBuilder.Commit(strResult)) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- Commit failed: %s\n", __func__, strResult.original);
        return false;
    }

    // use the same nCachedLastSuccessBlock as for DS mixing to prevent race
    m_clientman.UpdatedSuccessBlock();

    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::%s -- txid: %s\n", __func__, strResult.original);

    return true;
}

void CCoinJoinClientSession::RelayIn(const CCoinJoinEntry& entry, CConnman& connman) const
{
    if (!mixingMasternode) return;

    connman.ForNode(mixingMasternode->pdmnState->addr, [&entry, &connman, this](CNode* pnode) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::RelayIn -- found master, relaying message to %s\n",
                         pnode->addr.ToStringAddrPort());
        CNetMsgMaker msgMaker(pnode->GetCommonVersion());
        connman.PushMessage(pnode, msgMaker.Make(NetMsgType::DSVIN, entry));
        return true;
    });
}

void CCoinJoinClientSession::SetState(PoolState nStateNew)
{
    WalletCJLogPrint(m_wallet, "CCoinJoinClientSession::SetState -- nState: %d, nStateNew: %d\n", nState.load(), nStateNew);
    if (nStateNew == POOL_STATE_QUEUE) m_queue_ready = false;
    nState = nStateNew;
}

void CCoinJoinClientManager::UpdatedBlockTip(const CBlockIndex* pindex)
{
    nCachedBlockHeight = pindex->nHeight;
    WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::UpdatedBlockTip -- nCachedBlockHeight: %d\n", nCachedBlockHeight);
}

void CCoinJoinClientQueueManager::DoMaintenance()
{
    if (m_is_masternode) return; // no client-side mixing on masternodes

    if (!m_mn_sync.IsBlockchainSynced() || ShutdownRequested()) return;

    CheckQueue();
}

void CCoinJoinClientManager::DoMaintenance(ChainstateManager& chainman, CConnman& connman, const CTxMemPool& mempool)
{
    ReleaseUnspentInputs(); // also while CoinJoin is off
    CheckTimeout(/*help=*/true); // this, too, and while the node is not synced

    if (!CCoinJoinClientOptions::IsEnabled()) return;
    if (m_is_masternode) return; // no client-side mixing on masternodes

    if (!m_mn_sync.IsBlockchainSynced() || ShutdownRequested()) return;

    m_tick++;
    CheckTimeout(/*help=*/false);
    ProcessPendingDsaRequest(connman);
    if (m_do_auto_next_run == m_tick) {
        DoAutomaticDenominating(chainman, connman, mempool);
        m_do_auto_next_run = m_tick + COINJOIN_AUTO_TIMEOUT_MIN + GetRandInt(COINJOIN_AUTO_TIMEOUT_MAX - COINJOIN_AUTO_TIMEOUT_MIN);
    }
    UpdateActivity();
}

void CCoinJoinClientSession::GetJsonInfo(UniValue& obj) const
{
    assert(obj.isObject());
    if (mixingMasternode != nullptr) {
        assert(mixingMasternode->pdmnState);
        obj.pushKV("protxhash", mixingMasternode->proTxHash.ToString());
        obj.pushKV("outpoint", mixingMasternode->collateralOutpoint.ToStringShort());
        obj.pushKV("service", mixingMasternode->pdmnState->addr.ToStringAddrPort());
    }
    obj.pushKV("denomination", ValueFromAmount(CoinJoin::DenominationToAmount(nSessionDenom)));
    obj.pushKV("state", GetStateString());
    obj.pushKV("entries_count", GetEntriesCount());
}

void CCoinJoinClientManager::GetJsonInfo(UniValue& obj) const
{
    assert(obj.isObject());
    const bool running{IsMixing()};
    obj.pushKV("running", running);
    if (running) obj.pushKV("no_mix_since", m_wallet->m_no_mix_since.load());

    UniValue arrSessions(UniValue::VARR);
    AssertLockNotHeld(cs_deqsessions);
    LOCK(cs_deqsessions);
    for (const auto& session : deqSessions) {
        if (session.GetState() != POOL_STATE_IDLE) {
            UniValue objSession(UniValue::VOBJ);
            session.GetJsonInfo(objSession);
            arrSessions.push_back(objSession);
        }
    }
    obj.pushKV("sessions", arrSessions);
}

void CoinJoinWalletManager::Add(const std::shared_ptr<CWallet>& wallet)
{
    {
        LOCK(cs_wallet_manager_map);
        m_wallet_manager_map.try_emplace(wallet->GetName(),
                                         std::make_unique<CCoinJoinClientManager>(wallet, *this, m_dmnman, m_mn_metaman,
                                                                                  m_mn_sync, m_isman, m_queueman,
                                                                                  m_is_masternode));
        TellWhetherAlone();
    }
    if (!CCoinJoinClientOptions::IsEnabled()) return;
    DoForClient(wallet->GetName(), [](CCoinJoinClientManager& manager) {
        g_wallet_init_interface.InitCoinJoinSettings(manager);
    });
}

void CoinJoinWalletManager::DoMaintenance(CConnman& connman)
{
    LOCK(cs_wallet_manager_map);
    for (auto& [_, clientman] : m_wallet_manager_map) {
        clientman->DoMaintenance(m_chainman, connman, m_mempool);
    }
}

void CoinJoinWalletManager::Remove(const std::string& name)
{
    LOCK(cs_wallet_manager_map);
    m_wallet_manager_map.erase(name);
    TellWhetherAlone();
}

void CoinJoinWalletManager::TellWhetherAlone()
{
    for (auto& [_, clientman] : m_wallet_manager_map) clientman->SetAlone(m_wallet_manager_map.size() == 1);
}

std::optional<std::string> CoinJoinWalletManager::SetAmountUnlessMixing(const std::string& name, int amount) const
{
    LOCK(cs_wallet_manager_map);
    std::optional<std::string> mixing;
    for (const auto& [wallet, clientman] : m_wallet_manager_map) {
        if (clientman->IsMixing() && (!mixing || wallet == name)) mixing = wallet;
    }
    if (!mixing) CCoinJoinClientOptions::SetAmount(amount);
    return mixing;
}

void CoinJoinWalletManager::Flush(const std::string& name)
{
    DoForClient(name, [](CCoinJoinClientManager& manager) {
        manager.ResetPool();
        manager.StopMixing();
    });
}

CDeterministicMNCPtr CCoinJoinClientManager::GetRandomUsedMasternode()
{
    auto mnList = m_dmnman.GetListAtChainTip();
    size_t nCountEnabled = mnList.GetValidMNsCount();

    WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::%s -- %d masternodes to choose from\n", __func__, nCountEnabled);
    if (nCountEnabled < 1) {
        return nullptr;
    }

    // fill a vector
    std::vector<CDeterministicMNCPtr> vpMasternodesShuffled;
    vpMasternodesShuffled.reserve(nCountEnabled);
    mnList.ForEachMNShared(true, [&vpMasternodesShuffled](const CDeterministicMNCPtr& dmn) {
        vpMasternodesShuffled.emplace_back(dmn);
    });

    // shuffle pointers
    Shuffle(vpMasternodesShuffled.begin(), vpMasternodesShuffled.end(), FastRandomContext());

    // loop through
    for (const auto& dmn : vpMasternodesShuffled) {
        WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::%s -- found, masternode=%s\n", __func__, dmn->collateralOutpoint.ToStringShort());
        return dmn;
    }

    WalletCJLogPrint(m_wallet, "CCoinJoinClientManager::%s -- failed\n", __func__);
    return nullptr;
}
