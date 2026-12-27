// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_NET_PROCESSING_H
#define BITCOIN_NET_PROCESSING_H

#include <net.h>
#include <validationinterface.h>
#include <version.h>

#include <atomic>

class CActiveMasternodeManager;
class AddrMan;
class CTxMemPool;
class CCoinJoinQueue;
class CDeterministicMNManager;
class CMasternodeMetaMan;
class CMasternodeSync;
class ChainstateManager;
class CCoinJoinServer;
class CGovernanceManager;
class CInv;
class CSporkManager;
class CTransaction;
struct CJContext;
struct LLMQContext;

namespace dsl {
class CPoSeServiceManager;
class CFaultInjector;
} // namespace dsl

/** Default for -maxorphantxsize, maximum size in megabytes the orphan map can grow before entries are removed */
static const unsigned int DEFAULT_MAX_ORPHAN_TRANSACTIONS_SIZE = 10; // this allows around 100 TXs of max size (and many more of normal size)
/** Default number of orphan+recently-replaced txn to keep around for block reconstruction */
static const unsigned int DEFAULT_BLOCK_RECONSTRUCTION_EXTRA_TXN = 100;
static const bool DEFAULT_PEERBLOOMFILTERS = true;
static const bool DEFAULT_PEERBLOCKFILTERS = false;
/** Threshold for marking a node to be discouraged, e.g. disconnected and added to the discouragement filter. */
static const int DISCOURAGEMENT_THRESHOLD{100};
/** Maximum number of outstanding CMPCTBLOCK requests for the same block. */
static const unsigned int MAX_CMPCTBLOCKS_INFLIGHT_PER_BLOCK = 3;
/** A header without its block is not taken if it branches off the active chain more than this many blocks below
 *  the tip: a node on the real chain is not reorganised that deep (with ChainLocks it cannot be), and a branch
 *  can then hold at most this many plus the height limit's worth of entries. Except from a peer the operator trusts
 *  (added by hand, or with the noban permission): the way back for a node left on a branch the network abandoned
 *  deeper than this (one upgraded late, or cut off), and such a peer can add a longer branch without blocks than
 *  others can. Regtest takes another depth (-testunbackedforkdepth). */
static constexpr int MAX_UNBACKED_FORK_DEPTH{100};

struct CNodeStateStats {
    int m_misbehavior_score = 0;
    int nSyncHeight = -1;
    int nCommonHeight = -1;
    int m_starting_height = -1;
    std::chrono::microseconds m_ping_wait;
    std::vector<int> vHeightInFlight;
    bool m_relay_txs;
    uint64_t m_addr_processed = 0;
    uint64_t m_addr_rate_limited = 0;
    bool m_addr_relay_enabled{false};
    ServiceFlags their_services;
};

/** Outcome of authorising an incoming object against what we asked a peer for.
 *
 * Used by object types that only ever travel inv -> getdata -> object, to tell an unsolicited push
 * apart from an honest answer to a GETDATA of ours whose bookkeeping is already gone. The latter is
 * routine: accepting the object from any source erases the announcements for it, and the expiry
 * sweep drops requests a peer answered too slowly. (dash#7484, adapted) */
enum class GetDataResponse {
    //! We had this object in flight from the peer; the request has now been consumed.
    REQUESTED,
    //! No in-flight request, but we did send this peer a GETDATA for this object recently, so the
    //! answer is merely late or was superseded. Process it, but do not treat it as unsolicited.
    LATE,
    //! We have no record of asking this peer for this object. Usually that is because we never did,
    //! which is what makes it worth scoring -- but a record we did keep is also gone once it ages
    //! out or is evicted, so an answer late enough is treated the same as one never asked for.
    UNREQUESTED,
};

/** SF1-C2: the overtake policy on a queued message's content (NetMessagePollGate::Overtake) -- which messages may go
 *  ahead of a Sentinel report whose pre-verification has not finished, in the wave window: a transaction, an
 *  InstantSend lock, the signing-session messages, a pong, and an inventory (INV, NOTFOUND; GETDATA only while the
 *  connection's send queue has room) all of whose entries are transactions, InstantSend locks or recovered
 *  signatures. Ahead of a report the scan found to be a copy of a held one (SF1-E1) only those that are ALWAYS: not a
 *  pong, a NOTFOUND (UNVERIFIED_ONLY) or a GETDATA (IF_SEND_ROOM). Reads only the message. */
int8_t DSLOvertakePolicy(const CNetMessage& msg);

/** Tests only: the report pre-verifier of each PeerManager made from now on -- 1 a thread of its own (the default), 0
 *  none, 2 one without a thread, whose jobs PeerManager::RunReportPreverifyJobsForTest runs. */
void SetDSLPreverifyModeForTest(int mode);
/** Tests only: the overtake policy the receive queue's gate asks instead of DSLOvertakePolicy (nullptr: that one). */
void SetDSLOvertakePolicyForTest(int8_t (*policy)(const CNetMessage&));
/** Tests only: called by the Sentinel tick once it has reserved the epoch's emission, before its observation copy and
 *  the emission, with no lock held (nullptr: none). */
void SetDSLEmitTestHookForTest(void (*hook)());
/** Tests only: called by the report pre-verification scan for a report it is about to give a job, before its last look
 *  at the store, with no lock of the store or the pre-verifier held (nullptr: none). */
void SetDSLScanTestHookForTest(void (*hook)());
/** Tests only: called by the scan with the store's lock held, between its last look at the store (the key free) and
 *  the offer (nullptr: none). */
void SetDSLOfferTestHookForTest(void (*hook)());
/** Tests only: called by the receive queue's gate at each of its holds of cs_main (1: the window, 2: the window again
 *  for the decision), with the epoch that look read, which it may stand in for, and as it asks for the connection's
 *  send occupancy (3, epoch nullptr) (nullptr: none). */
void SetDSLGateTestHookForTest(void (*hook)(int step, uint32_t* epoch));

class PeerManager : public CValidationInterface, public NetEventsInterface
{
public:
    static std::unique_ptr<PeerManager> make(const CChainParams& chainparams, CConnman& connman, AddrMan& addrman,
                                             BanMan* banman, ChainstateManager& chainman,
                                             CTxMemPool& pool, CMasternodeMetaMan& mn_metaman, CMasternodeSync& mn_sync,
                                             CGovernanceManager& govman, CSporkManager& sporkman,
                                             const CActiveMasternodeManager* const mn_activeman,
                                             const std::unique_ptr<CDeterministicMNManager>& dmnman,
                                             const std::unique_ptr<CJContext>& cj_ctx,
                                             const std::unique_ptr<LLMQContext>& llmq_ctx,
                                             const std::unique_ptr<dsl::CPoSeServiceManager>& dslman,
                                             bool ignore_incoming_txs,
                                             dsl::CFaultInjector* faultinjector = nullptr);
    virtual ~PeerManager() { }

    /**
     * Attempt to manually fetch block from a given peer. We must already have the header.
     *
     * @param[in]  peer_id      The peer id
     * @param[in]  block_index  The blockindex
     * @returns std::nullopt if a request was successfully made, otherwise an error message
     */
    virtual std::optional<std::string> FetchBlock(NodeId peer_id, const CBlockIndex& block_index) = 0;

    /** Begin running background tasks, should only be called once */
    virtual void StartScheduledTasks(CScheduler& scheduler) = 0;

    /** Get statistics from node state */
    virtual bool GetNodeStateStats(NodeId nodeid, CNodeStateStats& stats) const = 0;

    /** Whether this node ignores txs received over p2p. */
    virtual bool IgnoresIncomingTxs() = 0;

    /** Send ping message to all peers */
    virtual void SendPings() = 0;

    /** Is an inventory in the known inventory filter. Used by InstantSend. */
    virtual bool IsInvInFilter(NodeId nodeid, const uint256& hash) const = 0;

    /** Ask a number of our peers, which have a transaction in their inventory, for the transaction. */
    virtual void AskPeersForTransaction(const uint256& txid, bool is_masternode) = 0;

    /** Broadcast inventory message to a specific peer. */
    virtual void PushInventory(NodeId nodeid, const CInv& inv) = 0;

    /** Relay DSQ based on peer preference */
    virtual void RelayDSQ(const CCoinJoinQueue& queue) = 0;

    /** Relay inventories to all peers */
    virtual void RelayInv(CInv &inv) = 0;
    virtual void RelayInv(CInv &inv, const int minProtoVersion) = 0;
    virtual void RelayInvFiltered(CInv &inv, const CTransaction &relatedTx,
                                  const int minProtoVersion = MIN_PEER_PROTO_VERSION) = 0;

    /**
     * This overload will not update node filters, use it only for the cases
     * when other messages will update related transaction data in filters
     */
    virtual void RelayInvFiltered(CInv &inv, const uint256 &relatedTxHash,
                                  const int minProtoVersion = MIN_PEER_PROTO_VERSION) = 0;

    /** Relay transaction to all peers. */
    virtual void RelayTransaction(const uint256& txid) = 0;

    /** Relay recovered sigs to all interested peers */
    virtual void RelayRecoveredSig(const uint256& sigHash) = 0;

    /** Set the best height */
    virtual void SetBestHeight(int height) = 0;

    /**
     * Increment peer's misbehavior score. If the new value surpasses DISCOURAGEMENT_THRESHOLD (specified on startup or by default), mark node to be discouraged, meaning the peer might be disconnected & added to the discouragement filter.
     */
    virtual void Misbehaving(const NodeId pnode, const int howmuch, const std::string& message = "") = 0;

    /**
     * Evict extra outbound peers. If we think our tip may be stale, connect to an extra outbound.
     * Public for unit testing.
     */
    virtual void CheckForStaleTipAndEvictPeers() = 0;

    /** Process a single message from a peer. Public for fuzz testing */
    virtual void ProcessMessage(CNode& pfrom, const std::string& msg_type, CDataStream& vRecv,
                                const std::chrono::microseconds time_received, const std::atomic<bool>& interruptMsgProc) EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex) = 0;

    /** Finish message processing. Used for some specific messages */
    virtual void PostProcessMessage(MessageProcessingResult&& ret, NodeId node = -1) = 0;

    /** This function is used for testing the stale tip eviction logic, see denialofservice_tests.cpp */
    virtual void UpdateLastBlockAnnounceTime(NodeId node, int64_t time_in_seconds) = 0;

    virtual bool IsBanned(NodeId pnode) = 0;

    virtual void EraseObjectRequest(NodeId nodeid, const CInv& inv) = 0;
    /** Consume this peer's announcement or in-flight request for the full inv. Requires cs_main.
     *  A queued scheduling entry is left for SendMessages to discard. Unlike EraseObjectRequest,
     *  this does not mark the hash erased globally. Used by governance (dash#7442); GETDATA-only
     *  message types retain the stricter ConsumeGetDataResponse authorization below. */
    virtual bool ConsumeObjectRequest(NodeId nodeid, const CInv& inv) = 0;
    /** Consume this peer's in-flight GETDATA for the inv and report how the object was authorised.
     *  A bare announcement does not qualify, only a request we actually sent. Use for object types
     *  that are only ever sent in reply to a GETDATA (see IsGetDataOnlyObject), so a peer cannot
     *  authorise its own payload by announcing it first. Only UNREQUESTED leaves us with nothing to
     *  show we asked; see GetDataResponse. (dash#7484, adapted) */
    virtual GetDataResponse ConsumeGetDataResponse(NodeId nodeid, const CInv& inv) = 0;
    /** The same question for an answer that we cannot use: whether we had asked this peer for it, once for each GETDATA. The
     *  object is still missing, so other peers that have announced it are asked as if this one had not answered. */
    virtual bool ConsumeUselessGetDataResponse(NodeId nodeid, const CInv& inv) = 0;
    virtual void RequestObject(NodeId nodeid, const CInv& inv, std::chrono::microseconds current_time,
                               bool is_masternode, bool fForce = false) = 0;
    virtual size_t GetRequestedObjectCount(NodeId nodeid) const = 0;

    /** Tests only: with SetDSLPreverifyModeForTest(2) the report pre-verifier has no thread of its own. Runs up to `max` of its
     *  waiting jobs on the calling thread, in turn, and returns how many ran. */
    virtual size_t RunReportPreverifyJobsForTest(size_t max) = 0;
    /** Tests only: the peer's stored Sentinel message budget, as if it had just been refilled at the best height. */
    virtual void SetDSLTokensForTest(NodeId nodeid, double tokens) = 0;
    /** Tests only: the height the gate's look at the wave's positions reads without cs_main, until the next tip
     *  notification sets it again. */
    virtual void SetDSLChainHeightForTest(int height) = 0;
};

#endif // BITCOIN_NET_PROCESSING_H
