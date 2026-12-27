// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <evo/cbtx.h>
#include <net_processing.h>

#include <addrman.h>
#include <banman.h>
#include <blockencodings.h>
#include <blockfilter.h>
#include <chainparams.h>
#include <consensus/amount.h>
#include <consensus/validation.h>
#include <dbwrapper.h>
#include <hash.h>
#include <index/blockfilterindex.h>
#include <validation.h>
#include <warnings.h>
#include <merkleblock.h>
#include <netmessagemaker.h>
#include <netbase.h>
#include <net_types.h>
#include <node/blockstorage.h>
#include <node/interface_ui.h>
#include <node/txreconciliation.h>
#include <node/unbacked_headers.h>
#include <policy/policy.h>
#include <policy/settings.h>
#include <primitives/block.h>
#include <primitives/transaction.h>
#include <random.h>
#include <reverse_iterator.h>
#include <scheduler.h>
#include <shutdown.h>
#include <streams.h>
#include <unordered_lru_cache.h>
#include <sync.h>
#include <timedata.h>
#include <tinyformat.h>
#include <index/txindex.h>
#include <saltedhasher.h>
#include <txmempool.h>
#include <txorphanage.h>
#include <util/check.h> // For NDEBUG compile time check
#include <util/system.h>
#include <util/strencodings.h>
#include <util/trace.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <future>
#include <limits>
#include <list>
#include <memory>
#include <optional>
#include <typeinfo>

#include <spork.h>
#include <governance/governance.h>
#include <masternode/node.h>
#include <masternode/sync.h>
#include <masternode/meta.h>
#ifdef ENABLE_WALLET
#include <coinjoin/client.h>
#endif // ENABLE_WALLET
#include <coinjoin/context.h>
#include <coinjoin/server.h>

#include <evo/deterministicmns.h>
#include <evo/mnauth.h>
#include <evo/pose_service_manager.h>
#include <evo/pose_service_metrics.h>
#include <evo/pose_service_preverify.h>
#include <evo/pose_service_sigcache.h>
#include <evo/pose_service_seen.h>
#include <evo/pose_service_spread.h>
#include <evo/pose_service_faults.h>
#include <evo/simplifiedmns.h>
#include <llmq/blockprocessor.h>
#include <llmq/chainlocks.h>
#include <llmq/commitment.h>
#include <llmq/context.h>
#include <llmq/dkgsession.h>
#include <llmq/dkgsessionmgr.h>
#include <llmq/instantsend.h>
#include <llmq/options.h>
#include <llmq/quorums.h>
#include <llmq/signing.h>
#include <llmq/signing_shares.h>

#include <stats/client.h>

/** Maximum number of in-flight objects from a peer */
static constexpr int32_t MAX_PEER_OBJECT_IN_FLIGHT = 100;
/** Maximum number of announced objects from a peer */
static constexpr int32_t MAX_PEER_OBJECT_ANNOUNCEMENTS = 2 * MAX_INV_SZ;
/** How many microseconds to delay requesting transactions from inbound peers */
static constexpr auto INBOUND_PEER_TX_DELAY{2s};
/** How long to wait before downloading a transaction from an additional peer */
static constexpr auto GETDATA_TX_INTERVAL{60s};
/** Maximum delay for transaction requests to avoid biasing some peers over others. */
static constexpr auto MAX_GETDATA_RANDOM_DELAY{2s};
/** How long to wait (expiry * factor microseconds) before expiring an in-flight getdata request to a peer */
static constexpr int64_t TX_EXPIRY_INTERVAL_FACTOR = 10;
static_assert(INBOUND_PEER_TX_DELAY >= MAX_GETDATA_RANDOM_DELAY,
"To preserve security, MAX_GETDATA_RANDOM_DELAY should not exceed INBOUND_PEER_DELAY");
/** Limit to avoid sending big packets. Not used in processing incoming GETDATA for compatibility */
static const unsigned int MAX_GETDATA_SZ = 1000;

/** How long to cache transactions in mapRelay for normal relay */
static constexpr auto RELAY_TX_CACHE_TIME = 15min;
/** How long a transaction has to be in the mempool before it can unconditionally be relayed (even when not in mapRelay). */
static constexpr auto UNCONDITIONAL_RELAY_DELAY = 2min;
/** Headers download timeout.
 *  Timeout = base + per_header * (expected number of headers) */
static constexpr auto HEADERS_DOWNLOAD_TIMEOUT_BASE = 15min;
static constexpr auto HEADERS_DOWNLOAD_TIMEOUT_PER_HEADER = 1ms;
/** How long to wait for a peer to respond to a getheaders request */
static constexpr auto HEADERS_RESPONSE_TIME{2min};
/** Protect at least this many outbound peers from disconnection due to slow/
 * behind headers chain.
 */
static constexpr int32_t MAX_OUTBOUND_PEERS_TO_PROTECT_FROM_DISCONNECT = 4;
/** Timeout for (unprotected) outbound peers to sync to our chainwork */
static constexpr auto CHAIN_SYNC_TIMEOUT{20min};
/** How frequently to check for stale tips */
static constexpr auto STALE_CHECK_INTERVAL{150s}; // 2.5 minutes (~block interval)
/** How frequently to check for extra outbound peers and disconnect */
static constexpr auto EXTRA_PEER_CHECK_INTERVAL{45s};
/** Minimum time an outbound-peer-eviction candidate must be connected for, in order to evict */
static constexpr auto MINIMUM_CONNECT_TIME{30s};
/** SHA256("main address relay")[0:8] */
static constexpr uint64_t RANDOMIZER_ID_ADDRESS_RELAY = 0x3cac0035b5866b90ULL;
/// Age after which a stale block will no longer be served if requested as
/// protection against fingerprinting. Set to one month, denominated in seconds.
static constexpr int STALE_RELAY_AGE_LIMIT = 30 * 24 * 60 * 60;
/// Age after which a block is considered historical for purposes of rate
/// limiting block relay. Set to one week, denominated in seconds.
static constexpr int HISTORICAL_BLOCK_AGE = 7 * 24 * 60 * 60;
/** Time between pings automatically sent out for latency probing and keepalive */
static constexpr auto PING_INTERVAL{2min};
/** The maximum number of entries in a locator */
static const unsigned int MAX_LOCATOR_SZ = 101;
/** Number of blocks that can be requested at any given time from a single peer. */
static const int MAX_BLOCKS_IN_TRANSIT_PER_PEER = 16;
/** Default time during which a peer must stall block download progress before being disconnected.
 * the actual timeout is increased temporarily if peers are disconnected for hitting the timeout */
static constexpr auto BLOCK_STALLING_TIMEOUT_DEFAULT{2s};
/** Maximum timeout for stalling block download. */
static constexpr auto BLOCK_STALLING_TIMEOUT_MAX{64s};
/** Maximum depth of blocks we're willing to serve as compact blocks to peers
 *  when requested. For older blocks, a regular BLOCK response will be sent. */
static const int MAX_CMPCTBLOCK_DEPTH = 5;
/** Maximum depth of blocks we're willing to respond to GETBLOCKTXN requests for. */
static const int MAX_BLOCKTXN_DEPTH = 10;
/** Size of the "block download window": how far ahead of our current height do we fetch?
 *  Larger windows tolerate larger download speed differences between peer, but increase the potential
 *  degree of disordering of blocks on disk (which make reindexing and pruning harder). We'll probably
 *  want to make this a per-peer adaptive value at some point. */
static const unsigned int BLOCK_DOWNLOAD_WINDOW = 1024;
/** Block download timeout base, expressed in multiples of the block interval (i.e. 10 min) */
static constexpr double BLOCK_DOWNLOAD_TIMEOUT_BASE = 1;
/** Additional block download timeout per parallel downloading peer (i.e. 5 min) */
static constexpr double BLOCK_DOWNLOAD_TIMEOUT_PER_PEER = 0.5;
/** Maximum number of headers to announce when relaying blocks with headers message.*/
static const unsigned int MAX_BLOCKS_TO_ANNOUNCE = 8;
/** Maximum number of unconnecting headers announcements before DoS score */
static const int MAX_UNCONNECTING_HEADERS = 10;
/** A proof-of-stake header that comes without its block costs nothing to make: a header carries no kernel and no
 *  block signature, only a time after its parent's and the expected nBits. Each new one is a block index entry for
 *  good (it is also written to disk). So a header without its block is taken only up to this many heights above
 *  the active tip (or the last proof-of-work block, if that is higher), plus UNBACKED_HEADER_AHEAD_PER_SPACING for
 *  every block interval the tip's time lies behind: a node that has fallen behind still takes the real chain ahead
 *  of it. */
static constexpr int UNBACKED_HEADER_AHEAD{24};
static constexpr int UNBACKED_HEADER_AHEAD_PER_SPACING{4};
// MAX_UNBACKED_FORK_DEPTH (net_processing.h): how far below the tip a branch of headers without their blocks may
// leave the active chain (m_unbacked_fork_depth).
/** Headers an outbound peer serves on a branch too deep to take, offering a chain worth following (MaybeWarnDeepFork),
 *  are logged at most once per DEEP_FORK_LOG_INTERVAL, and the node's warning about them clears
 *  DEEP_FORK_WARNING_EXPIRY after the last such headers. */
static constexpr auto DEEP_FORK_LOG_INTERVAL{1h};
static constexpr auto DEEP_FORK_WARNING_EXPIRY{24h};
/** Of the new branches a peer opened within UNBACKED_FORK_WINDOW -- a header without its block, or a block it was
 *  not asked for, on a block that already has a child, at a proof-of-stake height -- at most this many may be on a
 *  block never connected; past it the peer's further new branches are not taken until the window has moved on.
 *  Nothing else happens to the peer: a real block that loses here (one of the tip's work that comes second) is, until
 *  it is connected, no different from one made for nothing, and it never is connected. A branch not taken from such a
 *  peer is taken from another peer, or from it once the window has moved on. A branch whose first block
 *  has been connected (its stake checked) no longer counts: anyone can put a header on a new tip before its real
 *  child is announced, and the peer announcing the real block must not pay for that. Having the block is not
 *  enough: a block that does not become the tip is kept unchecked (one of the tip's work is even fetched, and one
 *  sent unasked is stored), and its signature is its own coinstake key's. Whether a branch is the best one does not
 *  matter either: anyone can make a branch the best header for nothing. This bounds a rate, not the life of a
 *  connection: the entries stay, and a window later the peer may open as many again (a bound would need headers
 *  that prove their stake).
 *
 *  Whose count: an inbound connection is opened by the peer, as often as it likes, so a count kept with the
 *  connection starts again at every reconnect. Inbound peers without the noban permission are therefore counted
 *  together by network group (CNode::nKeyedNetGroup; node::UnbackedForkBudget), which a reconnect does not change;
 *  at most MAX_UNBACKED_FORK_GROUPS groups are held. The price: honest inbound peers of a group share its count with
 *  anyone else in it, and a real block on a tip that already has a child may be refused from them while the count is
 *  used up. Outbound peers (this node chose them, from different groups, and they cannot reconnect at will), peers
 *  added by hand and peers with noban keep the count of their own connection, so such a block still comes in. */
static constexpr size_t MAX_UNBACKED_FORKS_PER_PEER{32};
static constexpr auto UNBACKED_FORK_WINDOW{24h};
static constexpr size_t MAX_UNBACKED_FORK_GROUPS{4096};
/** Minimum blocks required to signal NODE_NETWORK_LIMITED */
static const unsigned int NODE_NETWORK_LIMITED_MIN_BLOCKS = 288;
/** Average delay between local address broadcasts */
static constexpr auto AVG_LOCAL_ADDRESS_BROADCAST_INTERVAL{24h};
/** Average delay between peer address broadcasts */
static constexpr auto AVG_ADDRESS_BROADCAST_INTERVAL{30s};
/** Delay between rotating the peers we relay a particular address to */
static constexpr auto ROTATE_ADDR_RELAY_DEST_INTERVAL{24h};
/** Average delay between trickled inventory transmissions for inbound peers.
 *  Blocks and peers with NetPermissionFlags::NoBan permission bypass this. */
static constexpr auto INBOUND_INVENTORY_BROADCAST_INTERVAL{5s};
/** Average delay between trickled inventory transmissions for outbound peers.
 *  Use a smaller delay as there is less privacy concern for them.
 *  Blocks and peers with NetPermissionFlags::NoBan permission bypass this.
 *  Masternode outbound peers get half this delay. */
static constexpr auto OUTBOUND_INVENTORY_BROADCAST_INTERVAL{2s};
/** Maximum rate of inventory items to send per second.
 *  Limits the impact of low-fee transaction floods.
 *  We have 4 times smaller block times in Dash, so we need to push 4 times more invs per 1MB. */
static constexpr unsigned int INVENTORY_BROADCAST_PER_SECOND = 7;
/** Maximum number of inventory items to send per transmission. */
static constexpr unsigned int INVENTORY_BROADCAST_MAX_PER_1MB_BLOCK = 4 * INVENTORY_BROADCAST_PER_SECOND * count_seconds(INBOUND_INVENTORY_BROADCAST_INTERVAL);
/** The number of most recently announced transactions a peer can request. */
static constexpr unsigned int INVENTORY_MAX_RECENT_RELAY = 3500;
/** Verify that INVENTORY_MAX_RECENT_RELAY is enough to cache everything typically
 *  relayed before unconditional relay from the mempool kicks in. This is only a
 *  lower bound, and it should be larger to account for higher inv rate to outbound
 *  peers, and random variations in the broadcast mechanism. */
static_assert(INVENTORY_MAX_RECENT_RELAY >= INVENTORY_BROADCAST_PER_SECOND * UNCONDITIONAL_RELAY_DELAY / std::chrono::seconds{1}, "INVENTORY_RELAY_MAX too low");
/** Maximum number of compact filters that may be requested with one getcfilters. See BIP 157. */
static constexpr uint32_t MAX_GETCFILTERS_SIZE = 1000;
/** Maximum number of cf hashes that may be requested with one getcfheaders. See BIP 157. */
static constexpr uint32_t MAX_GETCFHEADERS_SIZE = 2000;
/** the maximum percentage of addresses from our addrman to return in response to a getaddr message. */
static constexpr size_t MAX_PCT_ADDR_TO_SEND = 23;
/** The maximum number of address records permitted in an ADDR message. */
static constexpr size_t MAX_ADDR_TO_SEND{1000};
/** The maximum rate of address records we're willing to process on average. Can be bypassed using
 *  the NetPermissionFlags::Addr permission. */
static constexpr double MAX_ADDR_RATE_PER_SECOND{0.1};
/** The soft limit of the address processing token bucket (the regular MAX_ADDR_RATE_PER_SECOND
 *  based increments won't go above this, but the MAX_ADDR_TO_SEND increment following GETADDR
 *  is exempt from this limit). */
static constexpr size_t MAX_ADDR_PROCESSING_TOKEN_BUCKET{MAX_ADDR_TO_SEND};
/** The average rate of GETMNLISTDIFF requests we are willing to answer per peer. Each one builds a
 *  masternode list diff under cs_main; a synced light client needs about one per block (2.5 minutes),
 *  so this leaves ample headroom. Can be bypassed using the NetPermissionFlags::NoBan permission. */
static constexpr double MAX_MNLIST_REQUEST_RATE_PER_SECOND{0.1};
/** The capacity of the per-peer GETMNLISTDIFF token bucket, which starts full. Sized to cover the burst
 *  of diffs a light client asks for after a day offline (about 93 on 2.5 minute blocks). */
static constexpr double MAX_MNLIST_REQUEST_TOKEN_BUCKET{100.0};
/** The compactblocks version we support. See BIP 152. */
static constexpr uint64_t CMPCTBLOCKS_VERSION{1};

static int GetRequiredPeerProtocolVersion(int active_height, const Consensus::Params& consensus_params)
{
    // From the Q60 formation lead on. The first llmq_defcon commitment is mined
    // inside the lead and forks off every binary that does not know the
    // profile, so a peer below this version is on the old chain by construction
    // and everything it relays is old-chain data. Dropping it is cheaper than
    // filtering it, and it closes the one route the ChainLock pause
    // (llmq::IsChainLockPaused) does not: a legacy lock arriving through a peer
    // we would otherwise keep. The lead is the same number formation opens on.
    const int lead = llmq::ChainLocksV2FormationLead(consensus_params);
    if (lead > 0 && active_height >= consensus_params.nChainLocksV2ActivationHeight - lead) {
        return Q60_SWITCHOVER_PROTO_VERSION;
    }
    if (consensus_params.nForkRecoveryActivationHeight >= 0 &&
        active_height >= consensus_params.nForkRecoveryActivationHeight) {
        return FORK_RECOVERY_PROTO_VERSION;
    }
    return MIN_PEER_PROTO_VERSION;
}

// Internal stuff
namespace {
/** Blocks that are in flight, and that are in the queue to be downloaded. */
struct QueuedBlock {
    /** BlockIndex. We must have this since we only request blocks when we've already validated the header. */
    const CBlockIndex* pindex;
    /** Optional, used for CMPCTBLOCK downloads */
    std::unique_ptr<PartiallyDownloadedBlock> partialBlock;
};

/**
 * Data structure for an individual peer. This struct is not protected by
 * cs_main since it does not contain validation-critical data.
 *
 * Memory is owned by shared pointers and this object is destructed when
 * the refcount drops to zero.
 *
 * Mutexes inside this struct must not be held when locking m_peer_mutex.
 *
 * TODO: move most members from CNodeState to this structure.
 * TODO: move remaining application-layer data members from CNode to this structure.
 */
struct Peer {
    /** Same id as the CNode object for this peer */
    const NodeId m_id{0};

    /** Services we offered to this peer.
     *
     *  This is supplied by CConnman during peer initialization. It's const
     *  because there is no protocol defined for renegotiating services
     *  initially offered to a peer. The set of local services we offer should
     *  not change after initialization.
     *
     *  An interesting example of this is NODE_NETWORK and initial block
     *  download: a node which starts up from scratch doesn't have any blocks
     *  to serve, but still advertises NODE_NETWORK because it will eventually
     *  fulfill this role after IBD completes. P2P code is written in such a
     *  way that it can gracefully handle peers who don't make good on their
     *  service advertisements. */
    const ServiceFlags m_our_services;
    /** Services this peer offered to us. */
    std::atomic<ServiceFlags> m_their_services{NODE_NONE};

    /** Protects misbehavior data members */
    Mutex m_misbehavior_mutex;
    /** Accumulated misbehavior score for this peer */
    int m_misbehavior_score GUARDED_BY(m_misbehavior_mutex){0};
    /** Whether this peer should be disconnected and marked as discouraged (unless it has NetPermissionFlags::NoBan permission). */
    bool m_should_discourage GUARDED_BY(m_misbehavior_mutex){false};
    /** The score before and after the step that set m_should_discourage, and its reason, for the log. */
    std::string m_discourage_reason GUARDED_BY(m_misbehavior_mutex);

    /** Protects block inventory data members */
    Mutex m_block_inv_mutex;
    /** List of blocks that we'll anounce via an `inv` message.
     * There is no final sorting before sending, as they are always sent
     * immediately and in the order requested. */
    std::vector<uint256> m_blocks_for_inv_relay GUARDED_BY(m_block_inv_mutex);
    /** Unfiltered list of blocks that we'd like to announce via a `headers`
     * message. If we can't announce via a `headers` message, we'll fall back to
     * announcing via `inv`. */
    std::vector<uint256> m_blocks_for_headers_relay GUARDED_BY(m_block_inv_mutex);

    /** The final block hash that we sent in an `inv` message to this peer.
     * When the peer requests this block, we send an `inv` message to trigger
     * the peer to request the next sequence of block hashes.
     * Most peers use headers-first syncing, which doesn't use this mechanism */
    uint256 m_continuation_block GUARDED_BY(m_block_inv_mutex) {};

    /** This peer's reported block height when we connected */
    std::atomic<int> m_starting_height{-1};

    /** The pong reply we're expecting, or 0 if no pong expected. */
    std::atomic<uint64_t> m_ping_nonce_sent{0};
    /** When the last ping was sent, or 0 if no ping was ever sent */
    std::atomic<std::chrono::microseconds> m_ping_start{0us};
    /** Whether a ping has been requested by the user */
    std::atomic<bool> m_ping_queued{false};
    /** Whether the peer has requested to receive llmq recovered signatures */
    std::atomic<bool> m_wants_recsigs{false};

    /** Protects m_deferred_mnauth */
    Mutex m_deferred_mnauth_mutex;
    /** An MNAUTH that arrived before blockchain sync had finished, when the
     *  masternode list it is checked against is not usable yet. A masternode
     *  sends MNAUTH once per connection, so dropping it (as the handler still
     *  does before sync) left the connection unverified for its whole life
     *  (dash#7562). Held as its raw bytes, at most one per connection, it grants
     *  nothing until the ordinary handler has checked it after sync, and it goes
     *  away with this Peer when the connection does. */
    std::optional<std::vector<uint8_t>> m_deferred_mnauth GUARDED_BY(m_deferred_mnauth_mutex);

    struct TxRelay {
        mutable RecursiveMutex m_bloom_filter_mutex;
        /** Whether the peer wishes to receive transaction announcements.
         *
         * This is initially set based on the fRelay flag in the received
         * `version` message. If initially set to false, it can only be flipped
         * to true if we have offered the peer NODE_BLOOM services and it sends
         * us a `filterload` or `filterclear` message. See BIP37. */
        bool m_relay_txs GUARDED_BY(m_bloom_filter_mutex){false};
        /** A bloom filter for which transactions to announce to the peer. See BIP37. */
        std::unique_ptr<CBloomFilter> m_bloom_filter PT_GUARDED_BY(m_bloom_filter_mutex) GUARDED_BY(m_bloom_filter_mutex){nullptr};

        mutable RecursiveMutex m_tx_inventory_mutex;
        /** A filter of all the txids that the peer has announced to
         *  us or we have announced to the peer. We use this to avoid announcing
         *  the same txid to a peer that already has the transaction. */
        CRollingBloomFilter m_tx_inventory_known_filter GUARDED_BY(m_tx_inventory_mutex){50000, 0.000001};
        /** Set of transaction ids we still have to announce. We use the
         *  mempool to sort transactions in dependency order before relay, so
         *  this does not have to be sorted. */
        std::set<uint256> m_tx_inventory_to_send GUARDED_BY(m_tx_inventory_mutex);
        /** List of non-tx/non-block inventory items */
        std::vector<CInv> vInventoryOtherToSend GUARDED_BY(m_tx_inventory_mutex);
        /** Whether the peer has requested us to send our complete mempool. Only
         *  permitted if the peer has NetPermissionFlags::Mempool or we advertise
         *  NODE_BLOOM. See BIP35. */
        bool m_send_mempool GUARDED_BY(m_tx_inventory_mutex){false};
        /** The last time a BIP35 `mempool` request was serviced. */
        std::atomic<std::chrono::seconds> m_last_mempool_req{0s};
        /** The next time after which we will send an `inv` message containing
         *  transaction announcements to this peer. */
        std::chrono::microseconds m_next_inv_send_time GUARDED_BY(NetEventsInterface::g_msgproc_mutex){0};
    };

    /**
     * (Bitcoin) Initializes a TxRelay struct for this peer. Can be called at most once for a peer.
     * (Dash)    Enables the flag that allows GetTxRelay() to return m_tx_relay */
    TxRelay* SetTxRelay() LOCKS_EXCLUDED(m_tx_relay_mutex)
    {
        LOCK(m_tx_relay_mutex);
        Assume(!m_can_tx_relay);
        m_can_tx_relay = true;
        return m_tx_relay.get();
    };

    TxRelay* GetInvRelay() LOCKS_EXCLUDED(m_tx_relay_mutex)
    {
        return WITH_LOCK(m_tx_relay_mutex, return m_tx_relay.get());
    }

    TxRelay* GetTxRelay() LOCKS_EXCLUDED(m_tx_relay_mutex)
    {
        LOCK(m_tx_relay_mutex);
        return m_can_tx_relay ? m_tx_relay.get() : nullptr;
    };
    const TxRelay* GetTxRelay() const LOCKS_EXCLUDED(m_tx_relay_mutex)
    {
        LOCK(m_tx_relay_mutex);
        return m_can_tx_relay ? m_tx_relay.get() : nullptr;
    };

    /** A vector of addresses to send to the peer, limited to MAX_ADDR_TO_SEND. */
    std::vector<CAddress> m_addrs_to_send GUARDED_BY(NetEventsInterface::g_msgproc_mutex);
    /** Probabilistic filter to track recent addr messages relayed with this
     *  peer. Used to avoid relaying redundant addresses to this peer.
     *
     *  We initialize this filter for outbound peers (other than
     *  block-relay-only connections) or when an inbound peer sends us an
     *  address related message (ADDR, ADDRV2, GETADDR).
     *
     *  Presence of this filter must correlate with m_addr_relay_enabled.
     **/
    std::unique_ptr<CRollingBloomFilter> m_addr_known GUARDED_BY(NetEventsInterface::g_msgproc_mutex);
    /** Whether we are participating in address relay with this connection.
     *
     *  We set this bool to true for outbound peers (other than
     *  block-relay-only connections), or when an inbound peer sends us an
     *  address related message (ADDR, ADDRV2, GETADDR).
     *
     *  We use this bool to decide whether a peer is eligible for gossiping
     *  addr messages. This avoids relaying to peers that are unlikely to
     *  forward them, effectively blackholing self announcements. Reasons
     *  peers might support addr relay on the link include that they connected
     *  to us as a block-relay-only peer or they are a light client.
     *
     *  This field must correlate with whether m_addr_known has been
     *  initialized.*/
    std::atomic_bool m_addr_relay_enabled{false};
    /** Whether a getaddr request to this peer is outstanding. */
    bool m_getaddr_sent GUARDED_BY(NetEventsInterface::g_msgproc_mutex){false};
    /** Guards address sending timers. */
    mutable Mutex m_addr_send_times_mutex;
    /** Time point to send the next ADDR message to this peer. */
    std::chrono::microseconds m_next_addr_send GUARDED_BY(m_addr_send_times_mutex){0};
    /** Time point to possibly re-announce our local address to this peer. */
    std::chrono::microseconds m_next_local_addr_send GUARDED_BY(m_addr_send_times_mutex){0};
    /** Whether the peer has signaled support for receiving ADDRv2 (BIP155)
     *  messages, indicating a preference to receive ADDRv2 instead of ADDR ones. */
    std::atomic_bool m_wants_addrv2{false};

    enum class WantsDSQ {
        NONE, // Peer doesn't want DSQs
        INV, // Peer will be notified of DSQs over Inventory System (see: DSQ_INV_VERSION)
        ALL, // Peer will be notified of all DSQs, by simply sending them the DSQ
    };

    std::atomic<WantsDSQ> m_wants_dsq{WantsDSQ::NONE};

    /** Whether this peer has already sent us a getaddr message. */
    bool m_getaddr_recvd GUARDED_BY(NetEventsInterface::g_msgproc_mutex){false};
    /** Whether this peer has already requested sporks. */
    bool m_getsporks_recvd GUARDED_BY(NetEventsInterface::g_msgproc_mutex){false};
    /** Hashes of active sporks sent in the last getsporks response. */
    std::vector<uint256> m_getsporks_last_response GUARDED_BY(NetEventsInterface::g_msgproc_mutex){};
    /** Number of addresses that can be processed from this peer. Start at 1 to
     *  permit self-announcement. */
    double m_addr_token_bucket GUARDED_BY(NetEventsInterface::g_msgproc_mutex){1.0};
    /** When m_addr_token_bucket was last updated */
    std::chrono::microseconds m_addr_token_timestamp GUARDED_BY(NetEventsInterface::g_msgproc_mutex){GetTime<std::chrono::microseconds>()};
    /** Total number of addresses that were dropped due to rate limiting. */
    std::atomic<uint64_t> m_addr_rate_limited{0};
    /** Total number of addresses that were processed (excludes rate-limited ones). */
    std::atomic<uint64_t> m_addr_processed{0};

    /** Number of GETMNLISTDIFF requests from this peer that can still be answered. */
    double m_mnlist_request_token_bucket GUARDED_BY(NetEventsInterface::g_msgproc_mutex){MAX_MNLIST_REQUEST_TOKEN_BUCKET};
    /** When m_mnlist_request_token_bucket was last updated */
    std::chrono::microseconds m_mnlist_request_token_timestamp GUARDED_BY(NetEventsInterface::g_msgproc_mutex){GetTime<std::chrono::microseconds>()};

    /** DSL gossip messages this peer may still have read from it. Earned per
     *  block and granted up front only to a connection this node opened or a
     *  verified masternode, both in
     *  PeerManagerImpl::ChargeDSLMessageBudget; a new connection starts empty. */
    double m_dsl_token_bucket GUARDED_BY(NetEventsInterface::g_msgproc_mutex){0.0};
    /** The queue sequence number of the head report the gate last logged holding (SF1-C2), so a hold is logged once. */
    uint64_t m_dsl_gate_logged_seq GUARDED_BY(NetEventsInterface::g_msgproc_mutex){0};
    /** The chain height at which m_dsl_token_bucket was last refilled. It starts
     *  at the height the connection was made, so a peer earns from then on and
     *  not from its first DSL message: a quiet, long-lived peer must not meet
     *  its first burst with nothing earned. */
    int m_dsl_token_height GUARDED_BY(NetEventsInterface::g_msgproc_mutex);
    /** The height at which this peer last had a dropped DSL message logged, so
     *  that a peer deciding how often it is dropped does not also decide how
     *  much is written about it. */
    int m_dsl_rate_limited_logged GUARDED_BY(NetEventsInterface::g_msgproc_mutex){-1};
    /** Total DSL messages dropped unread from this peer by that budget. */
    std::atomic<uint64_t> m_dsl_rate_limited{0};
    /** Up-front DSL credit, which a connection receives at most once. It has two
     *  chances at it, each taken at most once: as a connection this node opened
     *  (the target's allowance), and as a verified masternode identity (the
     *  identity's allowance) -- the second only if the first granted nothing. */
    bool m_dsl_upfront_granted GUARDED_BY(NetEventsInterface::g_msgproc_mutex){false};
    bool m_dsl_outbound_checked GUARDED_BY(NetEventsInterface::g_msgproc_mutex){false};
    bool m_dsl_identity_checked GUARDED_BY(NetEventsInterface::g_msgproc_mutex){false};
    /** The chain height this connection was made at. When it disconnects, it
     *  decides whether the early announcements it vouched for keep its own
     *  identity or join the shared group of short-lived connections
     *  (ForgetDSLEarlyVoucher). */
    const int m_dsl_connected_height;

    /** Set of txids to reconsider once their parent transactions have been accepted **/
    std::set<uint256> m_orphan_work_set GUARDED_BY(g_cs_orphans);

    /** Whether we've sent this peer a getheaders in response to an inv prior to initial-headers-sync completing */
    bool m_inv_triggered_getheaders_before_sync GUARDED_BY(NetEventsInterface::g_msgproc_mutex){false};

    /** Protects m_getdata_requests **/
    Mutex m_getdata_requests_mutex;
    /** Work queue of items requested by this peer **/
    std::deque<CInv> m_getdata_requests GUARDED_BY(m_getdata_requests_mutex);

    /** Time of the last getheaders message to this peer */
    std::atomic<std::chrono::seconds> m_last_getheaders_timestamp GUARDED_BY(NetEventsInterface::g_msgproc_mutex){0s};

    explicit Peer(NodeId id, ServiceFlags our_services, int starting_height)
        : m_id(id)
        , m_our_services{our_services}
        , m_dsl_token_height{starting_height}
        , m_dsl_connected_height{starting_height}
    {}

private:
    mutable Mutex m_tx_relay_mutex;

    /** Transaction relay data.
     * (Bitcoin) Transaction relay data. May be a nullptr.
     * (Dash)    Always initialized but selectively available through GetTxRelay()
     *           (non-transaction relay should use GetInvRelay(), which will provide
     *           unconditional access) */
    std::unique_ptr<TxRelay> m_tx_relay GUARDED_BY(m_tx_relay_mutex){std::make_unique<TxRelay>()};
    /** Whether a peer can relay transactions */
    bool m_can_tx_relay GUARDED_BY(m_tx_relay_mutex) {false};
};

using PeerRef = std::shared_ptr<Peer>;

/** How many request intervals after sending a GETDATA an answer still counts as merely late rather
 *  than unsolicited (see CNodeState::m_recent_object_requests). GetObjectInterval() is already this
 *  node's statement of how long it is willing to wait before asking someone else, so the grace is
 *  kept in the same currency. In this tree an in-flight request itself survives until the expiry
 *  sweep (GetObjectExpiryInterval), which is far longer -- the grace exists for requests whose
 *  bookkeeping was erased early because the object was accepted from another source. (dash#7484,
 *  adapted) */
static constexpr int RECENT_OBJECT_REQUEST_TTL_INTERVALS{2};
/** Memory ceiling for the per-peer record of GETDATA-only requests (see
 *  CNodeState::m_recent_object_requests). Evicting early costs the late-answer grace for the oldest
 *  requests -- degrading them to the behaviour of the gate without this record -- never correctness,
 *  so it does not have to be proved large enough for any particular burst. */
static constexpr size_t MAX_RECENT_OBJECT_REQUESTS{256};

/** A GETDATA we sent for a GETDATA-only object: which type we asked for, and when.
 *
 * The type has to be remembered rather than taken from the answer, because the type in an INV is
 * whatever the peer said it was and is not bound to the payload until that payload arrives. A peer
 * can announce the hash of a DKG message as MSG_CLSIG, collect our GETDATA, and then send the DKG
 * message: the hashes match, so a record keyed on the hash alone would authorise it and would take
 * its grace from the answer's type rather than the request's. */
struct RequestedObject {
    uint32_t m_inv_type{0};
    std::chrono::microseconds m_time{0};
};

/**
 * Maintain validation-specific state about nodes, protected by cs_main, instead
 * by CNode's own locks. This simplifies asynchronous operation, where
 * processing of incoming data is done after the ProcessMessage call returns,
 * and we're no longer holding the node's locks.
 */
struct CNodeState {
    //! The best known block we know this peer has announced.
    const CBlockIndex* pindexBestKnownBlock{nullptr};
    //! The hash of the last unknown block this peer has announced.
    uint256 hashLastUnknownBlock{};
    //! The last full block we both have.
    const CBlockIndex* pindexLastCommonBlock{nullptr};
    //! The best header we have sent our peer.
    const CBlockIndex* pindexBestHeaderSent{nullptr};
    //! Length of current-streak of unconnecting headers announcements
    int nUnconnectingHeaders{0};
    //! The new branches this peer opened within UNBACKED_FORK_WINDOW (headers without blocks, or blocks not asked
    //! for), when, and their first entry; dropped once that has been connected (see MAX_UNBACKED_FORKS_PER_PEER), so
    //! at most that many. Entries are never freed. Not used for a peer counted by its network group
    //! (PeerManagerImpl::CountsUnbackedForksByGroup).
    std::deque<std::pair<std::chrono::seconds, const CBlockIndex*>> m_unbacked_forks;
    //! Headers from this peer above the height taken without blocks were dropped: the last one taken, or the block
    //! the dropped ones build on if none was. Asked on from there once the limit has moved past it (see
    //! MaxUnbackedHeaderHeight).
    const CBlockIndex* m_headers_cut_at{nullptr};
    //! When the limits on headers without blocks last dropped, cut or refused something from this peer: a header, a
    //! compact block, a block not asked for, or such a block that validation dropped before indexing it. For
    //! UNBACKED_FORK_WINDOW after it, the peer's headers that do not connect here are not counted as non-connecting
    //! headers (see HandleFewUnconnectingHeaders): they may build on anything dropped from it, on any of its branches.
    std::chrono::seconds m_unbacked_dropped_at{0};
    //! Whether we've started headers synchronization with this peer.
    bool fSyncStarted{false};
    //! When to potentially disconnect peer for stalling headers download
    std::chrono::microseconds m_headers_sync_timeout{0us};
    //! Since when we're stalling block download progress (in microseconds), or 0.
    std::chrono::microseconds m_stalling_since{0us};
    std::list<QueuedBlock> vBlocksInFlight;
    //! When the first entry in vBlocksInFlight started downloading. Don't care when vBlocksInFlight is empty.
    std::chrono::microseconds m_downloading_since{0us};
    //! Whether we consider this a preferred download peer.
    bool fPreferredDownload{false};
    //! Whether this peer wants invs or headers (when possible) for block announcements.
    bool fPreferHeaders{false};
    //! Whether this peer wants invs or compressed headers (when possible) for block announcements.
    bool fPreferHeadersCompressed{false};
    /** Whether this peer wants invs or cmpctblocks (when possible) for block announcements. */
    bool m_requested_hb_cmpctblocks{false};
    /** Whether this peer will send us cmpctblocks if we request them. */
    bool m_provides_cmpctblocks{false};

    /** State used to enforce CHAIN_SYNC_TIMEOUT and EXTRA_PEER_CHECK_INTERVAL logic.
      *
      * Both are only in effect for outbound, non-manual, non-protected connections.
      * Any peer protected (m_protect = true) is not chosen for eviction. A peer is
      * marked as protected if all of these are true:
      *   - its connection type is IsBlockOnlyConn() == false
      *   - it gave us a valid connecting header
      *   - we haven't reached MAX_OUTBOUND_PEERS_TO_PROTECT_FROM_DISCONNECT yet
      *   - its chain tip has at least as much work as ours
      *
      * CHAIN_SYNC_TIMEOUT: if a peer's best known block has less work than our tip,
      * set a timeout CHAIN_SYNC_TIMEOUT in the future:
      *   - If at timeout their best known block now has more work than our tip
      *     when the timeout was set, then either reset the timeout or clear it
      *     (after comparing against our current tip's work)
      *   - If at timeout their best known block still has less work than our
      *     tip did when the timeout was set, then send a getheaders message,
      *     and set a shorter timeout, HEADERS_RESPONSE_TIME seconds in future.
      *     If their best known block is still behind when that new timeout is
      *     reached, disconnect.
      *
      * EXTRA_PEER_CHECK_INTERVAL: after each interval, if we have too many outbound peers,
      * drop the outbound one that least recently announced us a new block.
      */
    struct ChainSyncTimeoutState {
        //! A timeout used for checking whether our peer has sufficiently synced
        std::chrono::seconds m_timeout{0s};
        //! A header with the work we require on our peer's chain
        const CBlockIndex* m_work_header{nullptr};
        //! After timeout is reached, set to true after sending getheaders
        bool m_sent_getheaders{false};
        //! Whether this peer is protected from disconnection due to a bad/slow chain
        bool m_protect{false};
    };

    ChainSyncTimeoutState m_chain_sync;

    //! Time of last new block announcement
    int64_t m_last_block_announcement{0};

    /*
     * State associated with objects download.
     *
     * Tx download algorithm:
     *
     *   When inv comes in, queue up (process_time, inv) inside the peer's
     *   CNodeState (m_object_process_time) as long as m_object_announced for the peer
     *   isn't too big (MAX_PEER_OBJECT_ANNOUNCEMENTS).
     *
     *   The process_time for a objects is set to nNow for outbound peers,
     *   nNow + 2 seconds for inbound peers. This is the time at which we'll
     *   consider trying to request the objects from the peer in
     *   SendMessages(). The delay for inbound peers is to allow outbound peers
     *   a chance to announce before we request from inbound peers, to prevent
     *   an adversary from using inbound connections to blind us to a
     *   objects (InvBlock).
     *
     *   When we call SendMessages() for a given peer,
     *   we will loop over the objects in m_object_process_time, looking
     *   at the objects whose process_time <= nNow. We'll request each
     *   such objects that we don't have already and that hasn't been
     *   requested from another peer recently, up until we hit the
     *   MAX_PEER_OBJECT_IN_FLIGHT limit for the peer. Then we'll update
     *   g_already_asked_for for each requested inv, storing the time of the
     *   GETDATA request. We use g_already_asked_for to coordinate objects
     *   requests amongst our peers.
     *
     *   For objects that we still need but we have already recently
     *   requested from some other peer, we'll reinsert (process_time, inv)
     *   back into the peer's m_object_process_time at the point in the future at
     *   which the most recent GETDATA request would time out (ie
     *   GetObjectInterval + the request time stored in g_already_asked_for).
     *   We add an additional delay for inbound peers, again to prefer
     *   attempting download from outbound peers first.
     *   We also add an extra small random delay up to 2 seconds
     *   to avoid biasing some peers over others. (e.g., due to fixed ordering
     *   of peer processing in ThreadMessageHandler).
     *
     *   When we receive a objects from a peer, we remove the inv from the
     *   peer's m_object_in_flight set and from their recently announced set
     *   (m_object_announced).  We also clear g_already_asked_for for that entry, so
     *   that if somehow the objects is not accepted but also not added to
     *   the reject filter, then we will eventually redownload from other
     *   peers.
     */
    struct ObjectDownloadState {
        /* Track when to attempt download of announced objects (process
         * time in micros -> inv)
         */
        std::multimap<std::chrono::microseconds, CInv> m_object_process_time;

        //! Store all the objects a peer has recently announced
        std::set<CInv> m_object_announced;

        //! Store objects which were requested by us, with timestamp
        std::map<CInv, std::chrono::microseconds> m_object_in_flight;

        //! Periodically check for stuck getdata requests
        std::chrono::microseconds m_check_expiry_timer{0};
    };

    ObjectDownloadState m_object_download;

    //! The GETDATA-only objects (see IsGetDataOnlyObject) we have recently asked this peer for.
    //! Only we ever add to this, so a peer cannot use it to authorise its own payload. An entry is
    //! erased by the answer it authorises and ages out after RECENT_OBJECT_REQUEST_TTL_INTERVALS, so
    //! one GETDATA buys exactly one accepted object, within a bounded window: a peer can neither
    //! replay the payload it induced a request for, nor bank an unanswered request to spend later.
    unordered_lru_cache<uint256, RequestedObject, StaticSaltedHasher, MAX_RECENT_OBJECT_REQUESTS>
        m_recent_object_requests;

    //! Whether this peer is an inbound connection
    const bool m_is_inbound;

    //! A rolling bloom filter of all announced tx CInvs to this peer.
    CRollingBloomFilter m_recently_announced_invs = CRollingBloomFilter{INVENTORY_MAX_RECENT_RELAY, 0.000001};

    CNodeState(bool is_inbound) : m_is_inbound(is_inbound) {}
};

class PeerManagerImpl final : public PeerManager
{
public:
    PeerManagerImpl(const CChainParams& chainparams, CConnman& connman, AddrMan& addrman, BanMan* banman,
                    ChainstateManager& chainman, CTxMemPool& pool,
                    CMasternodeMetaMan& mn_metaman, CMasternodeSync& mn_sync,
                    CGovernanceManager& govman, CSporkManager& sporkman,
                    const CActiveMasternodeManager* const mn_activeman,
                    const std::unique_ptr<CDeterministicMNManager>& dmnman,
                    const std::unique_ptr<CJContext>& cj_ctx,
                    const std::unique_ptr<LLMQContext>& llmq_ctx,
                    const std::unique_ptr<dsl::CPoSeServiceManager>& dslman,
                    bool ignore_incoming_txs,
                    dsl::CFaultInjector* faultinjector);

    /** Overridden from CValidationInterface. */
    void BlockConnected(const std::shared_ptr<const CBlock>& pblock, const CBlockIndex* pindexConnected) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, !m_recent_confirmed_transactions_mutex);
    void BlockDisconnected(const std::shared_ptr<const CBlock> &block, const CBlockIndex* pindex) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_recent_confirmed_transactions_mutex);
    void UpdatedBlockTip(const CBlockIndex *pindexNew, const CBlockIndex *pindexFork, bool fInitialDownload) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, !m_dsl_tick_mutex);
    void UpdatedBlockTipFinal(const CBlockIndex* pindexNew, const CBlockIndex* pindexFork, bool fInitialDownload) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_dsl_tick_mutex);
    void SynchronousUpdatedBlockTip(const CBlockIndex* pindexNew, const CBlockIndex* pindexFork, bool fInitialDownload) override;
    void BlockChecked(const CBlock& block, const BlockValidationState& state) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void NewPoWValidBlock(const CBlockIndex *pindex, const std::shared_ptr<const CBlock>& pblock) override;

    /** Implement NetEventsInterface */
    void InitializeNode(CNode& node, ServiceFlags our_services) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void FinalizeNode(const CNode& node) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    bool ProcessMessages(CNode* pfrom, std::atomic<bool>& interrupt) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, !m_recent_confirmed_transactions_mutex, !m_most_recent_block_mutex, g_msgproc_mutex);
    bool SendMessages(CNode* pto) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, !m_recent_confirmed_transactions_mutex, g_msgproc_mutex);

    /** Implement PeerManager */
    void StartScheduledTasks(CScheduler& scheduler) override;
    void CheckForStaleTipAndEvictPeers() override;
    std::optional<std::string> FetchBlock(NodeId peer_id, const CBlockIndex& block_index) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    bool GetNodeStateStats(NodeId nodeid, CNodeStateStats& stats) const override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    bool IgnoresIncomingTxs() override { return m_ignore_incoming_txs; }
    void SendPings() override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);;
    void PushInventory(NodeId nodeid, const CInv& inv) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void RelayInv(CInv &inv) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void RelayInv(CInv &inv, const int minProtoVersion) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void RelayInvFiltered(CInv &inv, const CTransaction &relatedTx, const int minProtoVersion) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void RelayInvFiltered(CInv &inv, const uint256 &relatedTxHash, const int minProtoVersion) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void RelayTransaction(const uint256& txid) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void RelayRecoveredSig(const uint256& sigHash) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void RelayDSQ(const CCoinJoinQueue& queue) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void SetBestHeight(int height) override { m_best_height = height; };
    void Misbehaving(const NodeId pnode, const int howmuch, const std::string& message = "") override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void ProcessMessage(CNode& pfrom, const std::string& msg_type, CDataStream& vRecv,
                        const std::chrono::microseconds time_received, const std::atomic<bool>& interruptMsgProc) override
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, !m_recent_confirmed_transactions_mutex, !m_most_recent_block_mutex, g_msgproc_mutex);
    void UpdateLastBlockAnnounceTime(NodeId node, int64_t time_in_seconds) override;
    bool IsBanned(NodeId pnode) override EXCLUSIVE_LOCKS_REQUIRED(cs_main, !m_peer_mutex);
    void EraseObjectRequest(NodeId nodeid, const CInv& inv) override EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    bool ConsumeObjectRequest(NodeId nodeid, const CInv& inv) override EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    GetDataResponse ConsumeGetDataResponse(NodeId nodeid, const CInv& inv) override EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    bool ConsumeUselessGetDataResponse(NodeId nodeid, const CInv& inv) override EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    void RequestObject(NodeId nodeid, const CInv& inv, std::chrono::microseconds current_time,
                       bool is_masternode, bool fForce = false) override EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    size_t GetRequestedObjectCount(NodeId nodeid) const override EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    size_t RunReportPreverifyJobsForTest(size_t max) override;
    void SetDSLTokensForTest(NodeId nodeid, double tokens) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void SetDSLChainHeightForTest(int height) override;
    bool IsInvInFilter(NodeId nodeid, const uint256& hash) const override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void AskPeersForTransaction(const uint256& txid, bool is_masternode) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
private:
    /** The DSL service probe: ingest a probe message from a peer and relay it on
     *  first sight. No-ops below the DSL activation height. */
    void ProcessDSLMessage(CNode& pfrom, Peer& peer, const std::string& msg_type, CDataStream& vRecv)
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, g_msgproc_mutex);
    /** Once an epoch: re-read the masternode count the DSL bounds are sized
     *  from, and forget the identities granted up-front credit. */
    void RefreshDSLBudgetEpoch() EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);
    /** Take one DSL message out of this peer's entry budget. False means the
     *  budget is empty and the message is dropped unread. */
    bool ChargeDSLMessageBudget(const CNode& pfrom, Peer& peer) EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);
    /** Read one DSL message off the wire, scoring the peer if it cannot be
     *  read at all. */
    template <typename T>
    bool ReadDSLMessage(CDataStream& vRecv, NodeId nodeid, const std::string& msg_type, T& obj)
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    /** Per-block DSL epoch tick: roll the epoch, announce our own liveness, and
     *  at the cutoff turn silence into signed reports. Runs at the end of the
     *  block's UpdatedBlockTip event (UpdatedBlockTipFinal); blockchain_synced is
     *  the masternode sync as UpdatedBlockTip found it, earlier in that event. */
    void ProcessDSLTick(const CBlockIndex* pindexNew, bool blockchain_synced, std::optional<uint64_t> obs_generation);
    /** Hold an announcement before its base block or local epoch tick.
     *  With a connected base, false means the tick already began that epoch
     *  (its drain may still be pending); process the response directly. */
    bool HoldDSLEarlyResponse(NodeId from, const dsl::CPoSeServiceResponse& resp, uint32_t tip_epoch, int64_t blocks_early,
                             size_t hold_max, const uint256& connected_base = uint256{},
                             const CBLSPublicKey* connected_operator = nullptr);
    /** A payload that is, byte for byte, a held announcement's serialization (dsl::ResponseWireHash), before it is
     *  decoded: it reads to that entry, so it vouches for it by HoldDSLEarlyResponse's rule where that rule needs
     *  no signature check -- the copy comes for the same connected base the entry was held for, or before its
     *  base. False when it did nothing: no such entry, a copy for another connected base (which needs its
     *  signature checked), or the tick already began the epoch; the copy then takes the ordinary path
     *  (sentinelfix.md 4.2). */
    bool VouchDSLEarlyResponseCopy(NodeId from, const dsl::ResponseWire& wire, int64_t blocks_early,
                                   const uint256& connected_base);
    /** A disconnecting peer stops vouching for the early announcements it
     *  delivered; connected_height is the chain height it connected at. */
    void ForgetDSLEarlyVoucher(NodeId id, int connected_height);
    /**
     * Whether an injected fault holds one of this node's own DSL actions back
     * at this height: a drop of the kind, or a delay whose `param` blocks past
     * `normalOffset` have not elapsed in the epoch. Counts the hit and logs it.
     * With no injector, or a disabled one, this is a null check and false.
     */
    bool DslFaultHolds(dsl::FaultKind drop, dsl::FaultKind delay, uint32_t pos, uint32_t normalOffset,
                       int height, const char* what);
    /** Flood a DSL probe message to every full-relay peer except `skip_id`. */
    template <typename T>
    void RelayDSLMessage(const std::string& msg_type, const T& obj, NodeId skip_id);
    /** The first relay of own reports taken from m_dsl_waiting. One goes back to wait while its epoch's base block is
     *  not on the active chain, where the peers would not take it, or while no peer is there to send it to. One the
     *  store no longer holds -- a reorg replaced the base -- or whose epoch is over is dropped. Called by the scheduler
     *  for those due and by the tick for all; no lock is held. */
    void RelayWaitingDSLReports(std::vector<dsl::WaitingReports::Entry> entries);
    /**
     * Whether a relayed Sentinel commitment is one a block producer here may
     * carry for its epoch: the format its boundary requires, bitfields the size
     * of the epoch-base list, the attesting profile and the quorum the epoch
     * selects, and a threshold signature that verifies over `msgHash`. The block
     * rule re-checks all of it before the commitment enters a block
     * (CheckPoSeServiceCommitmentTx); this decides whether it is kept and
     * relayed. `reason` names the first check that failed.
     */
    bool CheckRelayedServiceCommitment(const CPoSeServiceCommitment& commitment, const CBlockIndex* pindexEpochBase,
                                       const uint256& msgHash, std::string& reason) const;

    void _RelayTransaction(const uint256& txid) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    /** Helpers to process result of external handlers of message */
    void ProcessPeerMsgRet(const PeerMsgRet& ret, CNode& pfrom, const std::string& msg_type) EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);

    /** Hold an MNAUTH received before blockchain sync (see Peer::m_deferred_mnauth). */
    void DeferMNAuthUntilSynced(const CNode& pfrom, Peer& peer, const CDataStream& vRecv);
    /** Run a held MNAUTH through the ordinary handler once blockchain sync has finished. */
    void MaybeProcessDeferredMNAuth(CNode& node, Peer& peer) EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    void PostProcessMessage(MessageProcessingResult&& ret, NodeId node) override EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);

    /** Consider evicting an outbound peer based on the amount of time they've been behind our tip */
    void ConsiderEviction(CNode& pto, Peer& peer, std::chrono::seconds time_in_seconds) EXCLUSIVE_LOCKS_REQUIRED(cs_main, g_msgproc_mutex);

    /** If we have extra outbound peers, try to disconnect the one with the oldest block announcement */
    void EvictExtraOutboundPeers(std::chrono::seconds now) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    /** Retrieve unbroadcast transactions from the mempool and reattempt sending to peers */
    void ReattemptInitialBroadcast(CScheduler& scheduler) EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);

    /**
     * Private implementation of IsInvInFilter which does not call GetPeerRef; to be prefered when the PeerRef is available.
     */
    bool IsInvInFilter(const Peer& peer, const uint256& hash) const;

    /** Get a shared pointer to the Peer object.
     *  May return an empty shared_ptr if the Peer object can't be found. */
    PeerRef GetPeerRef(NodeId id) const EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);

    /** Get a shared pointer to the Peer object and remove it from m_peer_map.
     *  May return an empty shared_ptr if the Peer object can't be found. */
    PeerRef RemovePeer(NodeId id) EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);

    /**
     * Potentially mark a node discouraged based on the contents of a BlockValidationState object
     *
     * @param[in] via_compact_block this bool is passed in because net_processing should
     * punish peers differently depending on whether the data was provided in a compact
     * block message or not. If the compact block had a valid header, but contained invalid
     * txs, the peer should not be punished. See BIP 152.
     *
     * @return Returns true if the peer was punished (probably disconnected)
     */
    bool MaybePunishNodeForBlock(NodeId nodeid, const BlockValidationState& state,
                                 bool via_compact_block, const std::string& message = "")
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);

    /**
     * Potentially ban a node based on the contents of a TxValidationState object
     *
     * @return Returns true if the peer was punished (probably disconnected)
     *
     * Changes here may need to be reflected in TxRelayMayResultInDisconnect().
     */
    bool MaybePunishNodeForTx(NodeId nodeid, const TxValidationState& state, const std::string& message = "")
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);

    /** Maybe disconnect a peer and discourage future connections from its address.
     *
     * @param[in]   pnode     The node to check.
     * @param[in]   peer      The peer object to check.
     * @return                True if the peer was marked for disconnection in this function
     */
    bool MaybeDiscourageAndDisconnect(CNode& pnode, Peer& peer);

    /** Log, without -debug too, why the address of the peer gets marked as discouraged, if it is the address of a masternode. */
    void LogDiscouragedMasternode(const CNode& pnode, const std::string& reason) const;

    void ProcessOrphanTx(std::set<uint256>& orphan_work_set) EXCLUSIVE_LOCKS_REQUIRED(cs_main, g_cs_orphans)
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);
    /** Process a single headers message from a peer (`compressed`: a headers2 message). */
    void ProcessHeadersMessage(CNode& pfrom, Peer& peer,
                               const std::vector<CBlockHeader>& headers,
                               bool via_compact_block, bool compressed)
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, g_msgproc_mutex);
    /** Various helpers for headers processing, invoked by ProcessHeadersMessage() */
    /** Deal with state tracking and headers sync for peers that send the
     * occasional non-connecting header (this can happen due to BIP 130 headers
     * announcements for blocks interacting with the MAX_FUTURE_BLOCK_TIME rule). */
    void HandleFewUnconnectingHeaders(CNode& pfrom, Peer& peer, const std::vector<CBlockHeader>& headers)
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, g_msgproc_mutex);
    /** Return true if the headers connect to each other, false otherwise */
    bool CheckHeadersAreContinuous(const std::vector<CBlockHeader>& headers) const;
    /** The highest height a header without its block is taken at now (see UNBACKED_HEADER_AHEAD) */
    int MaxUnbackedHeaderHeight() const EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Of a header without its block about to be taken: whether it branches off too deep to take, and whether it
     *  opens a new branch (its parent already has a child), at a proof-of-stake height */
    void ClassifyUnbackedHeader(const CBlockIndex& parent, bool& too_deep, bool& opens_branch) const EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Whether this peer's new branches count against its network group instead of its connection: inbound, without
     *  the noban permission (see MAX_UNBACKED_FORKS_PER_PEER) */
    static bool CountsUnbackedForksByGroup(const CNode& pfrom) { return pfrom.IsInboundConn() && !pfrom.HasPermission(NetPermissionFlags::NoBan); }
    /** Whether this peer may open another new branch now: fewer than MAX_UNBACKED_FORKS_PER_PEER of the branches it
     *  (or, for a peer counted by group, its network group) opened within UNBACKED_FORK_WINDOW are on a block never
     *  connected (the others are forgotten here) */
    bool UnbackedForkRoom(const CNode& pfrom) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Notes that this peer opened a new branch with `hash`, if that is now an index entry never connected */
    void NoteUnbackedFork(const CNode& pfrom, const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Notes that the limits on headers without blocks (or validation, for a block not asked for) dropped something
     *  from this peer now (see CNodeState::m_unbacked_dropped_at) */
    void NoteUnbackedDrop(NodeId nodeid) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** A peer the depth limit on headers without blocks does not apply to (MAX_UNBACKED_FORK_DEPTH): one added by
     *  hand, or with the noban permission */
    static bool TrustedWithDeepFork(const CNode& pfrom) { return pfrom.IsManualConn() || pfrom.HasPermission(NetPermissionFlags::NoBan); }
    /** The depth limit dropped headers from this peer: `branch`, the new ones, on `parent`, `count` of the message's
     *  own `limit`. From an outbound peer, when they offer more work than the tip or fill the message
     *  (node::DeepForkWarrants): a log line without -debug (at most once per DEEP_FORK_LOG_INTERVAL) and the node's
     *  warning on (cleared in CheckForStaleTipAndEvictPeers) */
    void MaybeWarnDeepFork(const CNode& pfrom, const CBlockIndex& parent, Span<const CBlockHeader> branch,
                           size_t count, size_t limit) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Request further headers from this peer with a given locator.
     * We don't issue a getheaders message if we have a recent one outstanding.
     * This returns true if a getheaders is actually sent, and false otherwise.
     */
    bool MaybeSendGetHeaders(CNode& pfrom, const std::string& msg_type, const CBlockLocator& locator, Peer& peer)
        EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);
    /** Potentially fetch blocks from this peer upon receipt of a new headers tip */
    void HeadersDirectFetchBlocks(CNode& pfrom, const Peer& peer, const CBlockIndex* pindexLast);
    /** Update peer state based on received headers message */
    void UpdatePeerStateForReceivedHeaders(CNode& pfrom, const CBlockIndex *pindexLast, bool received_new_header, bool may_have_more_headers);

    void SendBlockTransactions(CNode& pfrom, const CBlock& block, const BlockTransactionsRequest& req)
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex);

    /** Send a version message to a peer */
    void PushNodeVersion(CNode& pnode, const Peer& peer);

    /** Send a ping message every PING_INTERVAL or if requested via RPC. May
     *  mark the peer to be disconnected if a ping has timed out.
     *  We use mockable time for ping timeouts, so setmocktime may cause pings
     *  to time out. */
    void MaybeSendPing(CNode& node_to, Peer& peer, std::chrono::microseconds now);

    /** Send `addr` messages on a regular schedule. */
    void MaybeSendAddr(CNode& node, Peer& peer, std::chrono::microseconds current_time)
        EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);

    /** Relay (gossip) an address to a few randomly chosen nodes.
     *
     * @param[in] originator   The id of the peer that sent us the address. We don't want to relay it back.
     * @param[in] addr         Address to relay.
     * @param[in] fReachable   Whether the address' network is reachable. We relay unreachable
     *                         addresses less.
     */
    void RelayAddress(NodeId originator, const CAddress& addr, bool fReachable)
        EXCLUSIVE_LOCKS_REQUIRED(!m_peer_mutex, g_msgproc_mutex);

    const CChainParams& m_chainparams;
    CConnman& m_connman;
    AddrMan& m_addrman;
    /** Pointer to this node's banman. May be nullptr - check existence before dereferencing. */
    BanMan* const m_banman;
    ChainstateManager& m_chainman;
    CTxMemPool& m_mempool;
    std::unique_ptr<TxReconciliationTracker> m_txreconciliation;
    const std::unique_ptr<CDeterministicMNManager>& m_dmnman;
    const std::unique_ptr<CJContext>& m_cj_ctx;
    const std::unique_ptr<LLMQContext>& m_llmq_ctx;
    CMasternodeMetaMan& m_mn_metaman;
    CMasternodeSync& m_mn_sync;
    CGovernanceManager& m_govman;
    CSporkManager& m_sporkman;
    const CActiveMasternodeManager* const m_mn_activeman;
    const std::unique_ptr<dsl::CPoSeServiceManager>& m_dslman;
    /** DSL fault injection; null or disabled on every network but devnet/regtest, and then never consulted. */
    dsl::CFaultInjector* const m_faultinjector;

    /** The last epoch this node announced its own liveness in, the last it
     *  emitted its sentinel reports for, and the last it asked the attesting
     *  quorum to sign; -1 before the first. Only the validation-interface
     *  thread writes them. */
    std::atomic<int64_t> m_dsl_last_announced_epoch{-1};
    std::atomic<int64_t> m_dsl_last_emitted_epoch{-1};
    /** This node's own reports, signed and stored, whose first relay is spread over dsl::EmitSpread(). */
    dsl::WaitingReports m_dsl_waiting;
    std::atomic<int64_t> m_dsl_last_signed_epoch{-1};
    /** What this node asked the quorum to sign for m_dsl_last_signed_epoch:
     *  the message hash and the quorum. The later ticks of the signing window
     *  ask again for exactly that hash until the signature is recovered
     *  (ProcessDSLTick). Null when that epoch was retired without a request,
     *  i.e. this node is not a member. Validation-interface thread only. */
    uint256 m_dsl_signed_msg_hash;
    uint256 m_dsl_signed_quorum_hash;
    /** An epoch entered mid-way (a start or restart inside it): its verdict is
     *  a warm-up, never emitted, since this node did not watch it from the
     *  start and would report announcements it simply never saw as MISSED. */
    std::atomic<int64_t> m_dsl_warmup_epoch{-1};
    /** An announcement that arrived before its epoch's base block did: the
     *  announcer had connected that block and this node had not. The flood
     *  forwards each copy once, so rejecting it would lose it for the epoch
     *  and report an honest node MISSED; it is held until the block connects
     *  and processed on that tick. Nothing about it can be verified before
     *  then -- the base block, and with it the masternode list and the
     *  operator key, do not exist here yet -- so what the hold knows about an
     *  entry is who vouches for it: every LIVE peer that delivered a copy.
     *  The flood carries a genuine announcement through every honest peer, so
     *  a genuine entry gathers vouchers as the base approaches; junk is
     *  vouched for only by whoever made it up, and a peer that disconnects
     *  takes its vouching with it (ForgetDSLEarlyVoucher) -- credit does not
     *  outlive the connection, so reconnecting buys nothing. */
    struct DSLEarlyResponse {
        dsl::CPoSeServiceResponse resp;
        uint256 connected_base; // null for announcements received before their base
        std::vector<NodeId> vouchers; // live peers that delivered it, first deliverer first
        /** Who delivered it and has since disconnected -- what the drain needs
         *  to tell one departed deliverer from another, and what the contest,
         *  which weighs live vouching only, never reads. A connection that
         *  lived at least an epoch keeps its own id here; a shorter-lived one,
         *  or one past DSL_EARLY_VOUCHERS_MAX, only sets departed_shared, so
         *  that reconnecting cannot multiply the identities a drain has to
         *  tell apart. */
        std::vector<NodeId> departed;
        bool departed_shared{false};
        /** SHA-256 of its serialization (dsl::ResponseWireHash): a payload of exactly these bytes reads to this
         *  entry, so it vouches without being decoded. */
        uint256 wire_hash;
    };
    struct DSLEarlyEpoch {
        std::vector<DSLEarlyResponse> held;   // oldest first
        /** Every peer still connected that vouches for something here, and how
         *  many of this epoch's entries it vouches for. A peer disappears from
         *  this map when it disconnects, so presence here is what "live" means. */
        std::map<NodeId, size_t> vouchers;
    };
    /** Held announcements by epoch. Written by the message thread, drained by
     *  the validation-interface thread. At most two epochs are ever keyed --
     *  the tip's own, whose tick an unsynced node never runs, and the next,
     *  the only one an early announcement can name -- so the map holds at
     *  most twice DSLEarlyResponsesMax() entries whether or not a tick ever
     *  drains it; the insert path keeps that bound, not the tick. */
    Mutex m_dsl_early_mutex;
    std::map<uint32_t, DSLEarlyEpoch> m_dsl_early_responses GUARDED_BY(m_dsl_early_mutex);
    /** Which connected peers already have which exact Sentinel message (sentinelfix.md 4.3): RelayDSLMessage leaves
     *  out a peer that sent us these bytes, or was sent them outside a relay, before this node first relays them; a
     *  later relay of the same bytes starts over, and a reorg the store follows is followed here too (ProcessDSLTick).
     *  It has its own lock; its capacity and expiry follow the epoch (RefreshDSLBudgetEpoch, at the first Sentinel
     *  message after an epoch change; before the first one, the capacity of the masternode floor). A note carries
     *  the table's generation as read before the message touched the store, and the tick brackets the store's
     *  forgetting and the table's in a ForgetWindow, so that following a reorg races no note and no relay. */
    dsl::SeenTable m_dsl_seen;
    /** The Sentinel tick of the UpdatedBlockTip event being delivered: UpdatedBlockTip notes its block and whether
     *  the blockchain stage of the masternode sync was done at that point, and UpdatedBlockTipFinal runs the tick
     *  from the note at the end of the same event. Only the validation queue's thread uses it, one event at a time;
     *  there is at most one note, taken by its own event's end. It carries the generation of this event's own
     *  notification (dsl::ObservationMark::EventBegin), if the event has one. */
    struct DSLTickNote {
        const CBlockIndex* pindex{nullptr};
        bool blockchain_synced{false};
        std::optional<uint64_t> obs_generation;
    };
    Mutex m_dsl_tick_mutex;
    std::optional<DSLTickNote> m_dsl_tick_note GUARDED_BY(m_dsl_tick_mutex);
    bool m_dsl_first_tick{true};
    /** The masternode count the per-peer DSL budget is sized from, and the
     *  epoch in which it was read: the list is walked once an epoch, not once
     *  a message. A list that grows mid-epoch is accounted for at the next
     *  one, which the budget's headroom covers several times over. */
    int64_t m_dsl_budget_mn_count GUARDED_BY(g_msgproc_mutex){0};
    int64_t m_dsl_budget_epoch GUARDED_BY(g_msgproc_mutex){-1};
    /** Connections of each masternode identity handed up-front DSL credit in
     *  the current epoch. Only MNAUTH-verified identities are ever keyed, and
     *  the map is emptied at every epoch, so it holds at most the list. */
    std::map<uint256, int> m_dsl_identity_grants GUARDED_BY(g_msgproc_mutex);
    /** Connections this node opened to each target handed up-front DSL credit
     *  in the current epoch, keyed by address without the port, or by the name
     *  a name-proxied connection was opened by. Emptied at every epoch; nothing
     *  else bounds it but how many connections this node opens in one. */
    std::map<std::string, int> m_dsl_outbound_grants GUARDED_BY(g_msgproc_mutex);

    /** The height of the best chain */
    std::atomic<int> m_best_height{-1};
    /** DSL activation follows the connected chain, even while the queued
     *  UpdatedBlockTip callback (and the local epoch tick) is delayed. */
    std::atomic<int> m_dsl_chain_height{-1};

    /** Next time to check for stale tip */
    std::chrono::seconds m_stale_tip_check_time GUARDED_BY(cs_main){0s};

    /** Whether this node is running in -blocksonly mode */
    const bool m_ignore_incoming_txs;

    /** The depth limit on headers without their blocks (MAX_UNBACKED_FORK_DEPTH; regtest: -testunbackedforkdepth) */
    const int m_unbacked_fork_depth;

    /** The new branches inbound peers opened, by network group (see MAX_UNBACKED_FORKS_PER_PEER). In memory only: a
     *  restart starts the counts again, as it does the connections'. */
    node::UnbackedForkBudget m_unbacked_group_forks GUARDED_BY(cs_main){MAX_UNBACKED_FORKS_PER_PEER, UNBACKED_FORK_WINDOW, MAX_UNBACKED_FORK_GROUPS};

    /** While the node's deep-fork warning is on: when an outbound peer last served headers that warrant it
     *  (MaybeWarnDeepFork); and when such headers were last logged */
    std::optional<std::chrono::seconds> m_deep_fork_seen_at GUARDED_BY(cs_main);
    std::optional<std::chrono::seconds> m_deep_fork_logged_at GUARDED_BY(cs_main);

    bool RejectIncomingTxs(const CNode& peer) const;

    /** Whether we've completed initial sync yet, for determining when to turn
      * on extra block-relay-only peers. */
    bool m_initial_sync_finished GUARDED_BY(cs_main){false};

    /** Protects m_peer_map. This mutex must not be locked while holding a lock
     *  on any of the mutexes inside a Peer object. */
    mutable Mutex m_peer_mutex;
    /**
     * Map of all Peer objects, keyed by peer id. This map is protected
     * by the m_peer_mutex. Once a shared pointer reference is
     * taken, the lock may be released. Individual fields are protected by
     * their own locks.
     */
    std::map<NodeId, PeerRef> m_peer_map GUARDED_BY(m_peer_mutex);

    /** Map maintaining per-node state. */
    std::map<NodeId, CNodeState> m_node_states GUARDED_BY(cs_main);

    /** Get a pointer to a const CNodeState, used when not mutating the CNodeState object. */
    const CNodeState* State(NodeId pnode) const EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Get a pointer to a mutable CNodeState. */
    CNodeState* State(NodeId pnode) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    std::atomic<std::chrono::microseconds> m_next_inv_to_inbounds{0us};

    /** Check whether the last unknown block a peer advertised is not yet known. */
    void ProcessBlockAvailability(NodeId nodeid) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Update tracking information about which blocks a peer is assumed to have. */
    void UpdateBlockAvailability(NodeId nodeid, const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    bool CanDirectFetch() EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Whether a block from a peer on `parent` waits until the chain it builds on is complete here (see ProcessBlock):
     *  above the last proof-of-work block, outside initial block download. */
    bool BlockWaitsForParent(const CBlockIndex& parent) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    /** Blocks asked for with getblockfrompeer, each with the peer it was asked from: processed whatever the chain
     *  they build on (see ProcessBlock), until that peer has answered, the block is stored or the peer is gone. */
    std::map<uint256, NodeId> m_blocks_fetched_on_request GUARDED_BY(cs_main);

    /**
     * To prevent fingerprinting attacks, only send blocks/headers outside of the
     * active chain if they are no more than a month older (both in time, and in
     * best equivalent proof of work) than the best header chain we know about and
     * we fully-validated them at some point.
     */
    bool BlockRequestAllowed(const CBlockIndex* pindex) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    bool AlreadyHaveBlock(const uint256& block_hash) EXCLUSIVE_LOCKS_REQUIRED(cs_main);
    void ProcessGetBlockData(CNode& pfrom, Peer& peer, const CInv& inv, llmq::CInstantSendManager& isman);

    /**
     * Validation logic for compact filters request handling.
     *
     * May disconnect from the peer in the case of a bad request.
     *
     * @param[in]   node            The node that we received the request from
     * @param[in]   peer            The peer that we received the request from
     * @param[in]   filter_type     The filter type the request is for. Must be basic filters.
     * @param[in]   start_height    The start height for the request
     * @param[in]   stop_hash       The stop_hash for the request
     * @param[in]   max_height_diff The maximum number of items permitted to request, as specified in BIP 157
     * @param[out]  stop_index      The CBlockIndex for the stop_hash block, if the request can be serviced.
     * @param[out]  filter_index    The filter index, if the request can be serviced.
     * @return                      True if the request can be serviced.
     */
    bool PrepareBlockFilterRequest(CNode& node, Peer& peer,
                                   BlockFilterType filter_type, uint32_t start_height,
                                   const uint256& stop_hash, uint32_t max_height_diff,
                                   const CBlockIndex*& stop_index,
                                   BlockFilterIndex*& filter_index);

    /**
     * Handle a cfilters request.
     *
     * May disconnect from the peer in the case of a bad request.
     *
     * @param[in]   node            The node that we received the request from
     * @param[in]   peer            The peer that we received the request from
     * @param[in]   vRecv           The raw message received
     */
    void ProcessGetCFilters(CNode& node, Peer& peer, CDataStream& vRecv);

    /**
     * Handle a cfheaders request.
     *
     * May disconnect from the peer in the case of a bad request.
     *
     * @param[in]   node            The node that we received the request from
     * @param[in]   peer            The peer that we received the request from
     * @param[in]   vRecv           The raw message received
     */
    void ProcessGetCFHeaders(CNode& node, Peer& peer, CDataStream& vRecv);

    /**
     * Handle a getcfcheckpt request.
     *
     * May disconnect from the peer in the case of a bad request.
     *
     * @param[in]   node            The node that we received the request from
     * @param[in]   peer            The peer that we received the request from
     * @param[in]   vRecv           The raw message received
     */
    void ProcessGetCFCheckPt(CNode& node, Peer& peer, CDataStream& vRecv);

    /** Checks if address relay is permitted with peer. If needed, initializes
     * the m_addr_known bloom filter and sets m_addr_relay_enabled to true.
     *
     *  @return   True if address relay is enabled with peer
     *            False if address relay is disallowed
     */
    bool SetupAddressRelay(const CNode& node, Peer& peer) EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);

    void AddAddressKnown(Peer& peer, const CAddress& addr) EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);
    void PushAddress(Peer& peer, const CAddress& addr, FastRandomContext& insecure_rand) EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);

    /** Refill the peer's GETMNLISTDIFF token bucket and take a token if one is available. */
    bool ConsumeMNListRequestToken(const CNode& node, Peer& peer) EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);

    /** Number of nodes with fSyncStarted. */
    int nSyncStarted GUARDED_BY(cs_main) = 0;

    /** Hash of the last block we received via INV */
    uint256 m_last_block_inv_triggering_headers_sync GUARDED_BY(g_msgproc_mutex){};

    /**
     * Sources of received blocks, saved to be able punish them when processing
     * happens afterwards.
     * Set mapBlockSource[hash].second to false if the node should not be
     * punished if the block is invalid.
     */
    std::map<uint256, std::pair<NodeId, bool>> mapBlockSource GUARDED_BY(cs_main);

    /** Number of outbound peers with m_chain_sync.m_protect. */
    int m_outbound_peers_with_protect_from_disconnect GUARDED_BY(cs_main) = 0;

    /** Number of preferable block download peers. */
    int m_num_preferred_download_peers GUARDED_BY(cs_main){0};

    /** Stalling timeout for blocks in IBD */
    std::atomic<std::chrono::seconds> m_block_stalling_timeout{BLOCK_STALLING_TIMEOUT_DEFAULT};

    bool AlreadyHave(const CInv& inv)
        EXCLUSIVE_LOCKS_REQUIRED(cs_main, !m_recent_confirmed_transactions_mutex);

    /** Whether the node knows the transaction as mined: it is not in the mempool (where a transaction from a
     *  disconnected block is back), and either the rolling filter of recently confirmed transactions or the
     *  transaction index has its txid. */
    bool AlreadyMined(const uint256& txid)
        EXCLUSIVE_LOCKS_REQUIRED(cs_main, !m_recent_confirmed_transactions_mutex);

    /**
     * Filter for transactions that were recently rejected by the mempool.
     * These are not rerequested until the chain tip changes, at which point
     * the entire filter is reset.
     *
     * Without this filter we'd be re-requesting txs from each of our peers,
     * increasing bandwidth consumption considerably. For instance, with 100
     * peers, half of which relay a tx we don't accept, that might be a 50x
     * bandwidth increase. A flooding attacker attempting to roll-over the
     * filter using minimum-sized, 60byte, transactions might manage to send
     * 1000/sec if we have fast peers, so we pick 120,000 to give our peers a
     * two minute window to send invs to us.
     *
     * Decreasing the false positive rate is fairly cheap, so we pick one in a
     * million to make it highly unlikely for users to have issues with this
     * filter.
     *
     * Memory used: 1.3 MB
     */
    CRollingBloomFilter m_recent_rejects GUARDED_BY(::cs_main){120'000, 0.000'001};
    uint256 hashRecentRejectsChainTip GUARDED_BY(cs_main);

    /*
     * Filter for transactions that have been recently confirmed.
     * We use this to avoid requesting transactions that have already been
     * confirnmed.
     *
     * Blocks don't typically have more than 4000 transactions, so this should
     * be at least six blocks (~1 hr) worth of transactions that we can store,
     * inserting both a txid and wtxid for every observed transaction.
     * If the number of transactions appearing in a block goes up, or if we are
     * seeing getdata requests more than an hour after initial announcement, we
     * can increase this number.
     * The false positive rate of 1/1M should come out to less than 1
     * transaction per day that would be inadvertently ignored (which is the
     * same probability that we have in the reject filter).
     */
    Mutex m_recent_confirmed_transactions_mutex;
    CRollingBloomFilter m_recent_confirmed_transactions GUARDED_BY(m_recent_confirmed_transactions_mutex){48'000, 0.000'001};

    /**
     * For sending `inv`s to inbound peers, we use a single (exponentially
     * distributed) timer for all peers. If we used a separate timer for each
     * peer, a spy node could make multiple inbound connections to us to
     * accurately determine when we received the transaction (and potentially
     * determine the transaction's origin). */
    std::chrono::microseconds NextInvToInbounds(std::chrono::microseconds now,
                                                std::chrono::seconds average_interval);


    // All of the following cache a recent block, and are protected by m_most_recent_block_mutex
    Mutex m_most_recent_block_mutex;
    std::shared_ptr<const CBlock> m_most_recent_block GUARDED_BY(m_most_recent_block_mutex);
    std::shared_ptr<const CBlockHeaderAndShortTxIDs> m_most_recent_compact_block GUARDED_BY(m_most_recent_block_mutex);
    uint256 m_most_recent_block_hash GUARDED_BY(m_most_recent_block_mutex);

    /** Height of the highest block announced using BIP 152 high-bandwidth mode. */
    int m_highest_fast_announce GUARDED_BY(::cs_main){0};

    /** Have we requested this block from a peer */
    bool IsBlockRequested(const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    /** Have we requested this block from an outbound peer */
    bool IsBlockRequestedFromOutbound(const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    /** Remove this block from our tracked requested blocks. Called if:
     *  - the block has been received from a peer
     *  - the request for the block has timed out
     * If "from_peer" is specified, then only remove the block if it is in
     * flight from that peer (to avoid one peer's network traffic from
     * affecting another's state).
     */
    void RemoveBlockRequest(const uint256& hash, std::optional<NodeId> from_peer) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    /* Mark a block as in flight
     * Returns false, still setting pit, if the block was already in flight from the same peer
     * pit will only be valid as long as the same cs_main lock is being held
     */
    bool BlockRequested(NodeId nodeid, const CBlockIndex& block, std::list<QueuedBlock>::iterator** pit = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    bool TipMayBeStale() EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    /** Update pindexLastCommonBlock and add not-in-flight missing successors to vBlocks, until it has
     *  at most count entries.
     */
    void FindNextBlocksToDownload(const Peer& peer, unsigned int count, std::vector<const CBlockIndex*>& vBlocks, NodeId& nodeStaller) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    /* Multimap used to preserve insertion order */
    typedef std::multimap<uint256, std::pair<NodeId, std::list<QueuedBlock>::iterator>> BlockDownloadMap;
    BlockDownloadMap mapBlocksInFlight GUARDED_BY(cs_main);

    /** When our tip was last updated. */
    std::atomic<std::chrono::seconds> m_last_tip_update{0s};

    /** Determine whether or not a peer can request a transaction, and return it (or nullptr if not found or not allowed). */
    CTransactionRef FindTxForGetData(const CNode* peer, const uint256& txid, const std::chrono::seconds mempool_req, const std::chrono::seconds now) LOCKS_EXCLUDED(cs_main);

    void ProcessGetData(CNode& pfrom, Peer& peer, const std::atomic<bool>& interruptMsgProc) EXCLUSIVE_LOCKS_REQUIRED(peer.m_getdata_requests_mutex) LOCKS_EXCLUDED(::cs_main);

    /** Process a new block. Perform any post-processing housekeeping */
    void ProcessBlock(CNode& from, const std::shared_ptr<const CBlock>& pblock, bool force_processing);

    /** Process compact block txns  */
    void ProcessCompactBlockTxns(CNode& pfrom, Peer& peer, const BlockTransactions& block_transactions)
        EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex, !m_peer_mutex, !m_most_recent_block_mutex);

    /** Relay map (txid -> CTransactionRef) */
    typedef std::map<uint256, CTransactionRef> MapRelay;
    MapRelay mapRelay GUARDED_BY(cs_main);
    /** Expiration-time ordered list of (expire time, relay map entry) pairs. */
    std::deque<std::pair<std::chrono::microseconds, MapRelay::iterator>> g_relay_expiration GUARDED_BY(cs_main);

    /**
     * When a peer sends us a valid block, instruct it to announce blocks to us
     * using CMPCTBLOCK if possible by adding its nodeid to the end of
     * lNodesAnnouncingHeaderAndIDs, and keeping that list under a certain size by
     * removing the first element if necessary.
     */
    void MaybeSetPeerAsAnnouncingHeaderAndIDs(NodeId nodeid) EXCLUSIVE_LOCKS_REQUIRED(cs_main);

    /** Stack of nodes which we have set to announce using compact blocks */
    std::list<NodeId> lNodesAnnouncingHeaderAndIDs GUARDED_BY(cs_main);

    /** Number of peers from which we're downloading blocks. */
    int m_peers_downloading_from GUARDED_BY(cs_main) = 0;

    /** Storage for orphan information */
    TxOrphanage m_orphanage;

    void AddToCompactExtraTransactions(const CTransactionRef& tx) EXCLUSIVE_LOCKS_REQUIRED(g_cs_orphans);

    /** Orphan/conflicted/etc transactions that are kept for compact block reconstruction.
     *  The last -blockreconstructionextratxn/DEFAULT_BLOCK_RECONSTRUCTION_EXTRA_TXN of
     *  these are kept in a ring buffer */
    std::vector<std::pair<uint256, CTransactionRef>> vExtraTxnForCompact GUARDED_BY(g_cs_orphans);
    /** Offset into vExtraTxnForCompact to insert the next tx */
    size_t vExtraTxnForCompactIt GUARDED_BY(g_cs_orphans) = 0;

    // ---- SF1-C2: the report pre-verifier, and the receive queue's gate in the Sentinel wave window ----

    /** The wave window as one snapshot saw it (DSLWaveWindow), with the epoch and base the counters file it under and,
     *  for an open one, the generation of this node's observation it was open in (read under the same cs_main). */
    struct DSLWindow {
        bool open{false};
        uint32_t epoch{0};
        uint256 base;
        uint64_t generation{0};
    };
    /** Whether the wave window is open now: the active tip at or past activation, at the epoch's two wave positions
     *  (interval - interval/4 up to interval - interval/8 - 2; 18 and 19 of 24), not behind the tip last notified
     *  synchronously (no rewind under way), and on a masternode its own observation of this epoch finished on this
     *  base in the current generation. */
    DSLWindow DSLWaveWindow() const EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    /** SF1-E1: whether the wave window may be open, by the tip height the synchronous notification keeps
     *  (m_dsl_chain_height) and the positions DSLWaveWindow opens at; without cs_main. False only where that height
     *  says no: a stale height that says no leaves a held copy in arrival order for a moment (as without the gate),
     *  one that says yes leaves the answer to DSLWaveWindow. */
    bool DSLWavePositionMayBeOpen() const;
    /** Gives the peer's queued reports at its scan cursor their pre-verification jobs, as far as the peer's stored
     *  budget covers and nothing shows their processing would stop short of the signature check. */
    void ScanDSLReports(CNode& pfrom, Peer& peer)
        EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex, !m_dsl_view_mutex, !::cs_main);
    /** The list of an epoch's base, where the ordinary path has just resolved it, for the scan (sf1-c2 note 3.1). */
    void RefreshDSLView(uint32_t epoch, const CBlockIndex* base, const CDeterministicMNList& list)
        EXCLUSIVE_LOCKS_REQUIRED(!m_dsl_view_mutex, !::cs_main);
    /** The pre-verifier's limits from the masternode count the budget is sized from, wherever that count is read
     *  (RefreshDSLBudgetEpoch): waiting jobs above lowered limits go at once, without waiting for another report. */
    void ApplyDSLPreverifyLimits() EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex);

    /** The tip SynchronousUpdatedBlockTip last saw, the generation every rewind or branch switch moves on, the
     *  notified tips whose events have not run yet, and this node's own observation of the epoch, marked by the tick
     *  that emitted its reports (dsl::ObservationMark). Shared with the arming the first notification queues in the
     *  validation queue, which may outlive this object. */
    const std::shared_ptr<dsl::ObservationMark> m_dsl_obs;
    /** The epoch, base and generation whose window opening the counters last recorded (wave_window_open). */
    std::optional<std::tuple<uint32_t, uint256, uint64_t>> m_dsl_window_opened GUARDED_BY(g_msgproc_mutex);

    /** The scan's view of one epoch: its base, the base's list and the assignments derived from it. Only the
     *  message thread reads and writes it; a leaf lock. */
    struct DSLView {
        uint32_t epoch{0};
        const CBlockIndex* base{nullptr};
        CDeterministicMNList list;
        std::map<uint256, std::vector<uint256>> assigned;
    };
    mutable Mutex m_dsl_view_mutex;
    std::optional<DSLView> m_dsl_view GUARDED_BY(m_dsl_view_mutex);

    /** The pre-verifier's mode (SetDSLPreverifyModeForTest; no option sets it): 0 none, 1 a thread of its own (the
     *  default), 2 no thread (tests run its jobs). */
    const int m_dsl_preverify_mode;
    /** Declared next to last, so it goes right after the store's observer below: its thread stops before anything else
     *  of this object goes. Shared only so that the observer can hold it weakly. */
    std::shared_ptr<dsl::ReportPreverifier> m_preverifier;
    /** The pre-verifier's observer of the store's inserts (CServiceReportStore::AddInsertObserver, which holds it
     *  weakly): declared last, so it goes first, and the store forgets it -- this object never touches the store to
     *  leave, so it may go after the store, or when its construction stops half way (SF1-C2). */
    std::shared_ptr<const dsl::CServiceReportStore::InsertObserver> m_dsl_insert_observer;
};

// Keeps track of the time (in microseconds) when transactions were requested last time
unordered_limitedmap<uint256, std::chrono::microseconds, StaticSaltedHasher> g_already_asked_for(MAX_INV_SZ, MAX_INV_SZ * 2);
unordered_limitedmap<uint256, std::chrono::microseconds, StaticSaltedHasher> g_erased_object_requests(MAX_INV_SZ, MAX_INV_SZ * 2);

const CNodeState* PeerManagerImpl::State(NodeId pnode) const EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    std::map<NodeId, CNodeState>::const_iterator it = m_node_states.find(pnode);
    if (it == m_node_states.end())
        return nullptr;
    return &it->second;
}

CNodeState* PeerManagerImpl::State(NodeId pnode) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    return const_cast<CNodeState*>(std::as_const(*this).State(pnode));
}

/**
 * Whether the peer supports the address. For example, a peer that does not
 * implement BIP155 cannot receive Tor v3 addresses because it requires
 * ADDRv2 (BIP155) encoding.
 */
static bool IsAddrCompatible(const Peer& peer, const CAddress& addr)
{
    return peer.m_wants_addrv2 || addr.IsAddrV1Compatible();
}

void PeerManagerImpl::AddAddressKnown(Peer& peer, const CAddress& addr)
{
    assert(peer.m_addr_known);
    peer.m_addr_known->insert(addr.GetKey());
}

void PeerManagerImpl::PushAddress(Peer& peer, const CAddress& addr, FastRandomContext& insecure_rand)
{
    // Known checking here is only to save space from duplicates.
    // Before sending, we'll filter it again for known addresses that were
    // added after addresses were pushed.
    assert(peer.m_addr_known);
    if (addr.IsValid() && !peer.m_addr_known->contains(addr.GetKey()) && IsAddrCompatible(peer, addr)) {
        if (peer.m_addrs_to_send.size() >= MAX_ADDR_TO_SEND) {
            peer.m_addrs_to_send[insecure_rand.randrange(peer.m_addrs_to_send.size())] = addr;
        } else {
            peer.m_addrs_to_send.push_back(addr);
        }
    }
}

static void AddKnownInv(Peer& peer, const uint256& hash)
{
    auto inv_relay = peer.GetInvRelay();
    assert(inv_relay);

    LOCK(inv_relay->m_tx_inventory_mutex);
    inv_relay->m_tx_inventory_known_filter.insert(hash);
}

/** Whether this peer can serve us blocks. */
static bool CanServeBlocks(const Peer& peer)
{
    return peer.m_their_services & (NODE_NETWORK|NODE_NETWORK_LIMITED);
}

/* Whether this peer supports compressed headers (DIP 25) */
static bool UsesCompressedHeaders(const Peer& peer)
{
    return peer.m_their_services & NODE_HEADERS_COMPRESSED;
}

/** Whether this peer can only serve limited recent blocks (e.g. because
 *  it prunes old blocks) */
static bool IsLimitedPeer(const Peer& peer)
{
    return (!(peer.m_their_services & NODE_NETWORK) &&
             (peer.m_their_services & NODE_NETWORK_LIMITED));
}

/** Get maximum number of headers that can be included in one batch */
static uint16_t GetHeadersLimit(const CNode& pfrom, bool compressed)
{
    if (pfrom.GetCommonVersion() >= INCREASE_MAX_HEADERS2_VERSION && compressed) {
        return MAX_HEADERS_COMPRESSED_RESULT;
    }
    return MAX_HEADERS_UNCOMPRESSED_RESULT;
}

static void PushInv(Peer& peer, const CInv& inv)
{
    auto inv_relay = peer.GetInvRelay();
    assert(inv_relay);

    ASSERT_IF_DEBUG(inv.type != MSG_BLOCK);
    if (inv.type == MSG_BLOCK) {
        LogPrintf("%s -- WARNING: using PushInv for BLOCK inv, peer=%d\n", __func__, peer.m_id);
        return;
    }

    LOCK(inv_relay->m_tx_inventory_mutex);
    if (inv_relay->m_tx_inventory_known_filter.contains(inv.hash)) {
        LogPrint(BCLog::NET, "%s -- skipping known inv: %s peer=%d\n", __func__, inv.ToString(), peer.m_id);
        return;
    }
    LogPrint(BCLog::NET, "%s -- adding new inv: %s peer=%d\n", __func__, inv.ToString(), peer.m_id);
    if (inv.type == MSG_TX || inv.type == MSG_DSTX) {
        inv_relay->m_tx_inventory_to_send.insert(inv.hash);
        return;
    }
    inv_relay->vInventoryOtherToSend.push_back(inv);
}

std::chrono::microseconds PeerManagerImpl::NextInvToInbounds(std::chrono::microseconds now,
                                                             std::chrono::seconds average_interval)
{
    if (m_next_inv_to_inbounds.load() < now) {
        // If this function were called from multiple threads simultaneously
        // it would possible that both update the next send variable, and return a different result to their caller.
        // This is not possible in practice as only the net processing thread invokes this function.
        m_next_inv_to_inbounds = GetExponentialRand(now, average_interval);
    }
    return m_next_inv_to_inbounds;
}

bool PeerManagerImpl::IsBlockRequested(const uint256& hash)
{
    return mapBlocksInFlight.count(hash);
}

bool PeerManagerImpl::IsBlockRequestedFromOutbound(const uint256& hash)
{
    for (auto range = mapBlocksInFlight.equal_range(hash); range.first != range.second; range.first++) {
        auto [nodeid, block_it] = range.first->second;
        CNodeState& nodestate = *Assert(State(nodeid));
        if (!nodestate.m_is_inbound) return true;
    }

    return false;
}

void PeerManagerImpl::RemoveBlockRequest(const uint256& hash, std::optional<NodeId> from_peer)
{
    auto range = mapBlocksInFlight.equal_range(hash);
    if (range.first == range.second) {
        // Block was not requested from any peer
        return;
    }

    // We should not have requested too many of this block
    Assume(mapBlocksInFlight.count(hash) <= MAX_CMPCTBLOCKS_INFLIGHT_PER_BLOCK);

    while (range.first != range.second) {
        auto [node_id, list_it] = range.first->second;

        if (from_peer && *from_peer != node_id) {
            range.first++;
            continue;
        }

        CNodeState& state = *Assert(State(node_id));

        if (state.vBlocksInFlight.begin() == list_it) {
            // First block on the queue was received, update the start download time for the next one
            state.m_downloading_since = std::max(state.m_downloading_since, GetTime<std::chrono::microseconds>());
        }
        state.vBlocksInFlight.erase(list_it);

        if (state.vBlocksInFlight.empty()) {
            // Last validated block on the queue for this peer was received.
            m_peers_downloading_from--;
        }
        state.m_stalling_since = 0us;

        range.first = mapBlocksInFlight.erase(range.first);
    }
}

bool PeerManagerImpl::BlockRequested(NodeId nodeid, const CBlockIndex& block, std::list<QueuedBlock>::iterator **pit)
{
    const uint256& hash{block.GetBlockHash()};

    CNodeState *state = State(nodeid);
    assert(state != nullptr);

    Assume(mapBlocksInFlight.count(hash) <= MAX_CMPCTBLOCKS_INFLIGHT_PER_BLOCK);

    // Short-circuit most stuff in case it is from the same node
    for (auto range = mapBlocksInFlight.equal_range(hash); range.first != range.second; range.first++) {
        if (range.first->second.first == nodeid) {
            if (pit) {
                *pit = &range.first->second.second;
            }
            return false;
        }
    }

    // Make sure it's not being fetched already from same peer.
    RemoveBlockRequest(hash, nodeid);

    std::list<QueuedBlock>::iterator it = state->vBlocksInFlight.insert(state->vBlocksInFlight.end(),
            {&block, std::unique_ptr<PartiallyDownloadedBlock>(pit ? new PartiallyDownloadedBlock(&m_mempool) : nullptr)});
    if (state->vBlocksInFlight.size() == 1) {
        // We're starting a block download (batch) from this peer.
        state->m_downloading_since = GetTime<std::chrono::microseconds>();
        m_peers_downloading_from++;
    }
    auto itInFlight = mapBlocksInFlight.insert(std::make_pair(hash, std::make_pair(nodeid, it)));
    if (pit) {
        *pit = &itInFlight->second.second;
    }
    return true;
}

void PeerManagerImpl::MaybeSetPeerAsAnnouncingHeaderAndIDs(NodeId nodeid)
{
    AssertLockHeld(cs_main);

    // When in -blocksonly mode, never request high-bandwidth mode from peers. Our
    // mempool will not contain the transactions necessary to reconstruct the
    // compact block.
    if (m_ignore_incoming_txs) return;

    CNodeState* nodestate = State(nodeid);
    if (!nodestate || !nodestate->m_provides_cmpctblocks) {
        // Don't request compact blocks if the peer has not signalled support
        return;
    }

    int num_outbound_hb_peers = 0;
    for (std::list<NodeId>::iterator it = lNodesAnnouncingHeaderAndIDs.begin(); it != lNodesAnnouncingHeaderAndIDs.end(); it++) {
        if (*it == nodeid) {
            lNodesAnnouncingHeaderAndIDs.erase(it);
            lNodesAnnouncingHeaderAndIDs.push_back(nodeid);
            return;
        }
        CNodeState *state = State(*it);
        if (state != nullptr && !state->m_is_inbound) ++num_outbound_hb_peers;
    }
    if (nodestate->m_is_inbound) {
        // If we're adding an inbound HB peer, make sure we're not removing
        // our last outbound HB peer in the process.
        if (lNodesAnnouncingHeaderAndIDs.size() >= 3 && num_outbound_hb_peers == 1) {
            CNodeState *remove_node = State(lNodesAnnouncingHeaderAndIDs.front());
            if (remove_node != nullptr && !remove_node->m_is_inbound) {
                // Put the HB outbound peer in the second slot, so that it
                // doesn't get removed.
                std::swap(lNodesAnnouncingHeaderAndIDs.front(), *std::next(lNodesAnnouncingHeaderAndIDs.begin()));
            }
        }
    }
    m_connman.ForNode(nodeid, [this](CNode* pfrom) EXCLUSIVE_LOCKS_REQUIRED(::cs_main) {
        AssertLockHeld(::cs_main);
        if (lNodesAnnouncingHeaderAndIDs.size() >= 3) {
            // As per BIP152, we only get 3 of our peers to announce
            // blocks using compact encodings.
            m_connman.ForNode(lNodesAnnouncingHeaderAndIDs.front(), [this](CNode* pnodeStop){
                m_connman.PushMessage(pnodeStop, CNetMsgMaker(pnodeStop->GetCommonVersion()).Make(NetMsgType::SENDCMPCT, /*high_bandwidth=*/false, /*version=*/CMPCTBLOCKS_VERSION));
                // save BIP152 bandwidth state: we select peer to be low-bandwidth
                pnodeStop->m_bip152_highbandwidth_to = false;
                return true;
            });
            lNodesAnnouncingHeaderAndIDs.pop_front();
        }
        m_connman.PushMessage(pfrom, CNetMsgMaker(pfrom->GetCommonVersion()).Make(NetMsgType::SENDCMPCT, /*high_bandwidth=*/true, /*version=*/CMPCTBLOCKS_VERSION));
        // save BIP152 bandwidth state: we select peer to be high-bandwidth
        pfrom->m_bip152_highbandwidth_to = true;
        lNodesAnnouncingHeaderAndIDs.push_back(pfrom->GetId());
        return true;
    });
}

bool PeerManagerImpl::TipMayBeStale()
{
    AssertLockHeld(cs_main);
    const Consensus::Params& consensusParams = m_chainparams.GetConsensus();
    if (m_last_tip_update.load() == 0s) {
        m_last_tip_update = GetTime<std::chrono::seconds>();
    }
    return m_last_tip_update.load() < GetTime<std::chrono::seconds>() - std::chrono::seconds{consensusParams.nPowTargetSpacing * 3} && mapBlocksInFlight.empty();
}

bool PeerManagerImpl::CanDirectFetch()
{
    return m_chainman.ActiveChain().Tip()->GetBlockTime() > GetAdjustedTime() - m_chainparams.GetConsensus().nPowTargetSpacing * 20;
}

bool PeerManagerImpl::BlockWaitsForParent(const CBlockIndex& parent)
{
    AssertLockHeld(cs_main);
    // nChainTx, not BLOCK_HAVE_DATA: it says the chain is complete here, and it stays set for a pruned block.
    return !parent.HaveTxsDownloaded() && parent.nHeight + 1 > m_chainparams.GetConsensus().lastPowBlock &&
           !m_chainman.ActiveChainstate().IsInitialBlockDownload();
}

static bool PeerHasHeader(CNodeState *state, const CBlockIndex *pindex) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    if (state->pindexBestKnownBlock && pindex == state->pindexBestKnownBlock->GetAncestor(pindex->nHeight))
        return true;
    if (state->pindexBestHeaderSent && pindex == state->pindexBestHeaderSent->GetAncestor(pindex->nHeight))
        return true;
    return false;
}

/**
 * Whether a block the peer announced should become its best known block. A best known block
 * on a chain found invalid since it was announced, e.g. by invalidateblock, has nothing left to
 * download towards, so it gives way even to an announced block with less work. Headers past our
 * last downloaded block are not marked when an ancestor fails, so their ancestry is checked
 * against the failed blocks, as AcceptBlockHeader does.
 */
static bool ReplacesBestKnownBlock(const ChainstateManager& chainman, const CBlockIndex& announced, const CBlockIndex* best_known) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    if (best_known == nullptr || announced.nChainWork >= best_known->nChainWork || !best_known->IsValid(BLOCK_VALID_TREE)) {
        return true;
    }
    return std::any_of(chainman.m_failed_blocks.begin(), chainman.m_failed_blocks.end(), [&](const CBlockIndex* failed) {
        return best_known->GetAncestor(failed->nHeight) == failed;
    });
}

void PeerManagerImpl::ProcessBlockAvailability(NodeId nodeid)
{
    CNodeState *state = State(nodeid);
    assert(state != nullptr);

    if (!state->hashLastUnknownBlock.IsNull()) {
        const CBlockIndex* pindex = m_chainman.m_blockman.LookupBlockIndex(state->hashLastUnknownBlock);
        if (pindex && pindex->nChainWork > 0) {
            if (ReplacesBestKnownBlock(m_chainman, *pindex, state->pindexBestKnownBlock)) {
                state->pindexBestKnownBlock = pindex;
            }
            state->hashLastUnknownBlock.SetNull();
        }
    }
}

void PeerManagerImpl::UpdateBlockAvailability(NodeId nodeid, const uint256 &hash)
{
    CNodeState *state = State(nodeid);
    assert(state != nullptr);

    ProcessBlockAvailability(nodeid);

    const CBlockIndex* pindex = m_chainman.m_blockman.LookupBlockIndex(hash);
    if (pindex && pindex->nChainWork > 0) {
        if (ReplacesBestKnownBlock(m_chainman, *pindex, state->pindexBestKnownBlock)) {
            state->pindexBestKnownBlock = pindex;
        }
    } else {
        // An unknown block was announced; just assume that the latest one is the best one.
        state->hashLastUnknownBlock = hash;
    }
}

void PeerManagerImpl::FindNextBlocksToDownload(const Peer& peer, unsigned int count, std::vector<const CBlockIndex*>& vBlocks, NodeId& nodeStaller)
{
    if (count == 0)
        return;

    vBlocks.reserve(vBlocks.size() + count);
    CNodeState *state = State(peer.m_id);
    assert(state != nullptr);

    // Make sure pindexBestKnownBlock is up to date, we'll need it.
    ProcessBlockAvailability(peer.m_id);

    if (state->pindexBestKnownBlock == nullptr || state->pindexBestKnownBlock->nChainWork < m_chainman.ActiveChain().Tip()->nChainWork || state->pindexBestKnownBlock->nChainWork < nMinimumChainWork) {
        // This peer has nothing interesting.
        return;
    }

    if (state->pindexLastCommonBlock == nullptr) {
        // Bootstrap quickly by guessing a parent of our best tip is the forking point.
        // Guessing wrong in either direction is not a problem.
        state->pindexLastCommonBlock = m_chainman.ActiveChain()[std::min(state->pindexBestKnownBlock->nHeight, m_chainman.ActiveChain().Height())];
    }

    // If the peer reorganized, our previous pindexLastCommonBlock may not be an ancestor
    // of its current tip anymore. Go back enough to fix that.
    state->pindexLastCommonBlock = LastCommonAncestor(state->pindexLastCommonBlock, state->pindexBestKnownBlock);
    if (state->pindexLastCommonBlock == state->pindexBestKnownBlock)
        return;

    std::vector<const CBlockIndex*> vToFetch;
    const CBlockIndex *pindexWalk = state->pindexLastCommonBlock;
    // Never fetch further than the best block we know the peer has, or more than BLOCK_DOWNLOAD_WINDOW + 1 beyond the last
    // linked block we have in common with this peer. The +1 is so we can detect stalling, namely if we would be able to
    // download that next block if the window were 1 larger.
    int nWindowEnd = state->pindexLastCommonBlock->nHeight + BLOCK_DOWNLOAD_WINDOW;
    int nMaxHeight = std::min<int>(state->pindexBestKnownBlock->nHeight, nWindowEnd + 1);
    NodeId waitingfor = -1;
    while (pindexWalk->nHeight < nMaxHeight) {
        // Read up to 128 (or more, if more blocks than that are needed) successors of pindexWalk (towards
        // pindexBestKnownBlock) into vToFetch. We fetch 128, because CBlockIndex::GetAncestor may be as expensive
        // as iterating over ~100 CBlockIndex* entries anyway.
        int nToFetch = std::min(nMaxHeight - pindexWalk->nHeight, std::max<int>(count - vBlocks.size(), 128));
        vToFetch.resize(nToFetch);
        pindexWalk = state->pindexBestKnownBlock->GetAncestor(pindexWalk->nHeight + nToFetch);
        vToFetch[nToFetch - 1] = pindexWalk;
        for (unsigned int i = nToFetch - 1; i > 0; i--) {
            vToFetch[i - 1] = vToFetch[i]->pprev;
        }

        // Iterate over those blocks in vToFetch (in forward direction), adding the ones that
        // are not yet downloaded and not in flight to vBlocks. In the meantime, update
        // pindexLastCommonBlock as long as all ancestors are already downloaded, or if it's
        // already part of our chain (and therefore don't need it even if pruned).
        for (const CBlockIndex* pindex : vToFetch) {
            if (!pindex->IsValid(BLOCK_VALID_TREE) || (pindex->nStatus & BLOCK_CONFLICT_CHAINLOCK)) {
                // We consider the chain that this peer is on invalid, or it lost to a ChainLock. A block marked for that is
                // refused when it comes, so it would be asked for again, and each time the peer that sends it would pay.
                return;
            }
            if (pindex->nStatus & BLOCK_HAVE_DATA || m_chainman.ActiveChain().Contains(pindex)) {
                if (pindex->HaveTxsDownloaded())
                    state->pindexLastCommonBlock = pindex;
            } else if (!IsBlockRequested(pindex->GetBlockHash())) {
                // The block is not already downloaded, and not yet in flight.
                if (pindex->pprev != nullptr && BlockWaitsForParent(*pindex->pprev)) {
                    // Its parent is not in yet (nor, then, anything after it): asked for once it is.
                    return;
                }
                if (pindex->nHeight > nWindowEnd) {
                    // We reached the end of the window.
                    if (vBlocks.size() == 0 && waitingfor != peer.m_id) {
                        // We aren't able to fetch anything, but we would be if the download window was one larger.
                        nodeStaller = waitingfor;
                    }
                    return;
                }
                vBlocks.push_back(pindex);
                if (vBlocks.size() == count) {
                    return;
                }
            } else if (waitingfor == -1) {
                // This is the first already-in-flight block.
                waitingfor = mapBlocksInFlight.lower_bound(pindex->GetBlockHash())->second.first;
            }
        }
    }
}
} // namespace

void PeerManagerImpl::PushNodeVersion(CNode& pnode, const Peer& peer)
{
    const auto& params = Params();

    uint64_t my_services{peer.m_our_services};
    const int64_t nTime{count_seconds(GetTime<std::chrono::seconds>())};
    uint64_t nonce = pnode.GetLocalNonce();
    const int nNodeStartingHeight{m_best_height};
    NodeId nodeid = pnode.GetId();
    CAddress addr = pnode.addr;

    CService addr_you = addr.IsRoutable() && !IsProxy(addr) && addr.IsAddrV1Compatible() ? addr : CService();
    uint64_t your_services{addr.nServices};

    uint256 mnauthChallenge;
    GetRandBytes({mnauthChallenge.begin(), mnauthChallenge.size()});
    pnode.SetSentMNAuthChallenge(mnauthChallenge);

    int nProtocolVersion = PROTOCOL_VERSION;
    if (params.NetworkIDString() != CBaseChainParams::MAIN && gArgs.IsArgSet("-pushversion")) {
        nProtocolVersion = gArgs.GetArg("-pushversion", PROTOCOL_VERSION);
    }

    const bool tx_relay{!RejectIncomingTxs(pnode)};
    m_connman.PushMessage(&pnode, CNetMsgMaker(INIT_PROTO_VERSION).Make(NetMsgType::VERSION, nProtocolVersion, my_services, nTime,
                          your_services, addr_you, // Together the pre-version-31402 serialization of CAddress "addrYou" (without nTime)
                          my_services, CService(), // Together the pre-version-31402 serialization of CAddress "addrMe" (without nTime)
                          nonce, strSubVersion, nNodeStartingHeight, tx_relay, mnauthChallenge, pnode.m_masternode_connection.load()));

    if (fLogIPs) {
        LogPrint(BCLog::NET, "send version message: version %d, blocks=%d, them=%s, txrelay=%d, peer=%d\n", nProtocolVersion, nNodeStartingHeight, addr_you.ToStringAddrPort(), tx_relay, nodeid);
    } else {
        LogPrint(BCLog::NET, "send version message: version %d, blocks=%d, txrelay=%d, peer=%d\n", nProtocolVersion, nNodeStartingHeight, tx_relay, nodeid);
    }
}

void PeerManagerImpl::EraseObjectRequest(NodeId nodeid, const CInv& inv)
{
    AssertLockHeld(cs_main);

    CNodeState* state = State(nodeid);
    if (state == nullptr)
        return;

    LogPrint(BCLog::NET, "%s -- inv=(%s)\n", __func__, inv.ToString());
    g_already_asked_for.erase(inv.hash);
    g_erased_object_requests.insert(std::make_pair(inv.hash, GetTime<std::chrono::microseconds>()));

    state->m_object_download.m_object_announced.erase(inv);
    state->m_object_download.m_object_in_flight.erase(inv);
}

bool PeerManagerImpl::ConsumeObjectRequest(NodeId nodeid, const CInv& inv)
{
    AssertLockHeld(cs_main);
    CNodeState* state = State(nodeid);
    if (state == nullptr) return false;

    auto& download = state->m_object_download;
    const bool announced = download.m_object_announced.erase(inv) != 0;
    const bool in_flight = download.m_object_in_flight.erase(inv) != 0;
    // Leave the queued process-time entry for SendMessages to discard without an O(n) scan.
    // In particular, an unsolicited response must not cancel another peer's request globally.
    return announced || in_flight;
}

std::chrono::microseconds GetObjectInterval(int invType);

GetDataResponse PeerManagerImpl::ConsumeGetDataResponse(NodeId nodeid, const CInv& inv)
{
    AssertLockHeld(cs_main);

    CNodeState* state = State(nodeid);
    if (state == nullptr) return GetDataResponse::UNREQUESTED;

    if (state->m_object_download.m_object_in_flight.count(inv) > 0) {
        // Answered while the request was still in flight. Consume the request, and spend the
        // late-answer grace too, so the one GETDATA cannot also pay for a replay of the payload.
        EraseObjectRequest(nodeid, inv);
        state->m_recent_object_requests.erase(inv.hash);
        return GetDataResponse::REQUESTED;
    }

    // No in-flight request. Before treating this as an unsolicited push, check whether we asked
    // this peer for it at all: the in-flight entry is erased once the object is accepted from any
    // source, and the expiry sweep drops requests answered too slowly. Neither means the peer
    // misbehaved.
    RequestedObject requested;
    if (state->m_recent_object_requests.get(inv.hash, requested)) {
        // Grace is one answer per GETDATA: erase it whatever the outcome, so further copies are
        // unsolicited again and a peer cannot replay the payload it induced a request for.
        state->m_recent_object_requests.erase(inv.hash);
        // Both the type and the window come from what we asked for, never from the answer: the
        // peer chose the type it announced, so letting the answer name it would let a request
        // for one object type authorise another, with that other type's grace.
        if (requested.m_inv_type == inv.type &&
            GetTime<std::chrono::microseconds>() - requested.m_time <=
                GetObjectInterval(requested.m_inv_type) * RECENT_OBJECT_REQUEST_TTL_INTERVALS) {
            // Tidy whatever bookkeeping is left, exactly as an on-time answer would have.
            EraseObjectRequest(nodeid, inv);
            return GetDataResponse::LATE;
        }
    }
    return GetDataResponse::UNREQUESTED;
}

bool PeerManagerImpl::ConsumeUselessGetDataResponse(NodeId nodeid, const CInv& inv)
{
    AssertLockHeld(cs_main);

    CNodeState* state = State(nodeid);
    if (state == nullptr) return false;

    bool asked{state->m_object_download.m_object_in_flight.count(inv) > 0};
    RequestedObject requested;
    if (state->m_recent_object_requests.get(inv.hash, requested)) {
        state->m_recent_object_requests.erase(inv.hash);
        // As in ConsumeGetDataResponse: the type and the time are those of the request.
        asked = asked || (requested.m_inv_type == inv.type && GetTime<std::chrono::microseconds>() - requested.m_time <=
                                                                  GetObjectInterval(requested.m_inv_type) * RECENT_OBJECT_REQUEST_TTL_INTERVALS);
    }
    // Only what is noted of this peer, which has answered. EraseObjectRequest would keep the others from being asked.
    if (asked) ConsumeObjectRequest(nodeid, inv);
    return asked;
}

std::chrono::microseconds GetObjectRequestTime(const CInv& inv) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    AssertLockHeld(cs_main);
    auto it = g_already_asked_for.find(inv.hash);
    if (it != g_already_asked_for.end()) {
        return it->second;
    }
    return {};
}

void UpdateObjectRequestTime(const CInv& inv, std::chrono::microseconds request_time) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    AssertLockHeld(cs_main);
    auto it = g_already_asked_for.find(inv.hash);
    if (it == g_already_asked_for.end()) {
        g_already_asked_for.insert(std::make_pair(inv.hash, request_time));
    } else {
        g_already_asked_for.update(it, request_time);
    }
}

std::chrono::microseconds GetObjectInterval(int invType)
{
    // some messages need to be re-requested faster when the first announcing peer did not answer to GETDATA
    switch(invType)
    {
        case MSG_QUORUM_RECOVERED_SIG:
            return 15s;
        case MSG_CLSIG:
            return 5s;
        case MSG_ISDLOCK:
            return 10s;
        default:
            return GETDATA_TX_INTERVAL;
    }
}

std::chrono::microseconds GetObjectExpiryInterval(int invType)
{
    return GetObjectInterval(invType) * TX_EXPIRY_INTERVAL_FACTOR;
}

//! The messages of a DKG session, which a peer has to be a verified masternode for (CDKGSessionHandler::ProcessMessage)
static bool IsDKGObject(int invType)
{
    return invType == MSG_QUORUM_CONTRIB || invType == MSG_QUORUM_COMPLAINT || invType == MSG_QUORUM_JUSTIFICATION ||
           invType == MSG_QUORUM_PREMATURE_COMMITMENT;
}

bool IsGetDataOnlyObject(int invType)
{
    // These object types only ever travel inv -> getdata -> object: the only places that send them
    // are the GETDATA handler (ProcessGetData), and no local producer pushes them. Receiving one we
    // never asked for is therefore always unsolicited, which lets the handlers drop it before doing
    // any work on the sender's behalf.
    //
    // Not every inv-driven type belongs here. MSG_QUORUM_RECOVERED_SIG (proactive relay to peers
    // that sent QSENDRECSIGS), MSG_DSQ (SENDDSQUEUE), MSG_ISDLOCK (pushed alongside MERKLEBLOCK for
    // BIP37 clients) and MSG_SPORK (bulk push in reply to GETSPORKS) all have a legitimate
    // unsolicited-push path. (dash#7484, adapted)
    switch (invType) {
        case MSG_CLSIG:
        case MSG_QUORUM_FINAL_COMMITMENT:
        case MSG_QUORUM_CONTRIB:
        case MSG_QUORUM_COMPLAINT:
        case MSG_QUORUM_JUSTIFICATION:
        case MSG_QUORUM_PREMATURE_COMMITMENT:
            return true;
        default:
            return false;
    }
}

std::chrono::microseconds GetObjectRandomDelay(int invType)
{
    if (invType == MSG_TX) {
        return GetRandMicros(MAX_GETDATA_RANDOM_DELAY);
    }
    return {};
}

std::chrono::microseconds CalculateObjectGetDataTime(const CInv& inv, std::chrono::microseconds current_time, bool is_masternode, bool use_inbound_delay) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    AssertLockHeld(cs_main);
    std::chrono::microseconds process_time;
    const auto last_request_time = GetObjectRequestTime(inv);
    // First time requesting this tx
    if (last_request_time.count() == 0) {
        process_time = current_time;
    } else {
        // Randomize the delay to avoid biasing some peers over others (such as due to
        // fixed ordering of peer processing in ThreadMessageHandler)
        process_time = last_request_time + GetObjectInterval(inv.type) + GetObjectRandomDelay(inv.type);
    }

    // We delay processing announcements from inbound peers
    if (inv.IsMsgTx() && !is_masternode && use_inbound_delay) process_time += INBOUND_PEER_TX_DELAY;

    return process_time;
}

void PeerManagerImpl::RequestObject(NodeId nodeid, const CInv& inv, std::chrono::microseconds current_time,
                                    bool is_masternode, bool fForce)
{
    AssertLockHeld(cs_main);

    CNodeState* state = State(nodeid);
    if (state == nullptr)
        return;

    CNodeState::ObjectDownloadState& peer_download_state = state->m_object_download;
    if (peer_download_state.m_object_announced.size() >= MAX_PEER_OBJECT_ANNOUNCEMENTS ||
            peer_download_state.m_object_process_time.size() >= MAX_PEER_OBJECT_ANNOUNCEMENTS ||
            peer_download_state.m_object_announced.count(inv)) {
        // Too many queued announcements from this peer, or we already have
        // this announcement
        return;
    }
    peer_download_state.m_object_announced.insert(inv);

    // Calculate the time to try requesting this transaction. Use
    // fPreferredDownload as a proxy for outbound peers.
    std::chrono::microseconds process_time = CalculateObjectGetDataTime(inv, current_time, is_masternode, !state->fPreferredDownload);

    peer_download_state.m_object_process_time.emplace(process_time, inv);

    if (fForce) {
        // make sure this object is actually requested ASAP
        g_erased_object_requests.erase(inv.hash);
        g_already_asked_for.erase(inv.hash);
    }

    LogPrint(BCLog::NET, "%s -- inv=(%s), current_time=%d, process_time=%d, delta=%d\n", __func__, inv.ToString(), current_time.count(), process_time.count(), (process_time - current_time).count());
}

size_t PeerManagerImpl::GetRequestedObjectCount(NodeId nodeid) const
{
    AssertLockHeld(cs_main);

    const CNodeState* state = State(nodeid);
    if (state == nullptr)
        return 0;

    return state->m_object_download.m_object_process_time.size();
}

void PeerManagerImpl::UpdateLastBlockAnnounceTime(NodeId node, int64_t time_in_seconds)
{
    LOCK(cs_main);
    CNodeState *state = State(node);
    if (state) state->m_last_block_announcement = time_in_seconds;
}

void PeerManagerImpl::InitializeNode(CNode& node, ServiceFlags our_services) {
    NodeId nodeid = node.GetId();
    m_dsl_seen.AddPeer(nodeid);
    {
        LOCK(cs_main);
        m_node_states.emplace_hint(m_node_states.end(), std::piecewise_construct, std::forward_as_tuple(nodeid), std::forward_as_tuple(node.IsInboundConn()));
    }
    PeerRef peer = std::make_shared<Peer>(nodeid, our_services, m_best_height.load());
    {
        LOCK(m_peer_mutex);
        m_peer_map.emplace_hint(m_peer_map.end(), nodeid, peer);
    }
    if (!node.IsInboundConn()) {
        PushNodeVersion(node, *peer);
    }
}

void PeerManagerImpl::ReattemptInitialBroadcast(CScheduler& scheduler)
{
    std::set<uint256> unbroadcast_txids = m_mempool.GetUnbroadcastTxs();

    for (const uint256& txid : unbroadcast_txids) {
        CTransactionRef tx = m_mempool.get(txid);

        if (tx != nullptr) {
            LOCK(cs_main);
            _RelayTransaction(txid);
        } else {
            m_mempool.RemoveUnbroadcastTx(txid, true);
        }
    }

    // Schedule next run for 10-15 minutes in the future.
    // We add randomness on every cycle to avoid the possibility of P2P fingerprinting.
    const std::chrono::milliseconds delta = 10min + GetRandMillis(5min);
    scheduler.scheduleFromNow([&] { ReattemptInitialBroadcast(scheduler); }, delta);
}

void PeerManagerImpl::FinalizeNode(const CNode& node) {
    NodeId nodeid = node.GetId();
    m_dsl_seen.RemovePeer(nodeid);
    // The peer's pre-verification jobs, waiting, running or done, no longer hold their places (SF1-C2).
    if (m_preverifier != nullptr) m_preverifier->DropPeer(nodeid);
    int misbehavior{0};
    int dsl_connected_height{-1};
    LOCK(cs_main);
    {
    {
        // We remove the PeerRef from g_peer_map here, but we don't always
        // destruct the Peer. Sometimes another thread is still holding a
        // PeerRef, so the refcount is >= 1. Be careful not to do any
        // processing here that assumes Peer won't be changed before it's
        // destructed.
        PeerRef peer = RemovePeer(nodeid);
        assert(peer != nullptr);
        misbehavior = WITH_LOCK(peer->m_misbehavior_mutex, return peer->m_misbehavior_score);
        dsl_connected_height = peer->m_dsl_connected_height;
    }
    CNodeState *state = State(nodeid);
    assert(state != nullptr);

    if (state->fSyncStarted)
        nSyncStarted--;

    for (const QueuedBlock& entry : state->vBlocksInFlight) {
        auto range = mapBlocksInFlight.equal_range(entry.pindex->GetBlockHash());
        while (range.first != range.second) {
            if (range.first->second.first != nodeid) {
                ++range.first;
            } else {
                range.first = mapBlocksInFlight.erase(range.first);
            }
        }
    }
    for (auto it{m_blocks_fetched_on_request.begin()}; it != m_blocks_fetched_on_request.end();) {
        it = it->second == nodeid ? m_blocks_fetched_on_request.erase(it) : std::next(it);
    }
    WITH_LOCK(g_cs_orphans, m_orphanage.EraseForPeer(nodeid));
    if (m_txreconciliation) m_txreconciliation->ForgetPeer(nodeid);
    m_num_preferred_download_peers -= state->fPreferredDownload;
    m_peers_downloading_from -= !state->vBlocksInFlight.empty();
    assert(m_peers_downloading_from >= 0);
    m_outbound_peers_with_protect_from_disconnect -= state->m_chain_sync.m_protect;
    assert(m_outbound_peers_with_protect_from_disconnect >= 0);

    m_node_states.erase(nodeid);

    if (m_node_states.empty()) {
        // Do a consistency check after the last peer is removed.
        assert(mapBlocksInFlight.empty());
        assert(m_num_preferred_download_peers == 0);
        assert(m_peers_downloading_from == 0);
        assert(m_outbound_peers_with_protect_from_disconnect == 0);
        assert(m_orphanage.Size() == 0);
    }
    } // cs_main

    ForgetDSLEarlyVoucher(nodeid, dsl_connected_height);

    if (node.fSuccessfullyConnected && misbehavior == 0 && !node.IsBlockOnlyConn() && !node.IsInboundConn()) {
        // Only change visible addrman state for full outbound peers.  We don't
        // call Connected() for feeler connections since they don't have
        // fSuccessfullyConnected set.
        m_addrman.Connected(node.addr);
    }

    LogPrint(BCLog::NET, "Cleared nodestate for peer=%d\n", nodeid);
}

PeerRef PeerManagerImpl::GetPeerRef(NodeId id) const
{
    LOCK(m_peer_mutex);
    auto it = m_peer_map.find(id);
    return it != m_peer_map.end() ? it->second : nullptr;
}

PeerRef PeerManagerImpl::RemovePeer(NodeId id)
{
    PeerRef ret;
    LOCK(m_peer_mutex);
    auto it = m_peer_map.find(id);
    if (it != m_peer_map.end()) {
        ret = std::move(it->second);
        m_peer_map.erase(it);
    }
    return ret;
}

bool PeerManagerImpl::GetNodeStateStats(NodeId nodeid, CNodeStateStats& stats) const
{
    {
        LOCK(cs_main);
        const CNodeState* state = State(nodeid);
        if (state == nullptr)
            return false;
        stats.nSyncHeight = state->pindexBestKnownBlock ? state->pindexBestKnownBlock->nHeight : -1;
        stats.nCommonHeight = state->pindexLastCommonBlock ? state->pindexLastCommonBlock->nHeight : -1;
        for (const QueuedBlock& queue : state->vBlocksInFlight) {
            if (queue.pindex)
                stats.vHeightInFlight.push_back(queue.pindex->nHeight);
        }
    }

    PeerRef peer = GetPeerRef(nodeid);
    if (peer == nullptr) return false;
    stats.m_misbehavior_score = WITH_LOCK(peer->m_misbehavior_mutex, return peer->m_misbehavior_score);
    stats.their_services = peer->m_their_services;
    stats.m_starting_height = peer->m_starting_height;
    // It is common for nodes with good ping times to suddenly become lagged,
    // due to a new block arriving or other large transfer.
    // Merely reporting pingtime might fool the caller into thinking the node was still responsive,
    // since pingtime does not update until the ping is complete, which might take a while.
    // So, if a ping is taking an unusually long time in flight,
    // the caller can immediately detect that this is happening.
    auto ping_wait{0us};
    if ((0 != peer->m_ping_nonce_sent) && (0 != peer->m_ping_start.load().count())) {
        ping_wait = GetTime<std::chrono::microseconds>() - peer->m_ping_start.load();
    }

    if (auto tx_relay = peer->GetTxRelay(); tx_relay != nullptr) {
        stats.m_relay_txs = WITH_LOCK(tx_relay->m_bloom_filter_mutex, return tx_relay->m_relay_txs);
    } else {
        stats.m_relay_txs = false;
    }

    stats.m_ping_wait = ping_wait;
    stats.m_addr_processed = peer->m_addr_processed.load();
    stats.m_addr_rate_limited = peer->m_addr_rate_limited.load();
    stats.m_addr_relay_enabled = peer->m_addr_relay_enabled.load();

    return true;
}

void PeerManagerImpl::AddToCompactExtraTransactions(const CTransactionRef& tx) EXCLUSIVE_LOCKS_REQUIRED(g_cs_orphans)
{
    size_t max_extra_txn = gArgs.GetArg("-blockreconstructionextratxn", DEFAULT_BLOCK_RECONSTRUCTION_EXTRA_TXN);
    if (max_extra_txn <= 0)
        return;
    if (!vExtraTxnForCompact.size())
        vExtraTxnForCompact.resize(max_extra_txn);
    vExtraTxnForCompact[vExtraTxnForCompactIt] = std::make_pair(tx->GetHash(), tx);
    vExtraTxnForCompactIt = (vExtraTxnForCompactIt + 1) % max_extra_txn;
}

void PeerManagerImpl::Misbehaving(const NodeId pnode, const int howmuch, const std::string& message)
{
    assert(howmuch > 0);

    PeerRef peer = GetPeerRef(pnode);
    if (peer == nullptr) return;

    LOCK(peer->m_misbehavior_mutex);
    const int score_before{peer->m_misbehavior_score};
    peer->m_misbehavior_score += howmuch;
    const int score_now{peer->m_misbehavior_score};

    const std::string message_prefixed = message.empty() ? "" : (": " + message);
    std::string warning;

    if (score_now >= DISCOURAGEMENT_THRESHOLD && score_before < DISCOURAGEMENT_THRESHOLD) {
        warning = " DISCOURAGE THRESHOLD EXCEEDED";
        peer->m_should_discourage = true;
        peer->m_discourage_reason = strprintf("%d -> %d%s", score_before, score_now, message_prefixed);
        ::g_stats_client->inc("misbehavior.banned", 1.0f);
    } else {
        ::g_stats_client->count("misbehavior.amount", howmuch, 1.0);
    }

    LogPrint(BCLog::NET, "Misbehaving: peer=%d (%d -> %d)%s%s\n",
             pnode, score_before, score_now, warning, message_prefixed);
}

bool PeerManagerImpl::IsBanned(NodeId pnode)
{
    PeerRef peer = GetPeerRef(pnode);
    if (peer == nullptr)
        return false;
    LOCK(peer->m_misbehavior_mutex);
    if (peer->m_should_discourage) {
        return true;
    }
    return false;
}

bool PeerManagerImpl::MaybePunishNodeForBlock(NodeId nodeid, const BlockValidationState& state,
                                              bool via_compact_block, const std::string& message)
{
    const std::string reason{message.empty() ? "rejected block: " + state.ToString() : message};
    switch (state.GetResult()) {
    case BlockValidationResult::BLOCK_RESULT_UNSET:
        break;
    // The node is providing invalid data:
    case BlockValidationResult::BLOCK_CONSENSUS:
    case BlockValidationResult::BLOCK_MUTATED:
        if (!via_compact_block) {
            Misbehaving(nodeid, 100, reason);
            return true;
        }
        break;
    case BlockValidationResult::BLOCK_CACHED_INVALID:
    case BlockValidationResult::BLOCK_CACHED_CHAINLOCK:
        {
            LOCK(cs_main);
            CNodeState *node_state = State(nodeid);
            if (node_state == nullptr) {
                break;
            }

            // Discourage outbound (but not inbound) peers if on an invalid chain.
            // Exempt HB compact block peers. Manual connections are always protected from discouragement.
            if (!via_compact_block && !node_state->m_is_inbound) {
                // One that lost to a ChainLock is no such chain yet for a peer that has not seen the lock.
                Misbehaving(nodeid, state.GetResult() == BlockValidationResult::BLOCK_CACHED_CHAINLOCK ? 10 : 100, reason);
                return true;
            }
            break;
        }
    case BlockValidationResult::BLOCK_INVALID_HEADER:
    case BlockValidationResult::BLOCK_CHECKPOINT:
    case BlockValidationResult::BLOCK_INVALID_PREV:
        Misbehaving(nodeid, 100, reason);
        return true;
    // Conflicting (but not necessarily invalid) data or different policy:
    case BlockValidationResult::BLOCK_MISSING_PREV:
    case BlockValidationResult::BLOCK_CHAINLOCK:
        Misbehaving(nodeid, 10, reason);
        return true;
    case BlockValidationResult::BLOCK_RECENT_CONSENSUS_CHANGE:
    case BlockValidationResult::BLOCK_TIME_FUTURE:
        break;
    }
    if (message != "") {
        LogPrint(BCLog::NET, "peer=%d: %s\n", nodeid, message);
    }
    return false;
}

bool PeerManagerImpl::MaybePunishNodeForTx(NodeId nodeid, const TxValidationState& state, const std::string& message) {
    switch (state.GetResult()) {
    case TxValidationResult::TX_RESULT_UNSET:
        break;
    // The node is providing invalid data:
    case TxValidationResult::TX_CONSENSUS:
        {
            LOCK(cs_main);
            Misbehaving(nodeid, 100, message.empty() ? "rejected transaction: " + state.ToString() : message);
            return true;
        }
    // Conflicting (but not necessarily invalid) data or different policy:
    case TxValidationResult::TX_RECENT_CONSENSUS_CHANGE:
    case TxValidationResult::TX_INPUTS_NOT_STANDARD:
    case TxValidationResult::TX_NOT_STANDARD:
    case TxValidationResult::TX_MISSING_INPUTS:
    case TxValidationResult::TX_PREMATURE_SPEND:
    case TxValidationResult::TX_CONFLICT:
    case TxValidationResult::TX_MEMPOOL_POLICY:
    case TxValidationResult::TX_NO_MEMPOOL:
    // moved from BLOCK
    case TxValidationResult::TX_BAD_SPECIAL:
    case TxValidationResult::TX_CONFLICT_LOCK:
        break;
    }
    if (message != "") {
        LogPrint(BCLog::NET, "peer=%d: %s\n", nodeid, message);
    }
    return false;
}

bool PeerManagerImpl::BlockRequestAllowed(const CBlockIndex* pindex)
{
    AssertLockHeld(cs_main);
    if (m_chainman.ActiveChain().Contains(pindex)) return true;
    return pindex->IsValid(BLOCK_VALID_SCRIPTS) && (m_chainman.m_best_header != nullptr) &&
           (m_chainman.m_best_header->GetBlockTime() - pindex->GetBlockTime() < STALE_RELAY_AGE_LIMIT) &&
           (GetBlockProofEquivalentTime(*m_chainman.m_best_header, *pindex, *m_chainman.m_best_header, m_chainparams.GetConsensus()) < STALE_RELAY_AGE_LIMIT);
}

std::optional<std::string> PeerManagerImpl::FetchBlock(NodeId peer_id, const CBlockIndex& block_index)
{
    if (fImporting) return "Importing...";
    if (fReindex) return "Reindexing...";

    // Ensure this peer exists and hasn't been disconnected
    PeerRef peer = GetPeerRef(peer_id);
    if (peer == nullptr) return "Peer does not exist";

    LOCK(cs_main);
    // This explicit RPC request replaces all prior requests for this block.
    RemoveBlockRequest(block_index.GetBlockHash(), std::nullopt);

    if (!BlockRequested(peer_id, block_index)) return "Already requested from this peer";
    m_blocks_fetched_on_request[block_index.GetBlockHash()] = peer_id;

    // Construct message to request the block
    const uint256& hash{block_index.GetBlockHash()};
    std::vector<CInv> invs{CInv(MSG_BLOCK, hash)};

    // Send block request message to the peer
    bool success = m_connman.ForNode(peer_id, [this, &invs](CNode* node) {
        const CNetMsgMaker msgMaker(node->GetCommonVersion());
        this->m_connman.PushMessage(node, msgMaker.Make(NetMsgType::GETDATA, invs));
        return true;
    });

    if (!success) return "Peer not fully connected";

    LogPrint(BCLog::NET, "Requesting block %s from peer=%d\n",
                 hash.ToString(), peer_id);
    return std::nullopt;
}

std::unique_ptr<PeerManager> PeerManager::make(const CChainParams& chainparams, CConnman& connman, AddrMan& addrman, BanMan* banman,
                                               ChainstateManager& chainman, CTxMemPool& pool,
                                               CMasternodeMetaMan& mn_metaman, CMasternodeSync& mn_sync,
                                               CGovernanceManager& govman, CSporkManager& sporkman,
                                               const CActiveMasternodeManager* const mn_activeman,
                                               const std::unique_ptr<CDeterministicMNManager>& dmnman,
                                               const std::unique_ptr<CJContext>& cj_ctx,
                                               const std::unique_ptr<LLMQContext>& llmq_ctx,
                                               const std::unique_ptr<dsl::CPoSeServiceManager>& dslman,
                                               bool ignore_incoming_txs,
                                               dsl::CFaultInjector* faultinjector)
{
    return std::make_unique<PeerManagerImpl>(chainparams, connman, addrman, banman, chainman, pool, mn_metaman, mn_sync, govman, sporkman, mn_activeman, dmnman, cj_ctx, llmq_ctx, dslman, ignore_incoming_txs, faultinjector);
}

/** The exact seen table's capacity for a list of mn_count masternodes (defined with the DSL bounds below). */
static size_t DSLSeenCapacity(int64_t mn_count, const Consensus::Params& consensus);
/** The report pre-verifier's limits for a list of mn_count masternodes: the jobs one peer may hold, and all peers
 *  together (defined with the DSL bounds below). */
static std::pair<size_t, size_t> DSLPreverifyLimits(int64_t mn_count, const Consensus::Params& consensus);

namespace {
/** Set by ProcessMessages for one report's processing when the pre-verifier's thread started that report's job: the
 *  thread has waited out the report's -dsltestprocessdelay, so ReadDSLMessage does not wait again (sf1-c2 note 3.6). */
thread_local bool g_dsl_report_delay_done{false};
class ReportDelayDoneScope
{
public:
    explicit ReportDelayDoneScope(bool done) : m_previous(g_dsl_report_delay_done) { g_dsl_report_delay_done = done; }
    ~ReportDelayDoneScope() { g_dsl_report_delay_done = m_previous; }
    ReportDelayDoneScope(const ReportDelayDoneScope&) = delete;
    ReportDelayDoneScope& operator=(const ReportDelayDoneScope&) = delete;

private:
    const bool m_previous;
};

/** The pre-verifier of a PeerManager made from now on (SetDSLPreverifyModeForTest): a thread of its own, unless a
 *  unit test asks for none (0) or for one without a thread whose jobs it runs (2). No option sets it. */
std::atomic<int> g_dsl_preverify_mode_for_test{1};

/** Tests only (SetDSLOvertakePolicyForTest): the overtake policy the receive queue's gate asks instead of
 *  DSLOvertakePolicy; nullptr, the default, for that one. */
std::atomic<int8_t (*)(const CNetMessage&)> g_dsl_overtake_policy_for_test{nullptr};

/** Tests only (SetDSLEmitTestHookForTest): called by the tick once it has reserved the epoch's emission, before the
 *  observation copy and the emission, with no lock held; nullptr, the default, for none. */
std::atomic<void (*)()> g_dsl_emit_test_hook{nullptr};

/** Tests only (SetDSLScanTestHookForTest): called by the scan for a report it is about to give a job, before its last
 *  look at the store, with no lock of the store or the pre-verifier held; nullptr, the default, for none. */
std::atomic<void (*)()> g_dsl_scan_test_hook{nullptr};

/** Tests only (SetDSLOfferTestHookForTest): called by the scan under the store's lock, between its last look at the
 *  store (the key free) and the offer; nullptr, the default, for none. */
std::atomic<void (*)()> g_dsl_offer_test_hook{nullptr};

/** Tests only (SetDSLGateTestHookForTest): called by the receive queue's gate at each of its holds of cs_main (1: the
 *  window, 2: the window again for the decision), with the epoch that look read, which it may stand in for, and as it
 *  asks for the send occupancy (3, no epoch); nullptr, the default, for none. */
std::atomic<void (*)(int, uint32_t*)> g_dsl_gate_test_hook{nullptr};

/** The pre-verifier's store key of a report (PreverifyJob::store_key): what the store keeps one report of. */
uint256 DSLStoreKey(uint32_t epoch, const uint256& target, const uint256& sentinel)
{
    CHashWriter key(SER_GETHASH, 0);
    key << std::string{"dsl-preverify-store"} << epoch << target << sentinel;
    return key.GetHash();
}

} // namespace

void SetDSLPreverifyModeForTest(int mode) { g_dsl_preverify_mode_for_test = mode; }
void SetDSLOvertakePolicyForTest(int8_t (*policy)(const CNetMessage&)) { g_dsl_overtake_policy_for_test = policy; }
void SetDSLEmitTestHookForTest(void (*hook)()) { g_dsl_emit_test_hook = hook; }
void SetDSLScanTestHookForTest(void (*hook)()) { g_dsl_scan_test_hook = hook; }
void SetDSLOfferTestHookForTest(void (*hook)()) { g_dsl_offer_test_hook = hook; }
void SetDSLGateTestHookForTest(void (*hook)(int, uint32_t*)) { g_dsl_gate_test_hook = hook; }

PeerManagerImpl::PeerManagerImpl(const CChainParams& chainparams, CConnman& connman, AddrMan& addrman, BanMan* banman,
                                 ChainstateManager& chainman, CTxMemPool& pool,
                                 CMasternodeMetaMan& mn_metaman, CMasternodeSync& mn_sync,
                                 CGovernanceManager& govman, CSporkManager& sporkman,
                                 const CActiveMasternodeManager* const mn_activeman,
                                 const std::unique_ptr<CDeterministicMNManager>& dmnman,
                                 const std::unique_ptr<CJContext>& cj_ctx,
                                 const std::unique_ptr<LLMQContext>& llmq_ctx,
                                 const std::unique_ptr<dsl::CPoSeServiceManager>& dslman,
                                 bool ignore_incoming_txs,
                                 dsl::CFaultInjector* faultinjector)
    : m_chainparams(chainparams),
      m_connman(connman),
      m_addrman(addrman),
      m_banman(banman),
      m_chainman(chainman),
      m_mempool(pool),
      m_dmnman(dmnman),
      m_cj_ctx(cj_ctx),
      m_llmq_ctx(llmq_ctx),
      m_mn_metaman(mn_metaman),
      m_mn_sync(mn_sync),
      m_govman(govman),
      m_sporkman(sporkman),
      m_mn_activeman(mn_activeman),
      m_dslman(dslman),
      m_faultinjector(faultinjector),
      m_ignore_incoming_txs(ignore_incoming_txs),
      m_unbacked_fork_depth{static_cast<int>(gArgs.GetArg("-testunbackedforkdepth", MAX_UNBACKED_FORK_DEPTH))},
      m_dsl_obs{std::make_shared<dsl::ObservationMark>(WITH_LOCK(cs_main, return m_chainman.ActiveChain().Tip()))},
      m_dsl_preverify_mode{g_dsl_preverify_mode_for_test.load()}
{
    m_dsl_chain_height.store(WITH_LOCK(cs_main, return m_chainman.ActiveChain().Height()), std::memory_order_relaxed);
    if (m_dsl_preverify_mode != 0) {
        m_preverifier = std::make_shared<dsl::ReportPreverifier>(dsl::PreverifyReport, /*threaded=*/m_dsl_preverify_mode == 1);
        // Until RefreshDSLBudgetEpoch reads the list (at the first Sentinel message), the limits of the masternode
        // floor, as the budget and the seen table below.
        const auto [per_peer, total] = DSLPreverifyLimits(0, chainparams.GetConsensus());
        m_preverifier->SetLimits(per_peer, total);
        // The store tells the pre-verifier of every report it is about to hold, under its own lock: the jobs of that
        // key that have not started go in the same step (SF1-C2). The store holds the observer weakly, and the
        // observer the pre-verifier: each goes with this object, without a word to the store.
        if (m_dslman != nullptr) {
            m_dsl_insert_observer = std::make_shared<const dsl::CServiceReportStore::InsertObserver>(
                [verifier = std::weak_ptr<dsl::ReportPreverifier>{m_preverifier}](uint32_t epoch, const uint256& target,
                                                                                const uint256& sentinel) {
                    if (const auto live = verifier.lock()) live->Stored(DSLStoreKey(epoch, target, sentinel));
                });
            m_dslman->Store().AddInsertObserver(m_dsl_insert_observer);
        }
    }
    // The seen table holds nothing at capacity 0, and RefreshDSLBudgetEpoch sizes it only at the first Sentinel
    // message: until then, the capacity of the masternode floor, so that a relay before it -- a restarted
    // masternode's first announcement -- still leaves its mark (pose_service_seen.h).
    m_dsl_seen.SetCapacity(DSLSeenCapacity(0, chainparams.GetConsensus()));
    // While Erlay support is incomplete, it must be enabled explicitly via -txreconciliation.
    // This argument can go away after Erlay support is complete.
    if (gArgs.GetBoolArg("-txreconciliation", DEFAULT_TXRECONCILIATION_ENABLE)) {
        m_txreconciliation = std::make_unique<TxReconciliationTracker>(TXRECONCILIATION_VERSION);
    }
}

void PeerManagerImpl::SynchronousUpdatedBlockTip(const CBlockIndex* pindexNew, const CBlockIndex* pindexFork, bool fInitialDownload)
{
    m_dsl_chain_height.store(pindexNew != nullptr ? pindexNew->nHeight : -1, std::memory_order_relaxed);
    // A rewind or branch switch clears this node's observation and moves its generation on; every notification queues
    // the generation for the tick of the event queued with it (dsl::ObservationMark). The first one also queues the
    // mark's arming: behind every event queued before it -- one queued before this object listened, too -- and ahead
    // of its own, which validation queues right after this call, under the same cs_main.
    dsl::NotifyObservationMark(m_dsl_obs, pindexNew);
}

PeerManagerImpl::DSLWindow PeerManagerImpl::DSLWaveWindow() const
{
    AssertLockHeld(::cs_main);
    DSLWindow window;
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    const CBlockIndex* tip = m_chainman.ActiveChain().Tip();
    if (tip == nullptr || consensus.nDSLEpochInterval <= 0 || tip->nHeight < consensus.nDSLActivationHeight) return window;
    const int interval{consensus.nDSLEpochInterval};
    const int pos{tip->nHeight % interval};
    window.epoch = static_cast<uint32_t>(tip->nHeight / interval);
    const CBlockIndex* base = m_chainman.ActiveChain()[tip->nHeight - pos];
    if (base == nullptr) return window;
    window.base = base->GetBlockHash();
    // The wave: from the block the reports are emitted on (as in ProcessDSLTick) up to the one before the signing.
    if (pos < interval - interval / 4 || pos > interval - interval / 8 - 2) return window;
    // A tip behind the one last notified synchronously is the middle of a rewind.
    if (!m_dsl_obs->NotRewinding(tip)) return window;
    // A masternode opens it only once its own observation of this epoch, on this base, is done.
    if (m_mn_activeman != nullptr && !m_dsl_obs->Done(window.epoch, window.base)) return window;
    // The generation it is open in: every notification that moves it on holds cs_main, as this does.
    window.generation = m_dsl_obs->Generation();
    window.open = true;
    return window;
}

bool PeerManagerImpl::DSLWavePositionMayBeOpen() const
{
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    const int height{m_dsl_chain_height.load(std::memory_order_relaxed)};
    if (height < 0 || consensus.nDSLEpochInterval <= 0 || height < consensus.nDSLActivationHeight) return false;
    const int interval{consensus.nDSLEpochInterval};
    const int pos{height % interval};
    // The positions of DSLWaveWindow.
    return pos >= interval - interval / 4 && pos <= interval - interval / 8 - 2;
}

int8_t DSLOvertakePolicy(const CNetMessage& msg)
{
    const std::string& type{msg.m_type};
    if (type == NetMsgType::TX || type == NetMsgType::ISDLOCK || type == NetMsgType::QSIGSESANN ||
        type == NetMsgType::QSIGSHARESINV || type == NetMsgType::QGETSIGSHARES || type == NetMsgType::QBSIGSHARES ||
        type == NetMsgType::QSIGSHARE || type == NetMsgType::QSIGREC) {
        return NetMessagePollGate::ALWAYS;
    }
    // A pong goes ahead of an unverified report only (SF1-E1): its outcome depends on the ping the send turn in between
    // may have replaced.
    if (type == NetMsgType::PONG) return NetMessagePollGate::UNVERIFIED_ONLY;
    // By content: an inventory each of whose entries is a transaction, an InstantSend lock or a recovered signature,
    // and no longer than its own handler takes without a score (INV and GETDATA: MAX_INV_SZ; NOTFOUND: the objects
    // and blocks a peer may have in flight). An empty, longer or unreadable one never overtakes.
    size_t limit;
    if (type == NetMsgType::INV || type == NetMsgType::GETDATA) {
        limit = MAX_INV_SZ;
    } else if (type == NetMsgType::NOTFOUND) {
        limit = static_cast<size_t>(MAX_PEER_OBJECT_IN_FLIGHT + MAX_BLOCKS_IN_TRANSIT_PER_PEER);
    } else {
        return NetMessagePollGate::NEVER;
    }
    // Read in place, without a copy, the way the handler's `vRecv >> vInv` reads it: a canonical compact size, then
    // that many entries of a 4-byte type and a 32-byte hash; bytes after them are not read.
    const Span<const unsigned char> bytes{MakeUCharSpan(msg.m_recv)};
    if (bytes.empty()) return NetMessagePollGate::NEVER;
    size_t pos{1};
    uint64_t count{bytes[0]};
    const auto read_le = [&](size_t width) {
        uint64_t value{0};
        for (size_t i = 0; i < width; ++i) value |= static_cast<uint64_t>(bytes[pos + i]) << (8 * i);
        pos += width;
        return value;
    };
    if (count >= 253) {
        const size_t width{count == 253 ? 2U : count == 254 ? 4U : 8U};
        const uint64_t least{count == 253 ? 253U : count == 254 ? 0x10000U : 0x100000000ULL};
        if (bytes.size() < pos + width) return NetMessagePollGate::NEVER;
        count = read_le(width);
        if (count < least) return NetMessagePollGate::NEVER; // not canonical: the handler's read throws
    }
    constexpr size_t ENTRY{4 + 32};
    if (count == 0 || count > limit || (bytes.size() - pos) / ENTRY < count) return NetMessagePollGate::NEVER;
    for (uint64_t i = 0; i < count; ++i, pos += ENTRY - 4) {
        const uint64_t inv_type{read_le(4)};
        if (inv_type != MSG_TX && inv_type != MSG_ISDLOCK && inv_type != MSG_QUORUM_RECOVERED_SIG) {
            return NetMessagePollGate::NEVER;
        }
    }
    // A GETDATA and a NOTFOUND go ahead of an unverified report only (SF1-E1): what they get, or find in flight, depends
    // on the send turn in between.
    if (type == NetMsgType::GETDATA) return NetMessagePollGate::IF_SEND_ROOM;
    if (type == NetMsgType::NOTFOUND) return NetMessagePollGate::UNVERIFIED_ONLY;
    return NetMessagePollGate::ALWAYS;
}

size_t PeerManagerImpl::RunReportPreverifyJobsForTest(size_t max)
{
    size_t ran{0};
    while (m_preverifier != nullptr && ran < max && m_preverifier->RunOne()) ++ran;
    return ran;
}

void PeerManagerImpl::SetDSLTokensForTest(NodeId nodeid, double tokens)
{
    PeerRef peer = GetPeerRef(nodeid);
    if (peer == nullptr) return;
    LOCK(NetEventsInterface::g_msgproc_mutex);
    peer->m_dsl_token_bucket = tokens;
    peer->m_dsl_token_height = m_best_height;
}

void PeerManagerImpl::SetDSLChainHeightForTest(int height) { m_dsl_chain_height.store(height, std::memory_order_relaxed); }

void PeerManagerImpl::StartScheduledTasks(CScheduler& scheduler)
{
    // Stale tip checking and peer eviction are on two different timers, but we
    // don't want them to get out of sync due to drift in the scheduler, so we
    // combine them in one function and schedule at the quicker (peer-eviction)
    // timer.
    static_assert(EXTRA_PEER_CHECK_INTERVAL < STALE_CHECK_INTERVAL, "peer eviction timer should be less than stale tip check timer");
    scheduler.scheduleEvery([this] { this->CheckForStaleTipAndEvictPeers(); }, std::chrono::seconds{EXTRA_PEER_CHECK_INTERVAL});

    // schedule next run for 10-15 minutes in the future
    const std::chrono::milliseconds delta = 10min + GetRandMillis(5min);
    scheduler.scheduleFromNow([&] { ReattemptInitialBroadcast(scheduler); }, delta);

    if (dsl::EmitSpread() > 0s) {
        scheduler.scheduleEvery([this] { RelayWaitingDSLReports(m_dsl_waiting.TakeDue(dsl::WaitingReports::Clock::now())); }, 1s);
    }
}

/**
 * Evict orphan txn pool entries based on a newly connected
 * block. Also save the time of the last tip update and
 * possibly reduce dynamic block stalling timeout.
 */
void PeerManagerImpl::BlockConnected(const std::shared_ptr<const CBlock>& pblock, const CBlockIndex* pindex)
{
    {
        LOCK2(::cs_main, g_cs_orphans);

        auto orphanWorkSet = m_orphanage.GetCandidatesForBlock(*pblock);
        while (!orphanWorkSet.empty()) {
            LogPrint(BCLog::MEMPOOL, "Trying to process %d orphans\n", orphanWorkSet.size());
            ProcessOrphanTx(orphanWorkSet);
        }
    }

    m_orphanage.EraseForBlock(*pblock);
    m_last_tip_update = GetTime<std::chrono::seconds>();

    {
        LOCK(m_recent_confirmed_transactions_mutex);
        for (const auto& ptx : pblock->vtx) {
            m_recent_confirmed_transactions.insert(ptx->GetHash());
        }
    }

    // In case the dynamic timeout was doubled once or more, reduce it slowly back to its default value
    auto stalling_timeout = m_block_stalling_timeout.load();
    Assume(stalling_timeout >= BLOCK_STALLING_TIMEOUT_DEFAULT);
    if (stalling_timeout != BLOCK_STALLING_TIMEOUT_DEFAULT) {
        const auto new_timeout = std::max(std::chrono::duration_cast<std::chrono::seconds>(stalling_timeout * 0.85), BLOCK_STALLING_TIMEOUT_DEFAULT);
        if (m_block_stalling_timeout.compare_exchange_strong(stalling_timeout, new_timeout)) {
            LogPrint(BCLog::NET, "Decreased stalling timeout to %d seconds\n", count_seconds(new_timeout));
        }
    }
}

void PeerManagerImpl::BlockDisconnected(const std::shared_ptr<const CBlock> &block, const CBlockIndex* pindex)
{
    // To avoid relay problems with transactions that were previously
    // confirmed, clear our filter of recently confirmed transactions whenever
    // there's a reorg.
    // This means that in a 1-block reorg (where 1 block is disconnected and
    // then another block reconnected), our filter will drop to having only one
    // block's worth of transactions in it, but that should be fine, since
    // presumably the most common case of relaying a confirmed transaction
    // should be just after a new block containing it is found.
    LOCK(m_recent_confirmed_transactions_mutex);
    m_recent_confirmed_transactions.reset();
}

/**
 * Maintain state about the best-seen block and fast-announce a compact block
 * to compatible peers.
 */
void PeerManagerImpl::NewPoWValidBlock(const CBlockIndex *pindex, const std::shared_ptr<const CBlock>& pblock) {
    auto pcmpctblock = std::make_shared<const CBlockHeaderAndShortTxIDs>(*pblock);
    const CNetMsgMaker msgMaker(PROTOCOL_VERSION);

    LOCK(cs_main);

    if (pindex->nHeight <= m_highest_fast_announce)
        return;
    m_highest_fast_announce = pindex->nHeight;

    uint256 hashBlock(pblock->GetHash());
    const std::shared_future<CSerializedNetMsg> lazy_ser{
        std::async(std::launch::deferred, [&] { return msgMaker.Make(NetMsgType::CMPCTBLOCK, *pcmpctblock); })};

    {
        LOCK(m_most_recent_block_mutex);
        m_most_recent_block_hash = hashBlock;
        m_most_recent_block = pblock;
        m_most_recent_compact_block = pcmpctblock;
    }

    m_connman.ForEachNode([this, pindex, &lazy_ser, &hashBlock](CNode* pnode) EXCLUSIVE_LOCKS_REQUIRED(::cs_main) {
        AssertLockHeld(::cs_main);
        // TODO: Avoid the repeated-serialization here
        if (pnode->fDisconnect)
            return;
        ProcessBlockAvailability(pnode->GetId());
        CNodeState &state = *State(pnode->GetId());
        // If the peer has, or we announced to them the previous block already,
        // but we don't think they have this one, go ahead and announce it
        if (state.m_requested_hb_cmpctblocks && !PeerHasHeader(&state, pindex) && PeerHasHeader(&state, pindex->pprev)) {
            LogPrint(BCLog::NET, "%s sending header-and-ids %s to peer=%d\n", "PeerManager::NewPoWValidBlock",
                    hashBlock.ToString(), pnode->GetId());

            const CSerializedNetMsg& ser_cmpctblock{lazy_ser.get()};
            m_connman.PushMessage(pnode, ser_cmpctblock.Copy());
            state.pindexBestHeaderSent = pindex;
        }
    });
}

/**
 * Update our best height and announce any block hashes which weren't previously
 * in m_chainman.ActiveChain() to our peers.
 */
void PeerManagerImpl::UpdatedBlockTip(const CBlockIndex *pindexNew, const CBlockIndex *pindexFork, bool fInitialDownload){
    // The start of this event: its own notification leaves the line (SynchronousUpdatedBlockTip put it there), whether
    // or not a tick follows -- none does during the initial block download -- and its generation goes with the note.
    const std::optional<uint64_t> obs_generation = m_dsl_obs->EventBegin(pindexNew);
    const auto perf_key = dsl::PerfEnabled() ? dsl::TipPerfKey(pindexNew, m_chainparams.GetConsensus()) : std::nullopt;
    dsl::LatencyTimer run_timer(perf_key, dsl::PerfMetric::PEERMAN_TIP_RUN);
    m_best_height = pindexNew->nHeight;

    SetServiceFlagsIBDCache(!fInitialDownload);

    // Don't relay inventory during initial block download.
    if (fInitialDownload) return;

    // Find the hashes of all blocks that weren't previously in the best chain.
    std::vector<uint256> vHashes;
    const CBlockIndex *pindexToAnnounce = pindexNew;
    while (pindexToAnnounce != pindexFork) {
        vHashes.push_back(pindexToAnnounce->GetBlockHash());
        pindexToAnnounce = pindexToAnnounce->pprev;
        if (vHashes.size() == MAX_BLOCKS_TO_ANNOUNCE) {
            // Limit announcements in case of a huge reorganization.
            // Rely on the peer's synchronization mechanism in that case.
            break;
        }
    }

    // Relay to all peers
    // TODO: Move CanRelay() to Peer and migrate to iteration through m_peer_map
    m_connman.ForEachNode([this, &vHashes](CNode* pnode) {
        if (!pnode->CanRelay()) return;

        PeerRef peer = GetPeerRef(pnode->GetId());
        if (peer == nullptr) return;

        LOCK(peer->m_block_inv_mutex);
        for (const uint256& hash : reverse_iterate(vHashes)) {
            peer->m_blocks_for_headers_relay.push_back(hash);
        }
    });
    m_connman.WakeMessageHandler();

    // The Sentinel tick runs at the end of this event (UpdatedBlockTipFinal), behind the DKG notification and the
    // other subscribers. Whether it may run is decided here, from the masternode sync as it stands at the point the
    // tick has always run at: a later subscriber of the same event can still reset the sync (sentinelfix.md 4.2).
    LOCK(m_dsl_tick_mutex);
    m_dsl_tick_note = DSLTickNote{pindexNew, m_mn_sync.IsBlockchainSynced(), obs_generation};
}

void PeerManagerImpl::UpdatedBlockTipFinal(const CBlockIndex* pindexNew, const CBlockIndex* pindexFork, bool fInitialDownload)
{
    // Nothing is noted during the initial block download (UpdatedBlockTip returns first), and a note is taken by
    // the end of its own event only.
    const auto note = WITH_LOCK(m_dsl_tick_mutex, return std::exchange(m_dsl_tick_note, std::nullopt));
    if (!note || note->pindex != pindexNew) return;
    const auto perf_key = dsl::PerfEnabled() ? dsl::TipPerfKey(pindexNew, m_chainparams.GetConsensus()) : std::nullopt;
    dsl::LatencyTimer tick_timer(perf_key, dsl::PerfMetric::DSL_TICK_RUN);
    ProcessDSLTick(pindexNew, note->blockchain_synced, note->obs_generation);
}

/**
 * Handle invalid block rejection and consequent peer discouragement, maintain which
 * peers announce compact blocks.
 */
void PeerManagerImpl::BlockChecked(const CBlock& block, const BlockValidationState& state)
{
    LOCK(cs_main);

    const uint256 hash(block.GetHash());
    std::map<uint256, std::pair<NodeId, bool> >::iterator it = mapBlockSource.find(hash);

    // If the block failed validation, we know where it came from and we're still connected
    // to that peer, maybe punish.
    if (state.IsInvalid() &&
        it != mapBlockSource.end() &&
        State(it->second.first)) {
            MaybePunishNodeForBlock(/*nodeid=*/ it->second.first, state, /*via_compact_block=*/ !it->second.second);
    }
    // Check that:
    // 1. The block is valid
    // 2. We're not in initial block download
    // 3. This is currently the best block we're aware of. We haven't updated
    //    the tip yet so we have no way to check this directly here. Instead we
    //    just check that there are currently no other blocks in flight.
    else if (state.IsValid() &&
             !m_chainman.ActiveChainstate().IsInitialBlockDownload() &&
             mapBlocksInFlight.count(hash) == mapBlocksInFlight.size()) {
        if (it != mapBlockSource.end()) {
            MaybeSetPeerAsAnnouncingHeaderAndIDs(it->second.first);
        }
    }
    if (it != mapBlockSource.end())
        mapBlockSource.erase(it);
}

//////////////////////////////////////////////////////////////////////////////
//
// Messages
//


bool PeerManagerImpl::AlreadyMined(const uint256& txid)
{
    if (m_mempool.exists(txid)) return false;
    {
        LOCK(m_recent_confirmed_transactions_mutex);
        if (m_recent_confirmed_transactions.contains(txid)) return true;
    }
    return g_txindex != nullptr && g_txindex->HasTx(txid);
}

bool PeerManagerImpl::AlreadyHave(const CInv& inv)
{
    switch (inv.type)
    {
    case MSG_TX:
    case MSG_DSTX:
        {
            if (m_chainman.ActiveChain().Tip()->GetBlockHash() != hashRecentRejectsChainTip)
            {
                // If the chain tip has changed previously rejected transactions
                // might be now valid, e.g. due to a nLockTime'd tx becoming valid,
                // or a double-spend. Reset the rejects filter and give those
                // txs a second chance.
                hashRecentRejectsChainTip = m_chainman.ActiveChain().Tip()->GetBlockHash();
                m_recent_rejects.reset();
            }

            if (m_orphanage.HaveTx(inv.hash)) return true;

            {
                LOCK(m_recent_confirmed_transactions_mutex);
                if (m_recent_confirmed_transactions.contains(inv.hash)) return true;
            }

            // When we receive an islock for a previously rejected transaction, we have to
            // drop the first-seen tx (which such a locked transaction was conflicting with)
            // and re-request the locked transaction (which did not make it into the mempool
            // previously due to txn-mempool-conflict rule). This means that we must ignore
            // m_recent_rejects filter for such locked txes here.
            // We also ignore m_recent_rejects filter for DSTX-es because a malicious peer  might
            // relay a valid DSTX as a regular TX first which would skip all the specific checks
            // but would cause such tx to be rejected by ATMP due to 0 fee. Ignoring it here
            // should let DSTX to be propagated by honest peer later. Note, that a malicious
            // masternode would not be able to exploit this to spam the network with specially
            // crafted invalid DSTX-es and potentially cause high load cheaply, because
            // corresponding checks in ProcessMessage won't let it to send DSTX-es too often.
            bool fIgnoreRecentRejects = inv.IsMsgDstx() ||
                                        m_llmq_ctx->isman->IsWaitingForTx(inv.hash) ||
                                        m_llmq_ctx->isman->IsLocked(inv.hash);

            return (!fIgnoreRecentRejects && m_recent_rejects.contains(inv.hash)) ||
                   (inv.IsMsgDstx() && static_cast<bool>(m_cj_ctx->dstxman->GetDSTX(inv.hash))) ||
                   m_mempool.exists(inv.hash) ||
                   (g_txindex != nullptr && g_txindex->HasTx(inv.hash));
        }

    /*
        Dash Related Inventory Messages

        --

        We shouldn't update the sync times for each of the messages when we already have it.
        We're going to be asking many nodes upfront for the full inventory list, so we'll get duplicates of these.
        We want to only update the time on new hits, so that we can time out appropriately if needed.
    */

    case MSG_SPORK:
        {
            return m_sporkman.GetSporkByHash(inv.hash).has_value();
        }

    case MSG_GOVERNANCE_OBJECT:
    case MSG_GOVERNANCE_OBJECT_VOTE:
        return !m_govman.ConfirmInventoryRequest(inv);

    case MSG_QUORUM_FINAL_COMMITMENT:
        return m_llmq_ctx->quorum_block_processor->HasMineableCommitment(inv.hash);
    case MSG_QUORUM_CONTRIB:
    case MSG_QUORUM_COMPLAINT:
    case MSG_QUORUM_JUSTIFICATION:
    case MSG_QUORUM_PREMATURE_COMMITMENT:
        return m_llmq_ctx->qdkgsman->AlreadyHave(inv);
    case MSG_QUORUM_RECOVERED_SIG:
        return m_llmq_ctx->sigman->AlreadyHave(inv);
    case MSG_CLSIG:
        return m_llmq_ctx->clhandler->AlreadyHave(inv);
    case MSG_ISDLOCK:
        return m_llmq_ctx->isman->AlreadyHave(inv);
    case MSG_DSQ:
#ifdef ENABLE_WALLET
        return m_cj_ctx->server->HasQueue(inv.hash) || (m_cj_ctx->queueman && m_cj_ctx->queueman->HasQueue(inv.hash));
#else
        return m_cj_ctx->server->HasQueue(inv.hash);
#endif
    }


    // Don't know what it is, just say we already got one
    return true;
}

bool PeerManagerImpl::AlreadyHaveBlock(const uint256& block_hash)
{
    return m_chainman.m_blockman.LookupBlockIndex(block_hash) != nullptr;
}

void PeerManagerImpl::SendPings()
{
    LOCK(m_peer_mutex);
    for(auto& it : m_peer_map) it.second->m_ping_queued = true;
}

void PeerManagerImpl::AskPeersForTransaction(const uint256& txid, bool is_masternode)
{
    std::vector<PeerRef> peersToAsk;
    peersToAsk.reserve(4);

    {
        LOCK(m_peer_mutex);
        // TODO consider prioritizing MNs again, once that flag is moved into Peer
        for (const auto& [_, peer] : m_peer_map) {
            if (peersToAsk.size() >= 4) {
                break;
            }
            if (IsInvInFilter(*peer, txid)) {
                peersToAsk.emplace_back(peer);
            }
        }
    }
    {
        CInv inv(MSG_TX, txid);
        LOCK(cs_main);
        for (PeerRef& peer : peersToAsk) {
            LogPrintf("PeerManagerImpl::%s -- txid=%s: asking other peer %d for correct TX\n", __func__,
                      txid.ToString(), peer->m_id);

            RequestObject(peer->m_id, inv, GetTime<std::chrono::microseconds>(), is_masternode,
                          /*fForce=*/true);
        }
    }
}

bool PeerManagerImpl::IsInvInFilter(NodeId nodeid, const uint256& hash) const
{
    PeerRef peer = GetPeerRef(nodeid);
    if (peer == nullptr)
        return false;
    return IsInvInFilter(*peer, hash);
}

bool PeerManagerImpl::IsInvInFilter(const Peer& peer, const uint256& hash) const
{
    if (auto tx_relay = peer.GetTxRelay(); tx_relay != nullptr) {
        LOCK(tx_relay->m_tx_inventory_mutex);
        return tx_relay->m_tx_inventory_known_filter.contains(hash);
    }
    return false;
}

void PeerManagerImpl::PushInventory(NodeId nodeid, const CInv& inv)
{
    // TODO: Get rid of this function at some point
    PeerRef peer = GetPeerRef(nodeid);
    if (peer == nullptr)
        return;
    PushInv(*peer, inv);
}

void PeerManagerImpl::RelayInv(CInv &inv, const int minProtoVersion)
{
    // TODO: Migrate to iteration through m_peer_map
    m_connman.ForEachNode([&](CNode* pnode) {
        if (pnode->nVersion < minProtoVersion || !pnode->CanRelay())
            return;

        PeerRef peer = GetPeerRef(pnode->GetId());
        if (peer == nullptr) return;
        PushInv(*peer, inv);
    });
}

void PeerManagerImpl::RelayInv(CInv &inv)
{
    LOCK(m_peer_mutex);
    for (const auto& [_, peer] : m_peer_map) {
        if (!peer->GetInvRelay()) continue;
        PushInv(*peer, inv);
    }
}

void PeerManagerImpl::RelayDSQ(const CCoinJoinQueue& queue)
{
    CInv inv{MSG_DSQ, queue.GetHash()};
    std::vector<NodeId> nodes_send_all;
    {
        LOCK(m_peer_mutex);
        for (const auto& [nodeid, peer] : m_peer_map) {
            switch (peer->m_wants_dsq) {
            case Peer::WantsDSQ::NONE:
                break;
            case Peer::WantsDSQ::INV:
                PushInv(*peer, inv);
                break;
            case Peer::WantsDSQ::ALL:
                nodes_send_all.push_back(nodeid);
                break;
            }
        }
    }
    for (auto nodeId : nodes_send_all) {
        m_connman.ForNode(nodeId, [&](CNode* pnode) -> bool {
            CNetMsgMaker msgMaker(pnode->GetCommonVersion());
            m_connman.PushMessage(pnode, msgMaker.Make(NetMsgType::DSQUEUE, queue));
            return true;
        });
    }
}

void PeerManagerImpl::RelayInvFiltered(CInv &inv, const CTransaction& relatedTx, const int minProtoVersion)
{
    // TODO: Migrate to iteration through m_peer_map
    m_connman.ForEachNode([&](CNode* pnode) {
        PeerRef peer = GetPeerRef(pnode->GetId());
        if (peer == nullptr) return;

        auto tx_relay = peer->GetTxRelay();
        if (pnode->nVersion < minProtoVersion || !pnode->CanRelay() || tx_relay == nullptr) {
            return;
        }

        {
            LOCK(tx_relay->m_bloom_filter_mutex);
            if (!tx_relay->m_relay_txs) {
                return;
            }
            if (tx_relay->m_bloom_filter && !tx_relay->m_bloom_filter->IsRelevantAndUpdate(relatedTx)) {
                return;
            }
        } // LOCK(tx_relay->m_bloom_filter_mutex)
        // An InstantSend lock is announced to masternode peers that take recovered signatures too: a masternode
        // that has not started the lock itself (one that leaves the transaction out, for one) has no lock to
        // build from the recovered signature.
        PushInv(*peer, inv);
    });
}

void PeerManagerImpl::RelayInvFiltered(CInv &inv, const uint256& relatedTxHash, const int minProtoVersion)
{
    // TODO: Migrate to iteration through m_peer_map
    m_connman.ForEachNode([&](CNode* pnode) {
        PeerRef peer = GetPeerRef(pnode->GetId());
        if (peer == nullptr) return;

        auto tx_relay = peer->GetTxRelay();
        if (pnode->nVersion < minProtoVersion || !pnode->CanRelay() || tx_relay == nullptr) {
            return;
        }

        {
            LOCK(tx_relay->m_bloom_filter_mutex);
            if (!tx_relay->m_relay_txs) {
                return;
            }
            if (tx_relay->m_bloom_filter && !tx_relay->m_bloom_filter->contains(relatedTxHash)) {
                return;
            }
        } // LOCK(tx_relay->m_bloom_filter_mutex)
        // An InstantSend lock is announced to masternode peers that take recovered signatures too: a masternode
        // that has not started the lock itself (one that leaves the transaction out, for one) has no lock to
        // build from the recovered signature.
        PushInv(*peer, inv);
    });
}

void PeerManagerImpl::RelayTransaction(const uint256& txid)
{
    WITH_LOCK(cs_main, _RelayTransaction(txid));
}

void PeerManagerImpl::_RelayTransaction(const uint256& txid)
{
    const CInv inv{m_cj_ctx->dstxman->GetDSTX(txid) ? MSG_DSTX : MSG_TX, txid};
    LOCK(m_peer_mutex);
    for(auto& it : m_peer_map) {
        Peer& peer = *it.second;
        auto tx_relay = peer.GetTxRelay();
        if (!tx_relay) continue;

        PushInv(peer, inv);
    };
}

void PeerManagerImpl::RelayRecoveredSig(const uint256& sigHash)
{
    const CInv inv{MSG_QUORUM_RECOVERED_SIG, sigHash};
    LOCK(m_peer_mutex);
    for (const auto& [_, peer] : m_peer_map) {
        if (peer->m_wants_recsigs) {
            PushInv(*peer, inv);
        }
    }
}

void PeerManagerImpl::RelayAddress(NodeId originator,
                                   const CAddress& addr,
                                   bool fReachable)
{
    // We choose the same nodes within a given 24h window (if the list of connected
    // nodes does not change) and we don't relay to nodes that already know an
    // address. So within 24h we will likely relay a given address once. This is to
    // prevent a peer from unjustly giving their address better propagation by sending
    // it to us repeatedly.

    if (!fReachable && !addr.IsRelayable()) return;

    // Relay to a limited number of other nodes
    // Use deterministic randomness to send to the same nodes for 24 hours
    // at a time so the m_addr_knowns of the chosen nodes prevent repeats
    const uint64_t hash_addr{CServiceHash(0, 0)(addr)};
    const auto current_time{GetTime<std::chrono::seconds>()};
    // Adding address hash makes exact rotation time different per address, while preserving periodicity.
    const uint64_t time_addr{(static_cast<uint64_t>(count_seconds(current_time)) + hash_addr) / count_seconds(ROTATE_ADDR_RELAY_DEST_INTERVAL)};
    const CSipHasher hasher{m_connman.GetDeterministicRandomizer(RANDOMIZER_ID_ADDRESS_RELAY)
                                .Write(hash_addr)
                                .Write(time_addr)};
    FastRandomContext insecure_rand;

    // Relay reachable addresses to 2 peers. Unreachable addresses are relayed randomly to 1 or 2 peers.
    unsigned int nRelayNodes = (fReachable || (hasher.Finalize() & 1)) ? 2 : 1;

    std::array<std::pair<uint64_t, Peer*>, 2> best{{{0, nullptr}, {0, nullptr}}};
    assert(nRelayNodes <= best.size());

    LOCK(m_peer_mutex);

    for (auto& [id, peer] : m_peer_map) {
        if (peer->m_addr_relay_enabled && id != originator && IsAddrCompatible(*peer, addr)) {
            uint64_t hashKey = CSipHasher(hasher).Write(id).Finalize();
            for (unsigned int i = 0; i < nRelayNodes; i++) {
                if (hashKey > best[i].first) {
                    std::copy(best.begin() + i, best.begin() + nRelayNodes - 1, best.begin() + i + 1);
                    best[i] = std::make_pair(hashKey, peer.get());
                    break;
                }
            }
        }
    };

    for (unsigned int i = 0; i < nRelayNodes && best[i].first != 0; i++) {
        PushAddress(*best[i].second, addr, insecure_rand);
    }
}

void PeerManagerImpl::ProcessGetBlockData(CNode& pfrom, Peer& peer, const CInv& inv, llmq::CInstantSendManager& isman)
{
    std::shared_ptr<const CBlock> a_recent_block;
    std::shared_ptr<const CBlockHeaderAndShortTxIDs> a_recent_compact_block;
    {
        LOCK(m_most_recent_block_mutex);
        a_recent_block = m_most_recent_block;
        a_recent_compact_block = m_most_recent_compact_block;
    }

    bool need_activate_chain = false;
    {
        LOCK(cs_main);
        const CBlockIndex* pindex = m_chainman.m_blockman.LookupBlockIndex(inv.hash);
        if (pindex) {
            if (pindex->HaveTxsDownloaded() && !pindex->IsValid(BLOCK_VALID_SCRIPTS) &&
                    pindex->IsValid(BLOCK_VALID_TREE)) {
                // If we have the block and all of its parents, but have not yet validated it,
                // we might be in the middle of connecting it (ie in the unlock of cs_main
                // before ActivateBestChain but after AcceptBlock).
                // In this case, we need to run ActivateBestChain prior to checking the relay
                // conditions below.
                need_activate_chain = true;
            }
        }
    } // release cs_main before calling ActivateBestChain
    if (need_activate_chain) {
        BlockValidationState state;
        if (!m_chainman.ActiveChainstate().ActivateBestChain(state, a_recent_block)) {
            LogPrint(BCLog::NET, "failed to activate chain (%s)\n", state.ToString());
        }
    }

    LOCK(cs_main);
    const CBlockIndex* pindex = m_chainman.m_blockman.LookupBlockIndex(inv.hash);
    if (!pindex) {
        return;
    }
    if (!BlockRequestAllowed(pindex)) {
        LogPrint(BCLog::NET, "%s: ignoring request from peer=%i for old block that isn't in the main chain\n", __func__, pfrom.GetId());
        return;
    }
    const CNetMsgMaker msgMaker(pfrom.GetCommonVersion());
    // disconnect node in case we have reached the outbound limit for serving historical blocks
    if (m_connman.OutboundTargetReached(true) &&
        (((m_chainman.m_best_header != nullptr) && (m_chainman.m_best_header->GetBlockTime() - pindex->GetBlockTime() > HISTORICAL_BLOCK_AGE)) || inv.IsMsgFilteredBlk()) &&
        !pfrom.HasPermission(NetPermissionFlags::Download) // nodes with the download permission may exceed target
    ) {
        LogPrint(BCLog::NET, "historical block serving limit reached, disconnect peer=%d\n", pfrom.GetId());
        pfrom.fDisconnect = true;
        return;
    }
    // Avoid leaking prune-height by never sending blocks below the NODE_NETWORK_LIMITED threshold
    if (!pfrom.HasPermission(NetPermissionFlags::NoBan) && (
            (((peer.m_our_services & NODE_NETWORK_LIMITED) == NODE_NETWORK_LIMITED) && ((peer.m_our_services & NODE_NETWORK) != NODE_NETWORK) && (m_chainman.ActiveChain().Tip()->nHeight - pindex->nHeight > (int)NODE_NETWORK_LIMITED_MIN_BLOCKS + 2 /* add two blocks buffer extension for possible races */) )
       )) {
        LogPrint(BCLog::NET, "Ignore block request below NODE_NETWORK_LIMITED threshold, disconnect peer=%d\n", pfrom.GetId());
        //disconnect node and prevent it from stalling (would otherwise wait for the missing block)
        pfrom.fDisconnect = true;
        return;
    }
    // Pruned nodes may have deleted the block, so check whether
    // it's available before trying to send.
    if (!(pindex->nStatus & BLOCK_HAVE_DATA)) {
        return;
    }
    std::shared_ptr<const CBlock> pblock;
    if (a_recent_block && a_recent_block->GetHash() == pindex->GetBlockHash()) {
        pblock = a_recent_block;
    } else {
        // Send block from disk
        std::shared_ptr<CBlock> pblockRead = std::make_shared<CBlock>();
        if (!ReadBlockFromDisk(*pblockRead, pindex, m_chainparams.GetConsensus()))
            assert(!"cannot load block from disk");
        pblock = pblockRead;
    }
    if (pblock) {
        if (inv.IsMsgBlk()) {
            m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::BLOCK, *pblock));
        } else if (inv.IsMsgFilteredBlk()) {
            bool sendMerkleBlock = false;
            CMerkleBlock merkleBlock;
            if (auto tx_relay = peer.GetTxRelay(); tx_relay != nullptr) {
                LOCK(tx_relay->m_bloom_filter_mutex);
                if (tx_relay->m_bloom_filter) {
                    sendMerkleBlock = true;
                    merkleBlock = CMerkleBlock(*pblock, *tx_relay->m_bloom_filter);
                }
            }
            if (sendMerkleBlock) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::MERKLEBLOCK, merkleBlock));
                // CMerkleBlock just contains hashes, so also push any transactions in the block the client did not see
                // This avoids hurting performance by pointlessly requiring a round-trip
                // Note that there is currently no way for a node to request any single transactions we didn't send here -
                // they must either disconnect and retry or request the full block.
                // Thus, the protocol spec specified allows for us to provide duplicate txn here,
                // however we MUST always provide at least what the remote peer needs
                typedef std::pair<unsigned int, uint256> PairType;
                for (PairType &pair : merkleBlock.vMatchedTxn) {
                    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::TX, *pblock->vtx[pair.first]));
                }
                for (PairType &pair : merkleBlock.vMatchedTxn) {
                    auto islock = isman.GetInstantSendLockByTxid(pair.second);
                    if (islock != nullptr) {
                        m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::ISDLOCK, *islock));
                    }
                }
            }
            // else
                // no response
        } else if (inv.IsMsgCmpctBlk()) {
            // If a peer is asking for old blocks, we're almost guaranteed
            // they won't have a useful mempool to match against a compact block,
            // and we don't feel like constructing the object for them, so
            // instead we respond with the full, non-compact block.
            if (CanDirectFetch() &&
                pindex->nHeight >= m_chainman.ActiveChain().Height() - MAX_CMPCTBLOCK_DEPTH) {
                if (a_recent_compact_block &&
                    a_recent_compact_block->header.GetHash() == pindex->GetBlockHash()) {
                    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::CMPCTBLOCK, *a_recent_compact_block));
                } else {
                    CBlockHeaderAndShortTxIDs cmpctblock{*pblock};
                    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::CMPCTBLOCK, cmpctblock));
                }
            } else {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::BLOCK, *pblock));
            }
        }
    }

    {
        LOCK(peer.m_block_inv_mutex);
        // Trigger the peer node to send a getblocks request for the next batch of inventory
        if (inv.hash == peer.m_continuation_block) {
            // Send immediately. This must send even if redundant,
            // and we want it right after the last block so they don't
            // wait for other stuff first.
            std::vector<CInv> vInv;
            vInv.push_back(CInv(MSG_BLOCK, m_chainman.ActiveChain().Tip()->GetBlockHash()));
            m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::INV, vInv));
            peer.m_continuation_block.SetNull();
        }
    }
}

//! Determine whether or not a peer can request a transaction, and return it (or nullptr if not found or not allowed).
CTransactionRef PeerManagerImpl::FindTxForGetData(const CNode* peer, const uint256& txid, const std::chrono::seconds mempool_req, const std::chrono::seconds now)
{
    auto txinfo = m_mempool.info(txid);
    if (txinfo.tx) {
        // If a TX could have been INVed in reply to a MEMPOOL request,
        // or is older than UNCONDITIONAL_RELAY_DELAY, permit the request
        // unconditionally.
        if ((mempool_req.count() && txinfo.m_time <= mempool_req) || txinfo.m_time <= now - UNCONDITIONAL_RELAY_DELAY) {
            return std::move(txinfo.tx);
        }
    }

    {
        LOCK(cs_main);

        // Otherwise, the transaction must have been announced recently.
        if (State(peer->GetId())->m_recently_announced_invs.contains(txid)) {
            // If it was, it can be relayed from either the mempool...
            if (txinfo.tx) return std::move(txinfo.tx);
            // ... or the relay pool.
            auto mi = mapRelay.find(txid);
            if (mi != mapRelay.end()) return mi->second;
        }
    }

    return {};
}

void PeerManagerImpl::ProcessGetData(CNode& pfrom, Peer& peer, const std::atomic<bool>& interruptMsgProc)
{
    AssertLockNotHeld(cs_main);

    auto tx_relay = peer.GetTxRelay();

    std::deque<CInv>::iterator it = peer.m_getdata_requests.begin();
    std::vector<CInv> vNotFound;
    const CNetMsgMaker msgMaker(pfrom.GetCommonVersion());

    const auto now{GetTime<std::chrono::seconds>()};
    // Get last mempool request time
    const auto mempool_req = tx_relay != nullptr ? tx_relay->m_last_mempool_req.load()
                                                 : std::chrono::seconds::min();

    // Process as many TX items from the front of the getdata queue as
    // possible, since they're common and it's efficient to batch process
    // them.
    while (it != peer.m_getdata_requests.end() && it->IsKnownType()) {
        if (interruptMsgProc)
            return;
        // The send buffer provides backpressure. If there's no space in
        // the buffer, pause processing until the next call.
        if (pfrom.fPauseSend)
            break;

        const CInv &inv = *it;

        if (inv.type == MSG_BLOCK || inv.type == MSG_FILTERED_BLOCK || inv.type == MSG_CMPCT_BLOCK) {
            break;
        }
        ++it;

        if (tx_relay == nullptr && NetMessageViolatesBlocksOnly(inv.GetCommand())) {
            // Note that if we receive a getdata for non-block messages
            // from a block-relay-only outbound peer that violate the policy,
            // we skip such getdata messages from this peer
            continue;
        }

        bool push = false;
        if (inv.IsGenTxMsg()) {
            CTransactionRef tx = FindTxForGetData(&pfrom, inv.hash, mempool_req, now);
            // Set only when a DSTX was asked for and the node keeps one for the hash.
            std::optional<CCoinJoinBroadcastTx> dstx;
            if (tx && inv.IsMsgDstx()) {
                dstx = m_cj_ctx->dstxman->GetDSTX(inv.hash);
                if (!*dstx) {
                    dstx.reset();
                } else if (pfrom.nVersion < COINJOIN_DFCN_DENOMS_PROTO_VERSION && dstx->HasDfcnScaleDenomination()) {
                    // A peer that does not know the DFCN-scale denominations would penalise this envelope:
                    // it is answered as not found. A request as MSG_TX still gets the plain transaction.
                    tx = nullptr;
                }
            }
            if (tx) {
                if (dstx) {
                    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::DSTX, *dstx));
                } else {
                    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::TX, *tx));
                }
                m_mempool.RemoveUnbroadcastTx(tx->GetHash());
                push = true;

                // As we're going to send tx, make sure its unconfirmed parents are made requestable.
                std::vector<uint256> parent_ids_to_add;
                {
                    LOCK(m_mempool.cs);
                    auto txiter = m_mempool.GetIter(tx->GetHash());
                    if (txiter) {
                        const CTxMemPoolEntry::Parents& parents = (*txiter)->GetMemPoolParentsConst();
                        parent_ids_to_add.reserve(parents.size());
                        for (const CTxMemPoolEntry& parent : parents) {
                            if (parent.GetTime() > now - UNCONDITIONAL_RELAY_DELAY) {
                                parent_ids_to_add.push_back(parent.GetTx().GetHash());
                            }
                        }
                    }
                }

                for (const uint256& parent_txid : parent_ids_to_add) {
                    // Relaying a transaction with a recent but unconfirmed parent.
                    if (WITH_LOCK(tx_relay->m_tx_inventory_mutex, return !tx_relay->m_tx_inventory_known_filter.contains(parent_txid))) {
                        LOCK(cs_main);
                        State(pfrom.GetId())->m_recently_announced_invs.insert(parent_txid);
                    }
                }
            }
        }

        if (!push && inv.type == MSG_SPORK) {
            if (auto opt_spork = m_sporkman.GetSporkByHash(inv.hash)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::SPORK, *opt_spork));
                push = true;
            }
        }

        if (!push && inv.type == MSG_GOVERNANCE_OBJECT) {
            CDataStream ss(SER_NETWORK, pfrom.GetCommonVersion());
            bool topush = false;
            if (m_govman.HaveObjectForHash(inv.hash)) {
                ss.reserve(1000);
                if (m_govman.SerializeObjectForHash(inv.hash, ss)) {
                    topush = true;
                }
            }
            if (topush) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::MNGOVERNANCEOBJECT, ss));
                push = true;
            }
        }

        if (!push && inv.type == MSG_GOVERNANCE_OBJECT_VOTE) {
            CDataStream ss(SER_NETWORK, pfrom.GetCommonVersion());
            bool topush = false;
            if (m_govman.HaveVoteForHash(inv.hash)) {
                ss.reserve(1000);
                if (m_govman.SerializeVoteForHash(inv.hash, ss)) {
                    topush = true;
                }
            }
            if (topush) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::MNGOVERNANCEOBJECTVOTE, ss));
                push = true;
            }
        }

        if (!push && (inv.type == MSG_QUORUM_FINAL_COMMITMENT)) {
            llmq::CFinalCommitment o;
            if (m_llmq_ctx->quorum_block_processor->GetMineableCommitmentByHash(
                    inv.hash, o)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::QFCOMMITMENT, o));
                push = true;
            }
        }

        if (!push && (inv.type == MSG_QUORUM_CONTRIB)) {
            llmq::CDKGContribution o;
            if (m_llmq_ctx->qdkgsman->GetContribution(inv.hash, o)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::QCONTRIB, o));
                push = true;
            }
        }

        if (!push && (inv.type == MSG_QUORUM_COMPLAINT)) {
            llmq::CDKGComplaint o;
            if (m_llmq_ctx->qdkgsman->GetComplaint(inv.hash, o)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::QCOMPLAINT, o));
                push = true;
            }
        }

        if (!push && (inv.type == MSG_QUORUM_JUSTIFICATION)) {
            llmq::CDKGJustification o;
            if (m_llmq_ctx->qdkgsman->GetJustification(inv.hash, o)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::QJUSTIFICATION, o));
                push = true;
            }
        }

        if (!push && (inv.type == MSG_QUORUM_PREMATURE_COMMITMENT)) {
            llmq::CDKGPrematureCommitment o;
            if (m_llmq_ctx->qdkgsman->GetPrematureCommitment(inv.hash, o)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::QPCOMMITMENT, o));
                push = true;
            }
        }

        if (!push && (inv.type == MSG_QUORUM_RECOVERED_SIG)) {
            llmq::CRecoveredSig o;
            if (m_llmq_ctx->sigman->GetRecoveredSigForGetData(inv.hash, o)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::QSIGREC, o));
                push = true;
            }
        }

        if (!push && (inv.type == MSG_CLSIG)) {
            llmq::CChainLockSig o;
            if (m_llmq_ctx->clhandler->GetChainLockByHash(inv.hash, o)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::CLSIG, o));
                push = true;
            }
        }

        if (!push && inv.type == MSG_ISDLOCK) {
            llmq::CInstantSendLock o;
            if (m_llmq_ctx->isman->GetInstantSendLockByHash(inv.hash, o)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::ISDLOCK, o));
                push = true;
            }
        }
        if (!push && inv.type == MSG_DSQ) {
            auto opt_dsq = m_cj_ctx->server->GetQueueFromHash(inv.hash);
#ifdef ENABLE_WALLET
            if (!opt_dsq.has_value() && m_cj_ctx->queueman) {
                opt_dsq = m_cj_ctx->queueman->GetQueueFromHash(inv.hash);
            }
#endif
            if (opt_dsq.has_value()) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::DSQUEUE, *opt_dsq));
                push = true;
            }
        }

        if (!push) {
            vNotFound.push_back(inv);
        }
    }

    // Only process one BLOCK item per call, since they're uncommon and can be
    // expensive to process.
    if (it != peer.m_getdata_requests.end() && !pfrom.fPauseSend) {
        const CInv &inv = *it++;
        if (inv.IsGenBlkMsg()) {
            ProcessGetBlockData(pfrom, peer, inv, *m_llmq_ctx->isman);
        }
        // else: If the first item on the queue is an unknown type, we erase it
        // and continue processing the queue on the next call.
    }

    peer.m_getdata_requests.erase(peer.m_getdata_requests.begin(), it);

    if (!vNotFound.empty()) {
        // Let the peer know that we didn't find what it asked for, so it doesn't
        // have to wait around forever.
        // SPV clients care about this message: it's needed when they are
        // recursively walking the dependencies of relevant unconfirmed
        // transactions. SPV clients want to do that because they want to know
        // about (and store and rebroadcast and risk analyze) the dependencies
        // of transactions relevant to them, without having to download the
        // entire memory pool.
        // Also, other nodes can use these messages to automatically request a
        // transaction from some other peer that annnounced it, and stop
        // waiting for us to respond.
        // In normal operation, we often send NOTFOUND messages for parents of
        // transactions that we relay; if a peer is missing a parent, they may
        // assume we have them and request the parents from us.
        m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::NOTFOUND, vNotFound));
    }
}

void PeerManagerImpl::SendBlockTransactions(CNode& pfrom, const CBlock& block, const BlockTransactionsRequest& req) {
    BlockTransactions resp(req);
    for (size_t i = 0; i < req.indexes.size(); i++) {
        if (req.indexes[i] >= block.vtx.size()) {
            Misbehaving(pfrom.GetId(), 100, "getblocktxn with out-of-bounds tx indices");
            return;
        }
        resp.txn[i] = block.vtx[req.indexes[i]];
    }
    CNetMsgMaker msgMaker(pfrom.GetCommonVersion());
    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::BLOCKTXN, resp));
}

/**
 * Special handling for unconnecting headers that might be part of a block
 * announcement.
 *
 * We'll send a getheaders message in response to try to connect the chain.
 *
 * The peer can send up to MAX_UNCONNECTING_HEADERS in a row that
 * don't connect before given DoS points.
 *
 * Once a headers message is received that is valid and does connect,
 * nUnconnectingHeaders gets reset back to 0.
 */
void PeerManagerImpl::HandleFewUnconnectingHeaders(CNode& pfrom, Peer& peer,
        const std::vector<CBlockHeader>& headers)
{
    LOCK(cs_main);
    CNodeState *nodestate = State(pfrom.GetId());

    // From a peer that the limits on headers without blocks dropped something from within the window, headers that do
    // not connect may build on any of it (on any of its branches, in any order) and cannot connect here, through no
    // fault of the peer, however many come before it answers: not counted. The request below still goes out, so
    // that a branch is taken once the limits allow. From a peer nothing was dropped from, they count as before.
    const bool after_drop{nodestate->m_unbacked_dropped_at.count() != 0 &&
                          GetTime<std::chrono::seconds>() < nodestate->m_unbacked_dropped_at + UNBACKED_FORK_WINDOW};
    if (!after_drop) nodestate->nUnconnectingHeaders++;
    // Try to fill in the missing headers.
    std::string msg_type = UsesCompressedHeaders(peer) ? NetMsgType::GETHEADERS2 : NetMsgType::GETHEADERS;
    if (MaybeSendGetHeaders(pfrom, msg_type, GetLocator(m_chainman.m_best_header), peer)) {
        LogPrint(BCLog::NET, "received header %s: missing prev block %s, sending %s (%d) to end (peer=%d, nUnconnectingHeaders=%d)\n",
            headers[0].GetHash().ToString(),
            headers[0].hashPrevBlock.ToString(),
            msg_type,
            m_chainman.m_best_header->nHeight,
            pfrom.GetId(), nodestate->nUnconnectingHeaders);
    }
    // Set hashLastUnknownBlock for this peer, so that if we
    // eventually get the headers - even from a different peer -
    // we can use this peer to download.
    UpdateBlockAvailability(pfrom.GetId(), headers.back().GetHash());

    // The peer may just be broken, so periodically assign DoS points if this
    // condition persists.
    if (!after_drop && nodestate->nUnconnectingHeaders % MAX_UNCONNECTING_HEADERS == 0) {
        Misbehaving(pfrom.GetId(), 20, strprintf("%d non-connecting headers", nodestate->nUnconnectingHeaders));
    }
}

bool PeerManagerImpl::CheckHeadersAreContinuous(const std::vector<CBlockHeader>& headers) const
{
    uint256 hashLastBlock;
    for (const CBlockHeader& header : headers) {
        if (!hashLastBlock.IsNull() && header.hashPrevBlock != hashLastBlock) {
            return false;
        }
        hashLastBlock = header.GetHash();
    }
    return true;
}

int PeerManagerImpl::MaxUnbackedHeaderHeight() const
{
    AssertLockHeld(cs_main);
    const Consensus::Params& consensus{m_chainparams.GetConsensus()};
    const CBlockIndex* tip{m_chainman.ActiveChain().Tip()};
    const int64_t behind{std::max<int64_t>(0, GetAdjustedTime() - tip->GetBlockTime())};
    const int64_t ahead{UNBACKED_HEADER_AHEAD + UNBACKED_HEADER_AHEAD_PER_SPACING * (behind / consensus.posTargetSpacing)};
    // Up to the last proof-of-work block a header carries its own proof of work: no limit there, and the margin
    // counts from there for a tip below it (a node syncing from the start).
    const int64_t highest{std::max<int64_t>(consensus.lastPowBlock, tip->nHeight) + ahead};
    return static_cast<int>(std::min<int64_t>(highest, std::numeric_limits<int>::max()));
}

void PeerManagerImpl::ClassifyUnbackedHeader(const CBlockIndex& parent, bool& too_deep, bool& opens_branch) const
{
    AssertLockHeld(cs_main);
    too_deep = opens_branch = false;
    // Up to the last proof-of-work block a header carries its own proof of work.
    if (parent.nHeight + 1 <= m_chainparams.GetConsensus().lastPowBlock) return;
    const CChain& active{m_chainman.ActiveChain()};
    const CBlockIndex* fork{active.FindFork(&parent)};
    too_deep = fork != nullptr && active.Height() - fork->nHeight > m_unbacked_fork_depth;
    opens_branch = m_chainman.m_blockman.m_prev_block_index.count(parent.GetBlockHash()) != 0;
}

bool PeerManagerImpl::UnbackedForkRoom(const CNode& pfrom)
{
    AssertLockHeld(cs_main);
    const auto now{GetTime<std::chrono::seconds>()};
    if (CountsUnbackedForksByGroup(pfrom)) {
        const bool room{m_unbacked_group_forks.Room(pfrom.nKeyedNetGroup, now)};
        if (!room && !m_unbacked_group_forks.Holds(pfrom.nKeyedNetGroup)) {
            // Not the group's own count: the table of groups is full, and a group not in it gets no room.
            LogPrint(BCLog::NET, "peer=%d: no new branch is taken from its network group, %u groups are counted already\n", pfrom.GetId(), MAX_UNBACKED_FORK_GROUPS);
        }
        return room;
    }
    CNodeState* state{State(pfrom.GetId())};
    if (state == nullptr) return true;
    auto& forks{state->m_unbacked_forks};
    for (auto it{forks.begin()}; it != forks.end();) {
        if (it->first + UNBACKED_FORK_WINDOW <= now || it->second->IsValid(BLOCK_VALID_SCRIPTS)) {
            it = forks.erase(it);
        } else {
            ++it;
        }
    }
    return forks.size() < MAX_UNBACKED_FORKS_PER_PEER;
}

void PeerManagerImpl::NoteUnbackedFork(const CNode& pfrom, const uint256& hash)
{
    AssertLockHeld(cs_main);
    const CBlockIndex* pindex{m_chainman.m_blockman.LookupBlockIndex(hash)};
    // Nothing kept (refused, e.g. as invalid or conflicting with a ChainLock), or kept and connected: no cost.
    if (pindex == nullptr || pindex->IsValid(BLOCK_VALID_SCRIPTS)) return;
    const auto now{GetTime<std::chrono::seconds>()};
    if (CountsUnbackedForksByGroup(pfrom)) {
        if (!m_unbacked_group_forks.Note(pfrom.nKeyedNetGroup, now, pindex)) {
            LogPrint(BCLog::NET, "peer=%d: its new branch is not counted, %u network groups are counted already\n", pfrom.GetId(), MAX_UNBACKED_FORK_GROUPS);
        }
        return;
    }
    CNodeState* state{State(pfrom.GetId())};
    if (state == nullptr) return;
    state->m_unbacked_forks.emplace_back(now, pindex);
}

void PeerManagerImpl::NoteUnbackedDrop(NodeId nodeid)
{
    AssertLockHeld(cs_main);
    if (CNodeState* state{State(nodeid)}) state->m_unbacked_dropped_at = GetTime<std::chrono::seconds>();
}

void PeerManagerImpl::MaybeWarnDeepFork(const CNode& pfrom, const CBlockIndex& parent, Span<const CBlockHeader> branch,
                                        size_t count, size_t limit)
{
    AssertLockHeld(cs_main);
    // Anyone can open an inbound connection: only the peers this node chose speak for the network here.
    if (!pfrom.IsOutboundOrBlockRelayConn()) return;
    arith_uint256 work{parent.nChainWork};
    for (const CBlockHeader& header : branch) work += GetBlockProof(CBlockIndex{header});
    const CChain& active{m_chainman.ActiveChain()};
    if (!node::DeepForkWarrants(work > active.Tip()->nChainWork, count, limit)) return;
    const auto now{GetTime<std::chrono::seconds>()};
    m_deep_fork_seen_at = now;
    if (!m_deep_fork_logged_at || now - *m_deep_fork_logged_at >= DEEP_FORK_LOG_INTERVAL) {
        m_deep_fork_logged_at = now;
        const CBlockIndex* fork{active.FindFork(&parent)};
        LogPrintf("Warning: outbound peer=%d serves headers on a branch off this node's chain at height %d, more than %d blocks below its tip at %d, which it does not take. If this node is on a chain the network has left (it was upgraded late, or cut off), add a trusted, up-to-date peer with addnode\n",
                  pfrom.GetId(), fork != nullptr ? fork->nHeight : -1, m_unbacked_fork_depth, active.Height());
    }
    if (SetDeepForkWarning(true)) uiInterface.NotifyAlertChanged();
}

bool PeerManagerImpl::MaybeSendGetHeaders(CNode& pfrom, const std::string& msg_type, const CBlockLocator& locator, Peer& peer)
{
    assert(msg_type == NetMsgType::GETHEADERS || msg_type == NetMsgType::GETHEADERS2);

    const CNetMsgMaker msgMaker(pfrom.GetCommonVersion());

    const auto current_time = GetTime<std::chrono::seconds>();
    // Only allow a new getheaders message to go out if we don't have a recent
    // one already in-flight
    if (peer.m_last_getheaders_timestamp.load() < current_time - HEADERS_RESPONSE_TIME) {
        m_connman.PushMessage(&pfrom, msgMaker.Make(msg_type, locator, uint256()));
        peer.m_last_getheaders_timestamp = current_time;
        return true;
    }
    return false;
}

/*
 * Given a new headers tip ending in pindexLast, potentially request blocks towards that tip.
 * We require that the given tip have at least as much work as our tip, and for
 * our current tip to be "close to synced" (see CanDirectFetch()).
 */
void PeerManagerImpl::HeadersDirectFetchBlocks(CNode& pfrom, const Peer& peer, const CBlockIndex* pindexLast)
{
    const CNetMsgMaker msgMaker(pfrom.GetCommonVersion());

    LOCK(cs_main);
    CNodeState *nodestate = State(pfrom.GetId());

    if (CanDirectFetch() && pindexLast->IsValid(BLOCK_VALID_TREE) && m_chainman.ActiveChain().Tip()->nChainWork <= pindexLast->nChainWork) {

        std::vector<const CBlockIndex*> vToFetch;
        const CBlockIndex *pindexWalk = pindexLast;
        // Calculate all the blocks we'd need to switch to pindexLast, up to a limit.
        while (pindexWalk && !m_chainman.ActiveChain().Contains(pindexWalk) && vToFetch.size() <= MAX_BLOCKS_IN_TRANSIT_PER_PEER) {
            if (pindexWalk->nStatus & BLOCK_CONFLICT_CHAINLOCK) {
                // It lost to a ChainLock, as in FindNextBlocksToDownload(): it and what is on top of it are of no use. What is
                // below it can be, the block that won may need it, too.
                vToFetch.clear();
            } else if (!(pindexWalk->nStatus & BLOCK_HAVE_DATA) &&
                    !IsBlockRequested(pindexWalk->GetBlockHash())) {
                // We don't have this block, and it's not yet in flight.
                vToFetch.push_back(pindexWalk);
            }
            pindexWalk = pindexWalk->pprev;
        }
        // If pindexWalk still isn't on our main chain, we're looking at a
        // very large reorg at a time we think we're close to caught up to
        // the main chain -- this shouldn't really happen.  Bail out on the
        // direct fetch and rely on parallel download instead.
        if (!m_chainman.ActiveChain().Contains(pindexWalk)) {
            LogPrint(BCLog::NET, "Large reorg, won't direct fetch to %s (%d)\n",
                    pindexLast->GetBlockHash().ToString(),
                    pindexLast->nHeight);
        } else {
            std::vector<CInv> vGetData;
            // Download as much as possible, from earliest to latest.
            for (const CBlockIndex *pindex : reverse_iterate(vToFetch)) {
                if (nodestate->vBlocksInFlight.size() >= MAX_BLOCKS_IN_TRANSIT_PER_PEER) {
                    // Can't download any more from this peer
                    break;
                }
                if (pindex->pprev != nullptr && BlockWaitsForParent(*pindex->pprev)) {
                    // Its parent is not in yet: the rest come one at a time (FindNextBlocksToDownload).
                    break;
                }
                vGetData.push_back(CInv(MSG_BLOCK, pindex->GetBlockHash()));
                BlockRequested(pfrom.GetId(), *pindex);
                LogPrint(BCLog::NET, "Requesting block %s from  peer=%d\n",
                        pindex->GetBlockHash().ToString(), pfrom.GetId());
            }
            if (vGetData.size() > 1) {
                LogPrint(BCLog::NET, "Downloading blocks toward %s (%d) via headers direct fetch\n",
                        pindexLast->GetBlockHash().ToString(), pindexLast->nHeight);
            }
            if (vGetData.size() > 0) {
                if (!m_ignore_incoming_txs &&
                        nodestate->m_provides_cmpctblocks &&
                        vGetData.size() == 1 &&
                        mapBlocksInFlight.size() == 1 &&
                        pindexLast->pprev->IsValid(BLOCK_VALID_CHAIN)) {
                    // In any case, we want to download using a compact block, not a regular one
                    vGetData[0] = CInv(MSG_CMPCT_BLOCK, vGetData[0].hash);
                }
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::GETDATA, vGetData));
            }
        }
    }
}

/**
 * Given receipt of headers from a peer ending in pindexLast, along with
 * whether that header was new and whether the headers message was full,
 * update the state we keep for the peer.
 */
void PeerManagerImpl::UpdatePeerStateForReceivedHeaders(CNode& pfrom,
        const CBlockIndex *pindexLast, bool received_new_header, bool may_have_more_headers)
{
    LOCK(cs_main);
    CNodeState *nodestate = State(pfrom.GetId());
    if (nodestate->nUnconnectingHeaders > 0) {
        LogPrint(BCLog::NET, "peer=%d: resetting nUnconnectingHeaders (%d -> 0)\n", pfrom.GetId(), nodestate->nUnconnectingHeaders);
    }
    nodestate->nUnconnectingHeaders = 0;

    assert(pindexLast);
    UpdateBlockAvailability(pfrom.GetId(), pindexLast->GetBlockHash());

    // From here, pindexBestKnownBlock should be guaranteed to be non-null,
    // because it is set in UpdateBlockAvailability. Some nullptr checks
    // are still present, however, as belt-and-suspenders.

    if (received_new_header && pindexLast->nChainWork > m_chainman.ActiveChain().Tip()->nChainWork) {
        nodestate->m_last_block_announcement = GetTime();
    }

    // If we're in IBD, we want outbound peers that will serve us a useful
    // chain. Disconnect peers that are on chains with insufficient work.
    if (m_chainman.ActiveChainstate().IsInitialBlockDownload() && !may_have_more_headers) {
        // If the peer has no more headers to give us, then we know we have
        // their tip.
        if (nodestate->pindexBestKnownBlock && nodestate->pindexBestKnownBlock->nChainWork < nMinimumChainWork) {
            // This peer has too little work on their headers chain to help
            // us sync -- disconnect if it is an outbound disconnection
            // candidate.
            // Note: We compare their tip to nMinimumChainWork (rather than
            // m_chainman.ActiveChain().Tip()) because we won't start block download
            // until we have a headers chain that has at least
            // nMinimumChainWork, even if a peer has a chain past our tip,
            // as an anti-DoS measure.
            if (pfrom.IsOutboundOrBlockRelayConn()) {
                LogPrintf("Disconnecting outbound peer %d -- headers chain has insufficient work\n", pfrom.GetId());
                pfrom.fDisconnect = true;
            }
        }
    }

    // If this is an outbound full-relay peer, check to see if we should protect
    // it from the bad/lagging chain logic.
    // Note that outbound block-relay peers are excluded from this protection, and
    // thus always subject to eviction under the bad/lagging chain logic.
    // See ChainSyncTimeoutState.
    if (!pfrom.fDisconnect && pfrom.IsFullOutboundConn() && nodestate->pindexBestKnownBlock != nullptr) {
        if (m_outbound_peers_with_protect_from_disconnect < MAX_OUTBOUND_PEERS_TO_PROTECT_FROM_DISCONNECT && nodestate->pindexBestKnownBlock->nChainWork >= m_chainman.ActiveChain().Tip()->nChainWork && !nodestate->m_chain_sync.m_protect) {
            LogPrint(BCLog::NET, "Protecting outbound peer=%d from eviction\n", pfrom.GetId());
            nodestate->m_chain_sync.m_protect = true;
            ++m_outbound_peers_with_protect_from_disconnect;
        }
    }
}

void PeerManagerImpl::ProcessHeadersMessage(CNode& pfrom, Peer& peer,
                                            const std::vector<CBlockHeader>& headers,
                                            bool via_compact_block, bool compressed)
{
    const CNetMsgMaker msgMaker(pfrom.GetCommonVersion());
    size_t nCount = headers.size();

    if (nCount == 0) {
        // Nothing interesting. Stop asking this peers for more headers.
        return;
    }

    const CBlockIndex *pindexLast = nullptr;

    // Do these headers connect to something in our block index?
    bool headers_connect_blockindex{WITH_LOCK(::cs_main, return m_chainman.m_blockman.LookupBlockIndex(headers[0].hashPrevBlock) != nullptr)};

    if (!headers_connect_blockindex) {
        if (nCount <= MAX_BLOCKS_TO_ANNOUNCE) {
            // If this looks like it could be a BIP 130 block announcement, use
            // special logic for handling headers that don't connect, as this
            // could be benign.
            HandleFewUnconnectingHeaders(pfrom, peer, headers);
        } else {
            Misbehaving(pfrom.GetId(), 10, "invalid header received");
        }
        return;
    }

    // At this point, the headers connect to something in our block index.
    if (!CheckHeadersAreContinuous(headers)) {
        Misbehaving(pfrom.GetId(), 20, "non-continuous headers sequence");
        return;
    }

    // Headers without their blocks (see UNBACKED_HEADER_AHEAD): taken only so far above the active tip, the rest
    // asked for again once the limit has moved (m_headers_cut_at); not taken at all if they branch off the active
    // chain too deep (MAX_UNBACKED_FORK_DEPTH, except from a peer added by hand or with noban) or open a new branch
    // past the peer's count (MAX_UNBACKED_FORKS_PER_PEER);
    // and a header opening a new branch counts against the peer, whatever becomes of the rest of the message.
    std::vector<CBlockHeader> taken{headers};
    uint256 opened; // the header new to the index that opens a new branch, if any
    bool cut{false};
    bool received_new_header{false};
    {
        LOCK(cs_main);
        const CBlockIndex* prev{m_chainman.m_blockman.LookupBlockIndex(headers[0].hashPrevBlock)};
        assert(prev); // checked above, and the block index never drops an entry
        // Below the minimum chain work no block is downloaded until a header chain reaches it, so there the height
        // limit would hold the node back for as long as the clock takes to move it (its tip could not): headers on
        // a parent below it are taken whatever their height. The depth limit and the branch count still apply.
        size_t below_min_work{0};
        for (arith_uint256 work{prev->nChainWork}; below_min_work < taken.size() && work < nMinimumChainWork; ++below_min_work) {
            work += GetBlockProof(CBlockIndex{taken[below_min_work]});
        }
        const int max_height{MaxUnbackedHeaderHeight()};
        const size_t room{std::max(static_cast<size_t>(std::max(0, max_height - prev->nHeight)), below_min_work)};
        if (taken.size() > room) {
            LogPrint(BCLog::NET, "peer=%d: %u headers without blocks above height %d (the tip is %d), dropped\n",
                     pfrom.GetId(), taken.size() - room, max_height, m_chainman.ActiveChain().Height());
            taken.resize(room);
            cut = true;
        }
        // The first header new to the index, and the block it builds on (the headers are one chain, so the
        // ones after it are new too, each on the one before).
        const CBlockIndex* parent{prev};
        size_t first_new{taken.size()};
        for (size_t i = 0; i < taken.size(); ++i) {
            const CBlockIndex* known{m_chainman.m_blockman.LookupBlockIndex(taken[i].GetHash())};
            if (known == nullptr) {
                first_new = i;
                break;
            }
            parent = known;
        }
        if (first_new < taken.size()) {
            bool too_deep, opens_branch;
            ClassifyUnbackedHeader(*parent, too_deep, opens_branch);
            bool refused{false}; // the new headers are not taken: nothing to ask on for
            if (too_deep && !TrustedWithDeepFork(pfrom)) {
                LogPrint(BCLog::NET, "peer=%d: headers without blocks branching off at height %d, more than %d below the tip, dropped\n",
                         pfrom.GetId(), parent->nHeight, m_unbacked_fork_depth);
                MaybeWarnDeepFork(pfrom, *parent, Span<const CBlockHeader>{headers}.subspan(first_new), nCount, GetHeadersLimit(pfrom, compressed));
                refused = true;
            } else if (opens_branch && !UnbackedForkRoom(pfrom)) {
                LogPrint(BCLog::NET, "peer=%d: headers without blocks opening a new branch at height %d, past %u such branches within %d s, dropped\n",
                         pfrom.GetId(), parent->nHeight + 1, MAX_UNBACKED_FORKS_PER_PEER, count_seconds(UNBACKED_FORK_WINDOW));
                refused = true;
            }
            if (refused) {
                taken.resize(first_new);
                cut = false;
            } else {
                if (opens_branch) opened = taken[first_new].GetHash();
                received_new_header = true;
            }
        }
        if (cut && taken.empty()) {
            // All of it above the limit (another peer may have given us the headers up to it): asked on from the
            // block they build on, which this peer has, so its blocks can be fetched from it meanwhile.
            if (CNodeState* nodestate{State(pfrom.GetId())}) nodestate->m_headers_cut_at = prev;
            UpdateBlockAvailability(pfrom.GetId(), prev->GetBlockHash());
        }
        if (taken.size() < headers.size()) {
            // Some dropped (cut at the height limit, or refused): the peer's next announcements may build on them.
            NoteUnbackedDrop(pfrom.GetId());
        }
        if (taken.empty()) {
            // Nothing taken, but the headers connect: the count of non-connecting headers starts again, as for any
            // reply that connects (UpdatePeerStateForReceivedHeaders, which is not reached from here).
            if (CNodeState* nodestate{State(pfrom.GetId())}) nodestate->nUnconnectingHeaders = 0;
            return;
        }
    }

    BlockValidationState state;
    const bool processed{m_chainman.ProcessNewBlockHeaders(taken, state, m_chainparams, &pindexLast)};
    // Noted first: an invalid header after the new branch must not undo its count.
    if (!opened.IsNull()) WITH_LOCK(cs_main, NoteUnbackedFork(pfrom, opened));
    if (!processed && state.GetResult() == BlockValidationResult::BLOCK_CHAINLOCK) {
        // Refused for a ChainLock, without an entry: a peer that has not seen the lock yet may announce more on
        // top of it, which cannot connect here, as after any header dropped above.
        WITH_LOCK(cs_main, NoteUnbackedDrop(pfrom.GetId()));
    }
    if (!processed && state.IsInvalid()) {
        MaybePunishNodeForBlock(pfrom.GetId(), state, via_compact_block, "invalid header received");
        return;
    }
    if (cut) {
        // Asked on from the last header taken once the limit has moved past it, also when all of them were known
        // already (another peer gave them first), not from this peer's best known block (another branch, maybe).
        LOCK(cs_main);
        const CBlockIndex* last{m_chainman.m_blockman.LookupBlockIndex(taken.back().GetHash())};
        CNodeState* nodestate{State(pfrom.GetId())};
        if (nodestate != nullptr && last != nullptr) nodestate->m_headers_cut_at = last;
    }
    if (pindexLast == nullptr) return; // only known headers, nothing new to update the peer with

    // Consider fetching more headers.
    const bool uses_compressed = UsesCompressedHeaders(peer);
    const std::string msg_type = uses_compressed ? NetMsgType::GETHEADERS2 : NetMsgType::GETHEADERS;
    // Cut short here, the peer may have more headers: also for the peer state below, so that it is not taken
    // for a peer whose chain has too little work.
    const bool may_have_more{cut || nCount == GetHeadersLimit(pfrom, uses_compressed)};
    if (may_have_more) {
        // Headers message had its maximum size (or was cut short); the peer may have more headers.
        if (MaybeSendGetHeaders(pfrom, msg_type, GetLocator(pindexLast), peer)) {
            LogPrint(BCLog::NET, "more %s (%d) to end to peer=%d (startheight:%d)\n",
                    msg_type, pindexLast->nHeight, pfrom.GetId(), peer.m_starting_height);
        }
    }

    UpdatePeerStateForReceivedHeaders(pfrom, pindexLast, received_new_header, may_have_more);

    // Consider immediately downloading blocks.
    HeadersDirectFetchBlocks(pfrom, peer, pindexLast);

    return;
}

/**
 * Reconsider orphan transactions after a parent has been accepted to the mempool.
 *
 * @param[in,out]  orphan_work_set  The set of orphan transactions to reconsider. Generally only one
 *                                  orphan will be reconsidered on each call of this function. This set
 *                                  may be added to if accepting an orphan causes its children to be
 *                                  reconsidered.
 */
void PeerManagerImpl::ProcessOrphanTx(std::set<uint256>& orphan_work_set)
{
    AssertLockHeld(cs_main);
    AssertLockHeld(g_cs_orphans);

    while (!orphan_work_set.empty()) {
        const uint256 orphanHash = *orphan_work_set.begin();
        orphan_work_set.erase(orphan_work_set.begin());

        const auto [porphanTx, from_peer] = m_orphanage.GetTx(orphanHash);
        if (porphanTx == nullptr) continue;

        const MempoolAcceptResult result = m_chainman.ProcessTransaction(porphanTx);
        const TxValidationState& state = result.m_state;

        if (result.m_result_type == MempoolAcceptResult::ResultType::VALID) {
            LogPrint(BCLog::MEMPOOL, "   accepted orphan tx %s\n", orphanHash.ToString());
            _RelayTransaction(porphanTx->GetHash());
            m_orphanage.AddChildrenToWorkSet(*porphanTx, orphan_work_set);
            m_orphanage.EraseTx(orphanHash);
            break;
        } else if (state.GetResult() != TxValidationResult::TX_MISSING_INPUTS) {
            if (state.IsInvalid()) {
                LogPrint(BCLog::MEMPOOL, "   invalid orphan tx %s from peer=%d. %s\n",
                    orphanHash.ToString(),
                    from_peer,
                    state.ToString());
                // Maybe punish peer that gave us an invalid orphan tx
                MaybePunishNodeForTx(from_peer, state);
            }
            // Has inputs but not accepted to mempool
            // Probably non-standard or insufficient fee
            LogPrint(BCLog::MEMPOOL, "   removed orphan tx %s\n", orphanHash.ToString());
            m_recent_rejects.insert(orphanHash);
            m_orphanage.EraseTx(orphanHash);
            break;
        }
    }
}

bool PeerManagerImpl::PrepareBlockFilterRequest(CNode& node, Peer& peer,
                                                BlockFilterType filter_type, uint32_t start_height,
                                                const uint256& stop_hash, uint32_t max_height_diff,
                                                const CBlockIndex*& stop_index,
                                                BlockFilterIndex*& filter_index)
{
    const bool supported_filter_type =
        (filter_type == BlockFilterType::BASIC_FILTER &&
         (peer.m_our_services & NODE_COMPACT_FILTERS));
    if (!supported_filter_type) {
        LogPrint(BCLog::NET, "peer %d requested unsupported block filter type: %d\n",
                 node.GetId(), static_cast<uint8_t>(filter_type));
        node.fDisconnect = true;
        return false;
    }

    {
        LOCK(cs_main);
        stop_index = m_chainman.m_blockman.LookupBlockIndex(stop_hash);

        // Check that the stop block exists and the peer would be allowed to fetch it.
        if (!stop_index || !BlockRequestAllowed(stop_index)) {
            LogPrint(BCLog::NET, "peer %d requested invalid block hash: %s\n",
                     node.GetId(), stop_hash.ToString());
            node.fDisconnect = true;
            return false;
        }
    }

    uint32_t stop_height = stop_index->nHeight;
    if (start_height > stop_height) {
        LogPrint(BCLog::NET, "peer %d sent invalid getcfilters/getcfheaders with " /* Continued */
                 "start height %d and stop height %d\n",
                 node.GetId(), start_height, stop_height);
        node.fDisconnect = true;
        return false;
    }
    if (stop_height - start_height >= max_height_diff) {
        LogPrint(BCLog::NET, "peer %d requested too many cfilters/cfheaders: %d / %d\n",
                 node.GetId(), stop_height - start_height + 1, max_height_diff);
        node.fDisconnect = true;
        return false;
    }

    filter_index = GetBlockFilterIndex(filter_type);
    if (!filter_index) {
        LogPrint(BCLog::NET, "Filter index for supported type %s not found\n", BlockFilterTypeName(filter_type));
        return false;
    }

    return true;
}

void PeerManagerImpl::ProcessGetCFilters(CNode& node,Peer& peer, CDataStream& vRecv)
{
    uint8_t filter_type_ser;
    uint32_t start_height;
    uint256 stop_hash;

    vRecv >> filter_type_ser >> start_height >> stop_hash;

    const BlockFilterType filter_type = static_cast<BlockFilterType>(filter_type_ser);

    const CBlockIndex* stop_index;
    BlockFilterIndex* filter_index;
    if (!PrepareBlockFilterRequest(node, peer, filter_type, start_height, stop_hash,
                                   MAX_GETCFILTERS_SIZE, stop_index, filter_index)) {
        return;
    }

    std::vector<BlockFilter> filters;
    if (!filter_index->LookupFilterRange(start_height, stop_index, filters)) {
        LogPrint(BCLog::NET, "Failed to find block filter in index: filter_type=%s, start_height=%d, stop_hash=%s\n",
                     BlockFilterTypeName(filter_type), start_height, stop_hash.ToString());
        return;
    }

    for (const auto& filter : filters) {
        CSerializedNetMsg msg = CNetMsgMaker(node.GetCommonVersion())
            .Make(NetMsgType::CFILTER, filter);
        m_connman.PushMessage(&node, std::move(msg));
    }
}

void PeerManagerImpl::ProcessGetCFHeaders(CNode& node, Peer& peer, CDataStream& vRecv)
{
    uint8_t filter_type_ser;
    uint32_t start_height;
    uint256 stop_hash;

    vRecv >> filter_type_ser >> start_height >> stop_hash;

    const BlockFilterType filter_type = static_cast<BlockFilterType>(filter_type_ser);

    const CBlockIndex* stop_index;
    BlockFilterIndex* filter_index;
    if (!PrepareBlockFilterRequest(node, peer, filter_type, start_height, stop_hash,
                                   MAX_GETCFHEADERS_SIZE, stop_index, filter_index)) {
        return;
    }

    uint256 prev_header;
    if (start_height > 0) {
        const CBlockIndex* const prev_block =
            stop_index->GetAncestor(static_cast<int>(start_height - 1));
        if (!filter_index->LookupFilterHeader(prev_block, prev_header)) {
            LogPrint(BCLog::NET, "Failed to find block filter header in index: filter_type=%s, block_hash=%s\n",
                         BlockFilterTypeName(filter_type), prev_block->GetBlockHash().ToString());
            return;
        }
    }

    std::vector<uint256> filter_hashes;
    if (!filter_index->LookupFilterHashRange(start_height, stop_index, filter_hashes)) {
        LogPrint(BCLog::NET, "Failed to find block filter hashes in index: filter_type=%s, start_height=%d, stop_hash=%s\n",
                     BlockFilterTypeName(filter_type), start_height, stop_hash.ToString());
        return;
    }

    CSerializedNetMsg msg = CNetMsgMaker(node.GetCommonVersion())
        .Make(NetMsgType::CFHEADERS,
              filter_type_ser,
              stop_index->GetBlockHash(),
              prev_header,
              filter_hashes);
    m_connman.PushMessage(&node, std::move(msg));
}

void PeerManagerImpl::ProcessGetCFCheckPt(CNode& node, Peer& peer, CDataStream& vRecv)
{
    uint8_t filter_type_ser;
    uint256 stop_hash;

    vRecv >> filter_type_ser >> stop_hash;

    const BlockFilterType filter_type = static_cast<BlockFilterType>(filter_type_ser);

    const CBlockIndex* stop_index;
    BlockFilterIndex* filter_index;
    if (!PrepareBlockFilterRequest(node, peer, filter_type, /*start_height=*/0, stop_hash,
                                   /*max_height_diff=*/std::numeric_limits<uint32_t>::max(),
                                   stop_index, filter_index)) {
        return;
    }

    std::vector<uint256> headers(stop_index->nHeight / CFCHECKPT_INTERVAL);

    // Populate headers.
    const CBlockIndex* block_index = stop_index;
    for (int i = headers.size() - 1; i >= 0; i--) {
        int height = (i + 1) * CFCHECKPT_INTERVAL;
        block_index = block_index->GetAncestor(height);

        if (!filter_index->LookupFilterHeader(block_index, headers[i])) {
            LogPrint(BCLog::NET, "Failed to find block filter header in index: filter_type=%s, block_hash=%s\n",
                         BlockFilterTypeName(filter_type), block_index->GetBlockHash().ToString());
            return;
        }
    }

    CSerializedNetMsg msg = CNetMsgMaker(node.GetCommonVersion())
        .Make(NetMsgType::CFCHECKPT,
              filter_type_ser,
              stop_index->GetBlockHash(),
              headers);
    m_connman.PushMessage(&node, std::move(msg));
}

// Misbehavior penalty to apply to the relaying peer; NONE means no penalty.
enum class DSTXValidationScore : int {
    NONE = 0,
    UNKNOWN_MASTERNODE = 1,
    INVALID = 10,
};

// do_return signals the caller to stop further processing of the DSTX.
struct DSTXValidationResult {
    DSTXValidationScore score;
    bool do_return;
};

static DSTXValidationResult ValidateDSTX(CDeterministicMNManager& dmnman, CDSTXManager& dstxman, ChainstateManager& chainman,
                                         CMasternodeMetaMan& mn_metaman, CTxMemPool& mempool, CCoinJoinBroadcastTx& dstx, uint256 hashTx)
{
    assert(mn_metaman.IsValid());

    if (!dstx.IsValidStructure()) {
        LogPrint(BCLog::COINJOIN, "DSTX -- Invalid DSTX structure: %s\n", hashTx.ToString());
        return {DSTXValidationScore::INVALID, true};
    }
    if (dstxman.GetDSTX(hashTx)) {
        LogPrint(BCLog::COINJOIN, "DSTX -- Already have %s, skipping...\n", hashTx.ToString());
        return {DSTXValidationScore::NONE, true}; // not an error
    }

    const CBlockIndex* pindex{nullptr};
    CDeterministicMNCPtr dmn{nullptr};
    {
        LOCK(cs_main);
        pindex = chainman.ActiveChain().Tip();
    }
    // It could be that a MN is no longer in the list but its DSTX is not yet mined.
    // Try to find a MN up to 24 blocks deep to make sure such dstx-es are relayed and processed correctly.
    if (dstx.masternodeOutpoint.IsNull()) {
        for (int i = 0; i < 24 && pindex; ++i) {
            dmn = dmnman.GetListForBlock(pindex).GetMN(dstx.m_protxHash);
            if (dmn) {
                dstx.masternodeOutpoint = dmn->collateralOutpoint;
                break;
            }
            pindex = pindex->pprev;
        }
    } else {
        for (int i = 0; i < 24 && pindex; ++i) {
            dmn = dmnman.GetListForBlock(pindex).GetMNByCollateral(dstx.masternodeOutpoint);
            if (dmn) {
                dstx.m_protxHash = dmn->proTxHash;
                break;
            }
            pindex = pindex->pprev;
        }
    }

    if (!dmn) {
        LogPrint(BCLog::COINJOIN, "DSTX -- Can't find masternode %s to verify %s\n", dstx.masternodeOutpoint.ToStringShort(), hashTx.ToString());
        // We can't verify the signature here, so apply only a small penalty.
        // The MN may have been removed very recently, but a peer flooding us with
        // unverifiable DSTX-es should still eventually be discouraged.
        return {DSTXValidationScore::UNKNOWN_MASTERNODE, true};
    }

    if (!mn_metaman.GetMetaInfo(dmn->proTxHash)->IsValidForMixingTxes()) {
        LogPrint(BCLog::COINJOIN, "DSTX -- Masternode %s is sending too many transactions %s\n", dstx.masternodeOutpoint.ToStringShort(), hashTx.ToString());
        return {DSTXValidationScore::NONE, true};
        // TODO: Not an error? Could it be that someone is relaying old DSTXes
        // we have no idea about (e.g we were offline)? How to handle them?
    }

    if (!dstx.CheckSignature(dmn->pdmnState->pubKeyOperator.Get())) {
        LogPrint(BCLog::COINJOIN, "DSTX -- CheckSignature() failed for %s\n", hashTx.ToString());
        return {DSTXValidationScore::INVALID, true};
    }

    LogPrint(BCLog::COINJOIN, "DSTX -- Got Masternode transaction %s\n", hashTx.ToString());
    mempool.PrioritiseTransaction(hashTx, 0.1*COIN);
    mn_metaman.DisallowMixing(dmn->proTxHash);

    return {DSTXValidationScore::NONE, false};
}

void PeerManagerImpl::ProcessBlock(CNode& node, const std::shared_ptr<const CBlock>& block, bool force_processing)
{
    {
        LOCK(cs_main);
        // Above the last proof-of-work block, outside initial block download, a block from a peer is processed only
        // once the chain it builds on is complete here. Nothing checked before ConnectBlock shows that real stake is
        // behind a proof-of-stake block, and one whose parent never comes is never connected: stored, it would stay
        // on disk for good, as many as a peer holding the parent back cares to send. The download asks for such a
        // block only once its parent is in (BlockWaitsForParent); one that comes anyway (not asked for, or out of
        // order) is dropped, its header kept, and asked for again in turn. Blocks from anywhere but a peer
        // (submitblock, -loadblock, -reindex, the minter) do not come here, and a block asked for with
        // getblockfrompeer is processed as before until the peer asked has answered: a copy another peer sends
        // first may fail its checks (a block's signature is not in its hash), and must not use the request up.
        const auto fetched{m_blocks_fetched_on_request.find(block->GetHash())};
        const bool fetched_on_request{fetched != m_blocks_fetched_on_request.end()};
        if (fetched_on_request && fetched->second == node.GetId()) m_blocks_fetched_on_request.erase(fetched);
        const CBlockIndex* parent{m_chainman.m_blockman.LookupBlockIndex(block->hashPrevBlock)};
        if (!fetched_on_request && parent != nullptr && BlockWaitsForParent(*parent)) {
            LogPrint(BCLog::NET, "peer=%d: block %s at height %d is not processed: the chain it builds on is not complete here\n",
                     node.GetId(), block->GetHash().ToString(), parent->nHeight + 1);
            mapBlockSource.erase(block->GetHash());
            return;
        }
    }
    bool new_block{false};
    m_chainman.ProcessNewBlock(m_chainparams, block, force_processing, &new_block);
    if (new_block) {
        node.m_last_block_time = GetTime<std::chrono::seconds>();
        // The accepted block may have arrived from a different peer than we requested.
        LOCK(cs_main);
        RemoveBlockRequest(block->GetHash(), std::nullopt);
        m_blocks_fetched_on_request.erase(block->GetHash());
    } else {
        LOCK(cs_main);
        mapBlockSource.erase(block->GetHash());
    }
}

void PeerManagerImpl::ProcessPeerMsgRet(const PeerMsgRet& ret, CNode& pfrom, const std::string& msg_type)
{
    if (ret) return;
    // When the handler gives no reason, the type of the message stands for it
    const std::string& reason{ret.error().message};
    Misbehaving(pfrom.GetId(), ret.error().score, reason.empty() ? msg_type + " message" : reason);
}

void PeerManagerImpl::DeferMNAuthUntilSynced(const CNode& pfrom, Peer& peer, const CDataStream& vRecv)
{
    // An MNAUTH is exactly a proRegTxHash and a BLS signature. Anything else is
    // not held: before sync it is ignored exactly as it always was, and a
    // well-formed copy costs this connection 128 bytes at most.
    static constexpr size_t MNAUTH_SIZE{sizeof(uint256) + CBLSSignature::SerSize};
    if (vRecv.size() != MNAUTH_SIZE) return;

    // The right size is not the right shape: a signature that is not a canonical
    // encoding under either BLS scheme throws while it is read. A live MNAUTH is
    // read inside ProcessMessages' try/catch; the held one is replayed from
    // SendMessages, which has none. Read a copy now, and hold only what reads --
    // the unreadable is ignored before sync, exactly as it always was. The reader
    // tries both schemes, so a scheme switch between now and the replay cannot
    // turn a readable message into a throwing one.
    try {
        CDataStream probe(vRecv);
        CMNAuth parsed;
        probe >> parsed;
    } catch (const std::exception& e) {
        LogPrint(BCLog::NET_NETCONN, "CMNAuth -- MNAUTH received before blockchain sync is unreadable (%s), not held, peer=%d\n", e.what(), pfrom.GetId());
        return;
    }

    LOCK(peer.m_deferred_mnauth_mutex);
    // The sender sends one per connection; keep the first, as a later one from
    // the same connection has no claim to replace it.
    if (peer.m_deferred_mnauth) return;
    peer.m_deferred_mnauth.emplace(UCharCast(vRecv.data()), UCharCast(vRecv.data()) + vRecv.size());
    LogPrint(BCLog::NET_NETCONN, "CMNAuth -- MNAUTH received before blockchain sync, held until it finishes, peer=%d\n", pfrom.GetId());
}

void PeerManagerImpl::MaybeProcessDeferredMNAuth(CNode& node, Peer& peer)
{
    if (!m_mn_sync.IsBlockchainSynced() || node.fDisconnect || !node.fSuccessfullyConnected) return;

    std::optional<std::vector<uint8_t>> held;
    {
        LOCK(peer.m_deferred_mnauth_mutex);
        if (!peer.m_deferred_mnauth) return;
        held.swap(peer.m_deferred_mnauth);
    }
    LogPrint(BCLog::NET_NETCONN, "CMNAuth -- processing the MNAUTH held until blockchain sync, peer=%d\n", node.GetId());
    // The same handler, the same list and the same misbehaviour accounting as a
    // live MNAUTH: holding it bought time, not trust.
    CDataStream vRecv(Span<const uint8_t>{*held}, SER_NETWORK, node.GetCommonVersion());
    // SendMessages runs outside the dispatcher's try/catch, and an exception
    // leaving here would end the message handler thread. The read was proved at
    // hold time; this is the same guard the live path has, kept anyway.
    try {
        ProcessPeerMsgRet(CMNAuth::ProcessMessage(node, peer.m_their_services, m_connman, m_mn_metaman, m_mn_activeman,
                                                  m_mn_sync, m_dmnman->GetListAtChainTip(), NetMsgType::MNAUTH, vRecv),
                          node, NetMsgType::MNAUTH);
    } catch (const std::exception& e) {
        LogPrint(BCLog::NET, "%s(mnauth, held): Exception '%s' (%s) caught, peer=%d\n", __func__, e.what(), typeid(e).name(), node.GetId());
    } catch (...) {
        LogPrint(BCLog::NET, "%s(mnauth, held): Unknown exception caught, peer=%d\n", __func__, node.GetId());
    }
}

void PeerManagerImpl::ProcessCompactBlockTxns(CNode& pfrom, Peer& peer, const BlockTransactions& block_transactions)
{
    std::shared_ptr<CBlock> pblock = std::make_shared<CBlock>();
    bool fBlockRead{false};
    const CNetMsgMaker msgMaker(pfrom.GetCommonVersion());
    {
        LOCK(cs_main);

        auto range_flight = mapBlocksInFlight.equal_range(block_transactions.blockhash);
        size_t already_in_flight = std::distance(range_flight.first, range_flight.second);
        bool requested_block_from_this_peer{false};

        // Multimap ensures ordering of outstanding requests. It's either empty or first in line.
        bool first_in_flight = already_in_flight == 0 || (range_flight.first->second.first == pfrom.GetId());

        while (range_flight.first != range_flight.second) {
            auto [node_id, block_it] = range_flight.first->second;
            if (node_id == pfrom.GetId() && block_it->partialBlock) {
                requested_block_from_this_peer = true;
                break;
            }
            range_flight.first++;
        }

        if (!requested_block_from_this_peer) {
            LogPrint(BCLog::NET, "Peer %d sent us block transactions for block we weren't expecting\n", pfrom.GetId());
            return;
        }

        PartiallyDownloadedBlock& partialBlock = *range_flight.first->second.second->partialBlock;

        if (partialBlock.header.IsNull()) {
            // It is possible for the header to be empty if a previous call to FillBlock wiped the header, but left
            // the PartiallyDownloadedBlock pointer around (i.e. did not call RemoveBlockRequest). Don't attempt to
            // reconstruct again.
            RemoveBlockRequest(block_transactions.blockhash, pfrom.GetId());
            Misbehaving(pfrom.GetId(), 100, "previous compact block reconstruction attempt failed");
            LogPrint(BCLog::NET, "Peer %d sent compact block transactions multiple times\n", pfrom.GetId());
            return;
        }

        ReadStatus status = partialBlock.FillBlock(*pblock, block_transactions.txn);
        if (status == READ_STATUS_INVALID) {
            RemoveBlockRequest(block_transactions.blockhash, pfrom.GetId()); // Reset in-flight state in case Misbehaving does not result in a disconnect
            Misbehaving(pfrom.GetId(), 100, "invalid compact block/non-matching block transactions");
            return;
        } else if (status == READ_STATUS_FAILED) {
            if (first_in_flight) {
                // Might have collided, fall back to getdata now :(
                // We keep the failed partialBlock to disallow processing another compact block announcement from the same
                // peer for the same block. We let the full block download below continue under the same m_downloading_since
                // timer.
                std::vector<CInv> invs;
                invs.push_back(CInv(MSG_BLOCK, block_transactions.blockhash));
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::GETDATA, invs));
            } else {
                RemoveBlockRequest(block_transactions.blockhash, pfrom.GetId());
                LogPrint(BCLog::NET, "Peer %d sent us a compact block but it failed to reconstruct, waiting on first download to complete\n", pfrom.GetId());
                return;
            }
        } else {
            // Block is okay for further processing
            RemoveBlockRequest(block_transactions.blockhash, pfrom.GetId()); // it is now an empty pointer
            fBlockRead = true;
            // mapBlockSource is used for potentially punishing peers and
            // updating which peers send us compact blocks, so the race
            // between here and cs_main in ProcessNewBlock is fine.
            // BIP 152 permits peers to relay compact blocks after validating
            // the header only; we should not punish peers if the block turns
            // out to be invalid.
            mapBlockSource.emplace(block_transactions.blockhash, std::make_pair(pfrom.GetId(), false));
        }
    } // Don't hold cs_main when we call into ProcessNewBlock
    if (fBlockRead) {
        // Since we requested this block (it was in mapBlocksInFlight), force it to be processed,
        // even if it would not be a candidate for new tip (missing previous block, chain not long enough, etc)
        // This bypasses some anti-DoS logic in AcceptBlock (eg to prevent
        // disk-space attacks), but this should be safe due to the
        // protections in the compact block handler -- see related comment
        // in compact block optimistic reconstruction handling.
        ProcessBlock(pfrom, pblock, /*force_processing=*/true);
    }
    return;
}

void PeerManagerImpl::PostProcessMessage(MessageProcessingResult&& result, NodeId node)
{
    if (result.m_error) {
        Misbehaving(node, result.m_error->score, result.m_error->message);
    }
    if (result.m_to_erase) {
        WITH_LOCK(cs_main, EraseObjectRequest(node, result.m_to_erase.value()));
    }
    for (const auto& tx : result.m_transactions) {
        WITH_LOCK(cs_main, _RelayTransaction(tx));
    }
    if (result.m_inventory) {
        RelayInv(result.m_inventory.value());
    }
}

void PeerManagerImpl::ProcessMessage(
    CNode& pfrom,
    const std::string& msg_type,
    CDataStream& vRecv,
    const std::chrono::microseconds time_received,
    const std::atomic<bool>& interruptMsgProc)
{
    AssertLockHeld(g_msgproc_mutex);

    LogPrint(BCLog::NET, "received: %s (%u bytes) peer=%d\n", SanitizeString(msg_type), vRecv.size(), pfrom.GetId());
    ::g_stats_client->inc("message.received." + SanitizeString(msg_type), 1.0f);

    const bool is_masternode = m_mn_activeman != nullptr;

    PeerRef peer = GetPeerRef(pfrom.GetId());
    if (peer == nullptr) return;

    if (msg_type == NetMsgType::VERSION) {
        if (pfrom.nVersion != 0) {
            LogPrint(BCLog::NET, "redundant version message from peer=%d\n", pfrom.GetId());
            return;
        }

        int64_t nTime;
        CService addrMe;
        uint64_t nNonce = 1;
        ServiceFlags nServices;
        int nVersion;
        std::string cleanSubVer;
        int starting_height = -1;
        bool fRelay = true;

        vRecv >> nVersion >> Using<CustomUintFormatter<8>>(nServices) >> nTime;
        if (nTime < 0) {
            nTime = 0;
        }
        vRecv.ignore(8); // Ignore the addrMe service bits sent by the peer
        vRecv >> addrMe;
        if (!pfrom.IsInboundConn())
        {
            m_addrman.SetServices(pfrom.addr, nServices);
        }
        if (pfrom.ExpectServicesFromConn() && !HasAllDesirableServiceFlags(nServices))
        {
            LogPrint(BCLog::NET, "peer=%d does not offer the expected services (%08x offered, %08x expected); disconnecting\n", pfrom.GetId(), nServices, GetDesirableServiceFlags(nServices));
            pfrom.fDisconnect = true;
            return;
        }

        int required_protocol_version;
        {
            LOCK(cs_main);
            required_protocol_version = GetRequiredPeerProtocolVersion(m_chainman.ActiveHeight(), m_chainparams.GetConsensus());
        }
        if (nVersion < required_protocol_version) {
            // disconnect from peers older than this proto version
            LogPrint(BCLog::NET, "peer=%d using obsolete version %i (required %i); disconnecting\n",
                     pfrom.GetId(), nVersion, required_protocol_version);
            pfrom.fDisconnect = true;
            return;
        }

        if (!vRecv.empty()) {
            // The version message includes information about the sending node which we don't use:
            //   - 8 bytes (service bits)
            //   - 16 bytes (ipv6 address)
            //   - 2 bytes (port)
            vRecv.ignore(26);
            vRecv >> nNonce;
        }
        if (!vRecv.empty()) {
            std::string strSubVer;
            vRecv >> LIMITED_STRING(strSubVer, MAX_SUBVERSION_LENGTH);
            cleanSubVer = SanitizeString(strSubVer);
        }
        if (!vRecv.empty()) {
            vRecv >> starting_height;
        }
        if (!vRecv.empty())
            vRecv >> fRelay;
        if (!vRecv.empty()) {
            uint256 receivedMNAuthChallenge;
            vRecv >> receivedMNAuthChallenge;
            pfrom.SetReceivedMNAuthChallenge(receivedMNAuthChallenge);
        }
        if (!vRecv.empty()) {
            bool fOtherMasternode = false;
            vRecv >> fOtherMasternode;
            if (pfrom.IsInboundConn()) {
                pfrom.m_masternode_connection = fOtherMasternode;
                if (fOtherMasternode) {
                    LogPrint(BCLog::NET_NETCONN, "peer=%d is an inbound masternode connection, not relaying anything to it\n", pfrom.GetId());
                    if (!is_masternode) {
                        LogPrint(BCLog::NET_NETCONN, "but we're not a masternode, disconnecting\n");
                        pfrom.fDisconnect = true;
                        return;
                    }
                }
            }
        }
        // Disconnect if we connected to ourself
        if (pfrom.IsInboundConn() && !m_connman.CheckIncomingNonce(nNonce))
        {
            LogPrintf("connected to self at %s, disconnecting\n", pfrom.addr.ToStringAddrPort());
            pfrom.fDisconnect = true;
            return;
        }

        if (pfrom.IsInboundConn() && addrMe.IsRoutable())
        {
            SeenLocal(addrMe);
        }

        // Be shy and don't send version until we hear
        if (pfrom.IsInboundConn()) {
            PushNodeVersion(pfrom, *peer);
        }

        if (Params().NetworkIDString() == CBaseChainParams::DEVNET) {
            if (cleanSubVer.find(strprintf("devnet.%s", gArgs.GetDevNetName())) == std::string::npos) {
                LogPrintf("connected to wrong devnet. Reported version is %s, expected devnet name is %s\n", cleanSubVer, gArgs.GetDevNetName());
                if (!pfrom.IsInboundConn())
                    Misbehaving(pfrom.GetId(), 100, "missing expected devnet marker"); // don't try to connect again
                else
                    Misbehaving(pfrom.GetId(), 1, "missing expected devnet marker"); // whover connected, might just have made a mistake, don't ban him immediately
                pfrom.fDisconnect = true;
                return;
            }
        }

        // Change version
        const int greatest_common_version = std::min(nVersion, PROTOCOL_VERSION);
        pfrom.SetCommonVersion(greatest_common_version);
        pfrom.nVersion = nVersion;

        const CNetMsgMaker msg_maker(greatest_common_version);
        // Signal ADDRv2 support (BIP155).
        if (greatest_common_version >= ADDRV2_PROTO_VERSION) {
            // BIP155 defines addrv2 and sendaddrv2 for all protocol versions, but some
            // implementations reject messages they don't know. As a courtesy, don't send
            // it to nodes with a version before ADDRV2_PROTO_VERSION.
            m_connman.PushMessage(&pfrom, msg_maker.Make(NetMsgType::SENDADDRV2));
        }

        pfrom.m_has_all_wanted_services = HasAllDesirableServiceFlags(nServices);
        peer->m_their_services = nServices;
        pfrom.SetAddrLocal(addrMe);
        {
            LOCK(pfrom.m_subver_mutex);
            pfrom.cleanSubVer = cleanSubVer;
        }
        peer->m_starting_height = starting_height;

        // We only initialize the m_tx_relay data structure if:
        // - this isn't an outbound block-relay-only connection; and
        // - this isn't an outbound feeler connection, and
        // - fRelay=true or we're offering NODE_BLOOM to this peer
        //   (NODE_BLOOM means that the peer may turn on tx relay later)
        if (!pfrom.IsBlockOnlyConn() &&
            !pfrom.IsFeelerConn() &&
            (fRelay || (peer->m_our_services & NODE_BLOOM))) {
            auto* const tx_relay = peer->SetTxRelay();
            {
                LOCK(tx_relay->m_bloom_filter_mutex);
                tx_relay->m_relay_txs = fRelay; // set to true after we get the first filter* message
            }
            if (fRelay) pfrom.m_relays_txs = true;
        }

        if (greatest_common_version >= INCREASE_MAX_HEADERS2_VERSION && m_txreconciliation) {
            // Per BIP-330, we announce txreconciliation support if:
            // - protocol version per the peer's VERSION message supports INCREASE_MAX_HEADERS2_VERSION;
            // - transaction relay is supported per the peer's VERSION message
            // - this is not a block-relay-only connection and not a feeler
            // - this is not an addr fetch connection;
            // - we are not in -blocksonly mode.
            const auto* tx_relay = peer->GetTxRelay();
            if (tx_relay && WITH_LOCK(tx_relay->m_bloom_filter_mutex, return tx_relay->m_relay_txs) &&
                !pfrom.IsAddrFetchConn() && !m_ignore_incoming_txs) {
                const uint64_t recon_salt = m_txreconciliation->PreRegisterPeer(pfrom.GetId());
                m_connman.PushMessage(&pfrom, msg_maker.Make(NetMsgType::SENDTXRCNCL,
                                                             TXRECONCILIATION_VERSION, recon_salt));
            }
        }

        m_connman.PushMessage(&pfrom, msg_maker.Make(NetMsgType::VERACK));

        // Potentially mark this peer as a preferred download peer.
        {
            LOCK(cs_main);
            CNodeState* state = State(pfrom.GetId());
            state->fPreferredDownload = (!pfrom.IsInboundConn() || pfrom.HasPermission(NetPermissionFlags::NoBan)) && !pfrom.IsAddrFetchConn() && CanServeBlocks(*peer);
            m_num_preferred_download_peers += state->fPreferredDownload;
        }

        // Attempt to initialize address relay for outbound peers and use result
        // to decide whether to send GETADDR, so that we don't send it to
        // inbound or outbound block-relay-only peers.
        bool send_getaddr{false};
        if (!pfrom.IsInboundConn()) {
            send_getaddr = SetupAddressRelay(pfrom, *peer);
        }
        if (send_getaddr) {
            // Do a one-time address fetch to help populate/update our addrman.
            // If we're starting up for the first time, our addrman may be pretty
            // empty, so this mechanism is important to help us connect to the network.
            // We skip this for block-relay-only peers. We want to avoid
            // potentially leaking addr information and we do not want to
            // indicate to the peer that we will participate in addr relay.
            m_connman.PushMessage(&pfrom, CNetMsgMaker(greatest_common_version).Make(NetMsgType::GETADDR));
            peer->m_getaddr_sent = true;
            // When requesting a getaddr, accept an additional MAX_ADDR_TO_SEND addresses in response
            // (bypassing the MAX_ADDR_PROCESSING_TOKEN_BUCKET limit).
            peer->m_addr_token_bucket += MAX_ADDR_TO_SEND;
        }

        if (!pfrom.IsInboundConn()) {
            // For non-inbound connections, we update the addrman to record
            // connection success so that addrman will have an up-to-date
            // notion of which peers are online and available.
            //
            // While we strive to not leak information about block-relay-only
            // connections via the addrman, not moving an address to the tried
            // table is also potentially detrimental because new-table entries
            // are subject to eviction in the event of addrman collisions.  We
            // mitigate the information-leak by never calling
            // AddrMan::Connected() on block-relay-only peers; see
            // FinalizeNode().
            //
            // This moves an address from New to Tried table in Addrman,
            // resolves tried-table collisions, etc.
            m_addrman.Good(pfrom.addr);
        }

        std::string remoteAddr;
        if (fLogIPs)
            remoteAddr = ", peeraddr=" + pfrom.addr.ToStringAddrPort();

        LogPrint(BCLog::NET, "receive version message: %s: version %d, blocks=%d, us=%s, txrelay=%d, peer=%d%s\n",
                  cleanSubVer, pfrom.nVersion,
                  peer->m_starting_height, addrMe.ToStringAddrPort(), fRelay, pfrom.GetId(),
                  remoteAddr);

        int64_t nTimeOffset = nTime - GetTime();
        pfrom.nTimeOffset = nTimeOffset;
        if (!pfrom.IsInboundConn()) {
            // Don't use timedata samples from inbound peers to make it
            // harder for others to tamper with our adjusted time.
            AddTimeData(pfrom.addr, nTimeOffset);
        }

        // Feeler connections exist only to verify if address is online.
        if (pfrom.IsFeelerConn()) {
            LogPrint(BCLog::NET_NETCONN, "feeler connection completed peer=%d; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
        }
        return;
    }

    if (pfrom.nVersion == 0) {
        // Must have a version message before anything else
        LogPrint(BCLog::NET, "non-version message before version handshake. Message \"%s\" from peer=%d\n", SanitizeString(msg_type), pfrom.GetId());
        return;
    }

    // At this point, the outgoing message serialization version can't change.
    const CNetMsgMaker msgMaker(pfrom.GetCommonVersion());

    if (msg_type == NetMsgType::VERACK) {
        if (pfrom.fSuccessfullyConnected) {
            LogPrint(BCLog::NET, "ignoring redundant verack message from peer=%d\n", pfrom.GetId());
            return;
        }

        // Log succesful connections unconditionally for outbound, but not for inbound as those
        // can be triggered by an attacker at high rate.
        if (!pfrom.IsInboundConn() || LogAcceptCategory(BCLog::NET, BCLog::Level::Debug)) {
            LogPrintf("New %s %s peer connected: version: %d, blocks=%d, peer=%d%s\n",
                      pfrom.ConnectionTypeAsString(),
                      TransportTypeAsString(pfrom.m_transport->GetInfo().transport_type),
                      pfrom.nVersion.load(), peer->m_starting_height,
                      pfrom.GetId(), (fLogIPs ? strprintf(", peeraddr=%s", pfrom.addr.ToStringAddrPort()) : ""));
        }

        if (is_masternode && !pfrom.m_masternode_probe_connection) {
            CMNAuth::PushMNAUTH(pfrom, m_connman, *m_mn_activeman);
        }

        // Tell our peer we prefer to receive headers rather than inv's
        // We send this to non-NODE NETWORK peers as well, because even
        // non-NODE NETWORK peers can announce blocks (such as pruning
        // nodes)
        m_connman.PushMessage(&pfrom, msgMaker.Make(UsesCompressedHeaders(*peer) ? NetMsgType::SENDHEADERS2 : NetMsgType::SENDHEADERS));

        if (pfrom.CanRelay()) {
            // Tell our peer we are willing to provide version 1 cmpctblocks.
            // However, we do not request new block announcements using
            // cmpctblock messages.
            // We send this to non-NODE NETWORK peers as well, because
            // they may wish to request compact blocks from us
            m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::SENDCMPCT, /*high_bandwidth=*/false, /*version=*/CMPCTBLOCKS_VERSION));
        }

        if (!RejectIncomingTxs(pfrom)) {
            // Tell our peer that he should send us CoinJoin queue messages
            m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::SENDDSQUEUE, true));
            // Tell our peer that he should send us intra-quorum messages
            const auto tip_mn_list = Assert(m_dmnman)->GetListAtChainTip();
            if (llmq::IsWatchQuorumsEnabled() && m_connman.IsMasternodeQuorumNode(&pfrom, tip_mn_list)) {
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::QWATCH));
            }
        }

        if (m_txreconciliation) {
            if (pfrom.nVersion < INCREASE_MAX_HEADERS2_VERSION || !m_txreconciliation->IsPeerRegistered(pfrom.GetId())) {
                // We could have optimistically pre-registered/registered the peer. In that case,
                // we should forget about the reconciliation state here if the node version is below
                // our minimum supported version.
                m_txreconciliation->ForgetPeer(pfrom.GetId());
            }
        }

        pfrom.fSuccessfullyConnected = true;
        return;
    }

    if (msg_type == NetMsgType::SENDHEADERS) {
        LOCK(cs_main);
        State(pfrom.GetId())->fPreferHeaders = true;
        return;
    }

    if (msg_type == NetMsgType::SENDHEADERS2) {
        LOCK(cs_main);
        State(pfrom.GetId())->fPreferHeadersCompressed = true;
        return;
    }

    if (msg_type == NetMsgType::SENDCMPCT) {
        bool sendcmpct_hb{false};
        uint64_t sendcmpct_version{0};
        vRecv >> sendcmpct_hb >> sendcmpct_version;

        if (sendcmpct_version != CMPCTBLOCKS_VERSION) return;

        LOCK(cs_main);
        CNodeState *nodestate = State(pfrom.GetId());
        nodestate->m_provides_cmpctblocks = true;
        nodestate->m_requested_hb_cmpctblocks = sendcmpct_hb;
        // save whether peer selects us as BIP152 high-bandwidth peer
        // (receiving sendcmpct(1) signals high-bandwidth, sendcmpct(0) low-bandwidth)
        pfrom.m_bip152_highbandwidth_from = sendcmpct_hb;
        return;
    }

    // BIP155 defines feature negotiation of addrv2 and sendaddrv2, which must happen
    // between VERSION and VERACK.
    if (msg_type == NetMsgType::SENDADDRV2) {
        if (pfrom.GetCommonVersion() < ADDRV2_PROTO_VERSION) {
            // Ignore previous implementations
            return;
        }
        if (pfrom.fSuccessfullyConnected) {
            // Disconnect peers that send a SENDADDRV2 message after VERACK.
            LogPrint(BCLog::NET_NETCONN, "sendaddrv2 received after verack from peer=%d; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }
        peer->m_wants_addrv2 = true;
        return;
    }

    // Received from a peer demonstrating readiness to announce transactions via reconciliations.
    // This feature negotiation must happen between VERSION and VERACK to avoid relay problems
    // from switching announcement protocols after the connection is up.
    if (msg_type == NetMsgType::SENDTXRCNCL) {
        if (!m_txreconciliation) {
            LogPrintLevel(BCLog::NET, BCLog::Level::Debug, "sendtxrcncl from peer=%d ignored, as our node does not have txreconciliation enabled\n", pfrom.GetId());
            return;
        }

        if (pfrom.fSuccessfullyConnected) {
            LogPrintLevel(BCLog::NET, BCLog::Level::Debug, "sendtxrcncl received after verack from peer=%d; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }

        // Peer must not offer us reconciliations if we specified no tx relay support in VERSION.
        if (RejectIncomingTxs(pfrom)) {
            LogPrintLevel(BCLog::NET, BCLog::Level::Debug, "sendtxrcncl received from peer=%d to which we indicated no tx relay; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }

        // Peer must not offer us reconciliations if they specified no tx relay support in VERSION.
        // This flag might also be false in other cases, but the RejectIncomingTxs check above
        // eliminates them, so that this flag fully represents what we are looking for.
        const auto* tx_relay = peer->GetTxRelay();
        if (!tx_relay || !WITH_LOCK(tx_relay->m_bloom_filter_mutex, return tx_relay->m_relay_txs)) {
            LogPrintLevel(BCLog::NET, BCLog::Level::Debug, "sendtxrcncl received from peer=%d which indicated no tx relay to us; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }

        uint32_t peer_txreconcl_version;
        uint64_t remote_salt;
        vRecv >> peer_txreconcl_version >> remote_salt;

        const ReconciliationRegisterResult result = m_txreconciliation->RegisterPeer(pfrom.GetId(), pfrom.IsInboundConn(),
                                                                                     peer_txreconcl_version, remote_salt);
        switch (result) {
        case ReconciliationRegisterResult::NOT_FOUND:
            LogPrintLevel(BCLog::NET, BCLog::Level::Debug, "Ignore unexpected txreconciliation signal from peer=%d\n", pfrom.GetId());
            break;
        case ReconciliationRegisterResult::SUCCESS:
            break;
        case ReconciliationRegisterResult::ALREADY_REGISTERED:
            LogPrintLevel(BCLog::NET, BCLog::Level::Debug, "txreconciliation protocol violation from peer=%d (sendtxrcncl received from already registered peer); disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        case ReconciliationRegisterResult::PROTOCOL_VIOLATION:
            LogPrintLevel(BCLog::NET, BCLog::Level::Debug, "txreconciliation protocol violation from peer=%d; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }
        return;
    }

    if (!pfrom.fSuccessfullyConnected) {
        LogPrint(BCLog::NET, "Unsupported message \"%s\" prior to verack from peer=%d\n", SanitizeString(msg_type), pfrom.GetId());
        return;
    }

    if (pfrom.nTimeFirstMessageReceived.load() == 0s) {
        // First message after VERSION/VERACK
        pfrom.nTimeFirstMessageReceived = GetTime<std::chrono::seconds>();
        pfrom.fFirstMessageIsMNAUTH = msg_type == NetMsgType::MNAUTH;
        // Note: do not break the flow here

        if (pfrom.m_masternode_probe_connection && !pfrom.fFirstMessageIsMNAUTH) {
            LogPrint(BCLog::NET, "connection is a masternode probe but first received message is not MNAUTH, peer=%d\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }
    }

    // Stop processing non-block data early in blocks only mode and for block-relay-only peers
    if (RejectIncomingTxs(pfrom) && NetMessageViolatesBlocksOnly(msg_type)) {
        LogPrint(BCLog::NET, "%s sent in violation of protocol peer=%d\n", msg_type, pfrom.GetId());
        pfrom.fDisconnect = true;
        return;
    }

    if (msg_type == NetMsgType::ADDR || msg_type == NetMsgType::ADDRV2) {
        int stream_version = vRecv.GetVersion();
        if (msg_type == NetMsgType::ADDRV2) {
            // Add ADDRV2_FORMAT to the version so that the CNetAddr and CAddress
            // unserialize methods know that an address in v2 format is coming.
            stream_version |= ADDRV2_FORMAT;
        }

        OverrideStream<CDataStream> s(&vRecv, vRecv.GetType(), stream_version);
        std::vector<CAddress> vAddr;

        s >> vAddr;

        if (!SetupAddressRelay(pfrom, *peer)) {
            LogPrint(BCLog::NET, "ignoring %s message from %s peer=%d\n", msg_type, pfrom.ConnectionTypeAsString(), pfrom.GetId());
            return;
        }

        if (vAddr.size() > MAX_ADDR_TO_SEND)
        {
            Misbehaving(pfrom.GetId(), 20, strprintf("%s message size = %u", msg_type, vAddr.size()));
            return;
        }

        // Store the new addresses
        std::vector<CAddress> vAddrOk;
        const auto current_a_time{Now<NodeSeconds>()};

        // Update/increment addr rate limiting bucket.
        const auto current_time{GetTime<std::chrono::microseconds>()};
        if (peer->m_addr_token_bucket < MAX_ADDR_PROCESSING_TOKEN_BUCKET) {
            // Don't increment bucket if it's already full
            const auto time_diff = std::max(current_time - peer->m_addr_token_timestamp, 0us);
            const double increment = CountSecondsDouble(time_diff) * MAX_ADDR_RATE_PER_SECOND;
            peer->m_addr_token_bucket = std::min<double>(peer->m_addr_token_bucket + increment, MAX_ADDR_PROCESSING_TOKEN_BUCKET);
        }
        peer->m_addr_token_timestamp = current_time;

        const bool rate_limited = !pfrom.HasPermission(NetPermissionFlags::Addr);
        uint64_t num_proc = 0;
        uint64_t num_rate_limit = 0;
        Shuffle(vAddr.begin(), vAddr.end(), FastRandomContext());
        for (CAddress& addr : vAddr)
        {
            if (interruptMsgProc)
                return;

            // Apply rate limiting.
            if (peer->m_addr_token_bucket < 1.0) {
                if (rate_limited) {
                    ++num_rate_limit;
                    continue;
                }
            } else {
                peer->m_addr_token_bucket -= 1.0;
            }
            // We only bother storing full nodes, though this may include
            // things which we would not make an outbound connection to, in
            // part because we may make feeler connections to them.
            if (!MayHaveUsefulAddressDB(addr.nServices) && !HasAllDesirableServiceFlags(addr.nServices))
                continue;

            if (addr.nTime <= NodeSeconds{100000000s} || addr.nTime > current_a_time + 10min) {
                addr.nTime = current_a_time - 5 * 24h;
            }
            AddAddressKnown(*peer, addr);
            if (m_banman && (m_banman->IsDiscouraged(addr) || m_banman->IsBanned(addr))) {
                // Do not process banned/discouraged addresses beyond remembering we received them
                continue;
            }
            ++num_proc;
            bool fReachable = IsReachable(addr);
            if (addr.nTime > current_a_time - 10min && !peer->m_getaddr_sent && vAddr.size() <= 10 && addr.IsRoutable()) {
                // Relay to a limited number of other nodes
                RelayAddress(pfrom.GetId(), addr, fReachable);
            }
            // Do not store addresses outside our network
            if (fReachable)
                vAddrOk.push_back(addr);
        }
        peer->m_addr_processed += num_proc;
        peer->m_addr_rate_limited += num_rate_limit;
        LogPrint(BCLog::NET, "Received addr: %u addresses (%u processed, %u rate-limited) from peer=%d\n",
                 vAddr.size(), num_proc, num_rate_limit, pfrom.GetId());

        m_addrman.Add(vAddrOk, pfrom.addr, 2h);
        if (vAddr.size() < 1000) peer->m_getaddr_sent = false;

        // AddrFetch: Require multiple addresses to avoid disconnecting on self-announcements
        if (pfrom.IsAddrFetchConn() && vAddr.size() > 1) {
            LogPrint(BCLog::NET_NETCONN, "addrfetch connection completed peer=%d; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
        }
        return;
    }

    if (msg_type == NetMsgType::SENDDSQUEUE)
    {
        bool b;
        vRecv >> b;
        if (!b) {
            peer->m_wants_dsq = Peer::WantsDSQ::NONE;
        } else if (pfrom.GetCommonVersion() < DSQ_INV_VERSION) {
            peer->m_wants_dsq = Peer::WantsDSQ::ALL;
        } else {
            peer->m_wants_dsq = Peer::WantsDSQ::INV;
        }
        return;
    }


    if (msg_type == NetMsgType::QSENDRECSIGS) {
        bool b;
        vRecv >> b;
        peer->m_wants_recsigs = b;
        return;
    }

    if (msg_type == NetMsgType::INV) {
        std::vector<CInv> vInv;
        vRecv >> vInv;
        if (vInv.size() > MAX_INV_SZ)
        {
            Misbehaving(pfrom.GetId(), 20, strprintf("inv message size = %u", vInv.size()));
            return;
        }

        const bool reject_tx_invs{RejectIncomingTxs(pfrom)};

        LOCK(cs_main);

        const auto current_time{GetTime<std::chrono::microseconds>()};
        uint256* best_block{nullptr};

        for (CInv& inv : vInv) {
            if(!inv.IsKnownType()) {
                LogPrint(BCLog::NET, "got inv of unknown type %d: %s peer=%d\n", inv.type, inv.hash.ToString(), pfrom.GetId());
                continue;
            }

            if (interruptMsgProc) return;

            if (inv.IsMsgBlk()) {
                const bool fAlreadyHave = AlreadyHaveBlock(inv.hash);
                LogPrint(BCLog::NET, "got inv: %s  %s peer=%d\n", inv.ToString(), fAlreadyHave ? "have" : "new", pfrom.GetId());
                ::g_stats_client->inc(strprintf("message.received.inv_%s", inv.GetCommand()), 1.0f);

                UpdateBlockAvailability(pfrom.GetId(), inv.hash);
                if (!fAlreadyHave && !fImporting && !fReindex && !IsBlockRequested(inv.hash)) {
                    // Headers-first is the primary method of announcement on
                    // the network. If a node fell back to sending blocks by
                    // inv, it may be for a re-org, or because we haven't
                    // completed initial headers sync. The final block hash
                    // provided should be the highest, so send a getheaders and
                    // then fetch the blocks we need to catch up.
                    best_block = &inv.hash;
                }
            } else {
                if (reject_tx_invs && NetMessageViolatesBlocksOnly(inv.GetCommand())) {
                    LogPrint(BCLog::NET, "%s (%s) inv sent in violation of protocol, disconnecting peer=%d\n", inv.GetCommand(), inv.hash.ToString(), pfrom.GetId());
                    pfrom.fDisconnect = true;
                    return;
                }

                const bool fAlreadyHave = AlreadyHave(inv);
                LogPrint(BCLog::NET, "got inv: %s  %s peer=%d\n", inv.ToString(), fAlreadyHave ? "have" : "new", pfrom.GetId());
                ::g_stats_client->inc(strprintf("message.received.inv_%s", inv.GetCommand()), 1.0f);

                static std::set<int> allowWhileInIBDObjs = {
                        MSG_SPORK
                };

                AddKnownInv(*peer, inv.hash);
                if (!fAlreadyHave) {
                    if (reject_tx_invs && inv.type == MSG_ISDLOCK) {
                        if (pfrom.GetCommonVersion() <= ADDRV2_PROTO_VERSION) {
                            // It's ok to receive these invs, we just ignore them
                            // and do not request corresponding objects.
                            continue;
                        }
                        // Peers with newer versions should never send us these invs when we are in blocks-relay-only mode
                        LogPrint(BCLog::NET, "%s (%s) inv sent in violation of protocol, disconnecting peer=%d\n", inv.GetCommand(), inv.hash.ToString(), pfrom.GetId());
                        pfrom.fDisconnect = true;
                        return;
                    }
                    // A DKG message is of use only to a masternode, or a node that watches the quorums, and only from a masternode that has proved to be one
                    // (CDKGSessionManager::ProcessMessage, CDKGSessionHandler::ProcessMessage): any other answer would cost the peer points. A proof that came
                    // while this node was syncing is still held, and is looked at before anything is asked for (MaybeProcessDeferredMNAuth).
                    if (IsDKGObject(inv.type) &&
                        ((!is_masternode && !llmq::IsWatchQuorumsEnabled()) ||
                         (pfrom.GetVerifiedProRegTxHash().IsNull() && !WITH_LOCK(peer->m_deferred_mnauth_mutex, return peer->m_deferred_mnauth.has_value())))) {
                        continue;
                    }
                    bool allowWhileInIBD = allowWhileInIBDObjs.count(inv.type);
                    if (allowWhileInIBD || !m_chainman.ActiveChainstate().IsInitialBlockDownload()) {
                        RequestObject(pfrom.GetId(), inv, current_time, is_masternode);
                    }
                }
            }
        }
        if (best_block != nullptr) {
            // If we haven't started initial headers-sync with this peer, then
            // consider sending a getheaders now. On initial startup, there's a
            // reliability vs bandwidth tradeoff, where we are only trying to do
            // initial headers sync with one peer at a time, with a long
            // timeout (at which point, if the sync hasn't completed, we will
            // disconnect the peer and then choose another). In the meantime,
            // as new blocks are found, we are willing to add one new peer per
            // block to sync with as well, to sync quicker in the case where
            // our initial peer is unresponsive (but less bandwidth than we'd
            // use if we turned on sync with all peers).
            CNodeState& state{*Assert(State(pfrom.GetId()))};
            if (state.fSyncStarted || (!peer->m_inv_triggered_getheaders_before_sync && *best_block != m_last_block_inv_triggering_headers_sync)) {
                std::string msg_type = UsesCompressedHeaders(*peer) ? NetMsgType::GETHEADERS2 : NetMsgType::GETHEADERS;
                if (MaybeSendGetHeaders(pfrom, msg_type, GetLocator(m_chainman.m_best_header), *peer)) {
                    LogPrint(BCLog::NET, "%s (%d) %s to peer=%d\n",
                            msg_type, m_chainman.m_best_header->nHeight, best_block->ToString(),
                            pfrom.GetId());
                }
                if (!state.fSyncStarted) {
                    peer->m_inv_triggered_getheaders_before_sync = true;
                    // Update the last block hash that triggered a new headers
                    // sync, so that we don't turn on headers sync with more
                    // than 1 new peer every new block.
                    m_last_block_inv_triggering_headers_sync = *best_block;
                }
            }
        }

        return;
    }

    if (msg_type == NetMsgType::GETDATA) {
        std::vector<CInv> vInv;
        vRecv >> vInv;
        if (vInv.size() > MAX_INV_SZ)
        {

            Misbehaving(pfrom.GetId(), 20, strprintf("getdata message size = %u", vInv.size()));
            return;
        }

        LogPrint(BCLog::NET, "received getdata (%u invsz) peer=%d\n", vInv.size(), pfrom.GetId());

        if (vInv.size() > 0) {
            LogPrint(BCLog::NET, "received getdata for: %s peer=%d\n", vInv[0].ToString(), pfrom.GetId());
        }

        {
            LOCK(peer->m_getdata_requests_mutex);
            peer->m_getdata_requests.insert(peer->m_getdata_requests.end(), vInv.begin(), vInv.end());
            ProcessGetData(pfrom, *peer, interruptMsgProc);
        }
        return;
    }

    if (msg_type == NetMsgType::GETBLOCKS) {
        CBlockLocator locator;
        uint256 hashStop;
        vRecv >> locator >> hashStop;

        if (locator.vHave.size() > MAX_LOCATOR_SZ) {
            LogPrint(BCLog::NET, "getblocks locator size %lld > %d, disconnect peer=%d\n", locator.vHave.size(), MAX_LOCATOR_SZ, pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }

        // We might have announced the currently-being-connected tip using a
        // compact block, which resulted in the peer sending a getblocks
        // request, which we would otherwise respond to without the new block.
        // To avoid this situation we simply verify that we are on our best
        // known chain now. This is super overkill, but we handle it better
        // for getheaders requests, and there are no known nodes which support
        // compact blocks but still use getblocks to request blocks.
        {
            std::shared_ptr<const CBlock> a_recent_block;
            {
                LOCK(m_most_recent_block_mutex);
                a_recent_block = m_most_recent_block;
            }
            BlockValidationState state;
            if (!m_chainman.ActiveChainstate().ActivateBestChain(state, a_recent_block)) {
                LogPrint(BCLog::NET, "failed to activate chain (%s)\n", state.ToString());
            }
        }

        LOCK(cs_main);

        // Find the last block the caller has in the main chain
        const CBlockIndex* pindex = m_chainman.ActiveChainstate().FindForkInGlobalIndex(locator);

        // Send the rest of the chain
        if (pindex)
            pindex = m_chainman.ActiveChain().Next(pindex);
        int nLimit = 500;
        LogPrint(BCLog::NET, "getblocks %d to %s limit %d from peer=%d\n", (pindex ? pindex->nHeight : -1), hashStop.IsNull() ? "end" : hashStop.ToString(), nLimit, pfrom.GetId());
        for (; pindex; pindex = m_chainman.ActiveChain().Next(pindex))
        {
            if (pindex->GetBlockHash() == hashStop)
            {
                LogPrint(BCLog::NET, "  getblocks stopping at %d %s\n", pindex->nHeight, pindex->GetBlockHash().ToString());
                break;
            }
            // If pruning, don't inv blocks unless we have on disk and are likely to still have
            // for some reasonable time window (1 hour) that block relay might require.
            const int nPrunedBlocksLikelyToHave = MIN_BLOCKS_TO_KEEP - 3600 / m_chainparams.GetConsensus().nPowTargetSpacing;
            if (fPruneMode && (!(pindex->nStatus & BLOCK_HAVE_DATA) || pindex->nHeight <= m_chainman.ActiveChain().Tip()->nHeight - nPrunedBlocksLikelyToHave))
            {
                LogPrint(BCLog::NET, " getblocks stopping, pruned or too old block at %d %s\n", pindex->nHeight, pindex->GetBlockHash().ToString());
                break;
            }
            if (pfrom.CanRelay()) {
                WITH_LOCK(peer->m_block_inv_mutex, peer->m_blocks_for_inv_relay.push_back(pindex->GetBlockHash()));
            }
            if (--nLimit <= 0) {
                // When this block is requested, we'll send an inv that'll
                // trigger the peer to getblocks the next batch of inventory.
                LogPrint(BCLog::NET, "  getblocks stopping at limit %d %s\n", pindex->nHeight, pindex->GetBlockHash().ToString());
                WITH_LOCK(peer->m_block_inv_mutex, {peer->m_continuation_block = pindex->GetBlockHash();});
                break;
            }
        }
        return;
    }

    if (msg_type == NetMsgType::GETBLOCKTXN) {
        BlockTransactionsRequest req;
        vRecv >> req;

        std::shared_ptr<const CBlock> recent_block;
        {
            LOCK(m_most_recent_block_mutex);
            if (m_most_recent_block_hash == req.blockhash)
                recent_block = m_most_recent_block;
            // Unlock m_most_recent_block_mutex to avoid cs_main lock inversion
        }
        if (recent_block) {
            SendBlockTransactions(pfrom, *recent_block, req);
            return;
        }

        {
            LOCK(cs_main);

            const CBlockIndex* pindex = m_chainman.m_blockman.LookupBlockIndex(req.blockhash);
            if (!pindex || !(pindex->nStatus & BLOCK_HAVE_DATA)) {
                LogPrint(BCLog::NET, "Peer %d sent us a getblocktxn for a block we don't have\n", pfrom.GetId());
                return;
            }

            if (pindex->nHeight >= m_chainman.ActiveChain().Height() - MAX_BLOCKTXN_DEPTH) {
                CBlock block;
                bool ret = ReadBlockFromDisk(block, pindex, m_chainparams.GetConsensus());
                assert(ret);

                SendBlockTransactions(pfrom, block, req);
                return;
            }
        }

        // If an older block is requested (should never happen in practice,
        // but can happen in tests) send a block response instead of a
        // blocktxn response. Sending a full block response instead of a
        // small blocktxn response is preferable in the case where a peer
        // might maliciously send lots of getblocktxn requests to trigger
        // expensive disk reads, because it will require the peer to
        // actually receive all the data read from disk over the network.
        LogPrint(BCLog::NET, "Peer %d sent us a getblocktxn for a block > %i deep\n", pfrom.GetId(), MAX_BLOCKTXN_DEPTH);
        CInv inv{MSG_BLOCK, req.blockhash};
        WITH_LOCK(peer->m_getdata_requests_mutex, peer->m_getdata_requests.push_back(inv));
        // The message processing loop will go around again (without pausing) and we'll respond then (without cs_main)
        return;
    }

    if (msg_type == NetMsgType::GETHEADERS || msg_type == NetMsgType::GETHEADERS2) {
        CBlockLocator locator;
        uint256 hashStop;
        vRecv >> locator >> hashStop;

        if (locator.vHave.size() > MAX_LOCATOR_SZ) {
            LogPrint(BCLog::NET, "%s locator size %lld > %d, disconnect peer=%d\n", msg_type, locator.vHave.size(), MAX_LOCATOR_SZ, pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }

        if (fImporting || fReindex) {
            LogPrint(BCLog::NET, "Ignoring %s from peer=%d while importing/reindexing\n", msg_type, pfrom.GetId());
            return;
        }

        LOCK(cs_main);

        // Note that if we were to be on a chain that forks from the checkpointed
        // chain, then serving those headers to a peer that has seen the
        // checkpointed chain would cause that peer to disconnect us. Requiring
        // that our chainwork exceed nMinimumChainWork is a protection against
        // being fed a bogus chain when we started up for the first time and
        // getting partitioned off the honest network for serving that chain to
        // others.
        if (m_chainman.ActiveTip() == nullptr ||
                (m_chainman.ActiveTip()->nChainWork < nMinimumChainWork && !pfrom.HasPermission(NetPermissionFlags::Download))) {
            LogPrint(BCLog::NET, "Ignoring %s from peer=%d because active chain has too little work; sending empty response\n", msg_type, pfrom.GetId());
            // Just respond with an empty headers message, to tell the peer to
            // go away but not treat us as unresponsive.
            std::string ret_type = UsesCompressedHeaders(*peer) ? NetMsgType::HEADERS2 : NetMsgType::HEADERS;
            m_connman.PushMessage(&pfrom, msgMaker.Make(ret_type, std::vector<CBlock>()));
            return;
        }

        CNodeState *nodestate = State(pfrom.GetId());
        const CBlockIndex* pindex = nullptr;
        if (locator.IsNull())
        {
            // If locator is null, return the hashStop block
            pindex = m_chainman.m_blockman.LookupBlockIndex(hashStop);
            if (!pindex) {
                return;
            }

            if (!BlockRequestAllowed(pindex)) {
                LogPrint(BCLog::NET, "%s: ignoring request from peer=%i for old block header that isn't in the main chain\n", __func__, pfrom.GetId());
                return;
            }
        }
        else
        {
            // Find the last block the caller has in the main chain
            pindex = m_chainman.ActiveChainstate().FindForkInGlobalIndex(locator);
            if (pindex)
                pindex = m_chainman.ActiveChain().Next(pindex);
        }

        const auto send_headers = [this /* for m_connman */, &hashStop, &pindex, &nodestate, &pfrom, &msgMaker](auto msg_type_internal, auto& v_headers, auto callback) {
            int nLimit = GetHeadersLimit(pfrom, msg_type_internal == NetMsgType::HEADERS2);
            for (; pindex; pindex = m_chainman.ActiveChain().Next(pindex)) {
                v_headers.push_back(callback(pindex));

                if (--nLimit <= 0 || pindex->GetBlockHash() == hashStop)
                    break;
            }
            // pindex can be nullptr either if we sent m_chainman.ActiveChain().Tip() OR
            // if our peer has m_chainman.ActiveChain().Tip() (and thus we are sending an empty
            // headers message). In both cases it's safe to update
            // pindexBestHeaderSent to be our tip.
            //
            // It is important that we simply reset the BestHeaderSent value here,
            // and not max(BestHeaderSent, newHeaderSent). We might have announced
            // the currently-being-connected tip using a compact block, which
            // resulted in the peer sending a headers request, which we respond to
            // without the new block. By resetting the BestHeaderSent, we ensure we
            // will re-announce the new block via headers (or compact blocks again)
            // in the SendMessages logic.
            nodestate->pindexBestHeaderSent = pindex ? pindex : m_chainman.ActiveChain().Tip();
            m_connman.PushMessage(&pfrom, msgMaker.Make(msg_type_internal, v_headers));
        };

        LogPrint(BCLog::NET, "%s %d to %s from peer=%d\n", msg_type, (pindex ? pindex->nHeight : -1), hashStop.IsNull() ? "end" : hashStop.ToString(), pfrom.GetId());
        if (msg_type == NetMsgType::GETHEADERS) {
            // we must use CBlocks, as CBlockHeaders won't include the 0x00 nTx count at the end
            std::vector<CBlock> v_headers;
            send_headers(NetMsgType::HEADERS, v_headers, [](const auto block_pindex) { return block_pindex->GetBlockHeader(); });
        } else if (msg_type == NetMsgType::GETHEADERS2) {
            // Keeps track of the last 7 unique version blocks
            std::list<int32_t> last_unique_versions;
            std::vector<CompressibleBlockHeader> v_headers;

            send_headers(NetMsgType::HEADERS2, v_headers, [&v_headers, &last_unique_versions](const auto block_pindex) {
                CompressibleBlockHeader compressible_header{block_pindex->GetBlockHeader()};
                if (!v_headers.empty()) compressible_header.Compress(v_headers, last_unique_versions); // first block is always uncompressed
                return compressible_header;
            });
        }
        return;
    }

    if (msg_type == NetMsgType::TX || msg_type == NetMsgType::DSTX) {
        // Stop processing the transaction early if we are still in IBD since we don't
        // have enough information to validate it yet. Sending unsolicited transactions
        // is not considered a protocol violation, so don't punish the peer.
        if (m_chainman.ActiveChainstate().IsInitialBlockDownload()) return;

        CTransactionRef ptx;
        CCoinJoinBroadcastTx dstx;
        int nInvType = MSG_TX;

        // Read data and assign inv type
        if(msg_type == NetMsgType::TX) {
            vRecv >> ptx;
        } else if (msg_type == NetMsgType::DSTX) {
            vRecv >> dstx;
            ptx = dstx.tx;
            nInvType = MSG_DSTX;
        }
        const CTransaction& tx = *ptx;

        const uint256& txid = ptx->GetHash();
        AddKnownInv(*peer, txid);

        CInv inv(nInvType, tx.GetHash());
        {
            LOCK(cs_main);
            EraseObjectRequest(pfrom.GetId(), inv);
        }

        // Process custom logic, no matter if tx will be accepted to mempool later or not; but not for a transaction the
        // node knows as mined (AlreadyMined), as for a plain copy of it. Anyone can send a mined DSTX again, signed as
        // it is, once the DSTX cache has let it go: it is not to count against its masternode's mixing allowance,
        // raise the transaction's priority or cost a signature check.
        const bool mined_dstx{nInvType == MSG_DSTX && WITH_LOCK(cs_main, return AlreadyMined(txid))};
        if (nInvType == MSG_DSTX && !mined_dstx) {
            const auto result = ValidateDSTX(*m_dmnman, *(m_cj_ctx->dstxman), m_chainman, m_mn_metaman, m_mempool, dstx, tx.GetHash());
            if (result.do_return) {
                if (result.score != DSTXValidationScore::NONE) {
                    Misbehaving(pfrom.GetId(), static_cast<int>(result.score), "invalid dstx");
                }
                return;
            }
        }

        LOCK2(cs_main, g_cs_orphans);

        // A DSTX not checked above does not reach the mempool, even if its transaction has left the chain by now.
        if (mined_dstx || AlreadyHave(inv)) {
            if (pfrom.HasPermission(NetPermissionFlags::ForceRelay)) {
                // Always relay transactions received from peers with forcerelay permission, even
                // if they were already in the mempool,
                // allowing the node to function as a gateway for
                // nodes hidden behind it.
                if (!m_mempool.exists(tx.GetHash())) {
                    LogPrintf("Not relaying non-mempool transaction %s from forcerelay peer=%d\n", tx.GetHash().ToString(), pfrom.GetId());
                } else {
                    LogPrintf("Force relaying tx %s from peer=%d\n", tx.GetHash().ToString(), pfrom.GetId());
                    _RelayTransaction(tx.GetHash());
                }
            }
            return;
        }

        const MempoolAcceptResult result = m_chainman.ProcessTransaction(ptx);
        const TxValidationState& state = result.m_state;

        if (result.m_result_type == MempoolAcceptResult::ResultType::VALID) {
            // Process custom txes, this changes AlreadyHave to "true"
            if (nInvType == MSG_DSTX) {
                LogPrint(BCLog::COINJOIN, "DSTX -- Masternode transaction accepted, txid=%s, peer=%d\n",
                         tx.GetHash().ToString(), pfrom.GetId());
                m_cj_ctx->dstxman->AddDSTX(dstx);
            }

            _RelayTransaction(tx.GetHash());
            m_orphanage.AddChildrenToWorkSet(tx, peer->m_orphan_work_set);

            pfrom.m_last_tx_time = GetTime<std::chrono::seconds>();

            LogPrint(BCLog::MEMPOOL, "AcceptToMemoryPool: peer=%d: accepted %s (poolsz %u txn, %u kB)\n",
                     pfrom.GetId(),
                     tx.GetHash().ToString(),
                     m_mempool.size(), m_mempool.DynamicMemoryUsage() / 1000);

            // Recursively process any orphan transactions that depended on this one
            ProcessOrphanTx(peer->m_orphan_work_set);
        }
        else if (state.GetResult() == TxValidationResult::TX_MISSING_INPUTS)
        {
            bool fRejectedParents = false; // It may be the case that the orphans parents have all been rejected

            // Deduplicate parent txids, so that we don't have to loop over
            // the same parent txid more than once down below.
            std::vector<uint256> unique_parents;
            unique_parents.reserve(tx.vin.size());
            for (const CTxIn& txin : tx.vin) {
                // We start with all parents, and then remove duplicates below.
                unique_parents.push_back(txin.prevout.hash);
            }
            std::sort(unique_parents.begin(), unique_parents.end());
            unique_parents.erase(std::unique(unique_parents.begin(), unique_parents.end()), unique_parents.end());
            for (const uint256& parent_txid : unique_parents) {
                if (m_recent_rejects.contains(parent_txid)) {
                    fRejectedParents = true;
                    break;
                }
            }
            if (!fRejectedParents) {
                const auto current_time{GetTime<std::chrono::microseconds>()};

                for (const uint256& parent_txid : unique_parents) {
                    CInv _inv(MSG_TX, parent_txid);
                    AddKnownInv(*peer, _inv.hash);
                    if (!AlreadyHave(_inv)) RequestObject(pfrom.GetId(), _inv, current_time, is_masternode);
                    // We don't know if the previous tx was a regular or a mixing one, try both
                    CInv _inv2(MSG_DSTX, parent_txid);
                    AddKnownInv(*peer, _inv2.hash);
                    if (!AlreadyHave(_inv2)) RequestObject(pfrom.GetId(), _inv2, current_time, is_masternode);
                }

                if (m_orphanage.AddTx(ptx, pfrom.GetId())) {
                    AddToCompactExtraTransactions(ptx);
                }

                // DoS prevention: do not allow m_orphans to grow unbounded (see CVE-2012-3789)
                unsigned int nMaxOrphanTxSize = (unsigned int)std::max((int64_t)0, gArgs.GetArg("-maxorphantxsize", DEFAULT_MAX_ORPHAN_TRANSACTIONS_SIZE)) * 1000000;
                unsigned int nEvicted = m_orphanage.LimitOrphans(nMaxOrphanTxSize);
                if (nEvicted > 0) {
                    LogPrint(BCLog::MEMPOOL, "orphanage overflow, removed %u tx\n", nEvicted);
                }
            } else {
                LogPrint(BCLog::MEMPOOL, "not keeping orphan with rejected parents %s\n",tx.GetHash().ToString());
                // We will continue to reject this tx since it has rejected
                // parents so avoid re-requesting it from other peers.
                m_recent_rejects.insert(tx.GetHash());
                m_llmq_ctx->isman->TransactionRemovedFromMempool(ptx);
            }
        } else {
            m_recent_rejects.insert(tx.GetHash());
            if (RecursiveDynamicUsage(*ptx) < 100000) {
                AddToCompactExtraTransactions(ptx);
            }
        }

        // If a tx has been detected by m_recent_rejects, we will have reached
        // this point and the tx will have been ignored. Because we haven't
        // submitted the tx to our mempool, we won't have computed a DoS
        // score for it or determined exactly why we consider it invalid.
        //
        // This means we won't penalize any peer subsequently relaying a DoSy
        // tx (even if we penalized the first peer who gave it to us) because
        // we have to account for m_recent_rejects showing false positives. In
        // other words, we shouldn't penalize a peer if we aren't *sure* they
        // submitted a DoSy tx.
        //
        // Note that m_recent_rejects doesn't just record DoSy or invalid
        // transactions, but any tx not accepted by the m_mempool, which may be
        // due to node policy (vs. consensus). So we can't blanket penalize a
        // peer simply for relaying a tx that our m_recent_rejects has caught,
        // regardless of false positives.

        if (state.IsInvalid()) {
            LogPrint(BCLog::MEMPOOLREJ, "%s from peer=%d was not accepted: %s\n", tx.GetHash().ToString(),
                pfrom.GetId(),
                state.ToString());
            MaybePunishNodeForTx(pfrom.GetId(), state);
            m_llmq_ctx->isman->TransactionRemovedFromMempool(ptx);
        }
        return;
    }

    if (msg_type == NetMsgType::CMPCTBLOCK)
    {
        // Ignore cmpctblock received while importing
        if (fImporting || fReindex) {
            LogPrint(BCLog::NET, "Unexpected cmpctblock message received from peer %d\n", pfrom.GetId());
            return;
        }

        CBlockHeaderAndShortTxIDs cmpctblock;
        vRecv >> cmpctblock;

        bool received_new_header = false;
        bool opens_branch{false};
        const auto blockhash = cmpctblock.header.GetHash();

        {
        LOCK(cs_main);

        const CBlockIndex* prev{m_chainman.m_blockman.LookupBlockIndex(cmpctblock.header.hashPrevBlock)};
        if (!prev) {
            // Doesn't connect (or is genesis), instead of DoSing in AcceptBlockHeader, request deeper headers
            if (!m_chainman.ActiveChainstate().IsInitialBlockDownload()) {
                std::string ret_val = UsesCompressedHeaders(*peer) ? NetMsgType::GETHEADERS2 : NetMsgType::GETHEADERS;
                MaybeSendGetHeaders(pfrom, ret_val, GetLocator(m_chainman.m_best_header), *peer);
            }
            return;
        }

        if (!m_chainman.m_blockman.LookupBlockIndex(blockhash)) {
            received_new_header = true;
            // Until the block is rebuilt this is a header without its block: the same limits as for headers.
            bool too_deep;
            ClassifyUnbackedHeader(*prev, too_deep, opens_branch);
            // As for headers: the depth limit not for a peer added by hand or with noban, and no height limit on a
            // parent below the minimum chain work.
            const bool deep{too_deep && !TrustedWithDeepFork(pfrom)};
            const bool above{prev->nHeight + 1 > MaxUnbackedHeaderHeight() && prev->nChainWork >= nMinimumChainWork};
            const bool past_count{!deep && opens_branch && !UnbackedForkRoom(pfrom)};
            if (above || deep || past_count) {
                LogPrint(BCLog::NET, "peer=%d: cmpctblock %s at height %d is above the height taken without blocks, branches off too deep, or opens a new branch past the peer's count, dropped\n",
                         pfrom.GetId(), blockhash.ToString(), prev->nHeight + 1);
                if (deep) MaybeWarnDeepFork(pfrom, *prev, Span<const CBlockHeader>{&cmpctblock.header, 1}, 1, GetHeadersLimit(pfrom, /*compressed=*/false));
                NoteUnbackedDrop(pfrom.GetId());
                if (!deep && !past_count) {
                    // As for a cut headers reply: asked on from the block it builds on once the limit has moved.
                    if (CNodeState* nodestate{State(pfrom.GetId())}) nodestate->m_headers_cut_at = prev;
                    UpdateBlockAvailability(pfrom.GetId(), prev->GetBlockHash());
                }
                return;
            }
        }
        }

        const CBlockIndex *pindex = nullptr;
        BlockValidationState state;
        const bool processed{m_chainman.ProcessNewBlockHeaders({cmpctblock.header}, state, m_chainparams, &pindex)};
        if (opens_branch) WITH_LOCK(cs_main, NoteUnbackedFork(pfrom, blockhash));
        if (!processed) {
            if (state.GetResult() == BlockValidationResult::BLOCK_CHAINLOCK) {
                // As for headers: refused for a ChainLock without an entry, more may come on top of it.
                WITH_LOCK(cs_main, NoteUnbackedDrop(pfrom.GetId()));
            }
            if (state.IsInvalid()) {
                MaybePunishNodeForBlock(pfrom.GetId(), state, /*via_compact_block=*/true, "invalid header via cmpctblock");
                return;
            }
        }

        bool fProcessBLOCKTXN = false;

        // If we end up treating this as a plain headers message, call that as well
        // without cs_main.
        bool fRevertToHeaderProcessing = false;

        // Keep a CBlock for "optimistic" compactblock reconstructions (see
        // below)
        std::shared_ptr<CBlock> pblock = std::make_shared<CBlock>();
        bool fBlockReconstructed = false;

        {
        LOCK2(cs_main, g_cs_orphans);
        // If AcceptBlockHeader returned true, it set pindex
        assert(pindex);
        UpdateBlockAvailability(pfrom.GetId(), pindex->GetBlockHash());

        CNodeState *nodestate = State(pfrom.GetId());

        // If this was a new header with more work than our tip, update the
        // peer's last block announcement time
        if (received_new_header && pindex->nChainWork > m_chainman.ActiveChain().Tip()->nChainWork) {
            nodestate->m_last_block_announcement = GetTime();
        }

        if (pindex->nStatus & BLOCK_HAVE_DATA) // Nothing to do here
            return;

        auto range_flight = mapBlocksInFlight.equal_range(pindex->GetBlockHash());
        size_t already_in_flight = std::distance(range_flight.first, range_flight.second);
        bool requested_block_from_this_peer{false};

        // Multimap ensures ordering of outstanding requests. It's either empty or first in line.
        bool first_in_flight = already_in_flight == 0 || (range_flight.first->second.first == pfrom.GetId());

        while (range_flight.first != range_flight.second) {
            if (range_flight.first->second.first == pfrom.GetId()) {
                requested_block_from_this_peer = true;
                break;
            }
            range_flight.first++;
        }

        if (pindex->nChainWork <= m_chainman.ActiveChain().Tip()->nChainWork || // We know something better
                pindex->nTx != 0) { // We had this block at some point, but pruned it
            if (requested_block_from_this_peer) {
                // We requested this block for some reason, but our mempool will probably be useless
                // so we just grab the block via normal getdata
                std::vector<CInv> vInv(1);
                vInv[0] = CInv(MSG_BLOCK, blockhash);
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::GETDATA, vInv));
            }
            return;
        }

        // If we're not close to tip yet, give up and let parallel block fetch work its magic
        if (!already_in_flight && !CanDirectFetch()) {
            return;
        }

        // We want to be a bit conservative just to be extra careful about DoS
        // possibilities in compact block processing...
        if (pindex->nHeight <= m_chainman.ActiveChain().Height() + 2) {
            if ((already_in_flight < MAX_CMPCTBLOCKS_INFLIGHT_PER_BLOCK && nodestate->vBlocksInFlight.size() < MAX_BLOCKS_IN_TRANSIT_PER_PEER) ||
                 requested_block_from_this_peer) {
                std::list<QueuedBlock>::iterator *queuedBlockIt = nullptr;
                if (!BlockRequested(pfrom.GetId(), *pindex, &queuedBlockIt)) {
                    if (!(*queuedBlockIt)->partialBlock)
                        (*queuedBlockIt)->partialBlock.reset(new PartiallyDownloadedBlock(&m_mempool));
                    else {
                        // The block was already in flight using compact blocks from the same peer
                        LogPrint(BCLog::NET, "Peer sent us compact block we were already syncing!\n");
                        return;
                    }
                }

                PartiallyDownloadedBlock& partialBlock = *(*queuedBlockIt)->partialBlock;
                ReadStatus status = partialBlock.InitData(cmpctblock, vExtraTxnForCompact);
                if (status == READ_STATUS_INVALID) {
                    RemoveBlockRequest(pindex->GetBlockHash(), pfrom.GetId()); // Reset in-flight state in case Misbehaving does not result in a disconnect
                    Misbehaving(pfrom.GetId(), 100, "invalid compact block");
                    return;
                } else if (status == READ_STATUS_FAILED) {
                    if (first_in_flight)  {
                        // Duplicate txindexes, the block is now in-flight, so just request it
                        std::vector<CInv> vInv(1);
                        vInv[0] = CInv(MSG_BLOCK, blockhash);
                        m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::GETDATA, vInv));
                    } else {
                        // Give up for this peer and wait for other peer(s)
                        RemoveBlockRequest(pindex->GetBlockHash(), pfrom.GetId());
                    }
                    return;
                }

                BlockTransactionsRequest req;
                for (size_t i = 0; i < cmpctblock.BlockTxCount(); i++) {
                    if (!partialBlock.IsTxAvailable(i))
                        req.indexes.push_back(i);
                }
                if (req.indexes.empty()) {
                    fProcessBLOCKTXN = true;
                } else if (first_in_flight) {
                    // We will try to round-trip any compact blocks we get on failure,
                    // as long as it's first...
                    req.blockhash = pindex->GetBlockHash();
                    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::GETBLOCKTXN, req));
                } else if (pfrom.m_bip152_highbandwidth_to &&
                    (!pfrom.IsInboundConn() ||
                    IsBlockRequestedFromOutbound(blockhash) ||
                    already_in_flight < MAX_CMPCTBLOCKS_INFLIGHT_PER_BLOCK - 1)) {
                    // ... or it's a hb relay peer and:
                    // - peer is outbound, or
                    // - we already have an outbound attempt in flight(so we'll take what we can get), or
                    // - it's not the final parallel download slot (which we may reserve for first outbound)
                    req.blockhash = pindex->GetBlockHash();
                    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::GETBLOCKTXN, req));
                } else {
                    // Give up for this peer and wait for other peer(s)
                    RemoveBlockRequest(pindex->GetBlockHash(), pfrom.GetId());
                }
            } else {
                // This block is either already in flight from a different
                // peer, or this peer has too many blocks outstanding to
                // download from.
                // Optimistically try to reconstruct anyway since we might be
                // able to without any round trips.
                PartiallyDownloadedBlock tempBlock(&m_mempool);
                ReadStatus status = tempBlock.InitData(cmpctblock, vExtraTxnForCompact);
                if (status != READ_STATUS_OK) {
                    // TODO: don't ignore failures
                    return;
                }
                std::vector<CTransactionRef> dummy;
                status = tempBlock.FillBlock(*pblock, dummy);
                if (status == READ_STATUS_OK) {
                    fBlockReconstructed = true;
                }
            }
        } else {
            if (requested_block_from_this_peer) {
                // We requested this block, but its far into the future, so our
                // mempool will probably be useless - request the block normally
                std::vector<CInv> vInv(1);
                vInv[0] = CInv(MSG_BLOCK, blockhash);
                m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::GETDATA, vInv));
                return;
            } else {
                // If this was an announce-cmpctblock, we want the same treatment as a header message
                fRevertToHeaderProcessing = true;
            }
        }
        } // cs_main

        if (fProcessBLOCKTXN) {
            BlockTransactions txn;
            txn.blockhash = blockhash;
            return ProcessCompactBlockTxns(pfrom, *peer, txn);
        }

        if (fRevertToHeaderProcessing) {
            // Headers received from HB compact block peers are permitted to be
            // relayed before full validation (see BIP 152), so we don't want to disconnect
            // the peer if the header turns out to be for an invalid block.
            // Note that if a peer tries to build on an invalid chain, that
            // will be detected and the peer will be disconnected/discouraged.
            return ProcessHeadersMessage(pfrom, *peer, {cmpctblock.header}, /*via_compact_block=*/true, /*compressed=*/false);
        }

        if (fBlockReconstructed) {
            // If we got here, we were able to optimistically reconstruct a
            // block that is in flight from some other peer.
            {
                LOCK(cs_main);
                mapBlockSource.emplace(pblock->GetHash(), std::make_pair(pfrom.GetId(), false));
            }
            // Setting force_processing to true means that we bypass some of
            // our anti-DoS protections in AcceptBlock, which filters
            // unrequested blocks that might be trying to waste our resources
            // (eg disk space). Because we only try to reconstruct blocks when
            // we're close to caught up (via the CanDirectFetch() requirement
            // above, combined with the behavior of not requesting blocks until
            // we have a chain with at least nMinimumChainWork), and we ignore
            // compact blocks with less work than our tip, it is safe to treat
            // reconstructed compact blocks as having been requested.
            ProcessBlock(pfrom, pblock, /*force_processing=*/true);
            LOCK(cs_main); // hold cs_main for CBlockIndex::IsValid()
            if (pindex->IsValid(BLOCK_VALID_TRANSACTIONS)) {
                // Clear download state for this block, which is in
                // process from some other peer.  We do this after calling
                // ProcessNewBlock so that a malleated cmpctblock announcement
                // can't be used to interfere with block relay.
                RemoveBlockRequest(pblock->GetHash(), std::nullopt);
            }
        }
        return;
    }

    if (msg_type == NetMsgType::BLOCKTXN)
    {
        // Ignore blocktxn received while importing
        if (fImporting || fReindex) {
            LogPrint(BCLog::NET, "Unexpected blocktxn message received from peer %d\n", pfrom.GetId());
            return;
        }

        BlockTransactions resp;
        vRecv >> resp;

        return ProcessCompactBlockTxns(pfrom, *peer, resp);
    }

    if (msg_type == NetMsgType::HEADERS || msg_type == NetMsgType::HEADERS2) {
        // Ignore headers received while importing
        if (fImporting || fReindex) {
            LogPrint(BCLog::NET, "Unexpected headers message received from peer %d\n", pfrom.GetId());
            return;
        }

        // Assume that this is in response to any outstanding getheaders
        // request we may have sent, and clear out the time of our last request
        peer->m_last_getheaders_timestamp = 0s;

        std::vector<CBlockHeader> headers;

        // Bypass the normal CBlock deserialization, as we don't want to risk deserializing 2000 full blocks.
        unsigned int nCount = ReadCompactSize(vRecv);
        if (nCount > GetHeadersLimit(pfrom, msg_type == NetMsgType::HEADERS2)) {
            Misbehaving(pfrom.GetId(), 20, strprintf("headers message size = %u", nCount));
            return;
        }

        if (msg_type == NetMsgType::HEADERS) {
            headers.resize(nCount);
            for (unsigned int n = 0; n < nCount; n++) {
                vRecv >> headers[n];
                ReadCompactSize(vRecv); // ignore tx count; assume it is 0.
            }
        } else if (msg_type == NetMsgType::HEADERS2) {
            std::list<int32_t> last_unique_versions;
            for (unsigned int n = 0; n < nCount; n++) {
                CompressibleBlockHeader block_header_compressed;
                vRecv >> block_header_compressed;
                block_header_compressed.Uncompress(headers, last_unique_versions);
                headers.push_back(block_header_compressed);
            }
        }

        return ProcessHeadersMessage(pfrom, *peer, headers, /*via_compact_block=*/false, /*compressed=*/msg_type == NetMsgType::HEADERS2);
    }

    if (msg_type == NetMsgType::BLOCK)
    {
        // Ignore block received while importing
        if (fImporting || fReindex) {
            LogPrint(BCLog::NET, "Unexpected block message received from peer %d\n", pfrom.GetId());
            return;
        }

        std::shared_ptr<CBlock> pblock = std::make_shared<CBlock>();
        vRecv >> *pblock;

        LogPrint(BCLog::NET, "received block %s peer=%d\n", pblock->GetHash().ToString(), pfrom.GetId());

        // Check for possible mutation as a defence-in-depth mitigation against
        // attacks that leverage mutated blocks. Dash has no witness commitment,
        // so this reduces to the merkle-root / 64-byte-transaction malleation
        // checks and can be performed unconditionally.
        if (IsBlockMutated(/*block=*/*pblock)) {
            LogPrint(BCLog::NET, "Received mutated block from peer=%d\n", pfrom.GetId());
            Misbehaving(pfrom.GetId(), 100, "mutated block");
            WITH_LOCK(cs_main, RemoveBlockRequest(pblock->GetHash(), pfrom.GetId()));
            return;
        }

        bool forceProcessing = false;
        bool opens_branch{false};
        const uint256 hash(pblock->GetHash());
        {
            LOCK(cs_main);
            // Always process the block if we requested it, since we may
            // need it even when it's not a candidate for a new best tip.
            forceProcessing = IsBlockRequested(hash);
            RemoveBlockRequest(hash, pfrom.GetId());
            // A block not asked for, new to the index, is stored even if it never becomes the tip (one of the tip's
            // work is), and its stake is checked only when it is connected: until then it is as cheap to make as a
            // header without its block. One that opens a new branch counts against the peer as such a header does
            // (MAX_UNBACKED_FORKS_PER_PEER), and past the count it is not taken. A requested block's header was
            // counted when it came.
            if (!forceProcessing && m_chainman.m_blockman.LookupBlockIndex(hash) == nullptr) {
                if (const CBlockIndex* prev{m_chainman.m_blockman.LookupBlockIndex(pblock->hashPrevBlock)}) {
                    bool too_deep; // not applied: a block not asked for is kept only with at least the tip's work (AcceptBlock)
                    ClassifyUnbackedHeader(*prev, too_deep, opens_branch);
                    if (opens_branch && !UnbackedForkRoom(pfrom)) {
                        LogPrint(BCLog::NET, "peer=%d: block %s not asked for opens a new branch at height %d, past %u such branches within %d s, dropped\n",
                                 pfrom.GetId(), hash.ToString(), prev->nHeight + 1, MAX_UNBACKED_FORKS_PER_PEER, count_seconds(UNBACKED_FORK_WINDOW));
                        NoteUnbackedDrop(pfrom.GetId());
                        return;
                    }
                }
            }
            // mapBlockSource is only used for punishing peers and setting
            // which peers send us compact blocks, so the race between here and
            // cs_main in ProcessNewBlock is fine.
            mapBlockSource.emplace(hash, std::make_pair(pfrom.GetId(), true));
        }
        ProcessBlock(pfrom, pblock, forceProcessing);
        if (opens_branch) WITH_LOCK(cs_main, NoteUnbackedFork(pfrom, hash));
        if (!forceProcessing) {
            LOCK(cs_main);
            // A block not asked for, on a known block, that validation dropped before indexing it (AcceptBlock: less
            // work than the tip, too far ahead, below the minimum chain work): the peer's next announcements may
            // build on it and cannot connect here either.
            if (m_chainman.m_blockman.LookupBlockIndex(hash) == nullptr &&
                m_chainman.m_blockman.LookupBlockIndex(pblock->hashPrevBlock) != nullptr) {
                NoteUnbackedDrop(pfrom.GetId());
            }
        }
        return;
    }

    if (msg_type == NetMsgType::GETADDR) {
        // This asymmetric behavior for inbound and outbound connections was introduced
        // to prevent a fingerprinting attack: an attacker can send specific fake addresses
        // to users' AddrMan and later request them by sending getaddr messages.
        // Making nodes which are behind NAT and can only make outgoing connections ignore
        // the getaddr message mitigates the attack.
        if (!pfrom.IsInboundConn()) {
            LogPrint(BCLog::NET, "Ignoring \"getaddr\" from %s connection. peer=%d\n", pfrom.ConnectionTypeAsString(), pfrom.GetId());
            return;
        }

        // Since this must be an inbound connection, SetupAddressRelay will
        // never fail.
        Assume(SetupAddressRelay(pfrom, *peer));

        // Only send one GetAddr response per connection to reduce resource waste
        // and discourage addr stamping of INV announcements.
        if (peer->m_getaddr_recvd) {
            LogPrint(BCLog::NET, "Ignoring repeated \"getaddr\". peer=%d\n", pfrom.GetId());
            return;
        }
        peer->m_getaddr_recvd = true;

        peer->m_addrs_to_send.clear();
        std::vector<CAddress> vAddr;
        if (pfrom.HasPermission(NetPermissionFlags::Addr)) {
            vAddr = m_connman.GetAddresses(MAX_ADDR_TO_SEND, MAX_PCT_ADDR_TO_SEND, /* network */ std::nullopt);
        } else {
            vAddr = m_connman.GetAddresses(pfrom, MAX_ADDR_TO_SEND, MAX_PCT_ADDR_TO_SEND);
        }
        FastRandomContext insecure_rand;
        for (const CAddress &addr : vAddr) {
            PushAddress(*peer, addr, insecure_rand);
        }
        return;
    }

    if (msg_type == NetMsgType::MEMPOOL) {
        // Only process received mempool messages if we advertise NODE_BLOOM
        // or if the peer has mempool permissions.
        if (!(peer->m_our_services & NODE_BLOOM) && !pfrom.HasPermission(NetPermissionFlags::Mempool))
        {
            if (!pfrom.HasPermission(NetPermissionFlags::NoBan))
            {
                LogPrint(BCLog::NET, "mempool request with bloom filters disabled, disconnect peer=%d\n", pfrom.GetId());
                pfrom.fDisconnect = true;
            }
            return;
        }

        if (m_connman.OutboundTargetReached(false) && !pfrom.HasPermission(NetPermissionFlags::Mempool))
        {
            if (!pfrom.HasPermission(NetPermissionFlags::NoBan))
            {
                LogPrint(BCLog::NET, "mempool request with bandwidth limit reached, disconnect peer=%d\n", pfrom.GetId());
                pfrom.fDisconnect = true;
            }
            return;
        }

        if (auto tx_relay = peer->GetTxRelay(); tx_relay != nullptr) {
            LOCK(tx_relay->m_tx_inventory_mutex);
            tx_relay->m_send_mempool = true;
        }
        return;
    }

    if (msg_type == NetMsgType::PING) {
        uint64_t nonce = 0;
        vRecv >> nonce;
        // Echo the message back with the nonce. This allows for two useful features:
        //
        // 1) A remote node can quickly check if the connection is operational
        // 2) Remote nodes can measure the latency of the network thread. If this node
        //    is overloaded it won't respond to pings quickly and the remote node can
        //    avoid sending us more work, like chain download requests.
        //
        // The nonce stops the remote getting confused between different pings: without
        // it, if the remote node sends a ping once per second and this node takes 5
        // seconds to respond to each, the 5th ping the remote sends would appear to
        // return very quickly.
        m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::PONG, nonce));
        return;
    }

    if (msg_type == NetMsgType::PONG) {
        const auto ping_end = time_received;
        uint64_t nonce = 0;
        size_t nAvail = vRecv.in_avail();
        bool bPingFinished = false;
        std::string sProblem;

        if (nAvail >= sizeof(nonce)) {
            vRecv >> nonce;

            // Only process pong message if there is an outstanding ping (old ping without nonce should never pong)
            if (peer->m_ping_nonce_sent != 0) {
                if (nonce == peer->m_ping_nonce_sent) {
                    // Matching pong received, this ping is no longer outstanding
                    bPingFinished = true;
                    LogPrint(BCLog::NET, "pong nonce=%016x matched, peer=%d\n", nonce, pfrom.GetId());
                    const auto ping_time = ping_end - peer->m_ping_start.load();
                    if (ping_time.count() >= 0) {
                        // Let connman know about this successful ping-pong
                        pfrom.PongReceived(ping_time);
                    } else {
                        // This should never happen
                        sProblem = "Timing mishap";
                    }
                } else {
                    // Nonce mismatches are normal when pings are overlapping
                    sProblem = "Nonce mismatch";
                    if (nonce == 0) {
                        // This is most likely a bug in another implementation somewhere; cancel this ping
                        bPingFinished = true;
                        sProblem = "Nonce zero";
                    }
                }
            } else {
                sProblem = "Unsolicited pong without ping";
            }
        } else {
            // This is most likely a bug in another implementation somewhere; cancel this ping
            bPingFinished = true;
            sProblem = "Short payload";
        }

        if (!(sProblem.empty())) {
            LogPrint(BCLog::NET, "pong peer=%d: %s, %x expected, %x received, %u bytes\n",
                pfrom.GetId(),
                sProblem,
                peer->m_ping_nonce_sent,
                nonce,
                nAvail);
        }
        if (bPingFinished) {
            peer->m_ping_nonce_sent = 0;
        }
        return;
    }

    if (msg_type == NetMsgType::FILTERLOAD) {
        if (!(peer->m_our_services & NODE_BLOOM)) {
            LogPrint(BCLog::NET_NETCONN, "filterload received despite not offering bloom services from peer=%d; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }
        CBloomFilter filter;
        try {
            vRecv >> filter;
        } catch (const std::ios_base::failure& e) {
            // An oversized filter now throws pre-allocation; punish here instead of the outer catch. (dash#7444)
            Misbehaving(pfrom.GetId(), 100, strprintf("misformatted bloom filter. peer=%d error=%s", pfrom.GetId(), e.what()));
            return;
        }

        if (!filter.IsWithinSizeConstraints())
        {
            // There is no excuse for sending a too-large filter
            Misbehaving(pfrom.GetId(), 100, "too-large bloom filter");
        } else if (auto tx_relay = peer->GetTxRelay(); tx_relay != nullptr) {
            {
                LOCK(tx_relay->m_bloom_filter_mutex);
                tx_relay->m_bloom_filter.reset(new CBloomFilter(filter));
                tx_relay->m_relay_txs = true;
            }
            pfrom.m_bloom_filter_loaded = true;
            pfrom.m_relays_txs = true;
        }
        return;
    }

    if (msg_type == NetMsgType::FILTERADD) {
        if (!(peer->m_our_services & NODE_BLOOM)) {
            LogPrint(BCLog::NET_NETCONN, "filteradd received despite not offering bloom services from peer=%d; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }
        // Nodes must NEVER send a data item > 520 bytes (the max size for a script data object,
        // and thus, the maximum size any matched object can have) in a filteradd message. Bound
        // the declared length before allocation and punish a bad count here, not the outer catch.
        std::vector<unsigned char> vData;
        try {
            vRecv >> LIMITED_VECTOR(vData, MAX_SCRIPT_ELEMENT_SIZE);
        } catch (const std::ios_base::failure& e) {
            Misbehaving(pfrom.GetId(), 100, strprintf("bad filteradd message. peer=%d error=%s", pfrom.GetId(), e.what()));
            return;
        }

        bool bad = false;
        if (auto tx_relay = peer->GetTxRelay(); tx_relay != nullptr) {
            LOCK(tx_relay->m_bloom_filter_mutex);
            if (tx_relay->m_bloom_filter) {
                tx_relay->m_bloom_filter->insert(vData);
            } else {
                bad = true;
            }
        }
        if (bad) {
            Misbehaving(pfrom.GetId(), 100, "bad filteradd message");
        }
        return;
    }

    if (msg_type == NetMsgType::FILTERCLEAR) {
        if (!(peer->m_our_services & NODE_BLOOM)) {
            LogPrint(BCLog::NET_NETCONN, "filterclear received despite not offering bloom services from peer=%d; disconnecting\n", pfrom.GetId());
            pfrom.fDisconnect = true;
            return;
        }
        auto tx_relay = peer->GetTxRelay();
        if (!tx_relay) return;

        {
            LOCK(tx_relay->m_bloom_filter_mutex);
            tx_relay->m_bloom_filter = nullptr;
            tx_relay->m_relay_txs = true;
        }
        pfrom.m_bloom_filter_loaded = false;
        pfrom.m_relays_txs = true;
        return;
    }

    if (msg_type == NetMsgType::GETMNLISTDIFF) {
        CGetSimplifiedMNListDiff cmd;
        vRecv >> cmd;

        // Checked before cs_main is taken: a request past the limit is dropped without a reply or a score.
        if (!ConsumeMNListRequestToken(pfrom, *peer)) {
            LogPrint(BCLog::NET, "%s rate limited, ignoring request, peer=%d\n", msg_type, pfrom.GetId());
            return;
        }

        LOCK(cs_main);

        CSimplifiedMNListDiff mnListDiff;
        std::string strError;
        bool invalidRequest{false};
        if (BuildSimplifiedMNListDiff(*m_dmnman, m_chainman, *m_llmq_ctx->quorum_block_processor, *m_llmq_ctx->qman,
                                      cmd.baseBlockHash, cmd.blockHash, mnListDiff, strError, /*extended=*/false, &invalidRequest))
        {
            m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::MNLISTDIFF, mnListDiff));
        } else {
            strError = strprintf("getmnlistdiff failed for baseBlockHash=%s, blockHash=%s. error=%s", cmd.baseBlockHash.ToString(), cmd.blockHash.ToString(), strError);
            if (invalidRequest) {
                Misbehaving(pfrom.GetId(), 1, strError);
            } else {
                LogPrint(BCLog::NET, "%s: %s\n", __func__, strError);
            }
        }
        return;
    }

    if (msg_type == NetMsgType::GETCFILTERS) {
        ProcessGetCFilters(pfrom, *peer, vRecv);
        return;
    }

    if (msg_type == NetMsgType::GETCFHEADERS) {
        ProcessGetCFHeaders(pfrom, *peer, vRecv);
        return;
    }

    if (msg_type == NetMsgType::GETCFCHECKPT) {
        ProcessGetCFCheckPt(pfrom, *peer, vRecv);
        return;
    }


    if (msg_type == NetMsgType::MNLISTDIFF) {
        // we have never requested this
        Misbehaving(pfrom.GetId(), 100, strprintf("received not-requested mnlistdiff. peer=%d", pfrom.GetId()));
        return;
    }

    if (msg_type == NetMsgType::GETQUORUMROTATIONINFO || msg_type == NetMsgType::QUORUMROTATIONINFO) {
        // Quorum rotation (DIP0024) is gone from this chain, and with it the data these
        // two messages carried: neither is answered nor punished. The names stay known so
        // the v2 transport's short IDs (V2_DASH_IDS in net.cpp) keep their slots.
        LogPrint(BCLog::NET, "ignoring %s from peer=%d: quorum rotation is not supported\n", msg_type, pfrom.GetId());
        return;
    }

    if (msg_type == NetMsgType::NOTFOUND) {
        // Remove the NOTFOUND transactions from the peer
        std::vector<CInv> vInv;
        vRecv >> vInv;
        if (vInv.size() > MAX_PEER_OBJECT_IN_FLIGHT + MAX_BLOCKS_IN_TRANSIT_PER_PEER) {
            Misbehaving(pfrom.GetId(), 20, strprintf("notfound message size = %u", vInv.size()));
            return;
        }

        LOCK(cs_main);
        CNodeState *state = State(pfrom.GetId());
        for (CInv &inv : vInv) {
            if (inv.IsKnownType()) {
                // If we receive a NOTFOUND message for a txid we requested, erase
                // it from our data structures for this peer.
                auto in_flight_it = state->m_object_download.m_object_in_flight.find(inv);
                if (in_flight_it == state->m_object_download.m_object_in_flight.end()) {
                    // Skip any further work if this is a spurious NOTFOUND
                    // message.
                    continue;
                }
                state->m_object_download.m_object_in_flight.erase(in_flight_it);
                state->m_object_download.m_object_announced.erase(inv);
            }
        }
        return;
    }

    if (msg_type == NetMsgType::GETSPORKS) {
        // Ignore repeated requests only while the active spork set is unchanged. Some peers and
        // the functional tests request sporks again after a spork update; those requests must
        // receive the newer active set. (dash#7343, adapted: the response itself is sent by
        // CSporkManager::ProcessGetSporks through the extension dispatch below.)
        auto active_spork_hashes = m_sporkman.ActiveSporkHashes();
        if (peer->m_getsporks_recvd && peer->m_getsporks_last_response == active_spork_hashes) {
            LogPrint(BCLog::NET, "Ignoring repeated \"getsporks\". peer=%d\n", pfrom.GetId());
            return;
        }
        peer->m_getsporks_recvd = true;
        peer->m_getsporks_last_response = std::move(active_spork_hashes);
    }

    bool found = false;
    const std::vector<std::string> &allMessages = getAllNetMessageTypes();
    for (const std::string& msg : allMessages) {
        if(msg == msg_type) {
            found = true;
            break;
        }
    }

    if (found)
    {
        //probably one the extensions
#ifdef ENABLE_WALLET
        if (m_cj_ctx->queueman) {
            ProcessPeerMsgRet(m_cj_ctx->queueman->ProcessMessage(pfrom, m_connman, *this, msg_type, vRecv), pfrom, msg_type);
        }
        m_cj_ctx->walletman->ForEachCJClientMan([this, &pfrom, &msg_type, &vRecv](std::unique_ptr<CCoinJoinClientManager>& clientman) {
            clientman->ProcessMessage(pfrom, m_chainman.ActiveChainstate(), m_connman, m_mempool, msg_type, vRecv);
        });
#endif // ENABLE_WALLET
        ProcessPeerMsgRet(m_cj_ctx->server->ProcessMessage(pfrom, msg_type, vRecv), pfrom, msg_type);
        ProcessPeerMsgRet(m_sporkman.ProcessMessage(pfrom, m_connman, *this, msg_type, vRecv), pfrom, msg_type);
        m_mn_sync.ProcessMessage(pfrom, msg_type, vRecv);
        ProcessPeerMsgRet(m_govman.ProcessMessage(pfrom, m_connman, *this, msg_type, vRecv), pfrom, msg_type);
        if (msg_type == NetMsgType::MNAUTH && !m_mn_sync.IsBlockchainSynced()) {
            DeferMNAuthUntilSynced(pfrom, *peer, vRecv);
        } else {
            if (msg_type == NetMsgType::MNAUTH) {
                // A live MNAUTH after sync supersedes a held one: processing
                // both would read the second as a duplicate and punish it.
                WITH_LOCK(peer->m_deferred_mnauth_mutex, peer->m_deferred_mnauth.reset());
            }
            ProcessPeerMsgRet(CMNAuth::ProcessMessage(pfrom, peer->m_their_services, m_connman, m_mn_metaman, m_mn_activeman, m_mn_sync, m_dmnman->GetListAtChainTip(), msg_type, vRecv), pfrom, msg_type);
        }
        ProcessDSLMessage(pfrom, *peer, msg_type, vRecv);
        PostProcessMessage(m_llmq_ctx->quorum_block_processor->ProcessMessage(
                               pfrom, msg_type, vRecv,
                               [this, &pfrom](const CInv& inv) EXCLUSIVE_LOCKS_REQUIRED(!::cs_main) {
                                   return WITH_LOCK(::cs_main,
                                                    return ConsumeGetDataResponse(pfrom.GetId(), inv)) !=
                                          GetDataResponse::UNREQUESTED;
                               }),
                           pfrom.GetId());
        ProcessPeerMsgRet(m_llmq_ctx->qdkgsman->ProcessMessage(pfrom, *this, is_masternode, msg_type, vRecv), pfrom, msg_type);
        ProcessPeerMsgRet(m_llmq_ctx->qman->ProcessMessage(pfrom, m_connman, msg_type, vRecv), pfrom, msg_type);
        m_llmq_ctx->shareman->ProcessMessage(pfrom, *this, m_sporkman, msg_type, vRecv);
        ProcessPeerMsgRet(m_llmq_ctx->sigman->ProcessMessage(pfrom, *this, msg_type, vRecv), pfrom, msg_type);

        if (msg_type == NetMsgType::CLSIG) {
            if (llmq::AreChainLocksEnabled(m_sporkman)) {
                llmq::CChainLockSig clsig;
                vRecv >> clsig;
                const uint256& hash = ::SerializeHash(clsig);
                // A CLSIG is only ever sent in reply to a GETDATA (see ProcessGetData), so one we
                // never asked this peer for was pushed at us. Drop it before ProcessNewChainLock,
                // which exits without any penalty for a CLSIG at or below our best ChainLock -- and
                // since every distinct signature blob hashes differently, an unsolicited peer could
                // otherwise repeat that free work indefinitely. A bare announcement deliberately
                // does not qualify: it would let the peer authorise its own payload by sending INV
                // first. Authorise after the spork gate so a CLSIG dropped while ChainLocks are
                // disabled does not burn a later retransmit. (dash#7484, adapted)
                if (WITH_LOCK(::cs_main, return ConsumeGetDataResponse(pfrom.GetId(), CInv{MSG_CLSIG, hash})) ==
                    GetDataResponse::UNREQUESTED) {
                    LogPrint(BCLog::CHAINLOCKS, "CLSIG -- received unrequested CLSIG %s, peer=%d\n",
                             hash.ToString(), pfrom.GetId());
                    Misbehaving(pfrom.GetId(), UNREQUESTED_OBJECT_MISBEHAVIOR_SCORE, "unrequested clsig");
                    return;
                }
                PostProcessMessage(m_llmq_ctx->clhandler->ProcessNewChainLock(pfrom.GetId(), clsig, hash), pfrom.GetId());
            }
            return; // CLSIG
        }

        ProcessPeerMsgRet(m_llmq_ctx->isman->ProcessMessage(pfrom, *this, msg_type, vRecv), pfrom, msg_type);
        return;
    }

    // Ignore unknown commands for extensibility
    LogPrint(BCLog::NET, "Unknown command \"%s\" from peer=%d\n", SanitizeString(msg_type), pfrom.GetId());

    return;
}

template <typename T>
void PeerManagerImpl::RelayDSLMessage(const std::string& msg_type, const T& obj, NodeId skip_id)
{
    uint256 perf_base;
    if (dsl::PerfEnabled()) {
        const int64_t base_height = static_cast<int64_t>(obj.nEpoch) * m_chainparams.GetConsensus().nDSLEpochInterval;
        LOCK(cs_main);
        if (base_height >= 0 && base_height <= m_chainman.ActiveChain().Height()) {
            perf_base = m_chainman.ActiveChain()[static_cast<int>(base_height)]->GetBlockHash();
        }
    }
    // The exact seen table (sentinelfix.md 4.3/3): a peer that sent us these bytes, or was sent them outside a relay,
    // before this node first relays them has them and is left out; every other peer is sent them as before, and is
    // noted. Every relay is of something the store or the manager has just taken as new, so the same bytes relayed a
    // second time were forgotten in between, and the peers may have forgotten them too: BeginRelay then withholds them
    // from nobody (pose_service_seen.h), and so does a relay while the tick follows a reorg (a ForgetWindow).
    //
    // The message is serialized once. The DSL serializers do not depend on the stream version, so its payload is the
    // bytes each recipient is sent, whatever version it speaks: the key is taken from it, and each recipient gets a
    // copy of it.
    const CSerializedNetMsg message = [&] {
        dsl::PerfTimer serialize_timer(obj.nEpoch, perf_base, dsl::PerfMetric::RELAY_SERIALIZE);
        return CNetMsgMaker{PROTOCOL_VERSION}.Make(msg_type, obj);
    }();
    const uint256 seen_key{dsl::SeenTable::Key(msg_type, MakeUCharSpan(message.data))};
    const std::vector<dsl::SeenTable::PeerId> holders{m_dsl_seen.BeginRelay(seen_key)};
    std::vector<dsl::SeenTable::PeerId> sent;
    m_connman.ForEachNode([&](CNode* pnode) {
        if (pnode->GetId() == skip_id) return;
        if (!pnode->fSuccessfullyConnected || pnode->fDisconnect) return;
        // Block-only peers carry no such traffic, but masternode connections
        // must: CanRelay() is the inventory gate, and excluding them here left
        // the flood unable to cross the very links the quorum layer runs on.
        //
        // The node that suffers is the block producer. It is usually not a
        // masternode, it opens quorum connections like everyone else, and once
        // those fill its peer slots nothing relays announcements or reports to
        // it. The miner rebuilds the commitment from its own pool and compares
        // it with what the quorum signed (node/miner.cpp), so an empty pool
        // means "DSL report pool diverged from the quorum, no commitment" and
        // the epoch is absent network-wide -- nobody punished, nobody credited,
        // and the layer silently stops recording. Seen on an eight-node lab,
        // where every one of the miner's seven peers was a quorum connection.
        if (pnode->IsBlockOnlyConn()) return;
        if (std::binary_search(holders.begin(), holders.end(), pnode->GetId())) return;
        dsl::PerfTimer push_timer(obj.nEpoch, perf_base, dsl::PerfMetric::RELAY_PUSH);
        m_connman.PushMessage(pnode, message.Copy());
        sent.push_back(pnode->GetId());
    });
    m_dsl_seen.NoteRelayed(seen_key, obj.nEpoch, sent);
}

void PeerManagerImpl::RelayWaitingDSLReports(std::vector<dsl::WaitingReports::Entry> entries)
{
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    for (auto& entry : entries) {
        const dsl::CPoSeServiceReport& report{entry.report};
        CDataStream bytes{SER_NETWORK, PROTOCOL_VERSION};
        bytes << report;
        const auto wire = dsl::PeekReportWire(MakeUCharSpan(bytes));
        const int64_t base_height{static_cast<int64_t>(report.nEpoch) * consensus.nDSLEpochInterval};
        const auto [on_chain, over] = WITH_LOCK(cs_main,
            const CChain& chain{m_chainman.ActiveChain()};
            const CBlockIndex* const base{base_height <= chain.Height() ? chain[static_cast<int>(base_height)] : nullptr};
            return std::make_pair(base != nullptr && base->GetBlockHash() == entry.epoch_base && chain.Height() >= consensus.nDSLActivationHeight,
                                  chain.Height() >= base_height + consensus.nDSLEpochInterval));
        if (over || !wire || !m_dslman->Store().HaveIdenticalReport(*wire)) {
            LogPrint(BCLog::DSL, "DSL -- own report on %s for epoch %u not relayed: %s\n", report.targetProTxHash.ToString(),
                     report.nEpoch, over ? "its epoch is over" : "no longer held");
            continue;
        }
        bool anyone{false};
        m_connman.ForEachNode([&](CNode* pnode) { anyone |= !pnode->IsBlockOnlyConn(); });
        if (!on_chain || !anyone) {
            m_dsl_waiting.Add(std::move(entry));
            continue;
        }
        RelayDSLMessage(NetMsgType::POSEREPORT, report, /*skip_id=*/-1);
    }
}

/** The masternode count the DSL bounds below are sized for when the real list
 *  is smaller. A list this small cannot generate enough honest traffic for them
 *  to bind, and sizing strictly by it would throttle the lab networks the layer
 *  is tested on. */
static constexpr int64_t DSL_MSG_BUDGET_MIN_MNS{64};

/** Early announcements held per epoch, per masternode the list could name.
 *  Honest traffic needs one distinct entry per masternode -- the flood carries
 *  the same copy through every peer, and identical copies share an entry -- and
 *  two where a reorg had a masternode sign against a second base.
 *
 *  What the size decides is how many connections it takes to crowd honest
 *  entries out. On a node that fell behind, every honest peer delivers the
 *  same N announcements, so each holds a share of N in the contest of
 *  HoldDSLEarlyResponse, and k attacking connections splitting the rest of a
 *  hold of S entries start to win once k > S/N - 1. At four entries per
 *  masternode that was four connections on any network size; at 28 it takes
 *  28, about the number of peers each honest message arrived through on the
 *  devnet (29). A reorg epoch doubles the honest share and halves that.
 *
 *  What the size no longer decides is the drain. Every held entry naming a real
 *  masternode used to cost a signature check once the base connected, which is
 *  why the previous round tied the hold to four per masternode and made
 *  crowding cheap; the drain now stops checking entries vouched for only by
 *  peers that already delivered a bad signature (ProcessDSLTick), so what it
 *  pays follows the number of connections, not the size of the hold. */
static constexpr size_t DSL_EARLY_RESPONSES_PER_MN{28};
/** The hold never shrinks below this, whatever the list: a small network gets
 *  the bound a fixed hold always had. */
static constexpr size_t DSL_EARLY_RESPONSES_MIN{4096};
/** Nor grows past this. Once the hold is full, every further entry is weighed
 *  against all of it, which is linear in its size -- about a millisecond on the
 *  message thread here. Above 585 masternodes this caps it, and the number of
 *  connections that crowds honest entries out falls below 28 (16 at 1000). */
static constexpr size_t DSL_EARLY_RESPONSES_MAX{16384};
/** Vouchers remembered per entry; a further copy adds nothing. */
static constexpr size_t DSL_EARLY_VOUCHERS_MAX{32};

static size_t DSLEarlyResponsesMax(int64_t mn_count)
{
    const size_t sized{static_cast<size_t>(std::max(mn_count, DSL_MSG_BUDGET_MIN_MNS)) * DSL_EARLY_RESPONSES_PER_MN};
    return std::clamp(sized, DSL_EARLY_RESPONSES_MIN, DSL_EARLY_RESPONSES_MAX);
}

/** Epochs of honest DSL traffic one connection may hold in hand at once: the
 *  burst allowed when messages or blocks arrive bunched. */
static constexpr int64_t DSL_MSG_BUDGET_CAP_EPOCHS{4};
/** How many honest epochs' worth a connection earns over an epoch of blocks.
 *  Honest traffic averages exactly one, so this is a 100 % margin on the
 *  average; the cap absorbs the bursts around it. */
static constexpr int64_t DSL_MSG_BUDGET_REFILL_EPOCHS{2};
/** Connections of one masternode identity handed an epoch's worth up front, per
 *  epoch: the most it can honestly hold open to us at once, which is
 *  MAX_VERIFIED_INBOUND_PER_PROTX inbound and one outbound. Every connection of
 *  an identity carries the whole flood, so the buckets stay per connection --
 *  one bucket shared by the identity would throttle exactly that honest case --
 *  and what is bound to the identity is the credit handed out before it is
 *  earned. */
static constexpr int DSL_MSG_BUDGET_GRANTS_PER_IDENTITY{static_cast<int>(MAX_VERIFIED_INBOUND_PER_PROTX) + 1};
/** Connections this node opened to one address handed an epoch's worth up front,
 *  per epoch. A manual connection comes back on its own when the other side
 *  drops it -- -connect retries within about five seconds -- so credit per
 *  connection would be credit per reconnect, paid for by the remote end. Two
 *  covers one restart of a relay in an epoch, and hands out no more than a
 *  single connection held open earns over an epoch anyway
 *  (DSL_MSG_BUDGET_REFILL_EPOCHS). */
static constexpr int DSL_MSG_BUDGET_GRANTS_PER_OUTBOUND_ADDR{2};
/** Score for a DSL message that cannot be read. None of the three formats
 *  carries a version field, so an unreadable one has no benign reading; a
 *  format change therefore has to add that field before it ships, or a
 *  mixed-version network will score itself. A signature that fails to VERIFY
 *  is a different matter and is never scored: after a reorg the epoch's base
 *  block changes (BeginEpoch reports Rebased) and honest announcements already
 *  in flight are signed against the old one, so they fail legitimately, and
 *  scoring them would turn the network on itself exactly when it is
 *  recovering. */
static constexpr int DSL_MSG_MISBEHAVING_UNREADABLE{10};

/** Signed commitments (POSECOMMIT) one peer may legitimately deliver over one
 *  epoch. The members that signed relay the commitment once its signature is
 *  recovered and every node forwards a verified one once, so an honest peer
 *  delivers one; two covers an epoch whose base block a shallow reorg replaced. */
static constexpr int64_t DSL_COMMITMENTS_PER_EPOCH{2};

/** The largest POSECOMMIT read at all: the fixed fields and two bitfields for a
 *  list of DSL_POSECOMMIT_MAX_LIST masternodes. The bitfields are the only DSL
 *  wire field whose length the sender chooses, and they are read, copied,
 *  hashed and walked bit by bit before any check can compare them with the
 *  real list -- so without this bound one budget token buys work in proportion
 *  to a message of up to MAX_PROTOCOL_MESSAGE_LENGTH. No list is anywhere near
 *  the bound; a larger message cannot be honest and is scored as unreadable. */
static constexpr size_t DSL_POSECOMMIT_MAX_LIST{65536};
static constexpr size_t DSL_POSECOMMIT_MAX_SIZE{2 + 4 + 32 + 1 + 32 +
                                                2 * (5 + (DSL_POSECOMMIT_MAX_LIST + 7) / 8) + BLS_CURVE_SIG_SIZE};

/** The longest payload a relay of this Sentinel message type carries (sentinelfix.md 4.3/2): a report and a
 *  liveness announcement serialize to a fixed length, a signed commitment to at most DSL_POSECOMMIT_MAX_SIZE, and
 *  POSECHALLENGE is never relayed. A received payload longer than this can never be the bytes of a relay, so the
 *  seen table neither keys nor notes it -- and does not hash it. */
static size_t DSLSeenMaxPayload(const std::string& msg_type)
{
    static const size_t report_size{::GetSerializeSize(dsl::CPoSeServiceReport{}, PROTOCOL_VERSION)};
    static const size_t response_size{::GetSerializeSize(dsl::CPoSeServiceResponse{}, PROTOCOL_VERSION)};
    if (msg_type == NetMsgType::POSEREPORT) return report_size;
    if (msg_type == NetMsgType::POSERESPONSE) return response_size;
    if (msg_type == NetMsgType::POSECOMMIT) return DSL_POSECOMMIT_MAX_SIZE;
    return 0;
}

/** What one peer may legitimately deliver over one DSL epoch: every masternode
 *  announces once, EmitReports files a report for every target a sentinel is
 *  assigned whether the target answered or not, the quorum's signed commitment
 *  travels once (DSL_COMMITMENTS_PER_EPOCH), and the flood forwards each
 *  message once per peer. This is ordinary traffic, not a worst case --
 *  measured on the devnet, one peer delivered 1215 of 1216 in a single epoch
 *  while the commitments recorded nobody missing. Honest duplicates are free,
 *  because the manager's dedup filter runs before the signature check -- and a
 *  report that repeats a held one byte for byte is not even read. The
 *  targeted re-request (POSECHALLENGE) has no sender anywhere in this tree;
 *  whoever adds one has to be counted here. */
static int64_t DSLHonestEpochCeiling(int64_t mn_count, const Consensus::Params& consensus)
{
    const int64_t mns{std::max(mn_count, DSL_MSG_BUDGET_MIN_MNS)};
    return mns + mns * std::max<int64_t>(consensus.nDSLSentinelCount, 0) + DSL_COMMITMENTS_PER_EPOCH;
}

/** Epochs of honest traffic the exact seen table holds at most (sentinelfix.md 4.3/5): the tip's epoch, the one
 *  before and the next, each entry once, with room to spare. */
static constexpr int64_t DSL_SEEN_CAP_EPOCHS{4};

static size_t DSLSeenCapacity(int64_t mn_count, const Consensus::Params& consensus)
{
    return static_cast<size_t>(DSL_SEEN_CAP_EPOCHS * DSLHonestEpochCeiling(mn_count, consensus));
}

/** SF1-C2: the pre-verifier holds at most DSLHonestEpochCeiling jobs of one peer, and this many times as many in all. */
static constexpr size_t DSL_PREVERIFY_TOTAL_PEERS{16};

static std::pair<size_t, size_t> DSLPreverifyLimits(int64_t mn_count, const Consensus::Params& consensus)
{
    const size_t ceiling{static_cast<size_t>(std::max<int64_t>(DSLHonestEpochCeiling(mn_count, consensus), 1))};
    return {ceiling, ceiling * DSL_PREVERIFY_TOTAL_PEERS};
}

void PeerManagerImpl::ApplyDSLPreverifyLimits()
{
    if (m_preverifier == nullptr) return;
    const auto [per_peer, total] = DSLPreverifyLimits(m_dsl_budget_mn_count, m_chainparams.GetConsensus());
    m_preverifier->SetLimits(per_peer, total);
}

void PeerManagerImpl::RefreshDSLBudgetEpoch()
{
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    const int64_t interval{std::max<int64_t>(consensus.nDSLEpochInterval, 1)};
    const int64_t epoch{static_cast<int64_t>(m_best_height.load()) / interval};
    if (epoch == m_dsl_budget_epoch) return;
    m_dsl_budget_epoch = epoch;
    m_dsl_budget_mn_count = m_dmnman == nullptr
        ? 0
        : static_cast<int64_t>(m_dmnman->GetListAtChainTip().GetAllMNsCount());
    // up-front credit is per epoch, so an identity or address granted in the
    // last one starts this one afresh; the identity map never outgrows the list,
    // the address map never outgrows the connections this node opened in an epoch
    m_dsl_identity_grants.clear();
    m_dsl_outbound_grants.clear();
    m_dsl_seen.SetCapacity(DSLSeenCapacity(m_dsl_budget_mn_count, consensus));
    m_dsl_seen.Expire(static_cast<uint32_t>(epoch));
    // The pre-verifier's limits follow the count here, where it is read: jobs waiting above lowered limits go now.
    ApplyDSLPreverifyLimits();
}

bool PeerManagerImpl::ChargeDSLMessageBudget(const CNode& pfrom, Peer& peer)
{
    // An operator that whitelists a peer has said it is trusted, and this is
    // also the field escape hatch should a masternode list ever outgrow the
    // sizing below.
    if (pfrom.HasPermission(NetPermissionFlags::NoBan)) return true;

    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    const int64_t interval{std::max<int64_t>(consensus.nDSLEpochInterval, 1)};
    const int height{m_best_height};
    const double ceiling{static_cast<double>(DSLHonestEpochCeiling(m_dsl_budget_mn_count, consensus))};
    const double budget{ceiling * static_cast<double>(DSL_MSG_BUDGET_CAP_EPOCHS)};
    const double per_block{ceiling * static_cast<double>(DSL_MSG_BUDGET_REFILL_EPOCHS) / static_cast<double>(interval)};

    // The budget is earned per connected block, not per second, because what
    // it pays for is generated by the chain: a masternode announces on the tick
    // of its epoch's base block, and reports at a fixed offset from it. A clock
    // would be wrong in both directions -- on regtest a whole epoch passes in a
    // second of wall clock, and on a chain running faster than target (this
    // devnet's median block interval is 101 s against a 150 s target) honest
    // traffic would outrun a clock-based refill and be throttled. That failure
    // presents exactly as the lost epoch this layer has been chasing since
    // #207, which is why it is the risk this fix is shaped around.
    if (peer.m_dsl_token_bucket < budget) {
        const int64_t blocks{std::max<int64_t>(height - peer.m_dsl_token_height, 0)};
        peer.m_dsl_token_bucket = std::min(peer.m_dsl_token_bucket + static_cast<double>(blocks) * per_block, budget);
    }
    peer.m_dsl_token_height = height;

    // A connection starts with nothing it has not earned, unless this node
    // opened it or it is a verified masternode. Credit handed to a bare inbound
    // connection up front is
    // handed out again on every reconnect, and a connect-disconnect loop turns
    // that into as many signature checks as the message thread can run; DSL
    // ingest is on that single thread, so the loop would bring back exactly the
    // harm this budget exists to stop. A bare connection therefore earns its
    // budget block by block. The flood reaches a node through many peers --
    // each message arrived about 29 times over on this devnet -- so a peer that
    // has not earned enough yet costs the node nothing it will not receive
    // from the others.
    //
    // Two kinds of connection are handed an epoch's worth up front, once.
    //
    // A connection this node opened itself -- a full outbound or a manual one.
    // It matters for a block producer: it attaches the epoch's commitment only
    // from its own pool of reports, so one restarted behind a single relay
    // (-connect), or whose outbound links all came up before MNAUTH could be
    // heard, would otherwise meet the report burst with a few blocks earned and
    // could lose the epoch's commitment. That credit belongs to the address, not
    // the connection: a manual connection is re-opened automatically whenever
    // the other side drops it, so the remote end, not this node, sets how often
    // it comes back, and at most DSL_MSG_BUDGET_GRANTS_PER_OUTBOUND_ADDR
    // connections to one address are granted in an epoch. This covers the node's
    // own links, not every topology: a node with no outbound connection at all,
    // served only by unverified inbound peers, still earns block by block.
    // Feelers and address fetches get nothing, and a block-relay-only link never
    // gets here: DSL on it is a protocol violation and disconnects it.
    //
    // A verified masternode, on its first message after MNAUTH: quorum
    // connections reopen every DKG cycle, and a block producer whose peers are
    // all quorum links (#208) must not drop the burst that follows. That credit
    // belongs to the identity. MNAUTH needs the operator key of a registered
    // masternode (PoSe-banned ones included; the collateral stays locked), and
    // at most DSL_MSG_BUDGET_GRANTS_PER_IDENTITY of its connections are
    // granted in an epoch, so reconnecting buys nothing past the honest number
    // of links. An outbound connection's credit does not count against it.
    //
    // The two are tried in that order, and a connection receives at most one of
    // them. The second is not skipped because the first was tried: an outbound
    // link to a verified masternode that its target's allowance could not cover
    // is still a verified masternode. That case is ordinary wherever several
    // masternodes share an address on different ports -- on the devnet, ten to a
    // host -- and skipping it left a restarted node's own outbound masternode
    // links with nothing, the lost-burst case the outbound credit exists for.
    // (Mainnet requires the default port, so there one masternode holds an
    // address; unverified relays sharing an address still share its allowance.)
    // A reconnect loop to one verified masternode is thereby bounded by both
    // allowances together, and the second needs its operator key.
    if (!peer.m_dsl_upfront_granted && !peer.m_dsl_outbound_checked &&
        (pfrom.IsFullOutboundConn() || pfrom.IsManualConn())) {
        peer.m_dsl_outbound_checked = true;
        // The target's address without the port -- or, where a name proxy was
        // asked to reach a name and this node never learned the address
        // (CConnman::ConnectNode leaves it invalid then), the name the
        // connection was opened by, which the operator chose. Keying those by
        // their invalid address would put every name-proxied relay on one
        // shared allowance. The prefixes keep the two from colliding.
        const std::string target{pfrom.addr.IsValid() ? "addr " + pfrom.addr.ToStringAddr()
                                                      : "name " + pfrom.m_addr_name};
        int& grants{m_dsl_outbound_grants[target]};
        if (grants < DSL_MSG_BUDGET_GRANTS_PER_OUTBOUND_ADDR) {
            ++grants;
            peer.m_dsl_token_bucket = std::min(peer.m_dsl_token_bucket + ceiling, budget);
            peer.m_dsl_upfront_granted = true;
        }
    }
    if (!peer.m_dsl_upfront_granted && !peer.m_dsl_identity_checked) {
        if (const uint256 identity{pfrom.GetVerifiedProRegTxHash()}; !identity.IsNull()) {
            peer.m_dsl_identity_checked = true;
            int& grants{m_dsl_identity_grants[identity]};
            if (grants < DSL_MSG_BUDGET_GRANTS_PER_IDENTITY) {
                ++grants;
                peer.m_dsl_token_bucket = std::min(peer.m_dsl_token_bucket + ceiling, budget);
                peer.m_dsl_upfront_granted = true;
            }
        }
    }

    if (peer.m_dsl_token_bucket < 1.0) {
        const uint64_t dropped{++peer.m_dsl_rate_limited};
        if (peer.m_dsl_rate_limited_logged != height) {
            peer.m_dsl_rate_limited_logged = height;
            LogPrint(BCLog::NET, "DSL -- message from peer=%d dropped unread, per-peer budget exhausted " /* Continued */
                                 "(%d dropped in all; cap %d, %f returned per block)\n",
                     pfrom.GetId(), dropped, static_cast<int64_t>(budget), per_block);
        }
        return false;
    }
    peer.m_dsl_token_bucket -= 1.0;
    return true;
}

/** SF1-C2 (sf1-c2 note 3.2): at most this many of a peer's queued reports are scanned in one ProcessMessages call, and
 *  at most one assignment not yet in the view is derived. */
static constexpr size_t DSL_PREVERIFY_SCAN_MAX{16};
/** A head report younger than this, with a job not finished, may be held or overtaken in the wave window. (A copy of a
 *  held report the scan found may be overtaken at any age, and is never held: SF1-E1.) */
static constexpr auto DSL_GATE_YOUNG{5s};

void PeerManagerImpl::RefreshDSLView(uint32_t epoch, const CBlockIndex* base, const CDeterministicMNList& list)
{
    if (m_preverifier == nullptr) return;
    // Only the base's own list: AddReport refuses any other before the signature, so a job from it would be wasted.
    if (list.GetBlockHash() != base->GetBlockHash()) return;
    const auto replace = [&]() EXCLUSIVE_LOCKS_REQUIRED(m_dsl_view_mutex) {
        m_dsl_view = DSLView{epoch, base, list, {}};
    };
    {
        LOCK(m_dsl_view_mutex);
        // The same epoch and base: the view and its assignments stay.
        if (m_dsl_view && m_dsl_view->epoch == epoch && m_dsl_view->base == base) return;
        // A newer epoch, or another base for this one.
        if (!m_dsl_view || epoch >= m_dsl_view->epoch) {
            replace();
            return;
        }
    }
    // An older epoch only once the chain has gone back into it: one look at a retained older epoch leaves the view.
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    const bool rewound = WITH_LOCK(::cs_main, {
        const CBlockIndex* tip = m_chainman.ActiveChain().Tip();
        return tip != nullptr && consensus.nDSLEpochInterval > 0 &&
               static_cast<uint32_t>(tip->nHeight / consensus.nDSLEpochInterval) == epoch;
    });
    if (!rewound) return;
    LOCK(m_dsl_view_mutex);
    if (m_dsl_view && m_dsl_view->epoch == epoch && m_dsl_view->base == base) return;
    replace();
}

void PeerManagerImpl::ScanDSLReports(CNode& pfrom, Peer& peer)
{
    AssertLockHeld(g_msgproc_mutex);
    if (m_preverifier == nullptr || m_preverifier->Failed() || m_dslman == nullptr || m_dmnman == nullptr) return;
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    // Only where the ordinary path would take the peer's report: after the handshake, not in violation of blocks-only
    // (the connection's kind, -blocksonly and the relay permission, as ProcessMessage asks), not before a masternode
    // probe's first message, and once Sentinel messages are active, by the same height and test as ProcessDSLMessage.
    if (!pfrom.fSuccessfullyConnected) return;
    if (RejectIncomingTxs(pfrom) && NetMessageViolatesBlocksOnly(NetMsgType::POSEREPORT)) return;
    if (pfrom.m_masternode_probe_connection &&
        (pfrom.nTimeFirstMessageReceived.load() == 0s || !pfrom.fFirstMessageIsMNAUTH)) {
        return;
    }
    if (m_dsl_chain_height.load(std::memory_order_relaxed) < consensus.nDSLActivationHeight) return;
    if (consensus.nDSLEpochInterval <= 0) return;

    const bool noban{pfrom.HasPermission(NetPermissionFlags::NoBan)};
    // The stored budget, as ChargeDSLMessageBudget will find it before its refill: every queued message in front of a
    // report that costs a token, and a whole token for the report itself. Decided from the queue's counts before a
    // payload is copied.
    const double tokens{std::floor(peer.m_dsl_token_bucket)};
    const auto allowance = [&](size_t main_dsl, size_t scanned_before) -> size_t {
        if (noban) return DSL_PREVERIFY_SCAN_MAX;
        const double in_front{static_cast<double>(main_dsl + scanned_before)};
        return tokens < in_front + 1 ? 0 : static_cast<size_t>(std::min(tokens - in_front, static_cast<double>(DSL_PREVERIFY_SCAN_MAX)));
    };
    const ReportScanBatch batch = pfrom.PeekUnscannedReports(DSL_PREVERIFY_SCAN_MAX, dsl::CPoSeServiceReport::WIRE_SIZE, allowance);
    const bool perf{dsl::PerfEnabled()};
    const std::pair<uint32_t, uint256> perf_key{perf ? m_dslman->CurrentEpochAndHash() : std::pair<uint32_t, uint256>{}};
    const uint32_t perf_epoch{perf_key.first};
    const uint256& perf_base{perf_key.second};
    if (batch.budget_short) dsl::RecordPerf(perf_epoch, perf_base, dsl::PerfMetric::PREVERIFY_BUDGET_SHORT);
    if (batch.items.empty()) return;

    // The pre-verifier's limits are set where the masternode count they follow is read (RefreshDSLBudgetEpoch).
    size_t scanned{0};
    bool cold_derived{false};
    std::vector<std::pair<uint64_t, std::shared_ptr<NetMessagePrep>>> preps;
    std::vector<HeldCopyMark> held_copies; // in queue order
    for (const auto& item : batch.items) {
        // What the ordinary path checks before the signature, cheapest first; a report it would stop short of the
        // signature for gets no job.
        const auto excluded = [&]() {
            dsl::RecordPerf(perf_epoch, perf_base, dsl::PerfMetric::PREVERIFY_EXCLUDED);
            ++scanned;
        };
        if (!item.size_ok) {
            excluded();
            continue;
        }
        const auto wire = dsl::PeekReportWire(item.payload);
        if (!wire || !m_dslman->Store().EpochInWindow(wire->nEpoch)) {
            excluded();
            continue;
        }
        const CBlockIndex* active_base = WITH_LOCK(::cs_main, {
            const int64_t height = static_cast<int64_t>(wire->nEpoch) * consensus.nDSLEpochInterval;
            const CBlockIndex* found{nullptr};
            if (height >= 0 && height <= m_chainman.ActiveChain().Height()) found = m_chainman.ActiveChain()[static_cast<int>(height)];
            return found;
        });
        const bool in_view = active_base != nullptr && WITH_LOCK(m_dsl_view_mutex, return m_dsl_view &&
                                                                 m_dsl_view->epoch == wire->nEpoch &&
                                                                 m_dsl_view->base == active_base);
        if (!in_view) {
            excluded();
            continue;
        }
        // SF1-E1: byte for byte a report the store holds, on its base on the active chain: the ordinary path would drop
        // it unread. Marked as such, with the store's generation of that answer, so that a gate lets the messages that
        // may overtake a held copy go ahead of it for as long as the answer stands.
        uint64_t held_generation{0};
        const bool held_copy{m_dslman->Store().HaveIdenticalReport(*wire, held_generation)};
        if (held_copy) {
            held_copies.push_back({item.seq, held_generation, wire->nEpoch});
            // Both counters together.
            dsl::RecordPerfPair(perf_epoch, perf_base, dsl::PerfMetric::PREVERIFY_HELD_COPY,
                                dsl::PerfMetric::PREVERIFY_EXCLUDED);
            ++scanned;
            continue;
        }
        if (m_dslman->Store().HaveReport(wire->nEpoch, wire->targetProTxHash, wire->sentinelProTxHash)) {
            excluded();
            continue;
        }
        const uint256 base_hash{active_base->GetBlockHash()};
        // Both ends on the base's list, and the sentinel one the epoch assigned to the target.
        enum class Verdict { JOB, EXCLUDED, COLD_LATER } verdict{Verdict::EXCLUDED};
        CBLSPublicKey operator_key;
        {
            LOCK(m_dsl_view_mutex);
            if (m_dsl_view && m_dsl_view->epoch == wire->nEpoch && m_dsl_view->base == active_base) {
                const auto tdmn = m_dsl_view->list.GetMN(wire->targetProTxHash);
                const auto sdmn = m_dsl_view->list.GetMN(wire->sentinelProTxHash);
                if (tdmn && sdmn) {
                    auto it = m_dsl_view->assigned.find(wire->targetProTxHash);
                    if (it == m_dsl_view->assigned.end() && !cold_derived) {
                        cold_derived = true;
                        dsl::RecordPerf(wire->nEpoch, base_hash, dsl::PerfMetric::PREVERIFY_COLD_ASSIGN);
                        it = m_dsl_view->assigned
                                 .emplace(wire->targetProTxHash,
                                          dsl::CalcSentinelsForMN(m_dsl_view->list, wire->targetProTxHash, base_hash,
                                                                  static_cast<size_t>(consensus.nDSLSentinelCount)))
                                 .first;
                    }
                    if (it == m_dsl_view->assigned.end()) {
                        verdict = Verdict::COLD_LATER;
                    } else if (std::find(it->second.begin(), it->second.end(), wire->sentinelProTxHash) != it->second.end()) {
                        verdict = Verdict::JOB;
                        operator_key = sdmn->pdmnState->pubKeyOperator.Get();
                    }
                }
            }
        }
        if (verdict == Verdict::COLD_LATER) break; // its assignment is derived in a later call
        if (verdict == Verdict::EXCLUDED) {
            excluded();
            continue;
        }
        ++scanned;
        auto job = std::make_shared<dsl::PreverifyJob>();
        job->payload = item.payload;
        job->operator_key = operator_key;
        job->epoch = wire->nEpoch;
        job->base_hash = base_hash;
        job->peer = pfrom.GetId();
        {
            CHashWriter key(SER_GETHASH, 0);
            key << std::string{"dsl-preverify-dup"} << base_hash;
            key.write(MakeByteSpan(item.payload));
            job->dup_key = key.GetHash();
        }
        job->store_key = DSLStoreKey(wire->nEpoch, wire->targetProTxHash, wire->sentinelProTxHash);
        // The last look at the store and the offer, as one step under the store's lock: a report of the key the store
        // takes in after it drops the job there (its insert observer), and one it took in before is seen here. So the
        // job never starts once the store holds a report of its key (SF1-C2).
        if (const auto hook = g_dsl_scan_test_hook.load()) hook();
        bool evicted{false};
        auto result{dsl::ReportPreverifier::OfferResult::STOPPED};
        const auto offer = [&] {
            if (const auto hook = g_dsl_offer_test_hook.load()) hook();
            result = m_preverifier->Offer(job, &evicted);
        };
        if (!m_dslman->Store().IfAbsent(wire->nEpoch, wire->targetProTxHash, wire->sentinelProTxHash, offer)) {
            dsl::RecordPerf(perf_epoch, perf_base, dsl::PerfMetric::PREVERIFY_EXCLUDED);
            continue;
        }
        if (result == dsl::ReportPreverifier::OfferResult::QUEUED) {
            preps.emplace_back(item.seq, job->prep); // the queue entry keeps the state only
            if (evicted) dsl::RecordPerf(wire->nEpoch, base_hash, dsl::PerfMetric::PREVERIFY_EVICTED);
            LogPrint(BCLog::NET, "DSL preverify -- job for report seq=%d epoch=%d target=%s sentinel=%s%s, peer=%d\n",
                     item.seq, wire->nEpoch, wire->targetProTxHash.ToString(), wire->sentinelProTxHash.ToString(),
                     evicted ? " (another peer's waiting job dropped)" : "", pfrom.GetId());
        } else if (result == dsl::ReportPreverifier::OfferResult::DUP_PENDING) {
            dsl::RecordPerf(wire->nEpoch, base_hash, dsl::PerfMetric::PREVERIFY_DUP_PENDING);
        } else {
            if (result == dsl::ReportPreverifier::OfferResult::QUEUE_FULL) {
                dsl::RecordPerf(wire->nEpoch, base_hash, dsl::PerfMetric::PREVERIFY_QUEUE_FULL);
            }
            LogPrint(BCLog::NET, "DSL preverify -- no job for report seq=%d: %s, peer=%d\n", item.seq,
                     result == dsl::ReportPreverifier::OfferResult::QUEUE_FULL ? "queue full" : "thread stopped",
                     pfrom.GetId());
            if (result == dsl::ReportPreverifier::OfferResult::STOPPED) break;
        }
    }
    if (scanned > 0) pfrom.MarkReportsScanned(scanned, preps, held_copies);
}

template <typename T>
bool PeerManagerImpl::ReadDSLMessage(CDataStream& vRecv, NodeId nodeid, const std::string& msg_type, T& obj)
{
    // -dsltestprocessdelay: a report or liveness announcement read off the wire costs this much more, read
    // or not -- the reading is what it stands for. Once per report: not again for one whose pre-verification job
    // the pre-verifier's thread started, which has waited it out (sf1-c2 note 3.6).
    const bool delayed{msg_type == NetMsgType::POSERESPONSE ||
                       (msg_type == NetMsgType::POSEREPORT && !g_dsl_report_delay_done)};
    try {
        vRecv >> obj;
        if (delayed) dsl::TestProcessDelay();
        return true;
    } catch (const std::exception& e) {
        if (delayed) dsl::TestProcessDelay();
        // Caught here rather than left to the dispatcher's own handler, which
        // only logs -- and which the rest of this message's handlers never
        // reach, because the exception unwinds past them.
        Misbehaving(nodeid, DSL_MSG_MISBEHAVING_UNREADABLE, strprintf("unreadable %s: %s", msg_type, e.what()));
        return false;
    }
}

bool PeerManagerImpl::CheckRelayedServiceCommitment(const CPoSeServiceCommitment& c, const CBlockIndex* pindexEpochBase,
                                                    const uint256& msgHash, std::string& reason) const
{
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    const int64_t boundary = (static_cast<int64_t>(c.nEpoch) + 1) * consensus.nDSLEpochInterval;
    if (consensus.nDSLEpochInterval <= 0 || boundary > std::numeric_limits<int>::max()) {
        reason = "epoch out of range";
        return false;
    }
    const int boundaryHeight = static_cast<int>(boundary);
    const uint16_t required = RequiredServiceCommitmentVersion(consensus, boundaryHeight);
    if (c.nVersion != required) {
        reason = strprintf("format v%d where the boundary requires v%d", c.nVersion, required);
        return false;
    }
    TxValidationState state;
    if (!CheckServiceCommitmentBitfields(c, state)) {
        reason = state.GetRejectReason();
        return false;
    }
    if (c.epochBlockHash != pindexEpochBase->GetBlockHash()) {
        reason = "names another epoch base";
        return false;
    }
    const size_t list_size = m_dmnman->GetListForBlock(pindexEpochBase).GetAllMNsCount();
    if (c.missed.size() != list_size) {
        reason = strprintf("a bitfield of %d for a list of %d", c.missed.size(), list_size);
        return false;
    }
    if (c.llmqType != llmq::GetChainLocksLLMQType(consensus, boundaryHeight)) {
        reason = "not the attesting profile";
        return false;
    }
    const auto& llmq_params_opt = Params().GetLLMQ(c.llmqType);
    const CBlockIndex* pindexSelect = pindexEpochBase->GetAncestor(pindexEpochBase->nHeight - llmq::SIGN_HEIGHT_OFFSET);
    if (!llmq_params_opt.has_value() || pindexSelect == nullptr) {
        reason = "no attesting quorum can be selected";
        return false;
    }
    const auto selected = llmq::SelectQuorumForSigningAt(*llmq_params_opt, *m_llmq_ctx->qman, pindexSelect,
                                                         ServiceCommitmentQuorumSelectionHash(c.nEpoch));
    if (selected == nullptr || selected->qc->quorumHash != c.quorumHash) {
        reason = selected == nullptr ? "no attesting quorum can be selected" : "not the quorum the epoch selects";
        return false;
    }
    if (!c.Verify(*m_llmq_ctx->qman, msgHash, state)) {
        reason = state.GetRejectReason();
        return false;
    }
    return true;
}

void PeerManagerImpl::ProcessDSLMessage(CNode& pfrom, Peer& peer, const std::string& msg_type, CDataStream& vRecv)
{
    if (msg_type != NetMsgType::POSECHALLENGE && msg_type != NetMsgType::POSERESPONSE &&
        msg_type != NetMsgType::POSEREPORT && msg_type != NetMsgType::POSECOMMIT) {
        return;
    }
    if (m_dslman == nullptr || m_dmnman == nullptr) return;
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    const int chain_height{m_dsl_chain_height.load(std::memory_order_relaxed)};
    if (chain_height < consensus.nDSLActivationHeight) {
        if (dsl::PerfEnabled()) {
            dsl::RecordPerf(m_dslman->CurrentEpoch(), m_dslman->CurrentEpochHash(), dsl::PerfMetric::ACTIVATION_REFUSED);
        }
        return;
    }
    uint32_t perf_epoch{0};
    uint256 perf_base;
    if (dsl::PerfEnabled()) {
        perf_epoch = m_dslman->CurrentEpoch();
        perf_base = m_dslman->CurrentEpochHash();
        if (msg_type == NetMsgType::POSEREPORT) dsl::RecordPerf(perf_epoch, perf_base, dsl::PerfMetric::WIRE_REPORT);
    }

    // The per-peer budget, before any deserialization, so that it covers all
    // four message types and precedes the BLS verification each of them can
    // cost -- 2.49 ms on this tree, and a failed verification is not
    // remembered, so one real proTxHash with a wrong signature re-verifies for
    // as long as the sender keeps sending it. Per peer and not globally,
    // because a global quota is exhaustible and then the attacker's junk
    // crowds out the honest announcements. The epoch refresh runs first and for
    // every peer, whitelisted ones included: the early hold is sized from it.
    RefreshDSLBudgetEpoch();
    if (!ChargeDSLMessageBudget(pfrom, peer)) {
        if (msg_type == NetMsgType::POSEREPORT) dsl::RecordPerf(perf_epoch, perf_base, dsl::PerfMetric::BUDGET_REFUSED);
        return;
    }

    // The exact bytes this peer sent, for the seen table (sentinelfix.md 4.3/2): noted once the message's epoch is
    // known, read or not -- a copy dropped undecoded counts as much as a message read, and one that vouches for a held
    // early announcement is noted before it vouches -- and only for an epoch the table keeps: the tip's, the one
    // before or the next (a later epoch would pin the table, since nothing drops a newer epoch early). POSECHALLENGE
    // is never relayed, so it is not noted, and neither is a payload longer than any relay of its type
    // (DSLSeenMaxPayload): it is not even hashed.
    // The table's generation, read before this message touches the store or anything is sent: if the table follows
    // a reorg after this point, the notes below are dropped (pose_service_seen.h), so none of them can bring back a
    // bit the forget took.
    const uint64_t seen_generation{m_dsl_seen.Generation()};
    const bool seen_keyed{msg_type != NetMsgType::POSECHALLENGE && vRecv.size() <= DSLSeenMaxPayload(msg_type)};
    const uint256 seen_key{seen_keyed ? dsl::SeenTable::Key(msg_type, MakeUCharSpan(vRecv)) : uint256{}};
    const auto note_seen = [&](uint32_t epoch) {
        if (!seen_keyed) return;
        const int64_t tip_epoch{static_cast<int64_t>(m_best_height.load()) / std::max<int64_t>(consensus.nDSLEpochInterval, 1)};
        if (static_cast<int64_t>(epoch) + 1 >= tip_epoch && static_cast<int64_t>(epoch) <= tip_epoch + 1) {
            m_dsl_seen.NoteReceived(seen_key, epoch, pfrom.GetId(), seen_generation);
        }
    };

    // The epoch base block for a wire-supplied epoch, off this node's active
    // chain (not the manager's tick, which runs on the validation-interface
    // queue and can lag the wire by an epoch -- and the flood forwards each copy
    // only once, so a "not my epoch yet" rejection would lose the message).
    // nEpoch is attacker-controlled, so the base height is computed in int64 and
    // bounded against the tip before it indexes the chain. Ingest is then
    // validated against the masternode list AT THIS BASE -- the same list the
    // aggregator builds the bitfield from -- so a mid-epoch registration, removal
    // or operator-key change cannot make one node accept a report another rejects
    // and split the pool the quorum has to converge on.
    const auto epoch_base = [this, &consensus](uint32_t nEpoch) -> const CBlockIndex* {
        if (consensus.nDSLEpochInterval <= 0) return nullptr;
        LOCK(cs_main);
        const int64_t base_height = static_cast<int64_t>(nEpoch) * consensus.nDSLEpochInterval;
        if (base_height < 0 || base_height > m_chainman.ActiveChain().Height()) return nullptr;
        return m_chainman.ActiveChain()[static_cast<int>(base_height)];
    };

    if (msg_type == NetMsgType::POSERESPONSE) {
        // Announcements are flooded like reports, and nearly every arrival is a copy. A payload that is, byte for
        // byte, an announcement already accepted on its base would read to that announcement and be refused as seen
        // (ProcessResponse), so it is dropped here, unread. One that is, byte for byte, a held entry's serialization
        // would read to that entry and join its vouchers, and does so here, unread, where the hold needs no signature
        // check for it. Anything else -- another length, other bytes, an epoch or base with no such entry -- goes
        // down the ordinary path below (sentinelfix.md 4.2).
        if (const auto wire = dsl::PeekResponseWire(MakeUCharSpan(vRecv)); wire && consensus.nDSLEpochInterval > 0) {
            const auto [wire_base, wire_tip] = WITH_LOCK(cs_main, return std::make_pair(epoch_base(wire->nEpoch), m_chainman.ActiveChain().Height()));
            const uint32_t tip_epoch = static_cast<uint32_t>(std::max(wire_tip, 0)) / static_cast<uint32_t>(consensus.nDSLEpochInterval);
            bool unread{false};
            if (wire_base != nullptr &&
                m_dslman->HaveIdenticalResponse(wire->nEpoch, wire_base->GetBlockHash(), wire->proTxHash, wire->hash)) {
                LogPrint(BCLog::NET, "DSL -- poseresp epoch=%d proTx=%s accepted=%d, peer=%d\n",
                         wire->nEpoch, wire->proTxHash.ToString(), false, pfrom.GetId());
                note_seen(wire->nEpoch);
                unread = true;
            } else if (wire_base != nullptr) {
                // Where the ordinary path would hold it for a connected base (below). Noted before the vouch, so that
                // a drain racing it on the validation queue leaves this peer out.
                note_seen(wire->nEpoch);
                unread = m_mn_sync.IsBlockchainSynced() && wire->nEpoch == tip_epoch &&
                         VouchDSLEarlyResponseCopy(pfrom.GetId(), *wire, /*blocks_early=*/0, wire_base->GetBlockHash());
            } else {
                // Where the ordinary path would hold it before its base (below); noted before the vouch likewise.
                note_seen(wire->nEpoch);
                const int64_t blocks_early = static_cast<int64_t>(wire->nEpoch) * consensus.nDSLEpochInterval - static_cast<int64_t>(wire_tip);
                unread = blocks_early >= 1 && blocks_early <= static_cast<int64_t>(consensus.nDSLEpochInterval) &&
                         VouchDSLEarlyResponseCopy(pfrom.GetId(), *wire, blocks_early, uint256{});
            }
            if (unread) {
                dsl::RecordPerf(perf_epoch, perf_base, dsl::PerfMetric::DUPLICATE_RESPONSE_UNDECODED);
                return;
            }
        }
        dsl::CPoSeServiceResponse resp;
        dsl::PerfTimer decode_timer(perf_epoch, perf_base, dsl::PerfMetric::DECODE_RESPONSE);
        if (!ReadDSLMessage(vRecv, pfrom.GetId(), msg_type, resp)) return;
        decode_timer.Stop();
        note_seen(resp.nEpoch);
        const auto [base, tip] = WITH_LOCK(cs_main, return std::make_pair(epoch_base(resp.nEpoch), m_chainman.ActiveChain().Height()));
        if (base != nullptr && consensus.nDSLEpochInterval > 0 && m_mn_sync.IsBlockchainSynced()) {
            const uint32_t tip_epoch = static_cast<uint32_t>(std::max(tip, 0)) / static_cast<uint32_t>(consensus.nDSLEpochInterval);
            // The base may already be connected while BeginEpoch is still
            // queued. Keep only the chain's current epoch in the existing
            // bounded hold; its drain retains the normal signature checks.
            // Recheck under the hold lock so an entry cannot land after the
            // tick has already drained this epoch.
            if (resp.nEpoch == tip_epoch) {
                const auto dmn = m_dmnman->GetListForBlock(base).GetMN(resp.proTxHash);
                if (dmn == nullptr) return;
                if (HoldDSLEarlyResponse(pfrom.GetId(), resp, tip_epoch, /*blocks_early=*/0,
                                        DSLEarlyResponsesMax(m_dsl_budget_mn_count), base->GetBlockHash(),
                                        &dmn->pdmnState->pubKeyOperator.Get())) {
                    return;
                }
            }
        }
        if (base == nullptr && consensus.nDSLEpochInterval > 0) {
            // Early. A masternode announces on the tick of the block that opens
            // the epoch, and its announcement can outrun that block to a peer --
            // by one block on a lab with sub-second relay, and by several when
            // the peer is still connecting a burst: on 2026-09-11 the first node
            // to reach a base announced while five of its six peers were 5-10
            // blocks behind, and every one of them lost that announcement, since
            // the hold covered exactly one block and the flood forwards a copy
            // once, so a rejection here is final for the epoch. Held, not
            // rejected, for anything up to one epoch ahead: the drain in
            // ProcessDSLTick processes it once the base connects. Nothing is
            // verified until the base block exists, so what bounds the hold,
            // and who gives way when it is full, is HoldDSLEarlyResponse.
            const int64_t base_height = static_cast<int64_t>(resp.nEpoch) * consensus.nDSLEpochInterval;
            const int64_t blocks_early = base_height - static_cast<int64_t>(tip);
            if (blocks_early >= 1 && blocks_early <= static_cast<int64_t>(consensus.nDSLEpochInterval)) {
                const uint32_t tip_epoch = static_cast<uint32_t>(std::max(tip, 0)) / static_cast<uint32_t>(consensus.nDSLEpochInterval);
                HoldDSLEarlyResponse(pfrom.GetId(), resp, tip_epoch, blocks_early,
                                     DSLEarlyResponsesMax(m_dsl_budget_mn_count));
                return;
            }
        }
        // The retention window before the list of the epoch's base: ProcessResponse refuses an aged-out epoch anyway,
        // and building an old list replays diffs back to a snapshot. Asked of the manager's own epoch, not the tip's.
        const bool aged_out = base != nullptr && m_dslman->ResponseAgedOut(resp.nEpoch);
        if (aged_out) {
            LogPrint(BCLog::DSL, "DSL -- announcement by %s for epoch %u refused before the list build: aged out\n",
                     resp.proTxHash.ToString(), resp.nEpoch);
        }
        // the duplicate check inside ProcessResponse is what terminates the flood
        bool accepted{false};
        if (base != nullptr && !aged_out) {
            const auto list = m_dmnman->GetListForBlock(base);
            RefreshDSLView(resp.nEpoch, base, list); // the scan's view, where the list is resolved anyway
            accepted = m_dslman->ProcessResponse(resp, list, base->GetBlockHash());
        }
        LogPrint(BCLog::NET, "DSL -- poseresp epoch=%d proTx=%s accepted=%d, peer=%d\n",
                 resp.nEpoch, resp.proTxHash.ToString(), accepted, pfrom.GetId());
        if (accepted) {
            RelayDSLMessage(NetMsgType::POSERESPONSE, resp, pfrom.GetId());
        }
        return;
    }
    if (msg_type == NetMsgType::POSEREPORT) {
        // Reports are flooded without an inventory step, so each reaches this node
        // about as often as it has peers, and nearly all of those arrivals are
        // copies of a report the store already holds. AddReport drops a copy
        // without a word, but only after ReadDSLMessage has decompressed the
        // signature and checked its subgroup -- the largest cost this thread pays
        // while the flood runs. A payload that is, byte for byte, a report the
        // store holds would read to that same report and be refused there as a
        // duplicate, so it is dropped here, unread. Nothing else changes: the
        // budget has been charged above, the epoch's base is looked up as it
        // always was, and a payload that differs in any byte, is not exactly one
        // report long, or names an epoch the store would not look in goes down
        // the ordinary path below.
        const bool copy_timed{dsl::PerfEnabled()};
        const auto copy_start{copy_timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}};
        if (const auto wire = dsl::PeekReportWire(MakeUCharSpan(vRecv)); wire) {
            const CBlockIndex* wire_base = epoch_base(wire->nEpoch);
            if (wire_base != nullptr && m_dslman->Store().HaveIdenticalReport(*wire)) {
                const uint256 wire_base_hash = wire_base->GetBlockHash();
                dsl::RecordPerf(wire->nEpoch, wire_base_hash, dsl::PerfMetric::DUPLICATE);
                note_seen(wire->nEpoch);
                LogPrint(BCLog::NET, "DSL -- posereport epoch=%d target=%s accepted=%d, peer=%d\n",
                         wire->nEpoch, wire->targetProTxHash.ToString(), false, pfrom.GetId());
                // with the time this copy took from the start of the report's handling above
                dsl::RecordPerf(wire->nEpoch, wire_base_hash, dsl::PerfMetric::DUPLICATE_UNDECODED,
                                copy_timed ? dsl::NanosSince(copy_start) : 0);
                return;
            }
        }
        dsl::CPoSeServiceReport report;
        dsl::PerfTimer decode_timer(perf_epoch, perf_base, dsl::PerfMetric::DECODE_REPORT);
        if (!ReadDSLMessage(vRecv, pfrom.GetId(), msg_type, report)) {
            dsl::RecordPerf(perf_epoch, perf_base, dsl::PerfMetric::DECODE_REFUSED);
            return;
        }
        decode_timer.Stop();
        note_seen(report.nEpoch);
        const CBlockIndex* base = epoch_base(report.nEpoch);
        if (base == nullptr) dsl::RecordPerf(perf_epoch, perf_base, dsl::PerfMetric::BASE_REFUSED);
        // The retention window before the list, as for the announcement above; refused the way the store refuses it.
        const bool aged_out = base != nullptr && m_dslman->ReportAgedOut(report.nEpoch);
        if (aged_out) {
            dsl::RecordPerf(report.nEpoch, base->GetBlockHash(), dsl::PerfMetric::REFUSED);
            LogPrint(BCLog::DSL, "DSL -- report by %s on %s for epoch %u refused before the list build: epoch aged out\n",
                     report.sentinelProTxHash.ToString(), report.targetProTxHash.ToString(), report.nEpoch);
        }
        bool accepted{false};
        if (base != nullptr && !aged_out) {
            const auto list = m_dmnman->GetListForBlock(base);
            RefreshDSLView(report.nEpoch, base, list); // the scan's view, where the list is resolved anyway
            const dsl::ScopedVerifyContext admit(dsl::VerifyContext::NET_ADMIT);
            accepted = m_dslman->ProcessReport(report, list, base->GetBlockHash(), consensus);
        }
        LogPrint(BCLog::NET, "DSL -- posereport epoch=%d target=%s accepted=%d, peer=%d\n",
                 report.nEpoch, report.targetProTxHash.ToString(), accepted, pfrom.GetId());
        if (accepted) {
            RelayDSLMessage(NetMsgType::POSEREPORT, report, pfrom.GetId());
        }
        return;
    }
    if (msg_type == NetMsgType::POSECOMMIT) {
        if (vRecv.size() > DSL_POSECOMMIT_MAX_SIZE) {
            Misbehaving(pfrom.GetId(), DSL_MSG_MISBEHAVING_UNREADABLE,
                        strprintf("oversized %s: %u bytes, at most %u", msg_type, vRecv.size(), DSL_POSECOMMIT_MAX_SIZE));
            return;
        }
        CPoSeServiceCommitment commitment;
        if (!ReadDSLMessage(vRecv, pfrom.GetId(), msg_type, commitment)) return;
        note_seen(commitment.nEpoch);
        // Of use only until its boundary block is connected here: after that it
        // can enter no block on this chain, nor help a peer build one.
        const CBlockIndex* base = epoch_base(commitment.nEpoch);
        const int64_t boundary = (static_cast<int64_t>(commitment.nEpoch) + 1) * consensus.nDSLEpochInterval;
        const int tip = WITH_LOCK(cs_main, return m_chainman.ActiveChain().Height());
        if (base == nullptr || boundary <= tip) {
            LogPrint(BCLog::DSL, "DSL -- signed commitment for epoch %u from peer=%d ignored: %s\n", commitment.nEpoch,
                     pfrom.GetId(), base == nullptr ? "its epoch base is not on this chain" : "its boundary block is already connected");
            return;
        }
        const uint256 msgHash = dsl::MakeServiceCommitmentTx(commitment).msgHash;
        // The duplicate check first: every peer forwards a copy, and only the
        // first one pays for the signature check. Only a commitment that passed
        // every check is remembered, and a refusal is not: the hash leaves the
        // signature out, so remembering a failure would let one copy carrying a
        // forged signature shut out the genuine commitment it was copied from.
        if (m_dslman->HasSignedCommitment(commitment.nEpoch, msgHash)) return;
        std::string reason;
        if (!CheckRelayedServiceCommitment(commitment, base, msgHash, reason)) {
            LogPrint(BCLog::DSL, "DSL -- signed commitment for epoch %u from peer=%d refused: %s\n", commitment.nEpoch,
                     pfrom.GetId(), reason);
            return;
        }
        if (m_dslman->StoreSignedCommitment(commitment, msgHash)) {
            LogPrint(BCLog::DSL, "DSL -- signed commitment for epoch %u (missed=%d, unobserved=%d) accepted from peer=%d, relaying\n",
                     commitment.nEpoch, commitment.CountMissed(), commitment.CountUnobserved(), pfrom.GetId());
            RelayDSLMessage(NetMsgType::POSECOMMIT, commitment, pfrom.GetId());
        }
        return;
    }

    // POSECHALLENGE: a targeted re-request. If we are a masternode and the
    // challenge names our current epoch, re-announce directly to the asker.
    dsl::CPoSeServiceChallenge challenge;
    if (!ReadDSLMessage(vRecv, pfrom.GetId(), msg_type, challenge)) return;
    if (m_mn_activeman == nullptr) return;
    // The epoch first: resolving our identity may walk the masternode list, and
    // a challenge naming the wrong epoch must not pay for that walk.
    if (challenge.nEpoch != m_dslman->CurrentEpoch()) return;
    // The re-announcement speaks for the epoch, so who we are comes from the
    // epoch base's list, as in ProcessDSLTick: the list the asker checks it
    // against. On it, or the epoch has nothing for us; and still registered at
    // the tip. The answer is signed for that same epoch and base or not at all
    // (AnnounceLivenessFor, below): the tick's BeginEpoch may move the manager
    // on meanwhile, from the validation thread.
    const CBlockIndex* const challenge_base = epoch_base(challenge.nEpoch);
    if (challenge_base == nullptr) return;
    const uint256 challenge_base_hash = challenge_base->GetBlockHash();
    const auto base_list = m_dmnman->GetListForBlock(challenge_base);
    const uint256 myProTxHash = dsl::ResolveOwnProTxHash(base_list, m_mn_activeman->GetProTxHash(),
                                                         m_mn_activeman->GetPubKey());
    if (myProTxHash.IsNull() || !base_list.HasMN(myProTxHash)) return;
    if (!m_dmnman->GetListAtChainTip().HasMN(myProTxHash)) return;
    {
        // a node holding its announcement back must not leak it through a
        // targeted re-request either
        const int tipHeight = WITH_LOCK(cs_main, return m_chainman.ActiveChain().Height());
        const uint32_t tipPos = consensus.nDSLEpochInterval > 0
            ? static_cast<uint32_t>(tipHeight) % static_cast<uint32_t>(consensus.nDSLEpochInterval)
            : 0;
        if (DslFaultHolds(dsl::FaultKind::RESPONSE_DROP, dsl::FaultKind::RESPONSE_DELAY, tipPos, /*normalOffset=*/0,
                          tipHeight, "challenge re-announcement")) {
            return;
        }
    }
    const auto ann = m_dslman->AnnounceLivenessFor(challenge.nEpoch, challenge_base_hash, myProTxHash,
                                                   [this](const uint256& hash) {
                                                       return m_mn_activeman->Sign(hash, /*is_legacy=*/false);
                                                   });
    if (!ann) return; // the manager is no longer on that epoch and base: no answer for another one
    const CNetMsgMaker msgMaker(pfrom.GetCommonVersion());
    m_connman.PushMessage(&pfrom, msgMaker.Make(NetMsgType::POSERESPONSE, *ann));
    // the bytes just sent: the DSL serializers do not depend on the stream version, so they are the key's; noted with
    // the generation read before the send
    CDataStream wire{SER_NETWORK, PROTOCOL_VERSION};
    wire << *ann;
    m_dsl_seen.NoteSent(dsl::SeenTable::Key(NetMsgType::POSERESPONSE, MakeUCharSpan(wire)), ann->nEpoch, {pfrom.GetId()},
                        seen_generation);
}

bool PeerManagerImpl::DslFaultHolds(dsl::FaultKind drop, dsl::FaultKind delay, uint32_t pos, uint32_t normalOffset,
                                    int height, const char* what)
{
    if (m_faultinjector == nullptr || !m_faultinjector->Enabled()) return false;
    if (const auto fault = m_faultinjector->Apply(drop, height)) {
        LogPrintf("FAULTINJECT %s withheld at height %d: fault %d (%s), expires at %d\n", what, height, fault->id,
                  fault->scenarioId, fault->expiryHeight);
        return true;
    }
    if (const auto held = m_faultinjector->Active(delay, height); held && pos < normalOffset + held->param) {
        // counted as acting only while it actually holds the action back
        m_faultinjector->Apply(delay, height);
        LogPrintf("FAULTINJECT %s delayed at height %d (epoch position %d, releases at %d): fault %d (%s)\n", what,
                  height, pos, normalOffset + held->param, held->id, held->scenarioId);
        return true;
    }
    return false;
}

bool PeerManagerImpl::HoldDSLEarlyResponse(NodeId from, const dsl::CPoSeServiceResponse& resp, uint32_t tip_epoch, int64_t blocks_early,
                                         size_t hold_max, const uint256& connected_base, const CBLSPublicKey* connected_operator)
{
    LOCK(m_dsl_early_mutex);
    if (!connected_base.IsNull() && m_dslman->CurrentEpoch() == resp.nEpoch &&
        m_dslman->CurrentEpochHash() == connected_base) {
        return false;
    }

    // The global bound lives here, not on the tick: a node that is not yet
    // masternode-synced keeps connecting blocks while ProcessDSLTick returns
    // before it drains anything, so the tick cannot be what stops this map
    // from keying one more epoch at every boundary the tip crosses. An early
    // announcement can name the tip's epoch before its tick, or the next,
    // so any other key is stale -- left from a boundary the tip has passed,
    // or from a reorg that abandoned the base it was signed for -- and goes,
    // with a note:
    // those announcements were never judged, which on a node that could not
    // judge is the right outcome.
    for (auto it = m_dsl_early_responses.begin(); it != m_dsl_early_responses.end();) {
        if (it->first < tip_epoch || it->first > tip_epoch + 1) {
            LogPrint(BCLog::NET, "DSL -- %d held announcement(s) for epoch %d discarded, stale before any tick drained them\n",
                     it->second.held.size(), it->first);
            it = m_dsl_early_responses.erase(it);
        } else {
            ++it;
        }
    }

    auto& epoch = m_dsl_early_responses[resp.nEpoch];
    auto& held = epoch.held;
    auto& vouchers = epoch.vouchers;
    const auto log_outcome = [&](const std::string& outcome) {
        if (!connected_base.IsNull()) {
            LogPrint(BCLog::DSL, "DSL -- poseresp epoch=%d proTx=%s arrived before its local epoch tick, %s, peer=%d\n",
                     resp.nEpoch, resp.proTxHash.ToString(), outcome, from);
            return;
        }
        LogPrint(BCLog::NET, "DSL -- poseresp epoch=%d proTx=%s arrived %d block(s) before its base block, %s, peer=%d\n",
                 resp.nEpoch, resp.proTxHash.ToString(), blocks_early, outcome, from);
    };
    const auto vouch = [&](DSLEarlyResponse& entry) {
        if (std::find(entry.vouchers.begin(), entry.vouchers.end(), from) != entry.vouchers.end()) return;
        if (entry.vouchers.size() >= DSL_EARLY_VOUCHERS_MAX) return;
        entry.vouchers.push_back(from);
        ++vouchers[from];
    };

    // A copy of something already held. The flood forwards each announcement
    // once per peer, so a genuine one arrives from several, and every one of
    // them joins its vouchers -- which is also why a repeat costs a flooder
    // nothing and buys it nothing.
    const auto same = std::find_if(held.begin(), held.end(), [&resp](const DSLEarlyResponse& entry) {
        return entry.resp.proTxHash == resp.proTxHash && entry.resp.sig == resp.sig;
    });
    if (same != held.end()) {
        // A pre-base copy has not been verified. Only reuse verification for
        // this same connected base; otherwise verify before adding its relayer
        // and promote the entry so pre-base taint cannot discard it at drain.
        if (!connected_base.IsNull() && same->connected_base != connected_base) {
            if (connected_operator == nullptr ||
                !dsl::VerifyChallengeResponse(resp.sig, *connected_operator, connected_base, resp.proTxHash)) {
                log_outcome("refused (not signed for the connected base)");
                return true;
            }
            same->connected_base = connected_base;
        }
        vouch(*same);
        log_outcome(strprintf("already held, vouched for by %d peer(s)", same->vouchers.size()));
        return true;
    }

    // A connected-base tag records what we observed, not what the signature
    // signed: an honest old-base response may arrive only after a rebase. Verify
    // a new connected-base entry before holding it, without tainting its peer on
    // failure. Duplicates already verified for this base need no second check.
    // The entry budget already covers this BLS work; the drain still uses the normal
    // ProcessResponse verification. Pre-base entries keep their existing rule.
    if (!connected_base.IsNull() &&
        (connected_operator == nullptr ||
         !dsl::VerifyChallengeResponse(resp.sig, *connected_operator, connected_base, resp.proTxHash))) {
        log_outcome("refused (not signed for the connected base)");
        return true;
    }

    // Who competes with the newcomer: nobody until the hold is full, and then
    // all of it. An earlier version of this function also made the entries
    // naming one masternode contest among themselves once that identity had
    // four distinct payloads. That bounded what the drain pays in signature
    // checks for a single identity -- and it cost more than it bought:
    // measured, four connections sending ONE message each could hold that
    // small contest and keep the masternode's real announcement out for good,
    // with no number of honest relayers able to help, and the same four
    // connections could do it to several masternodes at once. The bound it was
    // buying belongs at the message entry, per connection, where it also bounds
    // the flood that fills the hold in the first place (ChargeDSLMessageBudget);
    // what the drain pays is bounded by the peers that vouch (ProcessDSLTick),
    // and how many connections it takes to crowd honest entries out by the
    // size of the hold (DSLEarlyResponsesMax).
    if (held.size() < hold_max) {
        held.push_back({resp, connected_base, {}, {}, false, dsl::ResponseWireHash(resp)});
        vouch(held.back());
        log_outcome("held");
        return true;
    }
    std::vector<size_t> candidates;
    candidates.reserve(held.size());
    for (size_t i = 0; i < held.size(); ++i) candidates.push_back(i);

    // The weakest entry gives way, and an entry is worth what its live
    // vouchers pushed INTO THIS CONTEST: the one whose lightest voucher
    // delivered the most of the very entries being chosen among is the
    // weakest, and an entry no live peer vouches for any more is weaker than
    // all of them. That is the rule this branch started with -- the peer
    // holding the most of what we are choosing among gives way, so a flooder
    // can only ever displace itself -- with the two corrections the reviews
    // measured: a peer that disconnected stops counting, so a reconnect buys
    // nothing; and the count is taken inside the contested set, so what an
    // honest peer relays elsewhere can never make its entry the greedy one.
    // Deliberately not counted: how MANY peers vouch (two connections would
    // beat any honest newcomer, which always starts at one) and how old a
    // connection is (the attacker keeps its own connections up; an honest
    // relayer's age is an accident). Nothing here authenticates anything --
    // it charges a flooder for exactly what it pushed here.
    std::map<NodeId, size_t> in_set;
    for (size_t i : candidates) {
        for (NodeId id : held[i].vouchers) {
            if (vouchers.count(id) != 0) ++in_set[id];
        }
    }
    // no value = no live voucher = weakest of all; otherwise the lightest live
    // voucher's share of this contest, where more is weaker
    const auto share_of = [&in_set](const std::vector<NodeId>& ids) {
        std::optional<size_t> lightest;
        for (NodeId id : ids) {
            const auto it = in_set.find(id);
            if (it == in_set.end()) continue;
            if (!lightest.has_value() || it->second < *lightest) lightest = it->second;
        }
        return lightest;
    };
    const auto weaker = [](const std::optional<size_t>& a, const std::optional<size_t>& b) {
        if (!a.has_value() || !b.has_value()) return !a.has_value() && b.has_value();
        return *a > *b;
    };
    size_t weakest{candidates.front()};
    std::optional<size_t> weakest_share{share_of(held[weakest].vouchers)};
    for (size_t i : candidates) {
        const std::optional<size_t> s{share_of(held[i].vouchers)};
        if (weaker(s, weakest_share)) {
            weakest = i;
            weakest_share = s;
        }
    }
    // the newcomer as it would be held: one voucher, whose share of this
    // contest is what it already pushed here plus this one. On a tie the
    // incumbent stays, so a flooder cannot churn the hold.
    const std::optional<size_t> newcomer{(in_set.count(from) != 0 ? in_set.at(from) : 0) + 1};
    if (!weaker(weakest_share, newcomer)) {
        log_outcome("dropped (hold full, no entry pushed here by fewer)");
        return true;
    }
    const auto share_str = weakest_share.has_value() ? strprintf("%d of this contest", *weakest_share)
                                                     : std::string{"nothing live"};
    for (NodeId id : held[weakest].vouchers) {
        if (const auto voucher = vouchers.find(id); voucher != vouchers.end() && --voucher->second == 0) vouchers.erase(voucher);
    }
    held.erase(held.begin() + static_cast<std::ptrdiff_t>(weakest));
    held.push_back({resp, connected_base, {}, {}, false, dsl::ResponseWireHash(resp)});
    vouch(held.back());
    log_outcome(strprintf("held in place of one whose lightest voucher pushed %s", share_str));
    return true;
}

bool PeerManagerImpl::VouchDSLEarlyResponseCopy(NodeId from, const dsl::ResponseWire& wire, int64_t blocks_early,
                                                const uint256& connected_base)
{
    LOCK(m_dsl_early_mutex);
    // As in HoldDSLEarlyResponse: once the tick began this epoch on this base, a copy is processed directly.
    if (!connected_base.IsNull() && m_dslman->CurrentEpoch() == wire.nEpoch &&
        m_dslman->CurrentEpochHash() == connected_base) {
        return false;
    }
    const auto epoch = m_dsl_early_responses.find(wire.nEpoch);
    if (epoch == m_dsl_early_responses.end()) return false;
    auto& held = epoch->second.held;
    const auto same = std::find_if(held.begin(), held.end(),
                                   [&wire](const DSLEarlyResponse& entry) { return entry.wire_hash == wire.hash; });
    if (same == held.end()) return false;
    // For another connected base HoldDSLEarlyResponse checks the signature against it first, which needs it decoded.
    if (!connected_base.IsNull() && same->connected_base != connected_base) return false;
    // HoldDSLEarlyResponse's vouch rule, unchanged.
    if (std::find(same->vouchers.begin(), same->vouchers.end(), from) == same->vouchers.end() &&
        same->vouchers.size() < DSL_EARLY_VOUCHERS_MAX) {
        same->vouchers.push_back(from);
        ++epoch->second.vouchers[from];
    }
    // The line HoldDSLEarlyResponse writes for a copy, word for word: tests read it (DUPLICATE_RESPONSE_UNDECODED
    // counts that this one was not read).
    const std::string outcome = strprintf("already held, vouched for by %d peer(s)", same->vouchers.size());
    if (!connected_base.IsNull()) {
        LogPrint(BCLog::DSL, "DSL -- poseresp epoch=%d proTx=%s arrived before its local epoch tick, %s, peer=%d\n",
                 wire.nEpoch, wire.proTxHash.ToString(), outcome, from);
    } else {
        LogPrint(BCLog::NET, "DSL -- poseresp epoch=%d proTx=%s arrived %d block(s) before its base block, %s, peer=%d\n",
                 wire.nEpoch, wire.proTxHash.ToString(), blocks_early, outcome, from);
    }
    return true;
}

void PeerManagerImpl::ForgetDSLEarlyVoucher(NodeId id, int connected_height)
{
    const int64_t interval{std::max<int64_t>(m_chainparams.GetConsensus().nDSLEpochInterval, 1)};
    const bool lived_an_epoch{connected_height >= 0 &&
                              static_cast<int64_t>(m_best_height.load()) - connected_height >= interval};
    LOCK(m_dsl_early_mutex);
    for (auto& keyed : m_dsl_early_responses) {
        DSLEarlyEpoch& epoch = keyed.second;
        if (epoch.vouchers.erase(id) == 0) continue;
        // the id goes from the entries' live vouchers as well, so the per-entry
        // lists and `vouchers` say the same thing about who is still live;
        // `vouchers` is the per-peer tally the contest weighs, and an entry left
        // with no live voucher is an orphan, which is what gives way first
        for (DSLEarlyResponse& entry : epoch.held) {
            const auto it = std::remove(entry.vouchers.begin(), entry.vouchers.end(), id);
            if (it == entry.vouchers.end()) continue;
            entry.vouchers.erase(it, entry.vouchers.end());
            // The drain still has to know who it was. One flag for every departed
            // deliverer let a single bad signature from a peer that had left
            // skip every other orphan unchecked -- a genuine announcement from an
            // honest relayer that had also left went with it. Keeping every id
            // instead would let a connection loop mint identities, each worth a
            // signature check. So a connection keeps its own id only if it
            // lived an epoch: an inbound slot holds at most one of those per
            // epoch's hold, while anything faster shares one group.
            if (lived_an_epoch && entry.departed.size() < DSL_EARLY_VOUCHERS_MAX) {
                entry.departed.push_back(id);
            } else {
                entry.departed_shared = true;
            }
        }
    }
}

void PeerManagerImpl::ProcessDSLTick(const CBlockIndex* pindexNew, bool blockchain_synced, std::optional<uint64_t> obs_generation)
try
{
    // obs_generation: the generation of this tick's own event, taken at the event's start (UpdatedBlockTip). A rewind
    // or branch switch since its notification -- even one that connected this block again -- left it behind, and the
    // emission below then marks nothing.
    if (m_dslman == nullptr || m_dmnman == nullptr) return;
    const Consensus::Params& consensus = m_chainparams.GetConsensus();
    if (pindexNew->nHeight < consensus.nDSLActivationHeight) return;
    // The last block before the signing window: from here on an own report no longer waits for its first relay. One tick
    // can stand for several blocks, so any position outside the wait sends what is left, before anything below can end
    // the tick: the reports are signed and valid whether or not this node may still speak for the epoch.
    const uint32_t emit_pos{static_cast<uint32_t>(consensus.nDSLEpochInterval - consensus.nDSLEpochInterval / 4)};
    const uint32_t last_wait_pos{static_cast<uint32_t>(consensus.nDSLEpochInterval - consensus.nDSLEpochInterval / 8 - 1)};
    if (const uint32_t tick_pos{static_cast<uint32_t>(pindexNew->nHeight % consensus.nDSLEpochInterval)};
        tick_pos >= last_wait_pos || tick_pos < emit_pos) {
        RelayWaitingDSLReports(m_dsl_waiting.TakeAll());
    }
    if (!blockchain_synced) {
        LogPrint(BCLog::NET, "DSL -- tick at height %d skipped, masternode sync not finished\n", pindexNew->nHeight);
        return;
    }

    const uint32_t interval{static_cast<uint32_t>(consensus.nDSLEpochInterval)};
    const uint32_t epoch = static_cast<uint32_t>(pindexNew->nHeight) / interval;
    const CBlockIndex* pindexBase = pindexNew->GetAncestor(static_cast<int>(epoch * interval));
    if (pindexBase == nullptr) return;
    // A queued tick can belong to a base that a reorg already disconnected.
    // Leave the hold for the active base's tick instead of draining new-base
    // announcements against that obsolete callback.
    if (WITH_LOCK(cs_main, return m_chainman.ActiveChain()[pindexBase->nHeight]) != pindexBase) return;
    const uint32_t pos = static_cast<uint32_t>(pindexNew->nHeight) % interval;
    // The store forgets in BeginEpoch on a reorg, and the seen table follows it: the window keeps a relay from reading
    // the bits, and a note from writing them, between the two (pose_service_seen.h). A later take of the same bytes
    // is then sent to every peer, which may have forgotten them as well.
    const auto change = [&] {
        const dsl::SeenTable::ForgetWindow seen_window{m_dsl_seen};
        const auto c = m_dslman->BeginEpoch(epoch, pindexBase->GetBlockHash());
        if (c == dsl::CPoSeServiceManager::EpochChange::Rebased || c == dsl::CPoSeServiceManager::EpochChange::Rewound) {
            m_dsl_seen.ForgetFrom(epoch);
        }
        return c;
    }();

    // A reorg changed this epoch's base block (Rebased) or moved the tip back
    // across a boundary into it (Rewound): the manager discarded the stale
    // responses and reports, so re-run every once-per-epoch action against the
    // new base. Treat the epoch as a warm-up as well -- the announcements from
    // before the reorg are gone, and judging the freshly-cleared set would
    // report honest nodes MISSED. The next full epoch is observed normally.
    if (change == dsl::CPoSeServiceManager::EpochChange::Rebased ||
        change == dsl::CPoSeServiceManager::EpochChange::Rewound) {
        m_dsl_last_announced_epoch = -1;
        m_dsl_last_emitted_epoch = -1;
        m_dsl_last_signed_epoch = -1;
        m_dsl_signed_msg_hash.SetNull();
        m_dsl_signed_quorum_hash.SetNull();
        m_dsl_warmup_epoch = epoch;
        LogPrint(BCLog::NET, "DSL -- epoch %d %s by a reorg, re-observing as warm-up\n", epoch,
                 change == dsl::CPoSeServiceManager::EpochChange::Rewound ? "rewound" : "rebased");
    }

    // A start or restart part-way through an epoch cannot judge it: the
    // announcements before this node arrived are gone, and reporting them
    // MISSED would be false. Mark the in-progress epoch a warm-up once, on the
    // first tick of this process.
    if (m_dsl_first_tick) {
        m_dsl_first_tick = false;
        if (pos != 0) {
            m_dsl_warmup_epoch = epoch;
            LogPrint(BCLog::NET, "DSL -- entered epoch %d mid-way (pos %d), treating as warm-up\n", epoch, pos);
        }
    }

    // Announcements held back because they arrived before this epoch's base
    // block did (ProcessDSLMessage): the base is connected now, so they are
    // processed and, if accepted, relayed -- what the flood would have done
    // had they come one block later. Holds for earlier epochs go with them;
    // every node drains, the miner included, since the pool lives there too.
    {
        std::vector<DSLEarlyResponse> early;
        {
            LOCK(m_dsl_early_mutex);
            for (auto it = m_dsl_early_responses.begin(); it != m_dsl_early_responses.end();) {
                if (it->first < epoch) {
                    it = m_dsl_early_responses.erase(it);
                } else if (it->first == epoch) {
                    early = std::move(it->second.held);
                    it = m_dsl_early_responses.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (!early.empty()) {
            const auto list_at_base = m_dmnman->GetListForBlock(pindexBase);
            // What bounds the drain is the peers, not the hold. An entry naming a
            // masternode on the list costs a signature check; one naming anything
            // else is refused before any -- cheaply, though not for free, which a
            // full hold of such entries still pays once per entry. So the entries
            // are checked most-vouched first -- a genuine announcement comes
            // through many peers -- and a bad signature makes everyone who
            // delivered it untrusted for the rest of this drain: a listed entry
            // delivered only by untrusted peers is not checked at all. "Everyone"
            // is the live vouchers, the departed ones that lived an epoch, each by
            // its own id, and the shared group of shorter-lived departures
            // (ForgetDSLEarlyVoucher). Each check either accepts (at most once
            // per masternode) or taints at least one id not tainted before, or
            // the shared group once, so the checks number at most the list plus
            // the ids kept here (live vouchers, and departed ones that lived an
            // epoch -- on a chain that advances normally, about one per slot per
            // hold, though nothing counts that separately) plus one, however
            // full the hold --
            // and at most once more per masternode whose genuine copy the message
            // thread accepts while this runs, since a later entry for it is a
            // duplicate and refused before any check. Entries verified for this
            // connected base bypass relayer taint and never add to it: their
            // normal ProcessResponse check accepts at most once per masternode,
            // and later duplicates are refused before signature verification.
            //
            // Honest peers never deliver a bad signature early -- they relay only
            // what they verified -- except across a reorg that moved the base
            // (Rebased), where honest announcements in flight were signed against
            // the old one. What that costs is entries delivered by nobody else,
            // skipped for this epoch on this node; nobody is scored for it. The
            // attacks it leaves: to be every one of the DSL_EARLY_VOUCHERS_MAX
            // first deliverers of a genuine announcement and to have delivered a
            // bad signature as well; or to share the short-lived group with an
            // honest relayer that delivered a genuine announcement alone and
            // disconnected within an epoch of connecting.
            std::stable_sort(early.begin(), early.end(), [](const DSLEarlyResponse& a, const DSLEarlyResponse& b) {
                return a.vouchers.size() + a.departed.size() > b.vouchers.size() + b.departed.size();
            });
            std::set<NodeId> untrusted;
            bool shared_untrusted{false};
            const auto in_shared_group = [](const DSLEarlyResponse& entry) {
                // an entry always had a first deliverer; one with no id left in
                // either list is treated as the shared group, whatever the reason
                return entry.departed_shared || (entry.vouchers.empty() && entry.departed.empty());
            };
            size_t accepted_count{0};
            size_t refused_count{0};
            size_t skipped_count{0};
            for (const auto& held : early) {
                // A response received while its old base was connected can be
                // legitimate across a rebase. Discard it without tainting peers
                // that also delivered announcements for the new active base.
                if (!held.connected_base.IsNull() && held.connected_base != pindexBase->GetBlockHash()) continue;
                // This entry was verified against the active base on insert
                // (or on a connected-base duplicate). Pre-base old signatures
                // can taint its relayer, but cannot invalidate that verification.
                const bool connected_verified{held.connected_base == pindexBase->GetBlockHash()};
                const bool listed{list_at_base.HasMN(held.resp.proTxHash)};
                if (listed && !connected_verified) {
                    const auto is_untrusted = [&untrusted](NodeId id) { return untrusted.count(id) != 0; };
                    const bool untrusted_only{
                        std::all_of(held.vouchers.begin(), held.vouchers.end(), is_untrusted) &&
                        std::all_of(held.departed.begin(), held.departed.end(), is_untrusted) &&
                        (!in_shared_group(held) || shared_untrusted)};
                    if (untrusted_only) {
                        ++skipped_count;
                        continue;
                    }
                }
                const bool held_accepted{m_dslman->ProcessResponse(held.resp, list_at_base, pindexBase->GetBlockHash())};
                dsl::TestProcessDelay(); // -dsltestprocessdelay: the check of a held announcement costs this much more
                if (held_accepted) {
                    ++accepted_count;
                    RelayDSLMessage(NetMsgType::POSERESPONSE, held.resp, /*skip_id=*/-1);
                } else if (listed && !connected_verified && !m_dslman->HasResponded(held.resp.proTxHash)) {
                    // A listed masternode, not a duplicate: the signature did not
                    // verify. Asked after the refusal and not before it, because
                    // the message thread can accept the genuine copy of this
                    // masternode meanwhile, and that refusal says nothing about
                    // the peers here.
                    ++refused_count;
                    if (in_shared_group(held)) shared_untrusted = true;
                    untrusted.insert(held.vouchers.begin(), held.vouchers.end());
                    untrusted.insert(held.departed.begin(), held.departed.end());
                }
            }
            LogPrint(BCLog::NET, "DSL -- %d of %d held announcement(s) for epoch %d accepted once its base block connected " /* Continued */
                                 "(%d refused for a bad signature, %d skipped: vouched for only by peers that delivered one)\n",
                     accepted_count, early.size(), epoch, refused_count, skipped_count);
        }
    }
    // only a listed masternode announces and reports
    if (m_mn_activeman == nullptr) return;
    // Every epoch-bound step below -- our own identity, our announcement, the
    // targets we probe and our reports -- works from the epoch base's list, the
    // one the receivers (ProcessDSLMessage) and the aggregation judge against.
    // The assignment counts only the valid, confirmed masternodes of a list, so
    // a tip list that moved since the base (a PoSe ban, ProUpRevTx, a revival, a
    // new confirmation, a spent collateral) names other sentinels than the ones
    // the network checks for: an assigned sentinel would stay silent and its
    // target lose the observation, an unassigned one would be refused.
    const auto mn_list = m_dmnman->GetListForBlock(pindexBase);
    const uint256 myProTxHash = dsl::ResolveOwnProTxHash(mn_list, m_mn_activeman->GetProTxHash(),
                                                         m_mn_activeman->GetPubKey());
    if (myProTxHash.IsNull()) {
        LogPrint(BCLog::NET, "DSL -- tick at height %d skipped, this node is not a registered masternode\n",
                 pindexNew->nHeight);
        return;
    }
    // On the base's list, or the epoch has nothing for us (a masternode
    // registered since speaks from the next epoch on); and still registered at
    // the tip, or we no longer speak for the epoch.
    if (!mn_list.HasMN(myProTxHash)) {
        LogPrint(BCLog::DSL, "DSL -- tick at height %d skipped, not on epoch %d's base list\n", pindexNew->nHeight,
                 epoch);
        return;
    }
    if (!m_dmnman->GetListAtChainTip().HasMN(myProTxHash)) return;
    const auto signer = [this](const uint256& hash) {
        return m_mn_activeman->Sign(hash, /*is_legacy=*/false);
    };

    // announce our own liveness once per epoch, and flood it. An injected
    // response fault is consulted before the epoch is marked announced, so a
    // fault that expires or is cleared mid-epoch lets the next tick announce:
    // recovery is the next block, not the next epoch.
    if (m_dsl_last_announced_epoch.load() != static_cast<int64_t>(epoch) &&
        !DslFaultHolds(dsl::FaultKind::RESPONSE_DROP, dsl::FaultKind::RESPONSE_DELAY, pos, /*normalOffset=*/0,
                       pindexNew->nHeight, "liveness announcement") &&
        m_dsl_last_announced_epoch.exchange(epoch) != static_cast<int64_t>(epoch)) {
        const auto ann = m_dslman->AnnounceLiveness(myProTxHash, signer);
        LogPrint(BCLog::NET, "DSL -- announcing liveness for epoch %d\n", epoch);
        if (m_dslman->ProcessResponse(ann, mn_list, pindexBase->GetBlockHash())) {
            RelayDSLMessage(NetMsgType::POSERESPONSE, ann, /*skip_id=*/-1);
        }
    }

    // at the cutoff, turn what we saw -- and did not see -- into signed reports,
    // unless this epoch is a warm-up we cannot fairly judge
    if (pos >= interval - interval / 4 &&
        static_cast<int64_t>(epoch) != m_dsl_warmup_epoch.load() &&
        m_dsl_last_emitted_epoch.load() != static_cast<int64_t>(epoch) &&
        !DslFaultHolds(dsl::FaultKind::REPORT_DROP, dsl::FaultKind::REPORT_DELAY, pos,
                       /*normalOffset=*/interval - interval / 4, pindexNew->nHeight, "sentinel reports") &&
        m_dsl_last_emitted_epoch.exchange(epoch) != static_cast<int64_t>(epoch)) {
        // Tests only: the emission reserved, the observation copy not made yet; no lock is held here.
        if (const auto hook = g_dsl_emit_test_hook.load()) hook();
        const auto reports = m_dslman->EmitReports(mn_list, myProTxHash, signer, consensus);
        // Every masternode emits on the same block. So that their reports do not reach every node at once, each report's
        // first relay waits for its place in the spread; the block before the signing sends what still waits (below).
        const std::chrono::seconds spread{pos < last_wait_pos ? dsl::EmitSpread() : 0s};
        const auto now = dsl::WaitingReports::Clock::now();
        LogPrint(BCLog::NET, "DSL -- emitting %d sentinel reports for epoch %d, spread over %d s\n", reports.size(), epoch,
                 spread.count());
        for (const auto& report : reports) {
            if (!m_dslman->ProcessReport(report, mn_list, pindexBase->GetBlockHash(), consensus)) continue;
            if (spread > 0s) {
                m_dsl_waiting.Add({now + dsl::EmitOffset(pindexBase->GetBlockHash(), report, spread), pindexBase->GetBlockHash(), report});
            } else {
                RelayDSLMessage(NetMsgType::POSEREPORT, report, /*skip_id=*/-1);
            }
        }
        // This node's own observation of the epoch is done: its reports emitted and kept by this very tick.
        // The wave window may open (DSLWaveWindow), unless a rewind or branch switch came since this tick's event
        // was queued. A later tick never marks it: after a rewind that kept the base, the window stays shut.
        if (obs_generation) m_dsl_obs->Publish(*obs_generation, epoch, pindexBase->GetBlockHash());
    }

    // once the reports have had time to pool, a member of the attesting quorum
    // aggregates them and asks the quorum to threshold-sign the bitfield. The
    // signing quorum is selected deterministically against the epoch base, so
    // every member -- and later the miner -- names the same one.
    // Not exchange(): the signing quorum can still be loading when the offset
    // is first reached, and marking the epoch signed on that first look would
    // spend the window on one failed attempt. The flag is set only once
    // signing actually starts, so a transient quorum-state delay is retried
    // on the next block instead of losing the epoch's commitment. A complete
    // candidate has the three blocks of the window for that; an incomplete one
    // is held until the last block (below), so it gets one attempt there.
    bool signed_this_tick{false};
    if (pos >= interval - interval / 8 &&
        static_cast<int64_t>(epoch) != m_dsl_warmup_epoch.load() &&
        m_dsl_last_signed_epoch.load() != static_cast<int64_t>(epoch) &&
        !DslFaultHolds(dsl::FaultKind::COMMITMENT_SKIP, dsl::FaultKind::_COUNT, pos,
                       /*normalOffset=*/0, pindexNew->nHeight, "commitment signing")) {
        const int boundaryHeight = static_cast<int>((epoch + 1) * interval);
        const auto llmqType = llmq::GetChainLocksLLMQType(consensus, boundaryHeight);
        const auto llmq_params_opt = Params().GetLLMQ(llmqType);
        if (llmq_params_opt.has_value()) {
            // The same selection the block rule re-derives; sharing the hash is
            // what keeps the two from drifting into a commitment the network
            // signs and then refuses.
            const auto quorum = llmq::SelectQuorumForSigning(
                *llmq_params_opt, m_chainman.ActiveChain(), *m_llmq_ctx->qman,
                ServiceCommitmentQuorumSelectionHash(epoch),
                /*signHeight=*/pindexBase->nHeight);
            if (quorum != nullptr) {
                // Only a member of the selected quorum signs it. For a 60-of-N
                // quorum that leaves most of the network out, and a non-member
                // would fail AsyncSignIfMember on every block of the window
                // while rebuilding the commitment each time for nothing.
                // Membership is fixed for the epoch, so a non-member has nothing
                // to sign -- retire the epoch here rather than retry it. This
                // mirrors AsyncSignIfMember's own IsValidMember gate.
                if (!quorum->IsValidMember(myProTxHash)) {
                    m_dsl_last_signed_epoch = epoch;
                    m_dsl_signed_msg_hash.SetNull();
                    m_dsl_signed_quorum_hash.SetNull();
                    LogPrint(BCLog::DSL, "DSL -- not in the signing quorum for epoch %d, nothing to sign\n", epoch);
                } else {
                    dsl::PerfTimer signing_timer(epoch, pindexBase->GetBlockHash(), dsl::PerfMetric::SIGNING_BUILD);
                    const auto candidate = dsl::BuildServiceCommitmentTx(
                        epoch, pindexBase->GetBlockHash(), llmqType, quorum->qc->quorumHash,
                        m_dslman->Store().GetReportsForEpoch(epoch),
                        m_dmnman->GetListForBlock(pindexBase), consensus);
                    signing_timer.Stop();
                    // Here AsyncSignIfMember can only fail if the signing session
                    // did not start (quorum state still loading); only a true
                    // return retires the epoch, so a transient delay is retried
                    // on the next block instead of losing the commitment.
                    // A late report can turn an unobserved target into a verdict,
                    // changing the hash that this member can sign only once. Give
                    // that pool until the last epoch block to fill; genuine outages
                    // must still be signed as unobserved at the deadline.
                    const bool wait_for_reports = m_chainparams.NetworkIDString() != CBaseChainParams::REGTEST ||
                                                  gArgs.GetBoolArg("-dslsignwait", true);
                    const int unobserved = candidate.commitment.CountUnobserved();
                    if (wait_for_reports && unobserved > 0 && pos < interval - 1) {
                        LogPrint(BCLog::DSL, "DSL -- holding commitment signing for epoch %d at position %d, unobserved=%d\n",
                                 epoch, pos, unobserved);
                    } else if (m_llmq_ctx->sigman->AsyncSignIfMember(llmqType, *m_llmq_ctx->shareman,
                                                              candidate.commitment.GetRequestId(),
                                                              candidate.msgHash, quorum->qc->quorumHash)) {
                        m_dsl_last_signed_epoch = epoch;
                        m_dsl_signed_msg_hash = candidate.msgHash;
                        m_dsl_signed_quorum_hash = quorum->qc->quorumHash;
                        signed_this_tick = true;
                        m_dslman->RememberSigningCandidate(candidate.commitment, candidate.msgHash);
                        LogPrint(BCLog::DSL, "DSL -- asked quorum %s to sign epoch %d (format v%d), missed=%d, unobserved=%d\n",
                                 quorum->qc->quorumHash.ToString(), epoch, candidate.commitment.nVersion,
                                 candidate.commitment.CountMissed(), candidate.commitment.CountUnobserved());
                    } else {
                        LogPrint(BCLog::DSL, "DSL -- sign start failed for epoch %d, retrying next block\n", epoch);
                    }
                }
            } else {
                // quorum still loading: flag left unset, retried next block. Was
                // silent; a whole window of these is how an epoch loses its
                // commitment without a trace.
                LogPrint(BCLog::DSL, "DSL -- no signing quorum selectable yet for epoch %d at height %d, retrying next block\n",
                         epoch, pindexNew->nHeight);
            }
        } else {
            LogPrint(BCLog::DSL, "DSL -- the ChainLock profile at the boundary of epoch %d is not registered here; nothing can sign it\n",
                     epoch);
        }
    }

    // Once the quorum's signature is recovered, a member that asked for it
    // relays the exact commitment that was signed. The block producer rebuilds
    // the commitment from its own pool, and a pool that took in reports after the
    // signing offset -- or missed some -- builds different bytes that the
    // signature does not cover. Consensus checks the signature, not the pool,
    // so the quorum's own commitment is what that producer needs. Tried on every
    // tick from the signing offset to the boundary; only the first success
    // relays (StoreSignedCommitment), and a node receiving it relays it on once.
    //
    // Until the signature is recovered, a member that asked for it asks again
    // on every later tick of the window, for exactly the hash it signed. Members
    // sign on different ticks -- a complete pool at the offset, a pool that
    // filled a block later, or the deadline -- and a signing session drops its
    // shares after SESSION_NEW_SHARES_TIMEOUT (60 s) without a new one, while a
    // member never signs the same request twice on its own. Two groups further
    // apart than that would never hold each other's shares at once, and the
    // epoch would end without a signature unless one group reached the
    // threshold by itself. Asking again re-creates and re-announces this node's
    // share, so the earlier group's shares meet the later group's. Same hash
    // only: the vote is cast, and a different one is neither asked for nor
    // accepted (allowDiffMsgHashSigning stays false).
    if (pos >= interval - interval / 8) {
        const int boundaryHeight = static_cast<int>((epoch + 1) * interval);
        const auto llmqType = llmq::GetChainLocksLLMQType(consensus, boundaryHeight);
        CPoSeServiceCommitment probe;
        probe.nEpoch = epoch;
        probe.epochBlockHash = pindexBase->GetBlockHash();
        llmq::CRecoveredSig recSig;
        if (m_llmq_ctx->sigman->GetRecoveredSigForId(llmqType, probe.GetRequestId(), recSig)) {
            if (auto signed_commitment = m_dslman->SigningCandidate(epoch, recSig.getMsgHash())) {
                signed_commitment->quorumSig = recSig.sig.Get();
                if (m_dslman->StoreSignedCommitment(*signed_commitment, recSig.getMsgHash())) {
                    LogPrint(BCLog::DSL, "DSL -- relaying the commitment the quorum signed for epoch %d (missed=%d, unobserved=%d)\n",
                             epoch, signed_commitment->CountMissed(), signed_commitment->CountUnobserved());
                    RelayDSLMessage(NetMsgType::POSECOMMIT, *signed_commitment, /*skip_id=*/-1);
                }
            }
        } else if (!signed_this_tick &&
                   m_dsl_last_signed_epoch.load() == static_cast<int64_t>(epoch) &&
                   !m_dsl_signed_msg_hash.IsNull()) {
            if (m_llmq_ctx->sigman->AsyncSignIfMember(llmqType, *m_llmq_ctx->shareman, probe.GetRequestId(),
                                                      m_dsl_signed_msg_hash, m_dsl_signed_quorum_hash,
                                                      /*allowReSign=*/true)) {
                LogPrint(BCLog::DSL, "DSL -- asked quorum %s to sign epoch %d again at position %d, no signature recovered yet\n",
                         m_dsl_signed_quorum_hash.ToString(), epoch, pos);
            } else {
                LogPrint(BCLog::DSL, "DSL -- could not ask quorum %s to sign epoch %d again at position %d\n",
                         m_dsl_signed_quorum_hash.ToString(), epoch, pos);
            }
        }
    }
} catch (const CoinbaseChainlockReadError& e) {
    LogPrintf("%s: local ChainLock history unavailable: %s\n", __func__, e.what());
    return;
}

void PeerManagerImpl::LogDiscouragedMasternode(const CNode& pnode, const std::string& reason) const
{
    const CNetAddr& address{pnode.addr};
    // A peer that a proxy reached by its name may have no address here, and a masternode may be registered without one
    if (!m_dmnman || !address.IsValid()) return;
    int masternodes{0};
    try {
        m_dmnman->GetListAtChainTip().ForEachMN(/*onlyValid=*/false, [&](const auto& dmn) {
            if (address == dmn.pdmnState->addr) ++masternodes;
        });
    } catch (const std::exception& e) {
        // SendMessages runs outside the dispatcher's try/catch: a list that cannot be read costs the line, not the thread
        LogPrint(BCLog::NET, "%s: Exception '%s' caught, peer=%d\n", __func__, e.what(), pnode.GetId());
    }
    if (masternodes == 0) return;
    const uint256 proTxHash{pnode.GetVerifiedProRegTxHash()};
    LogPrintf("Discouraging %s, the address of %d masternode(s), because of peer=%d (%s), score %s\n",
              address.ToStringAddr(), masternodes, pnode.GetId(),
              proTxHash.IsNull() ? "not verified" : "masternode " + proTxHash.ToString(), reason);
}

bool PeerManagerImpl::MaybeDiscourageAndDisconnect(CNode& pnode, Peer& peer)
{
    std::string reason;
    {
        LOCK(peer.m_misbehavior_mutex);

        // There's nothing to do if the m_should_discourage flag isn't set
        if (!peer.m_should_discourage) return false;

        peer.m_should_discourage = false;
        reason = peer.m_discourage_reason;
    } // peer.m_misbehavior_mutex

    if (pnode.HasPermission(NetPermissionFlags::NoBan)) {
        // We never disconnect or discourage peers for bad behavior if they have NetPermissionFlags::NoBan permission
        LogPrintf("Warning: not punishing noban peer %d!\n", peer.m_id);
        return false;
    }

    if (pnode.IsManualConn()) {
        // We never disconnect or discourage manual peers for bad behavior
        LogPrintf("Warning: not punishing manually connected peer %d!\n", peer.m_id);
        return false;
    }

    if (pnode.addr.IsLocal()) {
        // We disconnect local peers for bad behavior but don't discourage (since that would discourage
        // all peers on the same local address)
        LogPrint(BCLog::NET, "Warning: disconnecting but not discouraging %s peer %d!\n",
                 pnode.m_inbound_onion ? "inbound onion" : "local", peer.m_id);
        pnode.fDisconnect = true;
        return true;
    }

    // Normal case: Disconnect the peer only, but discourage all nodes sharing the address. Peers that share it (the
    // inbound ones that reach us through one Tor exit, say) are not the ones that misbehaved, and stay connected.
    LogPrint(BCLog::NET, "Disconnecting and discouraging peer %d!\n", peer.m_id);
    if (m_banman) {
        // Once: not again while the address is marked
        if (!m_banman->IsDiscouraged(pnode.addr)) LogDiscouragedMasternode(pnode, reason);
        m_banman->Discourage(pnode.addr);
    }
    pnode.fDisconnect = true;
    return true;
}

bool PeerManagerImpl::ProcessMessages(CNode* pfrom, std::atomic<bool>& interruptMsgProc)
{
    AssertLockHeld(g_msgproc_mutex);

    PeerRef peer = GetPeerRef(pfrom->GetId());
    if (peer == nullptr) return false;

    {
        LOCK(peer->m_getdata_requests_mutex);
        if (!peer->m_getdata_requests.empty()) {
            ProcessGetData(*pfrom, *peer, interruptMsgProc);
        }
    }

    {
        LOCK2(cs_main, g_cs_orphans);
        if (!peer->m_orphan_work_set.empty()) {
            ProcessOrphanTx(peer->m_orphan_work_set);
        }
    }

    if (pfrom->fDisconnect)
        return false;

    // this maintains the order of responses
    // and prevents m_getdata_requests to grow unbounded
    {
        LOCK(peer->m_getdata_requests_mutex);
        if (!peer->m_getdata_requests.empty()) return true;
    }

    {
        LOCK(g_cs_orphans);
        if (!peer->m_orphan_work_set.empty()) return true;
    }

    // Don't bother if send buffer is too full to respond anyway
    if (pfrom->fPauseSend) return false;

    // SF1-C2 (sf1-c2 note 1-3): jobs for the peer's queued reports, then, if its head report's job has not finished
    // (or, SF1-E1, the scan found it a copy of a held report, still held, another message that may give it way waits
    // behind it, and the tip is at the wave's positions), a snapshot for the gate. First the watermark and whether
    // the head report may wait at all, which reads no content. Then the wave window, in a short hold of cs_main. Only if it is open, and without cs_main -- an
    // inventory may be long, and validation must not wait for its reading -- the overtake policy's verdict on the head
    // of the other list, if that head was queued at the watermark (read under the queue's mutex, a leaf). Then, in one
    // more short hold of cs_main, the window again for the decision, with the send occupancy a GETDATA needs.
    ScanDSLReports(*pfrom, *peer);
    std::optional<NetMessagePollGate> gate;
    DSLWindow window;
    if (m_preverifier != nullptr) {
        const uint64_t watermark{pfrom->QueueWatermark()};
        // SF1-E1: a head report marked as a copy of a held one counts as such in the store's generation now only. It
        // asks for a snapshot only at the wave's positions, read without cs_main (DSLWavePositionMayBeOpen).
        const std::atomic<uint64_t>* const held_generation{m_dslman != nullptr ? &m_dslman->Store().GenerationCounter() : nullptr};
        HeadReportWait wait{pfrom->HeadReportMayWait(DSL_GATE_YOUNG, held_generation)};
        if (wait == HEAD_HELD_COPY && !DSLWavePositionMayBeOpen()) wait = HEAD_NO_WAIT;
        if (wait != HEAD_NO_WAIT) {
            const auto test_policy = g_dsl_overtake_policy_for_test.load();
            int8_t (*const policy)(const CNetMessage&){test_policy != nullptr ? test_policy : DSLOvertakePolicy};
            gate.emplace();
            gate->watermark = watermark;
            gate->young = DSL_GATE_YOUNG;
            gate->classify = policy;
            gate->held_generation = held_generation;
            const auto gate_hook = g_dsl_gate_test_hook.load();
            {
                LOCK(cs_main);
                window = DSLWaveWindow();
                if (gate_hook) gate_hook(1, &window.epoch);
            }
            const int8_t verdict{window.open ? pfrom->ClassifyMainHead(watermark, policy) : int8_t{-1}};
            if (verdict >= 0) {
                LOCK(cs_main);
                window = DSLWaveWindow();
                if (gate_hook) gate_hook(2, &window.epoch);
                // A held copy gives way to no GETDATA: its send occupancy is not asked for.
                if (window.open && verdict == NetMessagePollGate::IF_SEND_ROOM && wait == HEAD_UNVERIFIED) {
                    if (gate_hook) gate_hook(3, nullptr);
                    gate->getdata_ok = m_connman.SendBelowHalfPause(*pfrom);
                }
            }
            gate->window_open = window.open;
            // SF1-E1: a held copy's epoch base must be on the chain the decision's look saw (ProcessDSLMessage drops a
            // copy unread only then): its epoch not above the one of that chain's tip.
            gate->held_epoch_max = window.open ? int64_t{window.epoch} : -1;
            dsl::RecordPerf(window.epoch, window.base, dsl::PerfMetric::GATE_SNAPSHOT);
            // Once for each epoch, base and generation the window is seen open in.
            if (window.open) {
                const std::tuple<uint32_t, uint256, uint64_t> opened{window.epoch, window.base, window.generation};
                if (m_dsl_window_opened != opened) {
                    m_dsl_window_opened = opened;
                    dsl::RecordPerf(window.epoch, window.base, dsl::PerfMetric::WAVE_WINDOW_OPEN);
                }
            }
        }
    }

    NetMessagePollOutcome outcome;
    auto poll_result{pfrom->PollMessage(gate ? &*gate : nullptr, &outcome)};
    if (outcome.stale) dsl::RecordPerf(window.epoch, window.base, dsl::PerfMetric::GATE_SNAPSHOT_STALE);
    if (!poll_result) {
        if (outcome.gate_held) {
            // Nothing from this peer in this round: its head report waits for its job (at most DSL_GATE_YOUNG).
            dsl::RecordPerf(window.epoch, window.base, dsl::PerfMetric::GATE_HOLD);
            if (peer->m_dsl_gate_logged_seq != outcome.head_seq) {
                peer->m_dsl_gate_logged_seq = outcome.head_seq;
                LogPrint(BCLog::NET, "DSL gate -- holding report seq=%d job=%s, peer=%d\n", outcome.head_seq,
                         outcome.head_state == NetMessagePrep::RUNNING ? "running" : "pending", pfrom->GetId());
            }
        }
        // No message to process
        return false;
    }

    CNetMessage& msg{poll_result->first};
    bool fMoreWork = poll_result->second;

    if (outcome.overtook) {
        const auto waited = QueueClockNow() - msg.m_time_steady;
        dsl::RecordPerf(window.epoch, window.base, dsl::PerfMetric::MSG_OVERTOOK);
        dsl::RecordPerf(window.epoch, window.base, dsl::PerfMetric::OVERTAKE_WAIT,
                        static_cast<uint64_t>(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count())));
        // A pong's nonce, read from a copy and only from a whole one, so the ping it answers can be matched.
        std::string nonce;
        if (msg.m_type == NetMsgType::PONG && msg.m_recv.size() >= sizeof(uint64_t)) {
            nonce = strprintf(" nonce=%016x", ReadLE64(UCharCast(msg.m_recv.data())));
        }
        // With the message's own sequence number and the snapshot's watermark: whatever the peer sent up to that was
        // queued when the decision was taken.
        LogPrint(BCLog::NET, "DSL gate -- %s overtook report seq=%d job=%s%s, peer=%d msg_seq=%d watermark=%d\n",
                 SanitizeString(msg.m_type), outcome.head_seq,
                 outcome.head_copy ? "copy" : outcome.head_state == NetMessagePrep::RUNNING ? "running" : "pending", nonce,
                 pfrom->GetId(), msg.m_queue_seq, gate->watermark);
    }

    // A report taken: its wait in the queue, and its job, if it had one, no longer counts. The job's state says who
    // waits out the report's -dsltestprocessdelay: the pre-verifier's thread if it started the job, else ReadDSLMessage.
    bool report_delay_done{false};
    if (msg.m_type == NetMsgType::POSEREPORT) {
        if (dsl::PerfEnabled() && m_dslman != nullptr) {
            const auto lag = QueueClockNow() - msg.m_time_steady;
            const auto [lag_epoch, lag_base] = m_dslman->CurrentEpochAndHash();
            dsl::RecordPerf(lag_epoch, lag_base, dsl::PerfMetric::REPORT_ADMIT_LAG,
                            static_cast<uint64_t>(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(lag).count())));
        }
        if (msg.m_prep && m_preverifier != nullptr) {
            // The receive queue took the report as it handed it out (PollMessage: PENDING -> TAKEN), unless its job had
            // started, or was dropped, first: a job that started waits out the test delay itself.
            const uint8_t state{msg.m_prep->state.load()};
            report_delay_done = state == NetMessagePrep::RUNNING || state == NetMessagePrep::DONE;
            m_preverifier->Taken(*msg.m_prep);
        }
    }
    const ReportDelayDoneScope report_delay_scope(report_delay_done);

    // How long a block, or what announces one, waited behind this peer's earlier messages (and the other
    // peers' turns) before its processing starts, filed at the position of the block the chain waits for.
    if (dsl::PerfEnabled() && msg.m_time_steady != std::chrono::steady_clock::time_point{} &&
        (msg.m_type == NetMsgType::BLOCK || msg.m_type == NetMsgType::CMPCTBLOCK || msg.m_type == NetMsgType::BLOCKTXN ||
         msg.m_type == NetMsgType::HEADERS || msg.m_type == NetMsgType::HEADERS2)) {
        const CBlockIndex* tip = WITH_LOCK(cs_main, return m_chainman.ActiveChain().Tip());
        if (const auto key = dsl::TipPerfKey(tip, m_chainparams.GetConsensus())) {
            dsl::RecordLatency(key->epoch, key->base, dsl::PerfMetric::BLOCK_MSG_WAIT, dsl::PerfPosition(tip->nHeight + 1),
                               dsl::NanosSince(msg.m_time_steady));
        }
    }

    TRACE6(net, inbound_message,
        pfrom->GetId(),
        pfrom->m_addr_name.c_str(),
        pfrom->ConnectionTypeAsString().c_str(),
        msg.m_type.c_str(),
        msg.m_recv.size(),
        msg.m_recv.data()
    );

    if (gArgs.GetBoolArg("-capturemessages", false)) {
        CaptureMessage(pfrom->addr, msg.m_type, MakeUCharSpan(msg.m_recv), /* is_incoming */ true);
    }

    msg.SetVersion(pfrom->GetCommonVersion());

    try {
        ProcessMessage(*pfrom, msg.m_type, msg.m_recv, msg.m_time, interruptMsgProc);
        if (interruptMsgProc) return false;
        {
            LOCK(peer->m_getdata_requests_mutex);
            if (!peer->m_getdata_requests.empty()) fMoreWork = true;
        }
    } catch (const dbwrapper_error& e) {
        // Not something the peer sent: a store the message needed -- such as the
        // masternode list history an older list or epoch is rebuilt from -- is
        // missing or unreadable here. Logged as one more bad message, the node
        // would keep running on the damaged database, so stop it in order and name
        // the way out, as the block import does.
        AbortNode(strprintf("Database error while processing %s from peer=%d: %s. Restart with -reindex to "
                            "rebuild the databases; damaged masternode list diffs may also be recalculated "
                            "with -evodbrepair (add -forceevodbrepair if they were repaired before).",
                            SanitizeString(msg.m_type), pfrom->GetId(), e.what()),
                  _("Error reading from database, shutting down."));
        return false;
    } catch (const std::exception& e) {
        LogPrint(BCLog::NET, "%s(%s, %u bytes): Exception '%s' (%s) caught\n", __func__, SanitizeString(msg.m_type), msg.m_message_size, e.what(), typeid(e).name());
    } catch (...) {
        LogPrint(BCLog::NET, "%s(%s, %u bytes): Unknown exception caught\n", __func__, SanitizeString(msg.m_type), msg.m_message_size);
    }

    return fMoreWork;
}

void PeerManagerImpl::ConsiderEviction(CNode& pto, Peer& peer, std::chrono::seconds time_in_seconds)
{
    AssertLockHeld(cs_main);

    CNodeState &state = *State(pto.GetId());

    if (!state.m_chain_sync.m_protect && pto.IsOutboundOrBlockRelayConn() && state.fSyncStarted) {
        // This is an outbound peer subject to disconnection if they don't
        // announce a block with as much work as the current tip within
        // CHAIN_SYNC_TIMEOUT + HEADERS_RESPONSE_TIME seconds (note: if
        // their chain has more work than ours, we should sync to it,
        // unless it's invalid, in which case we should find that out and
        // disconnect from them elsewhere).
        if (state.pindexBestKnownBlock != nullptr && state.pindexBestKnownBlock->nChainWork >= m_chainman.ActiveChain().Tip()->nChainWork) {
            if (state.m_chain_sync.m_timeout != 0s) {
                state.m_chain_sync.m_timeout = 0s;
                state.m_chain_sync.m_work_header = nullptr;
                state.m_chain_sync.m_sent_getheaders = false;
            }
        } else if (state.m_chain_sync.m_timeout == 0s || (state.m_chain_sync.m_work_header != nullptr && state.pindexBestKnownBlock != nullptr && state.pindexBestKnownBlock->nChainWork >= state.m_chain_sync.m_work_header->nChainWork)) {
            // Our best block known by this peer is behind our tip, and we're either noticing
            // that for the first time, OR this peer was able to catch up to some earlier point
            // where we checked against our tip.
            // Either way, set a new timeout based on current tip.
            state.m_chain_sync.m_timeout = time_in_seconds + CHAIN_SYNC_TIMEOUT;
            state.m_chain_sync.m_work_header = m_chainman.ActiveChain().Tip();
            state.m_chain_sync.m_sent_getheaders = false;
        } else if (state.m_chain_sync.m_timeout > 0s && time_in_seconds > state.m_chain_sync.m_timeout) {
            // No evidence yet that our peer has synced to a chain with work equal to that
            // of our tip, when we first detected it was behind. Send a single getheaders
            // message to give the peer a chance to update us.
            if (state.m_chain_sync.m_sent_getheaders) {
                // They've run out of time to catch up!
                LogPrintf("Disconnecting outbound peer %d for old chain, best known block = %s\n", pto.GetId(), state.pindexBestKnownBlock != nullptr ? state.pindexBestKnownBlock->GetBlockHash().ToString() : "<none>");
                pto.fDisconnect = true;
            } else {
                assert(state.m_chain_sync.m_work_header);
                // Here, we assume that the getheaders message goes out,
                // because it'll either go out or be skipped because of a
                // getheaders in-flight already, in which case the peer should
                // still respond to us with a sufficiently high work chain tip.
                std::string msg_type = UsesCompressedHeaders(peer) ? NetMsgType::GETHEADERS2 : NetMsgType::GETHEADERS;
                MaybeSendGetHeaders(pto,
                        msg_type, GetLocator(state.m_chain_sync.m_work_header->pprev),
                        peer);
                LogPrint(BCLog::NET, "sending %s to outbound peer=%d to verify chain work (current best known block:%s, benchmark blockhash: %s)\n", msg_type, pto.GetId(), state.pindexBestKnownBlock != nullptr ? state.pindexBestKnownBlock->GetBlockHash().ToString() : "<none>", state.m_chain_sync.m_work_header->GetBlockHash().ToString());
                state.m_chain_sync.m_sent_getheaders = true;
                // Bump the timeout to allow a response, which could clear the timeout
                // (if the response shows the peer has synced), reset the timeout (if
                // the peer syncs to the required work but not to our tip), or result
                // in disconnect (if we advance to the timeout and pindexBestKnownBlock
                // has not sufficiently progressed)
                state.m_chain_sync.m_timeout = time_in_seconds + HEADERS_RESPONSE_TIME;
            }
        }
    }
}

void PeerManagerImpl::EvictExtraOutboundPeers(std::chrono::seconds now)
{
    // If we have any extra block-relay-only peers, disconnect the youngest unless
    // it's given us a block -- in which case, compare with the second-youngest, and
    // out of those two, disconnect the peer who least recently gave us a block.
    // The youngest block-relay-only peer would be the extra peer we connected
    // to temporarily in order to sync our tip; see net.cpp.
    // Note that we use higher nodeid as a measure for most recent connection.
    if (m_connman.GetExtraBlockRelayCount() > 0) {
        std::pair<NodeId, std::chrono::seconds> youngest_peer{-1, 0}, next_youngest_peer{-1, 0};

        m_connman.ForEachNode([&](CNode* pnode) {
            if (!pnode->IsBlockOnlyConn() || pnode->fDisconnect) return;
            if (pnode->GetId() > youngest_peer.first) {
                next_youngest_peer = youngest_peer;
                youngest_peer.first = pnode->GetId();
                youngest_peer.second = pnode->m_last_block_time;
            }
        });
        NodeId to_disconnect = youngest_peer.first;
        if (youngest_peer.second > next_youngest_peer.second) {
            // Our newest block-relay-only peer gave us a block more recently;
            // disconnect our second youngest.
            to_disconnect = next_youngest_peer.first;
        }
        m_connman.ForNode(to_disconnect, [&](CNode* pnode) EXCLUSIVE_LOCKS_REQUIRED(::cs_main) {
            AssertLockHeld(::cs_main);
            // Make sure we're not getting a block right now, and that
            // we've been connected long enough for this eviction to happen
            // at all.
            // Note that we only request blocks from a peer if we learn of a
            // valid headers chain with at least as much work as our tip.
            CNodeState *node_state = State(pnode->GetId());
            if (node_state == nullptr ||
                (now - pnode->m_connected >= MINIMUM_CONNECT_TIME && node_state->vBlocksInFlight.empty())) {
                pnode->fDisconnect = true;
                LogPrint(BCLog::NET, "disconnecting extra block-relay-only peer=%d (last block received at time %d)\n",
                         pnode->GetId(), count_seconds(pnode->m_last_block_time));
                return true;
            } else {
                LogPrint(BCLog::NET, "keeping block-relay-only peer=%d chosen for eviction (connect time: %d, blocks_in_flight: %d)\n",
                         pnode->GetId(), count_seconds(pnode->m_connected), node_state->vBlocksInFlight.size());
            }
            return false;
        });
    }

    // Check whether we have too many outbound-full-relay peers
    if (m_connman.GetExtraFullOutboundCount() > 0) {
        // If we have more outbound-full-relay peers than we target, disconnect one.
        // Pick the outbound-full-relay peer that least recently announced
        // us a new block, with ties broken by choosing the more recent
        // connection (higher node id)
        // Protect peers from eviction if we don't have another connection
        // to their network, counting both outbound-full-relay and manual peers.
        NodeId worst_peer = -1;
        int64_t oldest_block_announcement = std::numeric_limits<int64_t>::max();

        // We want to prevent recently connected to Onion peers from being disconnected here, protect them as long as
        // there are more non_onion nodes than onion nodes so far
        size_t onion_count = 0;

        m_connman.ForEachNode([&](CNode* pnode) EXCLUSIVE_LOCKS_REQUIRED(::cs_main, m_connman.GetNodesMutex()) {
            AssertLockHeld(::cs_main);
            if (pnode->addr.IsTor() && ++onion_count <= m_connman.GetMaxOutboundOnionNodeCount()) return;
            // Don't disconnect masternodes just because they were slow in block announcement
            if (pnode->m_masternode_connection) return;
            // Only consider outbound-full-relay peers that are not already
            // marked for disconnection
            if (!pnode->IsFullOutboundConn() || pnode->fDisconnect) return;
            CNodeState *state = State(pnode->GetId());
            if (state == nullptr) return; // shouldn't be possible, but just in case
            // Don't evict our protected peers
            if (state->m_chain_sync.m_protect) return;
            // If this is the only connection on a particular network that is
            // OUTBOUND_FULL_RELAY or MANUAL, protect it.
            if (!m_connman.MultipleManualOrFullOutboundConns(pnode->addr.GetNetwork())) return;
            if (state->m_last_block_announcement < oldest_block_announcement || (state->m_last_block_announcement == oldest_block_announcement && pnode->GetId() > worst_peer)) {
                worst_peer = pnode->GetId();
                oldest_block_announcement = state->m_last_block_announcement;
            }
        });
        if (worst_peer != -1) {
            bool disconnected = m_connman.ForNode(worst_peer, [&](CNode* pnode) EXCLUSIVE_LOCKS_REQUIRED(::cs_main) {
                AssertLockHeld(::cs_main);

                // Only disconnect a peer that has been connected to us for
                // some reasonable fraction of our check-frequency, to give
                // it time for new information to have arrived.
                // Also don't disconnect any peer we're trying to download a
                // block from.
                CNodeState &state = *State(pnode->GetId());
                if (now - pnode->m_connected > MINIMUM_CONNECT_TIME && state.vBlocksInFlight.empty()) {
                    LogPrint(BCLog::NET, "disconnecting extra outbound peer=%d (last block announcement received at time %d)\n", pnode->GetId(), oldest_block_announcement);
                    pnode->fDisconnect = true;
                    return true;
                } else {
                    LogPrint(BCLog::NET, "keeping outbound peer=%d chosen for eviction (connect time: %d, blocks_in_flight: %d)\n",
                             pnode->GetId(), count_seconds(pnode->m_connected), state.vBlocksInFlight.size());
                    return false;
                }
            });
            if (disconnected) {
                // If we disconnected an extra peer, that means we successfully
                // connected to at least one peer after the last time we
                // detected a stale tip. Don't try any more extra peers until
                // we next detect a stale tip, to limit the load we put on the
                // network from these extra connections.
                m_connman.SetTryNewOutboundPeer(false);
            }
        }
    }
}

void PeerManagerImpl::CheckForStaleTipAndEvictPeers()
{
    LOCK(cs_main);

    auto now{GetTime<std::chrono::seconds>()};

    EvictExtraOutboundPeers(now);

    // The deep-fork warning clears a day after an outbound peer last served headers that warrant it.
    if (m_deep_fork_seen_at && now - *m_deep_fork_seen_at >= DEEP_FORK_WARNING_EXPIRY) {
        m_deep_fork_seen_at.reset();
        if (SetDeepForkWarning(false)) uiInterface.NotifyAlertChanged();
    }

    if (now > m_stale_tip_check_time) {
        // Check whether our tip is stale, and if so, allow using an extra
        // outbound peer
        if (!fImporting && !fReindex && m_connman.GetNetworkActive() && m_connman.GetUseAddrmanOutgoing() && TipMayBeStale()) {
            LogPrintf("Potential stale tip detected, will try using extra outbound peer (last tip update: %d seconds ago)\n",
                      count_seconds(now - m_last_tip_update.load()));
            m_connman.SetTryNewOutboundPeer(true);
        } else if (m_connman.GetTryNewOutboundPeer()) {
            m_connman.SetTryNewOutboundPeer(false);
        }
        m_stale_tip_check_time = now + STALE_CHECK_INTERVAL;
    }

    if (!m_initial_sync_finished && CanDirectFetch()) {
        m_connman.StartExtraBlockRelayPeers();
        m_initial_sync_finished = true;
    }
}

void PeerManagerImpl::MaybeSendPing(CNode& node_to, Peer& peer, std::chrono::microseconds now)
{
    if (m_connman.ShouldRunInactivityChecks(node_to, std::chrono::duration_cast<std::chrono::seconds>(now)) &&
        peer.m_ping_nonce_sent &&
        now > peer.m_ping_start.load() + TIMEOUT_INTERVAL)
    {
        // The ping timeout is using mocktime. To disable the check during
        // testing, increase -peertimeout.
        LogPrint(BCLog::NET, "ping timeout: %fs peer=%d\n", 0.000001 * count_microseconds(now - peer.m_ping_start.load()), peer.m_id);
        node_to.fDisconnect = true;
        return;
    }

    const CNetMsgMaker msgMaker(node_to.GetCommonVersion());
    bool pingSend = false;

    // Read and cleared in one step, so the decision and the log below see the same request, and a request arriving
    // after it waits for the next round instead of being cleared unsent (SF1-C2).
    const bool rpc_ping{peer.m_ping_queued.exchange(false)};
    if (rpc_ping) {
        // RPC ping request by user
        pingSend = true;
    }

    if (peer.m_ping_nonce_sent == 0 && now > peer.m_ping_start.load() + PING_INTERVAL) {
        // Ping automatically sent as a latency probe & keepalive.
        pingSend = true;
    }

    if (pingSend) {
        uint64_t nonce = 0;
        while (nonce == 0) {
            GetRandBytes({(unsigned char*)&nonce, sizeof(nonce)});
        }
        // The nonce, so a pong can be matched with this ping in the log (SF1-C2), and whether an RPC asked for it.
        LogPrint(BCLog::NET, "sending ping nonce=%016x%s, peer=%d\n", nonce, rpc_ping ? " (rpc)" : "", node_to.GetId());
        peer.m_ping_start = now;
        peer.m_ping_nonce_sent = nonce;
        m_connman.PushMessage(&node_to, msgMaker.Make(NetMsgType::PING, nonce));
    }
}

void PeerManagerImpl::MaybeSendAddr(CNode& node, Peer& peer, std::chrono::microseconds current_time)
{
    // Nothing to do for non-address-relay peers
    if (!peer.m_addr_relay_enabled) return;

    LOCK(peer.m_addr_send_times_mutex);
    // Periodically advertise our local address to the peer.
    if (fListen && !m_chainman.ActiveChainstate().IsInitialBlockDownload() &&
        peer.m_next_local_addr_send < current_time) {
        // If we've sent before, clear the bloom filter for the peer, so that our
        // self-announcement will actually go out.
        // This might be unnecessary if the bloom filter has already rolled
        // over since our last self-announcement, but there is only a small
        // bandwidth cost that we can incur by doing this (which happens
        // once a day on average).
        if (peer.m_next_local_addr_send != 0us) {
            peer.m_addr_known->reset();
        }
        if (std::optional<CService> local_service = GetLocalAddrForPeer(node)) {
            CAddress local_addr{*local_service, peer.m_our_services, Now<NodeSeconds>()};
            FastRandomContext insecure_rand;
            PushAddress(peer, local_addr, insecure_rand);
        }
        peer.m_next_local_addr_send = GetExponentialRand(current_time, AVG_LOCAL_ADDRESS_BROADCAST_INTERVAL);
    }

    // We sent an `addr` message to this peer recently. Nothing more to do.
    if (current_time <= peer.m_next_addr_send) return;

    peer.m_next_addr_send = GetExponentialRand(current_time, AVG_ADDRESS_BROADCAST_INTERVAL);

    if (!Assume(peer.m_addrs_to_send.size() <= MAX_ADDR_TO_SEND)) {
        // Should be impossible since we always check size before adding to
        // m_addrs_to_send. Recover by trimming the vector.
        peer.m_addrs_to_send.resize(MAX_ADDR_TO_SEND);
    }

    // Remove addr records that the peer already knows about, and add new
    // addrs to the m_addr_known filter on the same pass.
    auto addr_already_known = [&peer](const CAddress& addr) EXCLUSIVE_LOCKS_REQUIRED(g_msgproc_mutex) {
        bool ret = peer.m_addr_known->contains(addr.GetKey());
        if (!ret) peer.m_addr_known->insert(addr.GetKey());
        return ret;
    };
    peer.m_addrs_to_send.erase(std::remove_if(peer.m_addrs_to_send.begin(), peer.m_addrs_to_send.end(), addr_already_known),
                           peer.m_addrs_to_send.end());

    // No addr messages to send
    if (peer.m_addrs_to_send.empty()) return;

    const char* msg_type;
    int make_flags;
    if (peer.m_wants_addrv2) {
        msg_type = NetMsgType::ADDRV2;
        make_flags = ADDRV2_FORMAT;
    } else {
        msg_type = NetMsgType::ADDR;
        make_flags = 0;
    }
    m_connman.PushMessage(&node, CNetMsgMaker(node.GetCommonVersion()).Make(make_flags, msg_type, peer.m_addrs_to_send));
    peer.m_addrs_to_send.clear();

    // we only send the big addr message once
    if (peer.m_addrs_to_send.capacity() > 40) {
        peer.m_addrs_to_send.shrink_to_fit();
    }
}

namespace {
class CompareInvMempoolOrder
{
    CTxMemPool *mp;
public:
    explicit CompareInvMempoolOrder(CTxMemPool *_mempool)
    {
        mp = _mempool;
    }

    bool operator()(std::set<uint256>::iterator a, std::set<uint256>::iterator b)
    {
        /* As std::make_heap produces a max-heap, we want the entries with the
         * fewest ancestors/highest fee to sort later. */
        return mp->CompareDepthAndScore(*b, *a);
    }
};
} // namespace

bool PeerManagerImpl::RejectIncomingTxs(const CNode& peer) const
{
    // block-relay-only peers may never send txs to us
    if (peer.IsBlockOnlyConn()) return true;
    if (peer.IsFeelerConn()) return true;
    // In -blocksonly mode, peers need the 'relay' permission to send txs to us
    if (m_ignore_incoming_txs && !peer.HasPermission(NetPermissionFlags::Relay)) return true;
    return false;
}

bool PeerManagerImpl::ConsumeMNListRequestToken(const CNode& node, Peer& peer)
{
    if (node.HasPermission(NetPermissionFlags::NoBan)) return true;

    const auto current_time{GetTime<std::chrono::microseconds>()};
    const auto time_diff{std::max(current_time - peer.m_mnlist_request_token_timestamp, 0us)};
    const double increment{CountSecondsDouble(time_diff) * MAX_MNLIST_REQUEST_RATE_PER_SECOND};
    peer.m_mnlist_request_token_bucket = std::min(peer.m_mnlist_request_token_bucket + increment, MAX_MNLIST_REQUEST_TOKEN_BUCKET);
    peer.m_mnlist_request_token_timestamp = current_time;

    if (peer.m_mnlist_request_token_bucket < 1.0) return false;
    peer.m_mnlist_request_token_bucket -= 1.0;
    return true;
}

bool PeerManagerImpl::SetupAddressRelay(const CNode& node, Peer& peer)
{
    // We don't participate in addr relay with outbound block-relay-only
    // connections to prevent providing adversaries with the additional
    // information of addr traffic to infer the link.
    if (node.IsBlockOnlyConn()) return false;

    if (!peer.m_addr_relay_enabled.exchange(true)) {
        // During version message processing (non-block-relay-only outbound peers)
        // or on first addr-related message we have received (inbound peers), initialize
        // m_addr_known.
        peer.m_addr_known = std::make_unique<CRollingBloomFilter>(5000, 0.001);
    }

    return true;
}

bool PeerManagerImpl::SendMessages(CNode* pto)
{
    AssertLockHeld(g_msgproc_mutex);

    assert(m_llmq_ctx);

    const bool is_masternode = m_mn_activeman != nullptr;

    PeerRef peer = GetPeerRef(pto->GetId());
    if (!peer) return false;
    const Consensus::Params& consensusParams = m_chainparams.GetConsensus();

    // Before the discouragement check, so a held MNAUTH that fails is accounted
    // for in this same pass.
    MaybeProcessDeferredMNAuth(*pto, *peer);

    // We must call MaybeDiscourageAndDisconnect first, to ensure that we'll
    // disconnect misbehaving peers even before the version handshake is complete.
    if (MaybeDiscourageAndDisconnect(*pto, *peer)) return true;

    // Don't send anything until the version handshake is complete
    if (!pto->fSuccessfullyConnected || pto->fDisconnect)
        return true;

    {
        LOCK(cs_main);
        const int required_protocol_version = GetRequiredPeerProtocolVersion(m_chainman.ActiveHeight(), consensusParams);
        if (pto->nVersion < required_protocol_version) {
            LogPrint(BCLog::NET, "peer=%d using obsolete version %i after the protocol floor moved (required %i); disconnecting\n",
                     pto->GetId(), pto->nVersion, required_protocol_version);
            pto->fDisconnect = true;
            return true;
        }
    }

    // If we get here, the outgoing message serialization version is set and can't change.
    const CNetMsgMaker msgMaker(pto->GetCommonVersion());

    const auto current_time{GetTime<std::chrono::microseconds>()};

    if (pto->IsAddrFetchConn() && current_time - pto->m_connected > 10 * AVG_ADDRESS_BROADCAST_INTERVAL) {
        LogPrint(BCLog::NET_NETCONN, "addrfetch connection timeout; disconnecting peer=%d\n", pto->GetId());
        pto->fDisconnect = true;
        return true;
    }

    MaybeSendPing(*pto, *peer, current_time);

    // MaybeSendPing may have marked peer for disconnection
    if (pto->fDisconnect) return true;

    MaybeSendAddr(*pto, *peer, current_time);

    {
        LOCK(cs_main);

        CNodeState &state = *State(pto->GetId());

        // Start block sync
        if (m_chainman.m_best_header == nullptr) {
            m_chainman.m_best_header = m_chainman.ActiveChain().Tip();
        }

        // Determine whether we might try initial headers sync or parallel
        // block download from this peer -- this mostly affects behavior while
        // in IBD (once out of IBD, we sync from all peers).
        bool sync_blocks_and_headers_from_peer = false;
        if (state.fPreferredDownload) {
            sync_blocks_and_headers_from_peer = true;
        } else if (CanServeBlocks(*peer) && !pto->IsAddrFetchConn()) {
            // Typically this is an inbound peer. If we don't have any outbound
            // peers, or if we aren't downloading any blocks from such peers,
            // then allow block downloads from this peer, too.
            // We prefer downloading blocks from outbound peers to avoid
            // putting undue load on (say) some home user who is just making
            // outbound connections to the network, but if our only source of
            // the latest blocks is from an inbound peer, we have to be sure to
            // eventually download it (and not just wait indefinitely for an
            // outbound peer to have it).
            if (m_num_preferred_download_peers == 0 || mapBlocksInFlight.empty()) {
                sync_blocks_and_headers_from_peer = true;
            }
        }

        if (!state.fSyncStarted && CanServeBlocks(*peer) && !fImporting && !fReindex && pto->CanRelay()) {
            // Only actively request headers from a single peer, unless we're close to end of initial download.
            if ((nSyncStarted == 0 && sync_blocks_and_headers_from_peer) || m_chainman.m_best_header->GetBlockTime() > GetAdjustedTime() - nMaxTipAge) {
                const CBlockIndex* pindexStart = m_chainman.m_best_header;
                /* If possible, start at the block preceding the currently
                   best known header.  This ensures that we always get a
                   non-empty list of headers back as long as the peer
                   is up-to-date.  With a non-empty response, we can initialise
                   the peer's known best block.  This wouldn't be possible
                   if we requested starting at m_chainman.m_best_header and
                   got back an empty response.  */
                if (pindexStart->pprev)
                    pindexStart = pindexStart->pprev;
                std::string msg_type = UsesCompressedHeaders(*peer) ? NetMsgType::GETHEADERS2 : NetMsgType::GETHEADERS;
                if (MaybeSendGetHeaders(*pto, msg_type, GetLocator(pindexStart), *peer)) {
                    LogPrint(BCLog::NET, "initial %s (%d) to peer=%d (startheight:%d)\n", msg_type, pindexStart->nHeight, pto->GetId(), peer->m_starting_height);

                    state.fSyncStarted = true;
                    state.m_headers_sync_timeout = current_time + HEADERS_DOWNLOAD_TIMEOUT_BASE +
                        (
                         // Convert HEADERS_DOWNLOAD_TIMEOUT_PER_HEADER to microseconds before scaling
                         // to maintain precision
                         std::chrono::microseconds{HEADERS_DOWNLOAD_TIMEOUT_PER_HEADER} *
                         (GetAdjustedTime() - m_chainman.m_best_header->GetBlockTime()) / consensusParams.nPowTargetSpacing
                        );
                    nSyncStarted++;
                }
            }
        }

        // Headers this peer sent above the height taken without blocks were dropped (MaxUnbackedHeaderHeight).
        // Once the limit has moved past where the cut reply left off (the tip has moved on, or time has passed),
        // ask again from there; a reply that comes too early is cut again and keeps this pending.
        if (state.m_headers_cut_at != nullptr && MaxUnbackedHeaderHeight() > state.m_headers_cut_at->nHeight) {
            const std::string msg_type = UsesCompressedHeaders(*peer) ? NetMsgType::GETHEADERS2 : NetMsgType::GETHEADERS;
            if (MaybeSendGetHeaders(*pto, msg_type, GetLocator(state.m_headers_cut_at), *peer)) {
                LogPrint(BCLog::NET, "more %s (%d) to peer=%d, after headers above the height taken without blocks\n",
                         msg_type, state.m_headers_cut_at->nHeight, pto->GetId());
                state.m_headers_cut_at = nullptr;
            }
        }

        //
        // Try sending block announcements via headers
        //
        if (pto->CanRelay()) {
            // If we have no more than MAX_BLOCKS_TO_ANNOUNCE in our
            // list of block hashes we're relaying, and our peer wants
            // headers announcements, then find the first header
            // not yet known to our peer but would connect, and send.
            // If no header would connect, or if we have too many
            // blocks, or if the peer doesn't want headers, just
            // add all to the inv queue.
            LOCK(peer->m_block_inv_mutex);
            std::vector<CBlock> vHeaders;
            bool fRevertToInv = ((!state.fPreferHeaders && !state.fPreferHeadersCompressed &&
                                 (!state.m_requested_hb_cmpctblocks || peer->m_blocks_for_headers_relay.size() > 1)) ||
                                 peer->m_blocks_for_headers_relay.size() > MAX_BLOCKS_TO_ANNOUNCE);
            const CBlockIndex *pBestIndex = nullptr; // last header queued for delivery
            ProcessBlockAvailability(pto->GetId()); // ensure pindexBestKnownBlock is up-to-date

            if (!fRevertToInv) {
                bool fFoundStartingHeader = false;
                // Try to find first header that our peer doesn't have, and
                // then send all headers past that one.  If we come across any
                // headers that aren't on m_chainman.ActiveChain(), give up.
                for (const uint256& hash : peer->m_blocks_for_headers_relay) {
                    const CBlockIndex* pindex = m_chainman.m_blockman.LookupBlockIndex(hash);
                    assert(pindex);
                    if (m_chainman.ActiveChain()[pindex->nHeight] != pindex) {
                        // Bail out if we reorged away from this block
                        fRevertToInv = true;
                        break;
                    }
                    if (pBestIndex != nullptr && pindex->pprev != pBestIndex) {
                        // This means that the list of blocks to announce don't
                        // connect to each other.
                        // This shouldn't really be possible to hit during
                        // regular operation (because reorgs should take us to
                        // a chain that has some block not on the prior chain,
                        // which should be caught by the prior check), but one
                        // way this could happen is by using invalidateblock /
                        // reconsiderblock repeatedly on the tip, causing it to
                        // be added multiple times to m_blocks_for_headers_relay.
                        // Robustly deal with this rare situation by reverting
                        // to an inv.
                        fRevertToInv = true;
                        break;
                    }
                    pBestIndex = pindex;
                    bool isPrevDevnetGenesisBlock = false;
                    if (!consensusParams.hashDevnetGenesisBlock.IsNull() &&
                        pindex->pprev != nullptr &&
                        pindex->pprev->GetBlockHash() == consensusParams.hashDevnetGenesisBlock) {
                        // even though the devnet genesis block was never transferred through the wire and thus not
                        // appear anywhere in the node state where we track what other nodes have or not have, we can
                        // assume that the other node already knows the devnet genesis block
                        isPrevDevnetGenesisBlock = true;
                    }
                    if (fFoundStartingHeader) {
                        // add this to the headers message
                        vHeaders.push_back(pindex->GetBlockHeader());
                    } else if (PeerHasHeader(&state, pindex)) {
                        continue; // keep looking for the first new block
                    } else if (pindex->pprev == nullptr || PeerHasHeader(&state, pindex->pprev) || isPrevDevnetGenesisBlock) {
                        // Peer doesn't have this header but they do have the prior one.
                        // Start sending headers.
                        fFoundStartingHeader = true;
                        vHeaders.push_back(pindex->GetBlockHeader());
                    } else {
                        // Peer doesn't have this header or the prior one -- nothing will
                        // connect, so bail out.
                        fRevertToInv = true;
                        break;
                    }
                }
            }
            if (!fRevertToInv && !vHeaders.empty()) {
                if (vHeaders.size() == 1 && state.m_requested_hb_cmpctblocks) {
                    // We only send up to 1 block as header-and-ids, as otherwise
                    // probably means we're doing an initial-ish-sync or they're slow
                    LogPrint(BCLog::NET, "%s sending header-and-ids %s to peer=%d\n", __func__,
                            vHeaders.front().GetHash().ToString(), pto->GetId());

                    std::optional<CSerializedNetMsg> cached_cmpctblock_msg;
                    {
                        LOCK(m_most_recent_block_mutex);
                        if (m_most_recent_block_hash == pBestIndex->GetBlockHash()) {
                            cached_cmpctblock_msg = msgMaker.Make(NetMsgType::CMPCTBLOCK, *m_most_recent_compact_block);
                        }
                    }
                    if (cached_cmpctblock_msg.has_value()) {
                        m_connman.PushMessage(pto, std::move(cached_cmpctblock_msg.value()));
                    } else {
                        CBlock block;
                        bool ret = ReadBlockFromDisk(block, pBestIndex, consensusParams);
                        assert(ret);
                        CBlockHeaderAndShortTxIDs cmpctblock{block};
                        m_connman.PushMessage(pto, msgMaker.Make(NetMsgType::CMPCTBLOCK, cmpctblock));
                    }
                    state.pindexBestHeaderSent = pBestIndex;
                } else if (state.fPreferHeadersCompressed) {
                    std::vector<CompressibleBlockHeader> vHeadersCompressed;
                    std::list<int32_t> last_unique_versions;

                    // Save other headers compressed
                    std::for_each(vHeaders.cbegin(), vHeaders.cend(), [&vHeadersCompressed, &last_unique_versions](const auto& block) {
                        CompressibleBlockHeader compressible_header{block.GetBlockHeader()};
                        compressible_header.Compress(vHeadersCompressed, last_unique_versions);
                        vHeadersCompressed.push_back(compressible_header);
                    });

                    // Push message to peer
                    m_connman.PushMessage(pto, msgMaker.Make(NetMsgType::HEADERS2, vHeadersCompressed));
                    state.pindexBestHeaderSent = pBestIndex;
                } else if (state.fPreferHeaders) {
                    if (vHeaders.size() > 1) {
                        LogPrint(BCLog::NET, "%s: %u headers, range (%s, %s), to peer=%d\n", __func__,
                                vHeaders.size(),
                                vHeaders.front().GetHash().ToString(),
                                vHeaders.back().GetHash().ToString(), pto->GetId());
                    } else {
                        LogPrint(BCLog::NET, "%s: sending header %s to peer=%d\n", __func__,
                                vHeaders.front().GetHash().ToString(), pto->GetId());
                    }
                    m_connman.PushMessage(pto, msgMaker.Make(NetMsgType::HEADERS, vHeaders));
                    state.pindexBestHeaderSent = pBestIndex;
                } else
                    fRevertToInv = true;
            }
            if (fRevertToInv) {
                // If falling back to using an inv, just try to inv the tip.
                // The last entry in m_blocks_for_headers_relay was our tip at some point
                // in the past.
                if (!peer->m_blocks_for_headers_relay.empty()) {
                    const uint256& hashToAnnounce = peer->m_blocks_for_headers_relay.back();
                    const CBlockIndex* pindex = m_chainman.m_blockman.LookupBlockIndex(hashToAnnounce);
                    assert(pindex);

                    // Warn if we're announcing a block that is not on the main chain.
                    // This should be very rare and could be optimized out.
                    // Just log for now.
                    if (m_chainman.ActiveChain()[pindex->nHeight] != pindex) {
                        LogPrint(BCLog::NET, "Announcing block %s not on main chain (tip=%s)\n",
                            hashToAnnounce.ToString(), m_chainman.ActiveChain().Tip()->GetBlockHash().ToString());
                    }

                    // If the peer's chain has this block, don't inv it back.
                    if (!PeerHasHeader(&state, pindex)) {
                        peer->m_blocks_for_inv_relay.push_back(hashToAnnounce);
                        LogPrint(BCLog::NET, "%s: sending inv peer=%d hash=%s\n", __func__,
                            pto->GetId(), hashToAnnounce.ToString());
                    }
                }
            }
            peer->m_blocks_for_headers_relay.clear();
        }

        //
        // Message: inventory
        //
        std::vector<CInv> vInv;
        {
            LOCK(peer->m_block_inv_mutex);

            size_t reserve = INVENTORY_BROADCAST_MAX_PER_1MB_BLOCK * MaxBlockSize() / 1000000;
            if (auto tx_relay = peer->GetTxRelay(); tx_relay != nullptr) {
                LOCK(tx_relay->m_tx_inventory_mutex);
                reserve = std::min<size_t>(tx_relay->m_tx_inventory_to_send.size(), reserve);
            }
            reserve = std::max<size_t>(reserve, peer->m_blocks_for_inv_relay.size());
            reserve = std::min<size_t>(reserve, MAX_INV_SZ);
            vInv.reserve(reserve);

            // Add blocks
            for (const uint256& hash : peer->m_blocks_for_inv_relay) {
                vInv.push_back(CInv(MSG_BLOCK, hash));
                if (vInv.size() == MAX_INV_SZ) {
                    m_connman.PushMessage(pto, msgMaker.Make(NetMsgType::INV, vInv));
                    vInv.clear();
                }
            }
            peer->m_blocks_for_inv_relay.clear();
        }

        auto queueAndMaybePushInv = [this, pto, peer, &vInv, &msgMaker](const CInv& invIn) {
            LogPrint(BCLog::NET, "SendMessages -- queued inv: %s  index=%d peer=%d\n", invIn.ToString(), vInv.size(), pto->GetId());
            // Responses to MEMPOOL requests bypass the m_recently_announced_invs filter.
            vInv.push_back(invIn);
            if (vInv.size() == MAX_INV_SZ) {
                LogPrint(BCLog::NET, "SendMessages -- pushing invs: count=%d peer=%d\n", vInv.size(), pto->GetId());
                m_connman.PushMessage(pto, msgMaker.Make(NetMsgType::INV, vInv));
                vInv.clear();
            }
        };

        if (auto tx_relay = peer->GetTxRelay(); tx_relay != nullptr) {
            LOCK(tx_relay->m_tx_inventory_mutex);
            // Check whether periodic sends should happen
            // Note: If this node is running in a Masternode mode, it makes no sense to delay outgoing txes
            // because we never produce any txes ourselves i.e. no privacy is lost in this case.
            bool fSendTrickle = pto->HasPermission(NetPermissionFlags::NoBan) || is_masternode;
            if (tx_relay->m_next_inv_send_time < current_time) {
                fSendTrickle = true;
                if (pto->IsInboundConn()) {
                    tx_relay->m_next_inv_send_time = NextInvToInbounds(current_time, INBOUND_INVENTORY_BROADCAST_INTERVAL);
                } else {
                    // Use half the delay for Masternode outbound peers, as there is less privacy concern for them.
                    tx_relay->m_next_inv_send_time = pto->GetVerifiedProRegTxHash().IsNull() ?
                                                     GetExponentialRand(current_time, OUTBOUND_INVENTORY_BROADCAST_INTERVAL) :
                                                     GetExponentialRand(current_time, OUTBOUND_INVENTORY_BROADCAST_INTERVAL / 2);
                }
            }

            // Time to send but the peer has requested we not relay transactions.
            if (fSendTrickle) {
                LOCK(tx_relay->m_bloom_filter_mutex);
                if (!tx_relay->m_relay_txs) tx_relay->m_tx_inventory_to_send.clear();
            }

            // Respond to BIP35 mempool requests
            if (fSendTrickle && tx_relay->m_send_mempool) {
                auto vtxinfo = m_mempool.infoAll();
                tx_relay->m_send_mempool = false;

                LOCK(tx_relay->m_bloom_filter_mutex);

                // Send invs for txes and corresponding IS-locks
                for (const auto& txinfo : vtxinfo) {
                    const uint256& hash = txinfo.tx->GetHash();
                    tx_relay->m_tx_inventory_to_send.erase(hash);
                    if (tx_relay->m_bloom_filter && !tx_relay->m_bloom_filter->IsRelevantAndUpdate(*txinfo.tx)) continue;

                    const auto dstx = m_cj_ctx->dstxman->GetDSTX(hash);
                    const bool is_dstx{static_cast<bool>(dstx)};
                    // Only the transaction's own item is held back from a peer that does not know the
                    // DFCN-scale denominations; its InstantSend lock below is still offered.
                    if (!(is_dstx && pto->nVersion < COINJOIN_DFCN_DENOMS_PROTO_VERSION && dstx.HasDfcnScaleDenomination())) {
                        int nInvType = is_dstx ? MSG_DSTX : MSG_TX;
                        tx_relay->m_tx_inventory_known_filter.insert(hash);
                        queueAndMaybePushInv(CInv(nInvType, hash));
                    }

                    const auto islock = m_llmq_ctx->isman->GetInstantSendLockByTxid(hash);
                    if (islock == nullptr) continue;
                    if (pto->nVersion < ISDLOCK_PROTO_VERSION) continue;
                    uint256 isLockHash{::SerializeHash(*islock)};
                    tx_relay->m_tx_inventory_known_filter.insert(isLockHash);
                    queueAndMaybePushInv(CInv(MSG_ISDLOCK, isLockHash));
                }

                // Send an inv for the best ChainLock we have
                const auto& clsig = m_llmq_ctx->clhandler->GetBestChainLock();
                if (!clsig.IsNull()) {
                    uint256 chainlockHash{::SerializeHash(clsig)};
                    tx_relay->m_tx_inventory_known_filter.insert(chainlockHash);
                    queueAndMaybePushInv(CInv(MSG_CLSIG, chainlockHash));
                }
                tx_relay->m_last_mempool_req = std::chrono::duration_cast<std::chrono::seconds>(current_time);
            }

            // Determine transactions to relay
            if (fSendTrickle) {
                LOCK(tx_relay->m_bloom_filter_mutex);

                // Produce a vector with all candidates for sending
                std::vector<std::set<uint256>::iterator> vInvTx;
                vInvTx.reserve(tx_relay->m_tx_inventory_to_send.size());
                for (std::set<uint256>::iterator it = tx_relay->m_tx_inventory_to_send.begin(); it != tx_relay->m_tx_inventory_to_send.end(); it++) {
                    vInvTx.push_back(it);
                }
                // Topologically and fee-rate sort the inventory we send for privacy and priority reasons.
                // A heap is used so that not all items need sorting if only a few are being sent.
                CompareInvMempoolOrder compareInvMempoolOrder(&m_mempool);
                std::make_heap(vInvTx.begin(), vInvTx.end(), compareInvMempoolOrder);
                // No reason to drain out at many times the network's capacity,
                // especially since we have many peers and some will draw much shorter delays.
                unsigned int nRelayedTransactions = 0;
                size_t broadcast_max{INVENTORY_BROADCAST_MAX_PER_1MB_BLOCK * MaxBlockSize() / 1000000 + (tx_relay->m_tx_inventory_to_send.size()/1000)*5};
                broadcast_max = std::min<size_t>(1000, broadcast_max);

                while (!vInvTx.empty() && nRelayedTransactions < broadcast_max) {
                    // Fetch the top element from the heap
                    std::pop_heap(vInvTx.begin(), vInvTx.end(), compareInvMempoolOrder);
                    std::set<uint256>::iterator it = vInvTx.back();
                    vInvTx.pop_back();
                    uint256 hash = *it;
                    // Remove it from the to-be-sent set
                    tx_relay->m_tx_inventory_to_send.erase(it);
                    // Check if not in the filter already
                    if (tx_relay->m_tx_inventory_known_filter.contains(hash)) {
                        continue;
                    }
                    // Not in the mempool anymore? don't bother sending it.
                    auto txinfo = m_mempool.info(hash);
                    if (!txinfo.tx) {
                        continue;
                    }
                    if (tx_relay->m_bloom_filter && !tx_relay->m_bloom_filter->IsRelevantAndUpdate(*txinfo.tx)) continue;
                    // One read of the DSTX cache decides both whether the item is held back and its type, as in
                    // the BIP35 reply: the cache can gain the envelope between two reads.
                    const auto dstx = m_cj_ctx->dstxman->GetDSTX(hash);
                    const bool is_dstx{static_cast<bool>(dstx)};
                    // A peer that does not know the DFCN-scale denominations is not offered such a DSTX.
                    // The check sits after the Bloom filter has seen the transaction (so a later spend of
                    // its outputs still matches for this peer) and before the announcement is booked (so the
                    // transaction does not become fetchable through an announcement the peer never got).
                    if (is_dstx && pto->nVersion < COINJOIN_DFCN_DENOMS_PROTO_VERSION && dstx.HasDfcnScaleDenomination()) continue;
                    // Send
                    State(pto->GetId())->m_recently_announced_invs.insert(hash);
                    nRelayedTransactions++;
                    {
                        // Expire old relay messages
                        while (!g_relay_expiration.empty() && g_relay_expiration.front().first < current_time)
                        {
                            mapRelay.erase(g_relay_expiration.front().second);
                            g_relay_expiration.pop_front();
                        }

                        auto ret = mapRelay.emplace(hash, std::move(txinfo.tx));
                        if (ret.second) {
                            g_relay_expiration.emplace_back(current_time + RELAY_TX_CACHE_TIME, ret.first);
                        }
                    }
                    int nInvType = is_dstx ? MSG_DSTX : MSG_TX;
                    tx_relay->m_tx_inventory_known_filter.insert(hash);
                    queueAndMaybePushInv(CInv(nInvType, hash));
                }
            }
        }
        {
            auto inv_relay = peer->GetInvRelay();

            // Send non-tx/non-block inventory items
            LOCK2(inv_relay->m_tx_inventory_mutex, inv_relay->m_bloom_filter_mutex);

            bool fSendIS = inv_relay->m_relay_txs && !pto->IsBlockRelayOnly();

            for (const auto& inv : inv_relay->vInventoryOtherToSend) {
                if (!inv_relay->m_relay_txs && NetMessageViolatesBlocksOnly(inv.GetCommand())) {
                    continue;
                }
                if (inv_relay->m_tx_inventory_known_filter.contains(inv.hash)) {
                    continue;
                }
                if (!fSendIS && inv.type == MSG_ISDLOCK) {
                    continue;
                }
                inv_relay->m_tx_inventory_known_filter.insert(inv.hash);
                queueAndMaybePushInv(inv);
            }
            inv_relay->vInventoryOtherToSend.clear();
        }
        if (!vInv.empty())
            m_connman.PushMessage(pto, msgMaker.Make(NetMsgType::INV, vInv));

        // Detect whether we're stalling
        auto stalling_timeout = m_block_stalling_timeout.load();
        if (state.m_stalling_since.count() && state.m_stalling_since < current_time - stalling_timeout) {
            // Stalling only triggers when the block download window cannot move. During normal steady state,
            // the download window should be much larger than the to-be-downloaded set of blocks, so disconnection
            // should only happen during initial block download.
            LogPrintf("Peer=%d%s is stalling block download, disconnecting\n", pto->GetId(), fLogIPs ? strprintf(" peeraddr=%s", pto->addr.ToStringAddrPort()) : "");
            pto->fDisconnect = true;
            // Increase timeout for the next peer so that we don't disconnect multiple peers if our own
            // bandwidth is insufficient.
            const auto new_timeout = std::min(2 * stalling_timeout, BLOCK_STALLING_TIMEOUT_MAX);
            if (stalling_timeout != new_timeout && m_block_stalling_timeout.compare_exchange_strong(stalling_timeout, new_timeout)) {
                LogPrint(BCLog::NET, "Increased stalling timeout temporarily to %d seconds\n", count_seconds(new_timeout));
            }
            return true;
        }
        // In case there is a block that has been in flight from this peer for block_interval * (1 + 0.5 * N)
        // (with N the number of peers from which we're downloading validated blocks), disconnect due to timeout.
        // We compensate for other peers to prevent killing off peers due to our own downstream link
        // being saturated. We only count validated in-flight blocks so peers can't advertise non-existing block hashes
        // to unreasonably increase our timeout.
        if (state.vBlocksInFlight.size() > 0) {
            QueuedBlock &queuedBlock = state.vBlocksInFlight.front();
            int nOtherPeersWithValidatedDownloads = m_peers_downloading_from - 1;
            if (current_time > state.m_downloading_since + std::chrono::seconds{consensusParams.nPowTargetSpacing} * (BLOCK_DOWNLOAD_TIMEOUT_BASE + BLOCK_DOWNLOAD_TIMEOUT_PER_PEER * nOtherPeersWithValidatedDownloads)) {
                LogPrintf("Timeout downloading block %s from peer=%d%s, disconnecting\n", queuedBlock.pindex->GetBlockHash().ToString(), pto->GetId(), fLogIPs ? strprintf(" peeraddr=%s", pto->addr.ToStringAddrPort()) : "");
                pto->fDisconnect = true;
                return true;
            }
        }
        // Check for headers sync timeouts
        if (state.fSyncStarted && state.m_headers_sync_timeout < std::chrono::microseconds::max()) {
            // Detect whether this is a stalling initial-headers-sync peer
            if (m_chainman.m_best_header->GetBlockTime() <= GetAdjustedTime() - nMaxTipAge) {
                if (current_time > state.m_headers_sync_timeout && nSyncStarted == 1 && (m_num_preferred_download_peers - state.fPreferredDownload >= 1)) {
                    // Disconnect a peer (without NetPermissionFlags::NoBan permission) if it is our only sync peer,
                    // and we have others we could be using instead.
                    // Note: If all our peers are inbound, then we won't
                    // disconnect our sync peer for stalling; we have bigger
                    // problems if we can't get any outbound peers.
                    if (!pto->HasPermission(NetPermissionFlags::NoBan)) {
                        LogPrintf("Timeout downloading headers from peer=%d%s, disconnecting\n", pto->GetId(), fLogIPs ? strprintf(" peeraddr=%s", pto->addr.ToStringAddrPort()) : "");
                        pto->fDisconnect = true;
                        return true;
                    } else {
                        LogPrintf("Timeout downloading headers from noban peer=%d%s, not disconnecting\n", pto->GetId(), fLogIPs ? strprintf(" peeraddr=%s", pto->addr.ToStringAddrPort()) : "");
                        // Reset the headers sync state so that we have a
                        // chance to try downloading from a different peer.
                        // Note: this will also result in at least one more
                        // getheaders message to be sent to
                        // this peer (eventually).
                        state.fSyncStarted = false;
                        nSyncStarted--;
                        state.m_headers_sync_timeout = 0us;
                    }
                }
            } else {
                // After we've caught up once, reset the timeout so we can't trigger
                // disconnect later.
                state.m_headers_sync_timeout = std::chrono::microseconds::max();
            }
        }

        // Check that outbound peers have reasonable chains
        // GetTime() is used by this anti-DoS logic so we can test this using mocktime
        ConsiderEviction(*pto, *peer, GetTime<std::chrono::seconds>());

        //
        // Message: getdata (blocks)
        //
        std::vector<CInv> vGetData;
        if (CanServeBlocks(*peer) && pto->CanRelay() && ((sync_blocks_and_headers_from_peer && !IsLimitedPeer(*peer)) || !m_chainman.ActiveChainstate().IsInitialBlockDownload()) && state.vBlocksInFlight.size() < MAX_BLOCKS_IN_TRANSIT_PER_PEER) {
            std::vector<const CBlockIndex*> vToDownload;
            NodeId staller = -1;
            FindNextBlocksToDownload(*peer, MAX_BLOCKS_IN_TRANSIT_PER_PEER - state.vBlocksInFlight.size(), vToDownload, staller);
            for (const CBlockIndex *pindex : vToDownload) {
                vGetData.push_back(CInv(MSG_BLOCK, pindex->GetBlockHash()));
                BlockRequested(pto->GetId(), *pindex);
                LogPrint(BCLog::NET, "Requesting block %s (%d) peer=%d\n", pindex->GetBlockHash().ToString(),
                    pindex->nHeight, pto->GetId());
            }
            if (state.vBlocksInFlight.empty() && staller != -1) {
                if (State(staller)->m_stalling_since == 0us) {
                    State(staller)->m_stalling_since = current_time;
                    LogPrint(BCLog::NET, "Stall started peer=%d\n", staller);
                }
            }
        }

        //
        // Message: getdata (non-blocks)
        //

        // For robustness, expire old requests after a long timeout, so that
        // we can resume downloading objects from a peer even if they
        // were unresponsive in the past.
        // Eventually we should consider disconnecting peers, but this is
        // conservative.
        if (state.m_object_download.m_check_expiry_timer <= current_time) {
            for (auto it=state.m_object_download.m_object_in_flight.begin(); it != state.m_object_download.m_object_in_flight.end();) {
                if (it->second <= current_time - GetObjectExpiryInterval(it->first.type)) {
                    LogPrint(BCLog::NET, "timeout of inflight object %s from peer=%d\n", it->first.ToString(), pto->GetId());
                    state.m_object_download.m_object_announced.erase(it->first);
                    state.m_object_download.m_object_in_flight.erase(it++);
                } else {
                    ++it;
                }
            }
            // On average, we do this check every GetObjectExpiryInterval. Randomize
            // so that we're not doing this for all peers at the same time.
            state.m_object_download.m_check_expiry_timer = current_time + GetObjectExpiryInterval(MSG_TX)/2 + GetRandMicros(GetObjectExpiryInterval(MSG_TX));
        }

        // DASH this code also handles non-TXs (Dash specific messages)
        auto& object_process_time = state.m_object_download.m_object_process_time;
        while (!object_process_time.empty() && object_process_time.begin()->first <= current_time && state.m_object_download.m_object_in_flight.size() < MAX_PEER_OBJECT_IN_FLIGHT) {
            const CInv inv = object_process_time.begin()->second;
            // Erase this entry from object_process_time (it may be added back for
            // processing at a later time, see below)
            object_process_time.erase(object_process_time.begin());
            // ConsumeObjectRequest clears only per-peer authorization, without a global erased
            // marker. Drop its stale scheduling entry instead of issuing another GETDATA.
            if (state.m_object_download.m_object_announced.count(inv) == 0 &&
                state.m_object_download.m_object_in_flight.count(inv) == 0) {
                continue;
            }
            if (g_erased_object_requests.count(inv.hash)) {
                LogPrint(BCLog::NET, "%s -- GETDATA skipping inv=(%s), peer=%d\n", __func__, inv.ToString(), pto->GetId());
                state.m_object_download.m_object_announced.erase(inv);
                state.m_object_download.m_object_in_flight.erase(inv);
                continue;
            }
            if (!AlreadyHave(inv)) {
                // If this object was last requested more than GetObjectInterval ago,
                // then request.
                const auto last_request_time = GetObjectRequestTime(inv);
                if (last_request_time <= current_time - GetObjectInterval(inv.type)) {
                    LogPrint(BCLog::NET, "Requesting %s peer=%d\n", inv.ToString(), pto->GetId());
                    vGetData.push_back(inv);
                    if (vGetData.size() >= MAX_GETDATA_SZ) {
                        m_connman.PushMessage(pto, msgMaker.Make(NetMsgType::GETDATA, vGetData));
                        vGetData.clear();
                    }
                    UpdateObjectRequestTime(inv, current_time);
                    state.m_object_download.m_object_in_flight.emplace(inv, current_time);
                    if (IsGetDataOnlyObject(inv.type)) {
                        // Remember that we asked, so that an answer arriving after the in-flight
                        // entry is gone -- erased because the object turned up elsewhere, or swept
                        // by expiry -- is not mistaken for an unsolicited push. See GetDataResponse.
                        state.m_recent_object_requests.insert(inv.hash,
                                                              RequestedObject{static_cast<uint32_t>(inv.type), current_time});
                    }
                } else {
                    // This object is in flight from someone else; queue
                    // up processing to happen after the download times out
                    // (with a slight delay for inbound peers, to prefer
                    // requests to outbound peers).
                    const auto next_process_time = CalculateObjectGetDataTime(inv, current_time, is_masternode, !state.fPreferredDownload);
                    object_process_time.emplace(next_process_time, inv);
                    LogPrint(BCLog::NET, "%s -- GETDATA re-queue inv=(%s), next_process_time=%d, delta=%d, peer=%d\n", __func__, inv.ToString(), next_process_time.count(), (next_process_time - current_time).count(), pto->GetId());
                }
            } else {
                // We have already seen this object, no need to download.
                state.m_object_download.m_object_announced.erase(inv);
                state.m_object_download.m_object_in_flight.erase(inv);
                LogPrint(BCLog::NET, "%s -- GETDATA already seen inv=(%s), peer=%d\n", __func__, inv.ToString(), pto->GetId());
            }
        }


        if (!vGetData.empty()) {
            m_connman.PushMessage(pto, msgMaker.Make(NetMsgType::GETDATA, vGetData));
            LogPrint(BCLog::NET, "SendMessages -- GETDATA -- pushed size = %lu peer=%d\n", vGetData.size(), pto->GetId());
        }
    } // release cs_main
    return true;
}
