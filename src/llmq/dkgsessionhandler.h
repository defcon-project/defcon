// Copyright (c) 2018-2025 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_LLMQ_DKGSESSIONHANDLER_H
#define BITCOIN_LLMQ_DKGSESSIONHANDLER_H

#include <bls/bls.h>
#include <net.h> // for NodeId
#include <saltedhasher.h>

#include <atomic>
#include <functional>
#include <list>
#include <map>
#include <unordered_map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

class CActiveMasternodeManager;
class CBLSWorker;
class CBlockIndex;
class CChainState;
class CConnman;
class CDeterministicMNManager;
class CMasternodeMetaMan;
class CNode;
class CSporkManager;
class PeerManager;
struct DKGSessionHandlerTestAccess;

namespace llmq
{
class CDKGContribution;
class CDKGComplaint;
class CDKGJustification;
class CDKGPrematureCommitment;
class CDKGDebugManager;
class CDKGSession;
class CDKGSessionManager;
class CQuorumBlockProcessor;

enum class QuorumPhase {
    Initialized = 1,
    Contribute,
    Complain,
    Justify,
    Commit,
    Finalize,
    Idle,
};

//! A signed DKG message as the batch below judges it: its sender, the hash its sender's operator key signed, the
//! signature and that key
struct DKGMessageSig {
    NodeId from;
    uint256 hash;
    CBLSSignature sig;
    CBLSPublicKey key;
};

//! The senders whose messages a batch drops, and those of them that are punished
struct DKGMessageSigVerdict {
    std::set<NodeId> bad;
    std::set<NodeId> punished;
};

/**
 * Judges the signatures of a batch of DKG messages, each signature and key valid. A message passes when its signature
 * passes verified alone (and otherwise only by a chance of at most about 2^-128): a message whose signature and key are
 * both in the prime-order subgroup goes into a sum in which each message has its own secret weight, any other is
 * verified alone (bls/bls_batchverifier.h says why). If something fails, a sender is bad when all messages came from it,
 * or else when one of its messages fails alone; with a hash twice, each message is verified alone.
 *
 * A node without the weights sums the signatures as they came and takes the whole batch if that sum passes, and relays
 * its messages: nobody is punished for that. The bad senders are punished only when that sum fails too (or the batch
 * holds a hash twice), as they were before the weights.
 */
DKGMessageSigVerdict VerifyDKGMessageSigs(const std::vector<DKGMessageSig>& items, bool legacyScheme);

/**
 * Acts as a FIFO queue for incoming DKG messages. The reason we need this is that deserialization of these messages
 * is too slow to be processed in the main message handler thread. So, instead of processing them directly from the
 * main handler thread, we push them into a CDKGPendingMessages object and later pop+deserialize them in the DKG phase
 * handler thread.
 * A message of the node's own goes to the front of the queue.
 *
 * Each message type has it's own instance of this class.
 */
//! Upper bound on the serialized size of a well-formed DKG message of the given
//! type for the given quorum params. Used to reject oversized payloads at intake
//! before any deserialization or retention, which closes the low-cost memory
//! amplification window (a legitimate message is bounded by quorum params, far
//! below the transport cap). Generous slack is added and the result is clamped
//! to a hard ceiling so a future params change can never silently re-open the
//! full transport window. (adapted from upstream's NetDKG intake layer)
size_t MaxDKGMessageSize(std::string_view msg_type, const Consensus::LLMQParams& params);

//! The inv of a DKG message (QCONTRIB and the like) as it was announced: its hash is that of all that is left of the payload.
CInv GetDKGMessageInv(std::string_view msg_type, const CDataStream& payload);
//! Whether a DKG message that this node cannot use is what it has asked the peer for, once for each request. Not if it is larger than one can be
bool IsUselessAnswer(PeerManager& peerman, const CNode& pfrom, std::string_view msg_type, const CDataStream& payload, const Consensus::LLMQParams& params);

//! Framing-only pre-validation before retention: walks the payload's wire
//! structure against the quorum params without decoding a single BLS point --
//! decoding happens exactly once, on the DKG worker, after retention. Returns
//! false on any params bound violation, trailing bytes, or truncation.
bool CheckDKGMessageWireStructure(std::string_view msg_type, const CDataStream& payload,
                                  const Consensus::LLMQParams& params);

class CDKGPendingMessages
{
public:
    using BinaryMessage = std::pair<NodeId, std::shared_ptr<CDataStream>>;

private:
    const int invType;
    const size_t maxMessagesPerProTx;
    mutable Mutex cs_messages;
    std::list<BinaryMessage> pendingMessages GUARDED_BY(cs_messages);
    // Keyed by proTxHash rather than NodeId so the quota survives reconnects,
    // and cumulative for the round (not refunded on pop) so draining the
    // queue does not regain retention slots. MNAuth pins keys to registered
    // masternodes. (dash#7583, adapted)
    std::unordered_map<uint256, size_t, StaticSaltedHasher> messagesPerProTx GUARDED_BY(cs_messages);
    std::set<uint256> seenMessages GUARDED_BY(cs_messages);

public:
    explicit CDKGPendingMessages(size_t _maxMessagesPerProTx, int _invType) :
            invType(_invType), maxMessagesPerProTx(_maxMessagesPerProTx) {};

    /**
     * Enqueue a serialized DKG message. @p sender_protx keys the per-proTx
     * quota: the sender's MNAuth-verified proTxHash for remote messages, or
     * this node's own for messages it produced itself (@p from == -1). Drops
     * silently on quota overflow or duplicate hash; quota-dropped messages
     * are not marked seen, so another sender with budget can re-deliver
     * them.
     */
    void PushPendingMessage(NodeId from, const uint256& sender_protx, std::shared_ptr<CDataStream> pm,
                            const uint256& hash);
    //! Hashes the payload, routes the erase-request to PeerManager for real
    //! peers, then enqueues through the overload above.
    void PushPendingMessage(NodeId from, const uint256& sender_protx, CDataStream& vRecv, PeerManager& peerman);
    std::list<BinaryMessage> PopPendingMessages(size_t maxCount);
    bool HasSeen(const uint256& hash) const;
    void Misbehaving(NodeId from, int score, PeerManager& peerman);
    void Clear();

    template <typename Message>
    void PushPendingMessage(NodeId from, const uint256& sender_protx, Message& msg, PeerManager& peerman)
    {
        CDataStream ds(SER_NETWORK, PROTOCOL_VERSION);
        ds << msg;
        PushPendingMessage(from, sender_protx, ds, peerman);
    }

    // Might return nullptr messages, which indicates that deserialization failed for some reason
    template<typename Message>
    std::vector<std::pair<NodeId, std::shared_ptr<Message>>> PopAndDeserializeMessages(size_t maxCount)
    {
        auto binaryMessages = PopPendingMessages(maxCount);
        if (binaryMessages.empty()) {
            return {};
        }

        std::vector<std::pair<NodeId, std::shared_ptr<Message>>> ret;
        ret.reserve(binaryMessages.size());
        for (const auto& bm : binaryMessages) {
            auto msg = std::make_shared<Message>();
            try {
                *bm.second >> *msg;
            } catch (...) {
                msg = nullptr;
            }
            ret.emplace_back(std::make_pair(bm.first, std::move(msg)));
        }

        return ret;
    }
};

/**
 * Handles multiple sequential sessions of one specific LLMQ type. There is one instance of this class per LLMQ type.
 *
 * It internally starts the phase handler thread, which constantly loops and sequentially processes one session at a
 * time and waiting for the next phase if necessary.
 */
class CDKGSessionHandler
{
private:
    friend class CDKGSessionManager;
    friend struct ::DKGSessionHandlerTestAccess;

private:
    std::atomic<bool> stopRequested{false};

    CBLSWorker& blsWorker;
    CChainState& m_chainstate;
    CDeterministicMNManager& m_dmnman;
    CDKGDebugManager& dkgDebugManager;
    CDKGSessionManager& dkgManager;
    CMasternodeMetaMan& m_mn_metaman;
    CQuorumBlockProcessor& quorumBlockProcessor;
    const CActiveMasternodeManager* const m_mn_activeman;
    const CSporkManager& m_sporkman;
    const Consensus::LLMQParams params;
    const int quorumIndex;

    std::atomic<int> currentHeight {-1};
    mutable Mutex cs_phase_qhash;
    QuorumPhase phase GUARDED_BY(cs_phase_qhash) {QuorumPhase::Idle};
    uint256 quorumHash GUARDED_BY(cs_phase_qhash);

    // Written only by the phase handler thread, through PublishSession() and under cs_phase_qhash, so that
    // the thread may read it without the lock. Every other thread reaches it only under cs_phase_qhash (the
    // getters below), and a replaced session is destroyed after that lock is released.
    std::unique_ptr<CDKGSession> curSession;
    std::thread phaseHandlerThread;
    std::string m_thread_name;

    // Do not guard these, they protect their internals themselves
    CDKGPendingMessages pendingContributions;
    CDKGPendingMessages pendingComplaints;
    CDKGPendingMessages pendingJustifications;
    CDKGPendingMessages pendingPrematureCommitments;

public:
    CDKGSessionHandler(CBLSWorker& _blsWorker, CChainState& chainstate, CDeterministicMNManager& dmnman,
                       CDKGDebugManager& _dkgDebugManager, CDKGSessionManager& _dkgManager,
                       CMasternodeMetaMan& mn_metaman, CQuorumBlockProcessor& _quorumBlockProcessor,
                       const CActiveMasternodeManager* const mn_activeman,
                       const CSporkManager& sporkman, const Consensus::LLMQParams& _params, int _quorumIndex);
    ~CDKGSessionHandler();

    void UpdatedBlockTip(const CBlockIndex *pindexNew);
    void ProcessMessage(const CNode& pfrom, PeerManager& peerman, const std::string& msg_type, CDataStream& vRecv);

    void StartThread(CConnman& connman, PeerManager& peerman);
    void StopThread();

    bool GetContribution(const uint256& hash, CDKGContribution& ret) const EXCLUSIVE_LOCKS_REQUIRED(cs_phase_qhash);
    bool GetComplaint(const uint256& hash, CDKGComplaint& ret) const EXCLUSIVE_LOCKS_REQUIRED(cs_phase_qhash);
    bool GetJustification(const uint256& hash, CDKGJustification& ret) const EXCLUSIVE_LOCKS_REQUIRED(cs_phase_qhash);
    bool GetPrematureCommitment(const uint256& hash, CDKGPrematureCommitment& ret) const EXCLUSIVE_LOCKS_REQUIRED(cs_phase_qhash);

private:
    bool InitNewQuorum(const CBlockIndex* pQuorumBaseBlockIndex);
    /**
     * Prepares `session` with `prepare` and then makes it the current one on every path: when `prepare` returns
     * false, and when it throws, in which case the same exception is rethrown after the swap. The swap is done
     * under cs_phase_qhash, and the replaced session is destroyed after the lock is released.
     */
    bool PublishSession(std::unique_ptr<CDKGSession> session, const std::function<bool(CDKGSession&)>& prepare)
        EXCLUSIVE_LOCKS_REQUIRED(!cs_phase_qhash);

    std::pair<QuorumPhase, uint256> GetPhaseAndQuorumHash() const;

    using StartPhaseFunc = std::function<void()>;
    using WhileWaitFunc = std::function<bool()>;
    /**
     * @param curPhase current QuorumPhase
     * @param nextPhase next QuorumPhase
     * @param expectedQuorumHash expected QuorumHash, defaults to null
     * @param shouldNotWait function that returns bool, defaults to function that returns false. If the function returns false, we will wait in the loop, if true, we don't wait
     */
    void WaitForNextPhase(std::optional<QuorumPhase> curPhase, QuorumPhase nextPhase, const uint256& expectedQuorumHash=uint256(), const WhileWaitFunc& shouldNotWait=[]{return false;}) const;
    void WaitForNewQuorum(const uint256& oldQuorumHash) const;
    void SleepBeforePhase(QuorumPhase curPhase, const uint256& expectedQuorumHash, double randomSleepFactor, const WhileWaitFunc& runWhileWaiting) const;
    void HandlePhase(QuorumPhase curPhase, QuorumPhase nextPhase, const uint256& expectedQuorumHash, double randomSleepFactor, const StartPhaseFunc& startPhaseFunc, const WhileWaitFunc& runWhileWaiting);
    void HandleDKGRound(CConnman& connman, PeerManager& peerman);
    void PhaseHandlerThread(CConnman& connman, PeerManager& peerman);
};

} // namespace llmq

#endif // BITCOIN_LLMQ_DKGSESSIONHANDLER_H
