// Copyright (c) 2018-2025 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <util/check.h>
#include <llmq/dkgsessionhandler.h>
#include <evo/cbtx.h>

#include <bls/bls.h>
#include <bls/bls_batchverifier.h>
#include <llmq/commitment.h>
#include <llmq/dkgsession.h>
#include <llmq/blockprocessor.h>
#include <llmq/debug.h>
#include <llmq/options.h>
#include <llmq/utils.h>

#include <evo/deterministicmns.h>

#include <deploymentstatus.h>
#include <masternode/node.h>
#include <chainparams.h>
#include <net_processing.h>
#include <validation.h>
#include <util/thread.h>
#include <util/underlying.h>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <exception>
#include <thread>

namespace llmq
{

CDKGSessionHandler::CDKGSessionHandler(CBLSWorker& _blsWorker, CChainState& chainstate, CDeterministicMNManager& dmnman,
                                       CDKGDebugManager& _dkgDebugManager, CDKGSessionManager& _dkgManager,
                                       CMasternodeMetaMan& mn_metaman, CQuorumBlockProcessor& _quorumBlockProcessor,
                                       const CActiveMasternodeManager* const mn_activeman, const CSporkManager& sporkman,
                                       const Consensus::LLMQParams& _params, int _quorumIndex) :
    blsWorker(_blsWorker),
    m_chainstate(chainstate),
    m_dmnman(dmnman),
    dkgDebugManager(_dkgDebugManager),
    dkgManager(_dkgManager),
    m_mn_metaman(mn_metaman),
    quorumBlockProcessor(_quorumBlockProcessor),
    m_mn_activeman(mn_activeman),
    m_sporkman(sporkman),
    params(_params),
    quorumIndex(_quorumIndex),
    curSession(std::make_unique<CDKGSession>(nullptr, _params, _blsWorker, dmnman, _dkgManager, _dkgDebugManager,
                                             m_mn_metaman, m_mn_activeman, sporkman)),
    pendingContributions(
        (size_t)_params.size * 2,
        MSG_QUORUM_CONTRIB), // we allow size*2 messages as we need to make sure we see bad behavior (double messages)
    pendingComplaints((size_t)_params.size * 2, MSG_QUORUM_COMPLAINT),
    pendingJustifications((size_t)_params.size * 2, MSG_QUORUM_JUSTIFICATION),
    pendingPrematureCommitments((size_t)_params.size * 2, MSG_QUORUM_PREMATURE_COMMITMENT)
{
    if (params.type == Consensus::LLMQType::LLMQ_NONE) {
        throw std::runtime_error("Can't initialize CDKGSessionHandler with LLMQ_NONE type.");
    }
}

CDKGSessionHandler::~CDKGSessionHandler() = default;

void CDKGPendingMessages::PushPendingMessage(NodeId from, const uint256& sender_protx,
                                             std::shared_ptr<CDataStream> pm, const uint256& hash)
{
    LOCK(cs_messages);

    // Check duplicates before the quota so resent hashes don't burn budget
    if (seenMessages.count(hash) != 0) {
        LogPrint(BCLog::LLMQ_DKG, "CDKGPendingMessages::%s -- already seen %s, peer=%d\n", __func__, hash.ToString(), from);
        return;
    }

    // Callers always pass an identity (the MNAuth gate for remote, our own
    // proTxHash for local); drop rather than share a null-keyed quota bucket
    if (!Assume(!sender_protx.IsNull())) {
        return;
    }
    auto& count = messagesPerProTx[sender_protx];
    if (count >= maxMessagesPerProTx) {
        // TODO ban?
        LogPrint(BCLog::LLMQ_DKG, "CDKGPendingMessages::%s -- too many messages from %s, peer=%d\n", __func__,
                 sender_protx.ToString(), from);
        return;
    }
    count++;

    seenMessages.emplace(hash);
    if (from == -1) {
        // Our own message must not wait behind the peers' messages already queued: it is relayed once processed
        pendingMessages.emplace_front(from, std::move(pm));
    } else {
        pendingMessages.emplace_back(from, std::move(pm));
    }
}

void CDKGPendingMessages::PushPendingMessage(NodeId from, const uint256& sender_protx, CDataStream& vRecv,
                                             PeerManager& peerman)
{
    // this will also consume the data, even if we bail out early
    auto pm = std::make_shared<CDataStream>(std::move(vRecv));

    CHashWriter hw(SER_GETHASH, 0);
    hw.write(AsWritableBytes(Span{*pm}));
    uint256 hash = hw.GetHash();

    if (from != -1) {
        WITH_LOCK(::cs_main, peerman.EraseObjectRequest(from, CInv(invType, hash)));
    }

    PushPendingMessage(from, sender_protx, std::move(pm), hash);
}

std::list<CDKGPendingMessages::BinaryMessage> CDKGPendingMessages::PopPendingMessages(size_t maxCount)
{
    LOCK(cs_messages);

    std::list<BinaryMessage> ret;
    while (!pendingMessages.empty() && ret.size() < maxCount) {
        ret.emplace_back(std::move(pendingMessages.front()));
        pendingMessages.pop_front();
    }

    return ret;
}

bool CDKGPendingMessages::HasSeen(const uint256& hash) const
{
    LOCK(cs_messages);
    return seenMessages.count(hash) != 0;
}

void CDKGPendingMessages::Misbehaving(const NodeId from, const int score, PeerManager& peerman)
{
    if (from == -1) return;
    peerman.Misbehaving(from, score, "invalid DKG message");
}

void CDKGPendingMessages::Clear()
{
    LOCK(cs_messages);
    pendingMessages.clear();
    messagesPerProTx.clear();
    seenMessages.clear();
}

//////

void CDKGSessionHandler::UpdatedBlockTip(const CBlockIndex* pindexNew)
{
    //AssertLockNotHeld(cs_main);
    LOCK(cs_phase_qhash);

    int quorumStageInt = (pindexNew->nHeight - quorumIndex) % params.dkgInterval;

    const CBlockIndex* pQuorumBaseBlockIndex = pindexNew->GetAncestor(pindexNew->nHeight - quorumStageInt);

    currentHeight = pindexNew->nHeight;
    quorumHash = pQuorumBaseBlockIndex->GetBlockHash();

    bool fNewPhase = (quorumStageInt % params.dkgPhaseBlocks) == 0;
    int phaseInt = quorumStageInt / params.dkgPhaseBlocks + 1;
    QuorumPhase oldPhase = phase;
    if (fNewPhase && phaseInt >= ToUnderlying(QuorumPhase::Initialized) && phaseInt <= ToUnderlying(QuorumPhase::Idle)) {
        phase = static_cast<QuorumPhase>(phaseInt);
    }

    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionHandler::%s -- %s qi[%d] currentHeight=%d, pQuorumBaseBlockIndex->nHeight=%d, oldPhase=%d, newPhase=%d\n", __func__,
             params.name, quorumIndex, currentHeight, pQuorumBaseBlockIndex->nHeight, ToUnderlying(oldPhase), ToUnderlying(phase));
}

namespace {

constexpr size_t DKG_MSG_PREFIX_SIZE = 1 + 32 + 32; // llmqType + quorumHash + proTxHash

// The framing walks below use throwing stream primitives; truncation anywhere
// surfaces as an exception CheckDKGMessageWireStructure turns into a reject.
// They return false on a params bound violation and true only when the whole
// payload was consumed. BLS encodings have fixed wire sizes, so the walks only
// establish that the bytes are present; decoding happens once, on the worker.

// Reads a DYNBITSET bounded by @p max_size and returns its bit count. Reuses
// ReadFixedBitSet -- the exact deserializer the typed path uses -- so
// truncation and padding-bit handling cannot diverge.
uint64_t ReadBoundedDynBitset(CDataStream& ds, size_t max_size)
{
    const uint64_t bit_count = ReadCompactSize(ds);
    if (bit_count > max_size) {
        throw std::ios_base::failure("dynamic bitset exceeds quorum size");
    }
    std::vector<bool> bits;
    ReadFixedBitSet(ds, bits, bit_count);
    return bit_count;
}

bool CheckContributionWireStructure(CDataStream& ds, const Consensus::LLMQParams& params)
{
    const size_t size = params.size > 0 ? static_cast<size_t>(params.size) : 0;
    const size_t min_size = params.minSize > 0 ? static_cast<size_t>(params.minSize) : 0;
    const size_t threshold = params.threshold > 0 ? static_cast<size_t>(params.threshold) : 0;

    ds.ignore(DKG_MSG_PREFIX_SIZE);
    if (ReadCompactSize(ds) != threshold) { // vvec
        return false;
    }
    ds.ignore(threshold * CBLSPublicKey::SerSize);
    ds.ignore(CBLSPublicKey::SerSize + 32); // IES ephemeralPubKey + ivSeed
    const uint64_t blob_count = ReadCompactSize(ds);
    // A quorum below minSize never forms, so a contribution carrying fewer
    // encrypted shares than that can never belong to a real session. (dash#7408)
    if (blob_count < min_size || blob_count > size) {
        return false;
    }
    for (uint64_t i = 0; i < blob_count; ++i) {
        ds.ignore(ReadCompactSize(ds)); // encrypted contribution blob
    }
    ds.ignore(CBLSSignature::SerSize);
    return ds.empty();
}

bool CheckComplaintWireStructure(CDataStream& ds, const Consensus::LLMQParams& params)
{
    const size_t size = params.size > 0 ? static_cast<size_t>(params.size) : 0;

    ds.ignore(DKG_MSG_PREFIX_SIZE);
    const uint64_t bad_members = ReadBoundedDynBitset(ds, size);
    const uint64_t complain_for_members = ReadBoundedDynBitset(ds, size);
    if (bad_members != complain_for_members) {
        return false;
    }
    ds.ignore(CBLSSignature::SerSize);
    return ds.empty();
}

bool CheckJustificationWireStructure(CDataStream& ds, const Consensus::LLMQParams& params)
{
    const size_t size = params.size > 0 ? static_cast<size_t>(params.size) : 0;

    ds.ignore(DKG_MSG_PREFIX_SIZE);
    const uint64_t contribution_count = ReadCompactSize(ds);
    if (contribution_count > size) {
        return false;
    }
    ds.ignore(contribution_count * (4 + CBLSSecretKey::SerSize)); // {u32 index, encrypted key share}
    ds.ignore(CBLSSignature::SerSize);
    return ds.empty();
}

bool CheckPrematureCommitmentWireStructure(CDataStream& ds, const Consensus::LLMQParams& params)
{
    const size_t size = params.size > 0 ? static_cast<size_t>(params.size) : 0;

    ds.ignore(DKG_MSG_PREFIX_SIZE);
    ReadBoundedDynBitset(ds, size); // validMembers
    // quorumPublicKey + quorumVvecHash + quorumSig + sig
    ds.ignore(CBLSPublicKey::SerSize + 32 + 2 * CBLSSignature::SerSize);
    return ds.empty();
}

} // namespace

size_t MaxDKGMessageSize(std::string_view msg_type, const Consensus::LLMQParams& params)
{
    constexpr size_t COMPACT = 5;          // max CompactSize for any realistic count
    constexpr size_t PREFIX = DKG_MSG_PREFIX_SIZE;
    constexpr size_t PUBKEY = BLS_CURVE_PUBKEY_SIZE; // 48
    constexpr size_t SIG = BLS_CURVE_SIG_SIZE;       // 96
    constexpr size_t SECKEY = BLS_CURVE_SECKEY_SIZE; // 32
    constexpr size_t BLOB = COMPACT + 128; // encrypted seckey blob, generous
    constexpr size_t SLACK = 1024;
    constexpr size_t HARD_CEILING = size_t{1} << 20; // 1 MiB

    const size_t size = params.size > 0 ? static_cast<size_t>(params.size) : 0;
    const size_t threshold = params.threshold > 0 ? static_cast<size_t>(params.threshold) : 0;

    size_t cap = 0;
    if (msg_type == NetMsgType::QCONTRIB) {
        // llmqType/quorumHash/proTxHash + vvec + contributions(IES) + sig
        cap = PREFIX + (COMPACT + threshold * PUBKEY) + (PUBKEY + 32 + COMPACT + size * BLOB) + SIG;
    } else if (msg_type == NetMsgType::QJUSTIFICATION) {
        // ... + contributions(index u32 + seckey) + sig
        cap = PREFIX + (COMPACT + size * (4 + SECKEY)) + SIG;
    } else if (msg_type == NetMsgType::QCOMPLAINT) {
        // ... + 2 dynamic bitsets (badMembers, complainForMembers) + sig
        cap = PREFIX + 2 * (COMPACT + (size + 7) / 8) + SIG;
    } else if (msg_type == NetMsgType::QPCOMMITMENT) {
        // ... + validMembers bitset + quorumPublicKey + quorumVvecHash + quorumSig + sig
        cap = PREFIX + (COMPACT + (size + 7) / 8) + PUBKEY + 32 + 2 * SIG;
    } else {
        return HARD_CEILING;
    }
    cap += SLACK;
    return cap < HARD_CEILING ? cap : HARD_CEILING;
}

bool CheckDKGMessageWireStructure(std::string_view msg_type, const CDataStream& payload,
                                  const Consensus::LLMQParams& params)
{
    // Walk a copy so the caller's read position (and the bytes backing its
    // retention hash) survive. The copy is a memcpy bounded by the size cap
    // applied just before this call -- negligible next to the BLS point
    // decompression that deserializing the payload here would have cost.
    CDataStream ds{payload};
    try {
        if (msg_type == NetMsgType::QCONTRIB) {
            return CheckContributionWireStructure(ds, params);
        } else if (msg_type == NetMsgType::QCOMPLAINT) {
            return CheckComplaintWireStructure(ds, params);
        } else if (msg_type == NetMsgType::QJUSTIFICATION) {
            return CheckJustificationWireStructure(ds, params);
        } else if (msg_type == NetMsgType::QPCOMMITMENT) {
            return CheckPrematureCommitmentWireStructure(ds, params);
        }
    } catch (const std::exception&) {
    }
    return false;
}

CInv GetDKGMessageInv(std::string_view msg_type, const CDataStream& payload)
{
    int inv_type{0};
    if (msg_type == NetMsgType::QCONTRIB) {
        inv_type = MSG_QUORUM_CONTRIB;
    } else if (msg_type == NetMsgType::QCOMPLAINT) {
        inv_type = MSG_QUORUM_COMPLAINT;
    } else if (msg_type == NetMsgType::QJUSTIFICATION) {
        inv_type = MSG_QUORUM_JUSTIFICATION;
    } else if (msg_type == NetMsgType::QPCOMMITMENT) {
        inv_type = MSG_QUORUM_PREMATURE_COMMITMENT;
    }
    CHashWriter hw(SER_GETHASH, 0);
    hw.write(AsBytes(Span{payload}));
    return CInv(inv_type, hw.GetHash());
}

bool IsUselessAnswer(PeerManager& peerman, const CNode& pfrom, std::string_view msg_type, const CDataStream& payload, const Consensus::LLMQParams& params)
{
    if (payload.size() > MaxDKGMessageSize(msg_type, params)) return false;
    const CInv inv{GetDKGMessageInv(msg_type, payload)};
    return WITH_LOCK(::cs_main, return peerman.ConsumeUselessGetDataResponse(pfrom.GetId(), inv));
}

void CDKGSessionHandler::ProcessMessage(const CNode& pfrom, PeerManager& peerman, const std::string& msg_type,
                                        CDataStream& vRecv)
{
    // DKG messages are relayed only among quorum members and carry
    // attacker-controlled payloads, so they must originate from an
    // MNAuth-verified masternode -- and that identity, not the transient
    // NodeId, keys the retention quota, so reconnecting under a fresh id
    // cannot refill it. (dash#7583, adapted; the verified-origin gate ships
    // with it because the quota key must never be null.)
    const uint256 sender_protx = pfrom.GetVerifiedProRegTxHash();
    if (sender_protx.IsNull()) {
        // A peer whose proof is still held, as it came while this node was syncing, only answers what it was asked for.
        if (!IsUselessAnswer(peerman, pfrom, msg_type, vRecv, params)) peerman.Misbehaving(pfrom.GetId(), 10, "DKG message from non-verified peer");
        return;
    }

    // Reject oversized payloads before any deserialization or retention. A
    // well-formed DKG message is bounded by quorum params; anything larger is an
    // amplification attempt against the per-proTx pending queue.
    if (vRecv.size() > MaxDKGMessageSize(msg_type, params)) {
        peerman.Misbehaving(pfrom.GetId(), 100, "oversized DKG message");
        return;
    }

    // Framing-only pre-validation before retention; BLS decoding happens
    // exactly once, on the DKG phase-handler thread, after retention.
    if (!CheckDKGMessageWireStructure(msg_type, vRecv, params)) {
        peerman.Misbehaving(pfrom.GetId(), 100, "malformed DKG message");
        return;
    }

    // DKG messages are only ever sent in reply to a GETDATA (see ProcessGetData), so one we never
    // asked this peer for was pushed at us and must not reach the pending queues, where it would be
    // retained until a worker gets around to verifying its signature. A bare announcement
    // deliberately does not qualify: it would let the peer authorise its own payload by sending INV
    // first.
    //
    // This check runs last so that every pre-existing rejection above -- and the heavier penalty it
    // carries -- is unchanged. It therefore bounds retention and signature verification, not the
    // parsing and structural validation above, which an unsolicited sender still gets to trigger.
    // (dash#7484, adapted)
    {
        // Same hash the pending queue will key retention on: the whole remaining payload.
        const CInv inv{GetDKGMessageInv(msg_type, vRecv)};
        if (WITH_LOCK(::cs_main, return peerman.ConsumeGetDataResponse(pfrom.GetId(), inv)) == GetDataResponse::UNREQUESTED) {
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionHandler -- received unrequested %s %s, peer=%d\n", msg_type,
                     inv.hash.ToString(), pfrom.GetId());
            peerman.Misbehaving(pfrom.GetId(), UNREQUESTED_OBJECT_MISBEHAVIOR_SCORE, "unrequested DKG message");
            return;
        }
    }

    // We don't handle messages in the calling thread as deserialization/processing of these would block everything
    if (msg_type == NetMsgType::QCONTRIB) {
        pendingContributions.PushPendingMessage(pfrom.GetId(), sender_protx, vRecv, peerman);
    } else if (msg_type == NetMsgType::QCOMPLAINT) {
        pendingComplaints.PushPendingMessage(pfrom.GetId(), sender_protx, vRecv, peerman);
    } else if (msg_type == NetMsgType::QJUSTIFICATION) {
        pendingJustifications.PushPendingMessage(pfrom.GetId(), sender_protx, vRecv, peerman);
    } else if (msg_type == NetMsgType::QPCOMMITMENT) {
        pendingPrematureCommitments.PushPendingMessage(pfrom.GetId(), sender_protx, vRecv, peerman);
    }
}

void CDKGSessionHandler::StartThread(CConnman& connman, PeerManager& peerman)
{
    if (phaseHandlerThread.joinable()) {
        throw std::runtime_error("Tried to start an already started CDKGSessionHandler thread.");
    }

    m_thread_name = strprintf("llmq-%d-%d", ToUnderlying(params.type), quorumIndex);
    phaseHandlerThread = std::thread(&util::TraceThread, m_thread_name.c_str(),
                                     [this, &connman, &peerman] { PhaseHandlerThread(connman, peerman); });
}

void CDKGSessionHandler::StopThread()
{
    stopRequested = true;
    if (phaseHandlerThread.joinable()) {
        phaseHandlerThread.join();
    }
}

bool CDKGSessionHandler::InitNewQuorum(const CBlockIndex* pQuorumBaseBlockIndex)
{
    if (!DeploymentDIP0003Enforced(pQuorumBaseBlockIndex->nHeight, Params().GetConsensus())) {
        return false;
    }

    auto session = std::make_unique<CDKGSession>(pQuorumBaseBlockIndex, params, blsWorker, m_dmnman, dkgManager,
                                                 dkgDebugManager, m_mn_metaman, m_mn_activeman, m_sporkman);

    // The fresh session replaces the previous one on every path, also when it does not form or its
    // initialization fails or throws, so a retired type keeps nothing; it is prepared before anyone else
    // can reach it.
    const char* const func{__func__}; // the log lines keep naming this function, not the lambda
    return PublishSession(std::move(session), [&](CDKGSession& fresh) {
        // A type that does not form at this cycle -- never on this network, or past its formation
        // end -- has no members by design, and that is not a failure. Same gate as the member list.
        if (!IsQuorumTypeEnabled(params.type, pQuorumBaseBlockIndex->pprev)) {
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- height[%d] %s qi[%d] does not form at this height\n", func,
                     pQuorumBaseBlockIndex->nHeight, params.name, quorumIndex);
            return false;
        }

        if (!fresh.Init(m_mn_activeman->GetProTxHash(), quorumIndex)) {
            LogPrintf("CDKGSessionManager::%s -- height[%d] quorum initialization failed for %s qi[%d]\n", func,
                      pQuorumBaseBlockIndex->nHeight, fresh.params.name, quorumIndex);
            return false;
        }

        LogPrintf("CDKGSessionManager::%s -- height[%d] quorum initialization OK for %s qi[%d]\n", func, pQuorumBaseBlockIndex->nHeight, fresh.params.name, quorumIndex);
        return true;
    });
}

bool CDKGSessionHandler::PublishSession(std::unique_ptr<CDKGSession> session,
                                        const std::function<bool(CDKGSession&)>& prepare)
{
    AssertLockNotHeld(cs_phase_qhash);
    bool prepared{false};
    std::exception_ptr error;
    try {
        prepared = prepare(*session);
    } catch (...) {
        error = std::current_exception();
    }
    {
        // The network threads read the current session under this lock (CDKGSessionManager::Get*), so
        // none of them is inside the previous one once the swap is done.
        LOCK(cs_phase_qhash);
        curSession.swap(session);
    }
    // The previous session, destroyed outside the lock.
    session.reset();
    if (error) std::rethrow_exception(error);
    return prepared;
}

std::pair<QuorumPhase, uint256> CDKGSessionHandler::GetPhaseAndQuorumHash() const
{
    LOCK(cs_phase_qhash);
    return std::make_pair(phase, quorumHash);
}

class AbortPhaseException : public std::exception {
};

void CDKGSessionHandler::WaitForNextPhase(std::optional<QuorumPhase> curPhase,
                                          QuorumPhase nextPhase,
                                          const uint256& expectedQuorumHash,
                                          const WhileWaitFunc& shouldNotWait) const
{
    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - starting, curPhase=%d, nextPhase=%d\n", __func__, params.name, quorumIndex, curPhase.has_value() ? ToUnderlying(*curPhase) : -1, ToUnderlying(nextPhase));

    while (true) {
        if (stopRequested) {
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - aborting due to stop/shutdown requested\n", __func__, params.name, quorumIndex);
            throw AbortPhaseException();
        }
        auto [_phase, _quorumHash] = GetPhaseAndQuorumHash();
        if (!expectedQuorumHash.IsNull() && _quorumHash != expectedQuorumHash) {
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - aborting due unexpected expectedQuorumHash change\n", __func__, params.name, quorumIndex);
            throw AbortPhaseException();
        }
        if (_phase == nextPhase) {
            break;
        }
        if (curPhase.has_value() && _phase != curPhase) {
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - aborting due unexpected phase change, _phase=%d, curPhase=%d\n", __func__, params.name, quorumIndex, ToUnderlying(_phase), curPhase.has_value() ? ToUnderlying(*curPhase) : -1);
            throw AbortPhaseException();
        }
        if (!shouldNotWait()) {
            UninterruptibleSleep(std::chrono::milliseconds{100});
        }
    }

    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - done, curPhase=%d, nextPhase=%d\n", __func__, params.name, quorumIndex, curPhase.has_value() ? ToUnderlying(*curPhase) : -1, ToUnderlying(nextPhase));

    if (nextPhase == QuorumPhase::Initialized) {
        dkgDebugManager.ResetLocalSessionStatus(params.type, quorumIndex);
    } else {
        dkgDebugManager.UpdateLocalSessionStatus(params.type, quorumIndex, [&](CDKGDebugSessionStatus& status) {
            bool changed = status.phase != nextPhase;
            status.phase = nextPhase;
            return changed;
        });
    }
}

void CDKGSessionHandler::WaitForNewQuorum(const uint256& oldQuorumHash) const
{
    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d]- starting\n", __func__, params.name, quorumIndex);

    while (true) {
        if (stopRequested) {
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - aborting due to stop/shutdown requested\n", __func__, params.name, quorumIndex);
            throw AbortPhaseException();
        }
        auto [_, _quorumHash] = GetPhaseAndQuorumHash();
        if (_quorumHash != oldQuorumHash) {
            break;
        }
        UninterruptibleSleep(std::chrono::milliseconds{100});
    }

    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - done\n", __func__, params.name, quorumIndex);
}

// Sleep some time to not fully overload the whole network
void CDKGSessionHandler::SleepBeforePhase(QuorumPhase curPhase,
                                          const uint256& expectedQuorumHash,
                                          double randomSleepFactor,
                                          const WhileWaitFunc& runWhileWaiting) const
{
    if (!curSession->AreWeMember()) {
        // Non-members do not participate and do not create any network load, no need to sleep.
        return;
    }

    if (Params().MineBlocksOnDemand()) {
        // On regtest, blocks can be mined on demand without any significant time passing between these.
        // We shouldn't wait before phases in this case.
        return;
    }

    // Two blocks can come very close to each other, this happens pretty regularly. We don't want to be
    // left behind and marked as a bad member. This means that we should not count the last block of the
    // phase as a safe one to keep sleeping, that's why we calculate the phase sleep time as a time of
    // the full phase minus one block here.
    double phaseSleepTime = (params.dkgPhaseBlocks - 1) * Params().GetConsensus().nPowTargetSpacing * 1000;
    // Expected phase sleep time per member
    double phaseSleepTimePerMember = phaseSleepTime / params.size;
    // Don't expect perfect block times and thus reduce the phase time to be on the secure side (caller chooses factor)
    double adjustedPhaseSleepTimePerMember = phaseSleepTimePerMember * randomSleepFactor;

    int64_t sleepTime = (int64_t)(adjustedPhaseSleepTimePerMember * curSession->GetMyMemberIndex().value_or(0));
    int64_t endTime = GetTimeMillis() + sleepTime;
    int heightTmp{currentHeight.load()};
    int heightStart{heightTmp};

    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - starting sleep for %d ms, curPhase=%d\n", __func__, params.name, quorumIndex, sleepTime, ToUnderlying(curPhase));

    while (GetTimeMillis() < endTime) {
        if (stopRequested) {
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - aborting due to stop/shutdown requested\n", __func__, params.name, quorumIndex);
            throw AbortPhaseException();
        }
        auto cur_height = currentHeight.load();
        if (cur_height > heightTmp) {
            // New block(s) just came in
            int64_t expectedBlockTime = (cur_height - heightStart) * Params().GetConsensus().nPowTargetSpacing * 1000;
            if (expectedBlockTime > sleepTime) {
                // Blocks came faster than we expected, jump into the phase func asap
                break;
            }
            heightTmp = cur_height;
        }
        if (WITH_LOCK(cs_phase_qhash, return phase != curPhase || quorumHash != expectedQuorumHash)) {
            // Something went wrong and/or we missed quite a few blocks and it's just too late now
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - aborting due unexpected phase/expectedQuorumHash change\n", __func__, params.name, quorumIndex);
            throw AbortPhaseException();
        }
        if (!runWhileWaiting()) {
            UninterruptibleSleep(std::chrono::milliseconds{100});
        }
    }

    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - done, curPhase=%d\n", __func__, params.name, quorumIndex, ToUnderlying(curPhase));
}

void CDKGSessionHandler::HandlePhase(QuorumPhase curPhase,
                                     QuorumPhase nextPhase,
                                     const uint256& expectedQuorumHash,
                                     double randomSleepFactor,
                                     const StartPhaseFunc& startPhaseFunc,
                                     const WhileWaitFunc& runWhileWaiting)
{
    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - starting, curPhase=%d, nextPhase=%d\n", __func__, params.name, quorumIndex, ToUnderlying(curPhase), ToUnderlying(nextPhase));

    SleepBeforePhase(curPhase, expectedQuorumHash, randomSleepFactor, runWhileWaiting);
    startPhaseFunc();
    WaitForNextPhase(curPhase, nextPhase, expectedQuorumHash, runWhileWaiting);

    LogPrint(BCLog::LLMQ_DKG, "CDKGSessionManager::%s -- %s qi[%d] - done, curPhase=%d, nextPhase=%d\n", __func__, params.name, quorumIndex, ToUnderlying(curPhase), ToUnderlying(nextPhase));
}

//! The senders of the items whose signature fails verified alone
static std::set<NodeId> SendersFailingAlone(const std::vector<DKGMessageSig>& items, bool legacyScheme)
{
    std::set<NodeId> ret;
    for (const auto& item : items) {
        if (ret.count(item.from) == 0 && !item.sig.VerifyInsecure(item.key, item.hash, legacyScheme)) {
            ret.emplace(item.from);
        }
    }
    return ret;
}

DKGMessageSigVerdict VerifyDKGMessageSigs(const std::vector<DKGMessageSig>& items, bool legacyScheme)
{
    DKGMessageSigVerdict verdict;
    if (items.empty()) {
        return verdict;
    }

    std::set<uint256> hashes;
    for (const auto& item : items) {
        // AggregateInsecure() asserts that both operands are valid; the caller leaves out what is not
        assert(item.sig.IsValid() && item.key.IsValid());
        if (!hashes.emplace(item.hash).second) {
            // can only happen in 2 cases:
            // 1. Someone sent us the same message twice but with differing signature, meaning that at least one of them
            //    must be invalid. In this case, we'd have to revert to single message verification nevertheless
            // 2. Someone managed to find a way to create two different binary representations of a message that deserializes
            //    to the same object representation. This would be some form of malleability. However, this shouldn't be
            //    possible as only deterministic/unique BLS signatures and very simple data types are involved
            verdict.bad = SendersFailingAlone(items, legacyScheme);
            verdict.punished = verdict.bad;
            return verdict;
        }
    }

    // This node's judgement: an item outside the subgroup alone, the others in a sum in which each has its own weight
    bool valid{true};
    {
        FastRandomContext rng;
        CBLSSignature weightedSig;
        std::vector<CBLSPublicKey> weightedKeys;
        std::vector<uint256> weightedHashes;
        for (const auto& item : items) {
            if (!item.sig.IsInSubgroup() || !item.key.IsInSubgroup()) {
                if (!item.sig.VerifyInsecure(item.key, item.hash, legacyScheme)) {
                    valid = false;
                    break;
                }
                continue;
            }
            const CBLSSecretKey weight{MakeBatchVerificationWeight(rng)};
            CBLSSignature sig{item.sig};
            sig.MulInsecure(weight);
            CBLSPublicKey key{item.key};
            key.MulInsecure(weight);
            if (weightedKeys.empty()) {
                weightedSig = sig;
            } else {
                weightedSig.AggregateInsecure(sig);
            }
            weightedKeys.emplace_back(key);
            weightedHashes.emplace_back(item.hash);
        }
        if (valid && !weightedKeys.empty()) {
            valid = weightedSig.VerifyInsecureAggregated(weightedKeys, weightedHashes, legacyScheme);
        }
    }
    if (valid) {
        return verdict;
    }

    // are all messages from the same node? if yes, take a short path: only him
    const bool oneSender{std::all_of(items.begin(), items.end(), [&](const auto& item) { return item.from == items.front().from; })};
    verdict.bad = oneSender ? std::set<NodeId>{items.front().from} : SendersFailingAlone(items, legacyScheme);
    if (verdict.bad.empty()) {
        return verdict;
    }

    // The judgement of a node without the weights: the signatures and keys summed as they came
    CBLSSignature sum{items.front().sig};
    std::vector<CBLSPublicKey> keys;
    std::vector<uint256> sumHashes;
    keys.reserve(items.size());
    sumHashes.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            sum.AggregateInsecure(items[i].sig);
        }
        keys.emplace_back(items[i].key);
        sumHashes.emplace_back(items[i].hash);
    }
    if (sum.VerifyInsecureAggregated(keys, sumHashes, legacyScheme)) {
        // Not seen among honest nodes: somebody built signatures whose errors cancel out
        LogPrint(BCLog::LLMQ, "%s -- %d bad senders pass the unweighted sum of the batch (%d messages): dropped, not punished\n",
                 __func__, verdict.bad.size(), items.size());
    } else {
        verdict.punished = verdict.bad;
    }
    return verdict;
}

// The senders whose messages are dropped, and those of them to punish (VerifyDKGMessageSigs). A message from an unknown
// member or with an invalid signature makes its sender bad and punished.
template<typename Message>
DKGMessageSigVerdict BatchVerifyMessageSigs(CDKGSession& session, const std::vector<std::pair<NodeId, std::shared_ptr<Message>>>& messages)
{
    DKGMessageSigVerdict verdict;
    std::vector<DKGMessageSig> items;
    items.reserve(messages.size());
    for (const auto& [nodeId, msg] : messages) {
        auto member = session.GetMember(msg->proTxHash);
        if (!member) {
            // should not happen as it was verified before
            verdict.bad.emplace(nodeId);
            verdict.punished.emplace(nodeId);
            continue;
        }

        // An invalid signature must never reach AggregateInsecure(), which asserts
        // that both operands are valid. Mark the sender bad and skip it instead of
        // aggregating it. This guard is mandatory: it covers every
        // message type the batch verifier is instantiated for, including those whose
        // per-message PreVerifyMessage does not (yet) reject invalid signatures.
        // A registered operator key is valid (the ProTx is checked); the key is guarded the same way all the same.
        const CBLSPublicKey& key{member->dmn->pdmnState->pubKeyOperator.Get()};
        if (!msg->sig.IsValid() || !key.IsValid()) {
            verdict.bad.emplace(nodeId);
            verdict.punished.emplace(nodeId);
            continue;
        }

        items.push_back(DKGMessageSig{nodeId, msg->GetSignHash(), msg->sig, key});
    }

    const DKGMessageSigVerdict sigs{VerifyDKGMessageSigs(items, bls::bls_legacy_scheme.load())};
    verdict.bad.insert(sigs.bad.begin(), sigs.bad.end());
    verdict.punished.insert(sigs.punished.begin(), sigs.punished.end());
    return verdict;
}

static void RelayInvToParticipants(const CDKGSession& session, const CConnman& connman, PeerManager& peerman,
                                   const CInv& inv)
{
    CDKGLogger logger(session, __func__, __LINE__);
    std::stringstream ss;
    const auto& relayMembers = session.RelayMembers();
    for (const auto& r : relayMembers) {
        ss << r.ToString().substr(0, 4) << " | ";
    }
    logger.Batch("RelayInvToParticipants inv[%s] relayMembers[%d] GetNodeCount[%d] GetNetworkActive[%d] "
                 "HasMasternodeQuorumNodes[%d] for quorumHash[%s] forMember[%s] relayMembers[%s]",
                 inv.ToString(), relayMembers.size(), connman.GetNodeCount(ConnectionDirection::Both),
                 connman.GetNetworkActive(),
                 connman.HasMasternodeQuorumNodes(session.GetParams().type, session.BlockIndex()->GetBlockHash()),
                 session.BlockIndex()->GetBlockHash().ToString(), session.ProTx().ToString().substr(0, 4), ss.str());

    std::stringstream ss2;
    connman.ForEachNode([&](const CNode* pnode) {
        if (pnode->qwatch ||
            (!pnode->GetVerifiedProRegTxHash().IsNull() && (relayMembers.count(pnode->GetVerifiedProRegTxHash()) != 0))) {
            peerman.PushInventory(pnode->GetId(), inv);
        }

        if (pnode->GetVerifiedProRegTxHash().IsNull()) {
            logger.Batch("node[%d:%s] not mn", pnode->GetId(), pnode->m_addr_name);
        } else if (relayMembers.count(pnode->GetVerifiedProRegTxHash()) == 0) {
            ss2 << pnode->GetVerifiedProRegTxHash().ToString().substr(0, 4) << " | ";
        }
    });
    logger.Batch("forMember[%s] NOTrelayMembers[%s]", session.ProTx().ToString().substr(0, 4), ss2.str());
    logger.Flush();
}

template <typename Message, int MessageType>
bool ProcessPendingMessageBatch(const CConnman& connman, CDKGSession& session, CDKGPendingMessages& pendingMessages,
                                PeerManager& peerman, size_t maxCount)
{
    auto msgs = pendingMessages.PopAndDeserializeMessages<Message>(maxCount);
    if (msgs.empty()) {
        return false;
    }

    std::vector<std::pair<NodeId, std::shared_ptr<Message>>> preverifiedMessages;
    preverifiedMessages.reserve(msgs.size());

    for (const auto& p : msgs) {
        const NodeId &nodeId = p.first;
        if (!p.second) {
            LogPrint(BCLog::LLMQ_DKG, "%s -- failed to deserialize message, peer=%d\n", __func__, nodeId);
            {
                pendingMessages.Misbehaving(nodeId, 100, peerman);
            }
            continue;
        }
        bool ban = false;
        if (!session.PreVerifyMessage(*p.second, ban)) {
            if (ban) {
                LogPrint(BCLog::LLMQ_DKG, "%s -- banning node due to failed preverification, peer=%d\n", __func__, nodeId);
                {
                    pendingMessages.Misbehaving(nodeId, 100, peerman);
                }
            }
            LogPrint(BCLog::LLMQ_DKG, "%s -- skipping message due to failed preverification, peer=%d\n", __func__, nodeId);
            continue;
        }
        preverifiedMessages.emplace_back(p);
    }
    if (preverifiedMessages.empty()) {
        return true;
    }

    const DKGMessageSigVerdict verdict{BatchVerifyMessageSigs(session, preverifiedMessages)};
    for (const NodeId nodeId : verdict.bad) {
        if (verdict.punished.count(nodeId) != 0) {
            LogPrint(BCLog::LLMQ_DKG, "%s -- failed to verify signature, peer=%d\n", __func__, nodeId);
            pendingMessages.Misbehaving(nodeId, 100, peerman);
        } else {
            LogPrint(BCLog::LLMQ_DKG, "%s -- failed to verify signature, dropped without a penalty, peer=%d\n", __func__, nodeId);
        }
    }

    for (const auto& p : preverifiedMessages) {
        const NodeId &nodeId = p.first;
        if (verdict.bad.count(nodeId)) {
            continue;
        }
        const std::optional<CInv> inv = session.ReceiveMessage(*p.second);
        if (inv) {
            RelayInvToParticipants(session, connman, peerman, *inv);
        }
    }

    return true;
}

void CDKGSessionHandler::HandleDKGRound(CConnman& connman, PeerManager& peerman)
{
    WaitForNextPhase(std::nullopt, QuorumPhase::Initialized);

    pendingContributions.Clear();
    pendingComplaints.Clear();
    pendingJustifications.Clear();
    pendingPrematureCommitments.Clear();
    uint256 curQuorumHash = WITH_LOCK(cs_phase_qhash, return quorumHash);

    const CBlockIndex* pQuorumBaseBlockIndex = WITH_LOCK(cs_main, return m_chainstate.m_blockman.LookupBlockIndex(curQuorumHash));

    if (!InitNewQuorum(pQuorumBaseBlockIndex)) {
        // This type does not form at this cycle, or it has too few members.
        WaitForNewQuorum(curQuorumHash);
        throw AbortPhaseException();
    }

    dkgDebugManager.UpdateLocalSessionStatus(params.type, quorumIndex, [&](CDKGDebugSessionStatus& status) {
        bool changed = status.phase != QuorumPhase::Initialized;
        status.phase = QuorumPhase::Initialized;
        return changed;
    });

    const auto tip_mn_list = m_dmnman.GetListAtChainTip();
    utils::EnsureQuorumConnections(params, connman, m_dmnman, m_sporkman, tip_mn_list, pQuorumBaseBlockIndex,
                                   curSession->myProTxHash, /* is_masternode = */ m_mn_activeman != nullptr);
    if (curSession->AreWeMember()) {
        utils::AddQuorumProbeConnections(params, connman, m_dmnman, m_mn_metaman, m_sporkman, tip_mn_list,
                                         pQuorumBaseBlockIndex, curSession->myProTxHash);
    }

    WaitForNextPhase(QuorumPhase::Initialized, QuorumPhase::Contribute, curQuorumHash);

    // Contribute
    auto fContributeStart = [this, &peerman]() { curSession->Contribute(pendingContributions, peerman); };
    auto fContributeWait = [this, &connman, &peerman] {
        return ProcessPendingMessageBatch<CDKGContribution, MSG_QUORUM_CONTRIB>(connman, *curSession,
                                                                                pendingContributions, peerman, 8);
    };
    HandlePhase(QuorumPhase::Contribute, QuorumPhase::Complain, curQuorumHash, 0.05, fContributeStart, fContributeWait);

    // Complain
    auto fComplainStart = [this, &connman, &peerman]() {
        curSession->VerifyAndComplain(connman, pendingComplaints, peerman);
    };
    auto fComplainWait = [this, &connman, &peerman] {
        return ProcessPendingMessageBatch<CDKGComplaint, MSG_QUORUM_COMPLAINT>(connman, *curSession, pendingComplaints,
                                                                               peerman, 8);
    };
    HandlePhase(QuorumPhase::Complain, QuorumPhase::Justify, curQuorumHash, 0.05, fComplainStart, fComplainWait);

    // Justify
    auto fJustifyStart = [this, &peerman]() { curSession->VerifyAndJustify(pendingJustifications, peerman); };
    auto fJustifyWait = [this, &connman, &peerman] {
        return ProcessPendingMessageBatch<CDKGJustification, MSG_QUORUM_JUSTIFICATION>(connman, *curSession,
                                                                                       pendingJustifications, peerman, 8);
    };
    HandlePhase(QuorumPhase::Justify, QuorumPhase::Commit, curQuorumHash, 0.05, fJustifyStart, fJustifyWait);

    // Commit
    auto fCommitStart = [this, &peerman]() { curSession->VerifyAndCommit(pendingPrematureCommitments, peerman); };
    auto fCommitWait = [this, &connman, &peerman] {
        return ProcessPendingMessageBatch<CDKGPrematureCommitment, MSG_QUORUM_PREMATURE_COMMITMENT>(
            connman, *curSession, pendingPrematureCommitments, peerman, 8);
    };
    HandlePhase(QuorumPhase::Commit, QuorumPhase::Finalize, curQuorumHash, 0.1, fCommitStart, fCommitWait);

    auto finalCommitments = curSession->FinalizeCommitments();
    for (const auto& fqc : finalCommitments) {
        if (auto inv_opt = quorumBlockProcessor.AddMineableCommitment(fqc); inv_opt.has_value()) {
            peerman.RelayInv(inv_opt.value());
        }
    }
}

void CDKGSessionHandler::PhaseHandlerThread(CConnman& connman, PeerManager& peerman)
{
    while (!stopRequested) {
        try {
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionHandler::%s -- %s qi[%d] - starting HandleDKGRound\n", __func__, params.name, quorumIndex);
            HandleDKGRound(connman, peerman);
        } catch (const CoinbaseChainlockReadError& e) {
            dkgDebugManager.UpdateLocalSessionStatus(params.type, quorumIndex, [&](CDKGDebugSessionStatus& status) {
                status.statusBits.aborted = true;
                return true;
            });
            LogPrintf("%s: abort current DKG round: local ChainLock history unavailable: %s\n", __func__, e.what());
            std::this_thread::sleep_for(std::chrono::milliseconds{100});
        } catch (AbortPhaseException& e) {
            dkgDebugManager.UpdateLocalSessionStatus(params.type, quorumIndex, [&](CDKGDebugSessionStatus& status) {
                status.statusBits.aborted = true;
                return true;
            });
            LogPrint(BCLog::LLMQ_DKG, "CDKGSessionHandler::%s -- %s qi[%d] - aborted current DKG session\n", __func__, params.name, quorumIndex);
        }
    }
}

bool CDKGSessionHandler::GetContribution(const uint256& hash, CDKGContribution& ret) const
{
    AssertLockHeld(cs_phase_qhash);
    LOCK(curSession->invCs);
    auto it = curSession->contributions.find(hash);
    if (it != curSession->contributions.end()) {
        ret = it->second;
        return true;
    }
    return false;
}

bool CDKGSessionHandler::GetComplaint(const uint256& hash, CDKGComplaint& ret) const
{
    AssertLockHeld(cs_phase_qhash);
    LOCK(curSession->invCs);
    auto it = curSession->complaints.find(hash);
    if (it != curSession->complaints.end()) {
        ret = it->second;
        return true;
    }
    return false;
}

bool CDKGSessionHandler::GetJustification(const uint256& hash, CDKGJustification& ret) const
{
    AssertLockHeld(cs_phase_qhash);
    LOCK(curSession->invCs);
    auto it = curSession->justifications.find(hash);
    if (it != curSession->justifications.end()) {
        ret = it->second;
        return true;
    }
    return false;
}

bool CDKGSessionHandler::GetPrematureCommitment(const uint256& hash, CDKGPrematureCommitment& ret) const
{
    AssertLockHeld(cs_phase_qhash);
    LOCK(curSession->invCs);
    auto it = curSession->prematureCommitments.find(hash);
    if (it != curSession->prematureCommitments.end() && curSession->validCommitments.count(hash)) {
        ret = it->second;
        return true;
    }
    return false;
}

} // namespace llmq
