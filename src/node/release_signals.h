// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_NODE_RELEASE_SIGNALS_H
#define BITCOIN_NODE_RELEASE_SIGNALS_H

#include <script/standard.h>
#include <sync.h>
#include <validationinterface.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class CBlock;
class CBlockIndex;
class CChainParams;
class CScript;

namespace node {
/**
 * What the project says about one of its releases, in an output of a transaction. A node only warns because of it: it
 * downloads and installs nothing.
 *
 * The output's script is OP_RETURN, OP_PUSHDATA1, 80 and 80 bytes of data, numbers big-endian:
 *
 *   0-2    "DR1"
 *   3      type
 *   4-6    version: major, minor, patch
 *   7-10   height from which the release is mandatory
 *   11-12  sequence number, which grows with every signal
 *   13-14  expiry, in units of EXPIRY_UNIT blocks from the start of the chain
 *   15-79  compact signature of Text(), made with signmessage and the key of an address in the chain parameters
 *
 * The first 15 bytes are the signal. The signature is not part of it: anyone can turn a valid one into another.
 */
struct ReleaseSignal {
    enum class Type : uint8_t {
        RECOMMENDED = 1,
        MANDATORY = 2,
        WITHDRAWN = 3, //!< nobody should run this version
        CANCEL = 4,    //!< voids the signals with a smaller sequence number
    };
    static constexpr int EXPIRY_UNIT{576};
    /** The blocks that count at a tip: the last WINDOW of the active chain. A signal ends while its block is among them. */
    static constexpr int WINDOW{20160};

    Type type{Type::RECOMMENDED};
    std::array<uint8_t, 3> version{}; //!< zero in a CANCEL
    uint32_t mandatory_height{0};     //!< zero unless MANDATORY
    uint16_t sequence{0};
    uint16_t expiry{0}; //!< zero in a CANCEL

    /** The last height at which the signal holds. */
    int Until() const { return expiry * EXPIRY_UNIT; }
    /** The text that is signed. */
    std::string Text(const std::string& network) const;
    /** The version as text, such as 23.3.0. */
    std::string Version() const { return FormatVersion(version); }
    static std::string FormatVersion(const std::array<uint8_t, 3>& version);

    friend bool operator==(const ReleaseSignal& a, const ReleaseSignal& b)
    {
        return a.type == b.type && a.version == b.version && a.mandatory_height == b.mandatory_height &&
               a.sequence == b.sequence && a.expiry == b.expiry;
    }
};

/** A signal as an output carries it: its signature is not checked yet. */
struct SignedReleaseSignal {
    ReleaseSignal signal;
    std::vector<unsigned char> signature; //!< 65 bytes
};

/** The signal in a script, if the script has the exact form of one and the fields its type does not use are zero. */
std::optional<SignedReleaseSignal> ParseReleaseSignal(const CScript& script);

/**
 * Whether a signal in a block at `height` can count: it holds in its own block, and it ends while that block is still in
 * the window. This depends on the block alone, so a signal is as valid after a restart as it was when its block
 * connected. A cancel can count in any block.
 */
bool CanCount(const ReleaseSignal& signal, int height);

/** The well-formed signals in the outputs of a block at `height` that can count there, in the order of the outputs. */
std::vector<SignedReleaseSignal> FindReleaseSignals(const CBlock& block, int height);

/** The keys whose signature makes a signal: those of the release addresses in the chain parameters. */
class ReleaseSigners
{
public:
    explicit ReleaseSigners(const CChainParams& params);
    /** Without an address no signal counts. */
    bool Empty() const { return m_keys.empty(); }
    /** Whether the signature is one of the keys', made with signmessage over the signal's text for this chain. */
    bool Signed(const SignedReleaseSignal& signed_signal) const;

private:
    const std::string m_network;
    std::vector<PKHash> m_keys;
};

/** A signal with a valid signature, and the block it is in. */
struct FoundReleaseSignal {
    ReleaseSignal signal;
    const CBlockIndex* block;
};

/**
 * Puts a valid signal among the others of its block, in the order of the outputs. A signal is kept once in a block, so
 * that a block full of copies of a valid one takes no memory; its place is that of its last valid copy, since of
 * signals with one sequence number the later counts. Returns whether it was not there yet.
 */
bool AddFound(std::vector<FoundReleaseSignal>& in_block, const FoundReleaseSignal& found);

/** What the signals say at a tip. */
struct ReleaseState {
    std::optional<FoundReleaseSignal> recommended;
    std::optional<FoundReleaseSignal> mandatory;
    std::vector<FoundReleaseSignal> withdrawn; //!< one for each version, by version
};

/**
 * The state at the tip at `height`, from the valid signals of the blocks up to it by height, each block's as AddFound()
 * keeps them. Only the last WINDOW blocks count. A cancel voids the signals with a smaller sequence number; a signal past
 * its last height does not count; of each type, and of withdrawn ones of each version, the largest sequence number
 * counts, and of equal ones the last in the chain.
 */
ReleaseState EvaluateReleaseSignals(const std::map<int, std::vector<FoundReleaseSignal>>& found, int height);

/**
 * The valid release signals in the last WINDOW blocks of the active chain, kept per block and only in memory.
 *
 * Nothing happens during the initial download, or when the chain parameters have no release address. At the first tip
 * after it the blocks are read back from the disk, newest first, and from then on blocks are followed as they connect
 * and disconnect. Until the whole window has been read GetStatus() reports nothing: a signal could look valid only
 * because the one that cancels it has not been read yet.
 *
 * A block that cannot be read, back from the tip or in its turn after it connected, leaves its signals unknown, and
 * GetStatus() reports nothing until the window has passed it or it is disconnected. What was read of the other blocks
 * is kept. Reading back from the tip stops at such a block, and tries it again when it comes back to it.
 *
 * All of the work is done in the queue of the validation notifications, in slices: after `slice` the rest goes to the
 * end of the queue, so the other subscribers' notifications wait for one slice at most, however many false signals a
 * block holds. A step of the work, one signature checked or one block read, is not cut: a slice ends after the step in
 * which its time ran out.
 *
 * The signals of the connected blocks wait for their check in memory, `max_queued` of them at most. When a block
 * connects its signals are counted, and taken from it only if they fit beside the waiting ones. If they do not, it and
 * the blocks connected after it are read back from the disk, each in its turn: no signal is lost to the limit, and a
 * block read back is checked alone, so more than `max_queued` wait only of a block that has more by itself. Besides
 * them wait the signals of the one block that is being read back from the tip. A waiting block that falls below the
 * kept ones is let go. Until the signals of the connected blocks are checked, GetStatus() reports nothing.
 */
class CReleaseSignals final : public CValidationInterface, public std::enable_shared_from_this<CReleaseSignals>
{
public:
    static constexpr std::chrono::microseconds DEFAULT_SLICE{20000};
    /** Blocks kept below the window, so that the window is still whole when the tip steps back this far. */
    static constexpr int MARGIN{576};
    /** More than the signals of a full block: an output of one takes 92 bytes, so 2 MB hold fewer than 21 740. */
    static constexpr size_t MAX_QUEUED{25000};

    enum class ReadResult {
        OK,
        NOT_STORED, //!< pruned
        FAILED,
    };
    using Reader = std::function<ReadResult(const CBlockIndex&, CBlock&)>;

    struct Status {
        bool complete{false};             //!< the whole window has been read and checked; `state` and `last_sequence` are empty until then
        const CBlockIndex* tip{nullptr};  //!< the tip this is true at, set whether or not it is complete: the notifications have reached it, the chain can be further
        int height{-1};                   //!< of the tip, set whether or not it is complete
        ReleaseState state;
        uint16_t last_sequence{0};        //!< the largest sequence number in the window, whether or not its signal holds
    };

    /**
     * Called in the notification queue with the status at the tip the chain settled at (in a reorganization, not on the
     * way there): when the tip is new, and once more as soon as the status there becomes complete, before another block
     * is read. A status that is not complete is given too: nothing is known then. Returns whether the status was taken:
     * one that was not (the active chain has moved on from its tip) is given again only after the next tip is told.
     */
    using OnStatus = std::function<bool(const Status&)>;

    /** `params` are the selected chain parameters. A test brings its own blocks, slice and limit. */
    explicit CReleaseSignals(const CChainParams& params, Reader reader = {}, std::chrono::microseconds slice = DEFAULT_SLICE,
                             OnStatus on_status = {}, size_t max_queued = MAX_QUEUED);

    /** Begin at the active tip, for a node that starts outside its initial download. The caller holds cs_main from
     *  reading the tip until here, so that the notifications queued after this are those of the blocks after it. */
    void Start(const CBlockIndex& tip) EXCLUSIVE_LOCKS_REQUIRED(::cs_main);
    /** Leave the rest of the work undone: after the call at most one more step begins. */
    void Stop() { m_stop = true; }
    /** Whether there is work in the queue. */
    bool Busy() const { return m_busy; }
    /** The longest call of the work function so far: a slice, with the step in which its time ran out. */
    std::chrono::microseconds LongestWork() const { return std::chrono::microseconds{m_longest_work.load()}; }
    /** The most candidate signals held at once so far: those of the connected blocks not done yet (all of a block's,
     *  the checked ones too, until the block is done), and those of the block being read back from the tip. */
    size_t MostHeld() const { return m_most_held; }

    Status GetStatus() const EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);

protected:
    void UpdatedBlockTip(const CBlockIndex* pindexNew, const CBlockIndex* pindexFork, bool fInitialDownload) override EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    void BlockConnected(const std::shared_ptr<const CBlock>& block, const CBlockIndex* pindex) override EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    void BlockDisconnected(const std::shared_ptr<const CBlock>& block, const CBlockIndex* pindex) override EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);

private:
    /** A connected block whose signals are not all checked. */
    struct Pending {
        const CBlockIndex* block;
        bool read;                                   //!< false: its signals were not taken, the block is read back in its turn
        std::vector<SignedReleaseSignal> candidates; //!< empty until it is read
        size_t checked{0};                           //!< of the candidates
    };

    // What follows runs in the notification queue only, one call after the other.
    void Begin(const CBlockIndex* tip) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    void MoveCursor(const CBlockIndex* cursor);
    int CursorHeight() const;
    /** The lowest height from which every block up to the tip has been read, or waits in m_connected. */
    int ReadFrom() const;
    /** The signals of a block that can count there, taken from it; MostHeld() counts them with those already held. */
    std::vector<SignedReleaseSignal> Take(const CBlock& block, int height);
    /** The reader's result; an error of the file system is a read that failed. */
    ReadResult Read(const CBlockIndex& index, CBlock& block) const;
    bool HasWork() const;
    void Schedule();
    void Work() EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    void Step() EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    void Check(const SignedReleaseSignal& candidate, const CBlockIndex& block) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    /** The status to m_on_status, if it is new: neither taken nor refused before. */
    void Report() EXCLUSIVE_LOCKS_REQUIRED(!m_mutex);
    /** Whether the whole window has been read and checked. */
    bool Complete() const EXCLUSIVE_LOCKS_REQUIRED(m_mutex);

    const std::string m_network;
    const ReleaseSigners m_signers;
    const Reader m_reader;
    const std::chrono::microseconds m_slice;
    const OnStatus m_on_status;
    const size_t m_max_queued;

    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_busy{false};
    std::atomic<int64_t> m_longest_work{0}; //!< in microseconds
    std::atomic<size_t> m_most_held{0};

    // Used in the notification queue only.
    const CBlockIndex* m_tip{nullptr};    //!< null until the work begins
    const CBlockIndex* m_new_tip{nullptr}; //!< the last tip the chain settled at; in a reorganization m_tip is on its way there
    using Given = std::pair<const CBlockIndex*, bool>; //!< the tip of a status, and whether it is complete
    Given m_given{nullptr, false};         //!< of the last status taken
    Given m_refused{nullptr, false};       //!< of the last status not taken; cleared when a tip is told
    std::deque<Pending> m_connected;      //!< the blocks connected since that have signals, oldest first
    size_t m_queued{0};                   //!< candidates held in m_connected
    std::deque<int> m_holes;              //!< connected blocks that could not be read in their turn, lowest first
    const CBlockIndex* m_cursor{nullptr}; //!< the next block to read back; null below the first block
    bool m_cursor_read{false};            //!< the cursor's block is read, and these are left of it:
    std::deque<SignedReleaseSignal> m_cursor_candidates;
    bool m_cursor_unreadable{false};      //!< reading back stopped at the cursor's block

    mutable Mutex m_mutex; //!< never held while a block is read or a signature is checked
    const CBlockIndex* m_at GUARDED_BY(m_mutex){nullptr}; //!< m_tip, for GetStatus()
    int m_height GUARDED_BY(m_mutex){-1};
    int m_read_from GUARDED_BY(m_mutex){0}; //!< ReadFrom()
    size_t m_pending GUARDED_BY(m_mutex){0}; //!< blocks in m_connected
    std::map<int, std::vector<FoundReleaseSignal>> m_found GUARDED_BY(m_mutex); //!< by height, as AddFound() keeps them
};
} // namespace node

#endif // BITCOIN_NODE_RELEASE_SIGNALS_H
