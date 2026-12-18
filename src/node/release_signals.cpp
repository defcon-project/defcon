// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <node/release_signals.h>

#include <chain.h>
#include <chainparams.h>
#include <consensus/merkle.h>
#include <crypto/common.h>
#include <fs.h>
#include <key_io.h>
#include <logging.h>
#include <node/blockstorage.h>
#include <primitives/block.h>
#include <pubkey.h>
#include <script/script.h>
#include <tinyformat.h>
#include <util/check.h>
#include <util/message.h>

#include <algorithm>
#include <cassert>
#include <iterator>
#include <utility>
#include <variant>

namespace node {
namespace {
constexpr size_t DATA_SIZE{80};
constexpr size_t SIGNAL_SIZE{15};

/** The first height of the last `count` blocks of a chain with this tip. */
int FirstOf(int count, int tip_height) { return std::max(0, tip_height - count + 1); }

/** How many signals FindReleaseSignals() finds in a block, without taking them: one is held at a time. */
size_t CountReleaseSignals(const CBlock& block, int height)
{
    size_t count{0};
    for (const CTransactionRef& tx : block.vtx) {
        for (const CTxOut& txout : tx->vout) {
            const auto signed_signal{ParseReleaseSignal(txout.scriptPubKey)};
            if (signed_signal && CanCount(signed_signal->signal, height)) ++count;
        }
    }
    return count;
}

CReleaseSignals::ReadResult ReadStoredBlock(const CBlockIndex& index, CBlock& block, const Consensus::Params& consensus)
{
    const auto [stored, count] = WITH_LOCK(::cs_main, return std::make_pair((index.nStatus & BLOCK_HAVE_DATA) != 0, index.nTx));
    if (!stored) return CReleaseSignals::ReadResult::NOT_STORED;
    if (!ReadBlockFromDisk(block, &index, consensus)) return CReleaseSignals::ReadResult::FAILED;
    // ReadBlockFromDisk() compares the header alone with the index: the transactions read are the block's only where
    // they are as many as the node counted when it took the block, and pass the check of the merkle root of its header
    // (as where validation.cpp checks the transaction versions of the stored blocks).
    bool mutated{false};
    if (block.vtx.size() != count) return CReleaseSignals::ReadResult::FAILED;
    if (BlockMerkleRoot(block, &mutated) != block.hashMerkleRoot || mutated) return CReleaseSignals::ReadResult::FAILED;
    return CReleaseSignals::ReadResult::OK;
}

void LogUnreadable(const CBlockIndex& block, CReleaseSignals::ReadResult result)
{
    LogPrintf("Release signals: block %s at height %d %s; the signals are unknown until %d blocks follow it\n", block.GetBlockHash().ToString(),
              block.nHeight, result == CReleaseSignals::ReadResult::NOT_STORED ? "is pruned" : "cannot be read", ReleaseSignal::WINDOW);
}
} // namespace

std::string ReleaseSignal::FormatVersion(const std::array<uint8_t, 3>& version)
{
    return strprintf("%d.%d.%d", version[0], version[1], version[2]);
}

std::string ReleaseSignal::Text(const std::string& network) const
{
    const std::string start{strprintf("DeFCoN release signal 1 %s ", network)};
    const std::string release{Version()};
    const std::string end{strprintf("seq %d until %d", sequence, Until())};
    switch (type) {
    case Type::RECOMMENDED: return start + "recommended " + release + " " + end;
    case Type::MANDATORY: return start + "mandatory " + release + strprintf(" height %d ", mandatory_height) + end;
    case Type::WITHDRAWN: return start + "withdrawn " + release + " " + end;
    case Type::CANCEL: return start + strprintf("cancel seq %d", sequence);
    } // no default case, so the compiler can warn about missing cases
    assert(false);
}

std::optional<SignedReleaseSignal> ParseReleaseSignal(const CScript& script)
{
    if (script.size() != 3 + DATA_SIZE || script[0] != OP_RETURN || script[1] != OP_PUSHDATA1 || script[2] != DATA_SIZE) return std::nullopt;
    const unsigned char* data{script.data() + 3};
    if (data[0] != 'D' || data[1] != 'R' || data[2] != '1' || data[3] < 1 || data[3] > 4) return std::nullopt;

    ReleaseSignal signal;
    signal.type = ReleaseSignal::Type{data[3]};
    signal.version = {data[4], data[5], data[6]};
    signal.mandatory_height = ReadBE32(data + 7);
    signal.sequence = ReadBE16(data + 11);
    signal.expiry = ReadBE16(data + 13);

    if ((signal.mandatory_height != 0) != (signal.type == ReleaseSignal::Type::MANDATORY)) return std::nullopt;
    if (signal.type == ReleaseSignal::Type::CANCEL && (signal.version != decltype(signal.version){} || signal.expiry != 0)) return std::nullopt;
    return SignedReleaseSignal{signal, {data + SIGNAL_SIZE, data + DATA_SIZE}};
}

bool CanCount(const ReleaseSignal& signal, int height)
{
    if (signal.type == ReleaseSignal::Type::CANCEL) return true;
    return signal.Until() >= height && signal.Until() - height < ReleaseSignal::WINDOW;
}

std::vector<SignedReleaseSignal> FindReleaseSignals(const CBlock& block, int height)
{
    std::vector<SignedReleaseSignal> found;
    for (const CTransactionRef& tx : block.vtx) {
        for (const CTxOut& txout : tx->vout) {
            auto signed_signal{ParseReleaseSignal(txout.scriptPubKey)};
            if (signed_signal && CanCount(signed_signal->signal, height)) found.push_back(std::move(*signed_signal));
        }
    }
    return found;
}

ReleaseSigners::ReleaseSigners(const CChainParams& params) : m_network{params.NetworkIDString()}
{
    for (const std::string& address : params.ReleaseAddresses()) {
        const CTxDestination destination{DecodeDestination(address, params)};
        m_keys.push_back(*Assert(std::get_if<PKHash>(&destination)));
    }
}

bool ReleaseSigners::Signed(const SignedReleaseSignal& signed_signal) const
{
    CPubKey key;
    if (!key.RecoverCompact(MessageHash(signed_signal.signal.Text(m_network)), signed_signal.signature)) return false;
    return std::find(m_keys.begin(), m_keys.end(), PKHash(key)) != m_keys.end();
}

bool AddFound(std::vector<FoundReleaseSignal>& in_block, const FoundReleaseSignal& found)
{
    const auto copy{std::find_if(in_block.begin(), in_block.end(), [&](const FoundReleaseSignal& f) { return f.signal == found.signal; })};
    if (copy != in_block.end()) {
        std::rotate(copy, copy + 1, in_block.end());
        return false;
    }
    in_block.push_back(found);
    return true;
}

ReleaseState EvaluateReleaseSignals(const std::map<int, std::vector<FoundReleaseSignal>>& found, int height)
{
    ReleaseState state;
    const auto window_begin{found.lower_bound(std::max(0, height - ReleaseSignal::WINDOW + 1))};
    const auto window_end{found.upper_bound(height)};
    uint16_t cancelled_below{0};
    for (auto it{window_begin}; it != window_end; ++it) {
        for (const FoundReleaseSignal& f : it->second) {
            if (f.signal.type == ReleaseSignal::Type::CANCEL) cancelled_below = std::max(cancelled_below, f.signal.sequence);
        }
    }
    // The largest sequence number counts, and of equal ones the last in the chain.
    const auto newest = [](std::optional<FoundReleaseSignal>& slot, const FoundReleaseSignal& f) {
        if (!slot || f.signal.sequence >= slot->signal.sequence) slot = f;
    };
    std::map<std::array<uint8_t, 3>, std::optional<FoundReleaseSignal>> withdrawn;
    for (auto it{window_begin}; it != window_end; ++it) {
        for (const FoundReleaseSignal& f : it->second) {
            if (f.signal.type == ReleaseSignal::Type::CANCEL) continue;
            if (f.signal.sequence < cancelled_below || f.signal.Until() < height) continue;
            switch (f.signal.type) {
            case ReleaseSignal::Type::RECOMMENDED: newest(state.recommended, f); break;
            case ReleaseSignal::Type::MANDATORY: newest(state.mandatory, f); break;
            case ReleaseSignal::Type::WITHDRAWN: newest(withdrawn[f.signal.version], f); break;
            case ReleaseSignal::Type::CANCEL: break;
            } // no default case, so the compiler can warn about missing cases
        }
    }
    for (const auto& [_, f] : withdrawn) state.withdrawn.push_back(*f);
    return state;
}

CReleaseSignals::CReleaseSignals(const CChainParams& params, Reader reader, std::chrono::microseconds slice, OnStatus on_status, size_t max_queued)
    : m_network{params.NetworkIDString()},
      m_signers{params},
      m_reader{reader ? std::move(reader) : Reader{[&consensus = params.GetConsensus()](const CBlockIndex& index, CBlock& block) {
          return ReadStoredBlock(index, block, consensus);
      }}},
      m_slice{slice},
      m_on_status{std::move(on_status)},
      m_max_queued{max_queued}
{
}

void CReleaseSignals::Start(const CBlockIndex& tip)
{
    AssertLockHeld(::cs_main);
    CallFunctionInValidationInterfaceQueue([self = shared_from_this(), &tip] {
        if (self->m_tip) return;
        self->m_new_tip = &tip;
        self->Begin(&tip);
    });
}

void CReleaseSignals::UpdatedBlockTip(const CBlockIndex* pindexNew, const CBlockIndex*, bool fInitialDownload)
{
    m_new_tip = pindexNew;
    m_refused = {}; // the chain has come to this tip: a status that was refused before can be the active tip's now
    // The blocks of a new tip are connected before it is told: another tip than the one followed means that a
    // notification was missed, and everything is read again at once, not only when the next block comes.
    if (m_tip ? pindexNew != m_tip : !fInitialDownload) Begin(pindexNew);
    Report(); // at once, even while signals wait for their check: a status that is not complete takes the warnings away
    Schedule(); // the blocks kept below the window, which wait for this (HasWork())
}

void CReleaseSignals::BlockConnected(const std::shared_ptr<const CBlock>& block, const CBlockIndex* pindex)
{
    if (!m_tip) return;
    if (pindex->pprev != m_tip) return Begin(pindex); // not the next block: read everything again

    m_tip = pindex;
    const int keep_from{FirstOf(ReleaseSignal::WINDOW + MARGIN, pindex->nHeight)};
    // A block below the kept ones is read whole if the tip steps back to it: what was checked of it goes below, a block
    // that still waits for its turn or could not be read in it is let go, and the cursor goes up to the highest of them.
    while (!m_connected.empty() && m_connected.front().block->nHeight < keep_from) {
        m_queued -= m_connected.front().candidates.size();
        m_connected.pop_front();
    }
    while (!m_holes.empty() && m_holes.front() < keep_from) m_holes.pop_front();
    if (CursorHeight() < keep_from) MoveCursor(pindex->GetAncestor(keep_from - 1));

    const size_t count{CountReleaseSignals(*block, pindex->nHeight)};
    if (count > 0) {
        // Once a block waits on the disk, so do the ones after it: when its turn comes, the blocks before it are checked,
        // and its signals are the only ones held.
        const bool behind{!m_connected.empty() && !m_connected.back().read};
        if (behind || m_queued + count > m_max_queued) {
            if (!behind) {
                LogPrintf("Release signals: %u signals wait for their check; block %s at height %d and the ones after it are read back in their turn\n",
                          m_queued, pindex->GetBlockHash().ToString(), pindex->nHeight);
            }
            m_connected.push_back({pindex, /*read=*/false, {}});
        } else {
            std::vector<SignedReleaseSignal> candidates{Take(*block, pindex->nHeight)};
            m_queued += candidates.size();
            m_connected.push_back({pindex, /*read=*/true, std::move(candidates)});
        }
    }
    {
        LOCK(m_mutex);
        m_found.erase(m_found.begin(), m_found.lower_bound(keep_from));
        m_at = pindex;
        m_height = pindex->nHeight;
        m_read_from = ReadFrom();
        m_pending = m_connected.size();
    }
    // The chain can come back to the tip it was told at, and not be told again: a competing branch turned out invalid,
    // and the block of that tip was connected again. Its status is given now, before another block is read.
    Report();
    Schedule();
}

void CReleaseSignals::BlockDisconnected(const std::shared_ptr<const CBlock>&, const CBlockIndex* pindex)
{
    if (!m_tip) return;
    if (pindex != m_tip) return Begin(pindex->pprev);

    m_tip = pindex->pprev;
    if (!m_connected.empty() && m_connected.back().block == pindex) {
        m_queued -= m_connected.back().candidates.size();
        m_connected.pop_back();
    }
    if (!m_holes.empty() && m_holes.back() == pindex->nHeight) m_holes.pop_back();
    if (CursorHeight() >= pindex->nHeight) MoveCursor(pindex->pprev);
    {
        LOCK(m_mutex);
        m_found.erase(pindex->nHeight);
        m_at = pindex->pprev;
        m_height = pindex->nHeight - 1;
        m_read_from = ReadFrom();
        m_pending = m_connected.size();
    }
    Schedule(); // the window reaches a block lower now
}

void CReleaseSignals::Begin(const CBlockIndex* tip)
{
    if (m_signers.Empty()) return;
    m_tip = tip;
    m_connected.clear();
    m_queued = 0;
    m_holes.clear();
    MoveCursor(tip);
    {
        LOCK(m_mutex);
        m_found.clear();
        m_at = tip;
        m_height = CursorHeight();
        m_read_from = ReadFrom();
        m_pending = 0;
    }
    Schedule();
}

void CReleaseSignals::MoveCursor(const CBlockIndex* cursor)
{
    m_cursor = cursor;
    m_cursor_read = false;
    m_cursor_candidates.clear();
    m_cursor_unreadable = false; // a block it stopped at before is tried again when it comes back to it
}

int CReleaseSignals::CursorHeight() const { return m_cursor ? m_cursor->nHeight : -1; }

int CReleaseSignals::ReadFrom() const
{
    // Every hole is above the cursor: it connected after the cursor's block, and when the cursor goes up, the holes
    // below it are let go.
    return std::max(CursorHeight(), m_holes.empty() ? -1 : m_holes.back()) + 1;
}

std::vector<SignedReleaseSignal> CReleaseSignals::Take(const CBlock& block, int height)
{
    std::vector<SignedReleaseSignal> candidates{FindReleaseSignals(block, height)};
    const size_t held{m_queued + m_cursor_candidates.size() + candidates.size()};
    if (held > m_most_held) m_most_held = held;
    return candidates;
}

bool CReleaseSignals::HasWork() const
{
    if (!m_tip) return false;
    if (!m_connected.empty()) return true;
    if (m_cursor_unreadable || CursorHeight() < FirstOf(ReleaseSignal::WINDOW + MARGIN, m_tip->nHeight)) return false;
    // Below the window, the blocks are kept for a step back, and the status at this tip does not wait for them: they are
    // read once the chain has settled at the tip, after its status is given. A step back connects nothing, so such a read
    // could come between its blocks and the notification of its tip, and hold that back.
    return CursorHeight() >= FirstOf(ReleaseSignal::WINDOW, m_tip->nHeight) || m_tip == m_new_tip;
}

void CReleaseSignals::Schedule()
{
    if (m_busy || !HasWork()) return;
    m_busy = true;
    CallFunctionInValidationInterfaceQueue([self = shared_from_this()] { self->Work(); });
}

void CReleaseSignals::Work()
{
    const auto start{std::chrono::steady_clock::now()};
    bool more{true};
    do {
        if (m_stop || !HasWork()) {
            more = false;
            break;
        }
        Step();
        // After every step, so that a status that is complete now is given before the next read (the blocks kept below
        // the window are still read after it), and before another notification can change it.
        Report();
    } while (std::chrono::steady_clock::now() < start + m_slice);
    const int64_t took{std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()};
    if (took > m_longest_work) m_longest_work = took;
    // And before the work is seen to end: whoever waits for the end finds the status given.
    Report();
    if (more && !m_stop) {
        CallFunctionInValidationInterfaceQueue([self = shared_from_this()] { self->Work(); });
        return;
    }
    m_busy = false;
}

void CReleaseSignals::Step()
{
    if (!m_connected.empty()) {
        Pending& pending{m_connected.front()};
        if (!pending.read) {
            CBlock block;
            const ReadResult result{Read(*pending.block, block)};
            if (result == ReadResult::OK) {
                pending.candidates = Take(block, pending.block->nHeight);
                m_queued += pending.candidates.size();
            } else {
                // A hole: until the window has passed the block, nothing is reported, and what was read of the others is
                // kept. The queue is in the order of the heights, so it is the highest one.
                LogUnreadable(*pending.block, result);
                m_holes.push_back(pending.block->nHeight);
            }
            pending.read = true;
        } else if (pending.checked < pending.candidates.size()) {
            Check(pending.candidates[pending.checked++], *pending.block);
        }
        if (pending.read && pending.checked == pending.candidates.size()) {
            m_queued -= pending.candidates.size();
            m_connected.pop_front();
            LOCK(m_mutex);
            m_read_from = ReadFrom();
            m_pending = m_connected.size();
        }
        return;
    }
    if (!m_cursor_read) {
        CBlock block;
        const ReadResult result{Read(*m_cursor, block)};
        if (result != ReadResult::OK) {
            // What lies below is needed again only if the tip steps back. Until the chain has grown a whole window above
            // this block, nothing is reported.
            m_cursor_unreadable = true;
            LogUnreadable(*m_cursor, result);
            return;
        }
        std::vector<SignedReleaseSignal> candidates{Take(block, m_cursor->nHeight)};
        m_cursor_candidates.assign(std::make_move_iterator(candidates.begin()), std::make_move_iterator(candidates.end()));
        m_cursor_read = true;
    } else if (!m_cursor_candidates.empty()) {
        Check(m_cursor_candidates.front(), *m_cursor);
        m_cursor_candidates.pop_front();
    }
    if (m_cursor_candidates.empty()) {
        MoveCursor(m_cursor->pprev);
        LOCK(m_mutex);
        m_read_from = ReadFrom();
    }
}

CReleaseSignals::ReadResult CReleaseSignals::Read(const CBlockIndex& index, CBlock& block) const
{
    try {
        return m_reader(index, block);
    } catch (const fs::filesystem_error& e) {
        // ReadBlockFromDisk() opens the file before its own try block: an error of the file system there comes as this
        // exception, which would end the thread of the notification queue.
        LogPrintf("Release signals: block %s at height %d: %s\n", index.GetBlockHash().ToString(), index.nHeight,
                  fsbridge::get_filesystem_error_message(e));
        return ReadResult::FAILED;
    }
}

void CReleaseSignals::Check(const SignedReleaseSignal& candidate, const CBlockIndex& block)
{
    if (!m_signers.Signed(candidate)) return;
    {
        LOCK(m_mutex);
        if (!AddFound(m_found[block.nHeight], FoundReleaseSignal{candidate.signal, &block})) return;
    }
    // Outside the lock: whoever the log calls may ask for the status.
    LogPrintf("%s (block %s at height %d)\n", candidate.signal.Text(m_network), block.GetBlockHash().ToString(), block.nHeight);
}

void CReleaseSignals::Report()
{
    if (!m_on_status || m_stop || !m_tip || m_tip != m_new_tip) return;
    // A status is given at each new tip, and once more when it is complete there: anything else would be the same again.
    // This is asked after every step, so the status itself is only made when it is new.
    const Given now{WITH_LOCK(m_mutex, return Given(m_at, Complete()))};
    if (now == m_given || now == m_refused) return;
    const Status status{GetStatus()};
    if (m_on_status(status)) {
        m_given = {status.tip, status.complete};
    } else {
        m_refused = {status.tip, status.complete};
    }
}

bool CReleaseSignals::Complete() const
{
    AssertLockHeld(m_mutex);
    // m_pending: a connected block whose signals are not all checked yet.
    return m_height >= 0 && m_read_from <= FirstOf(ReleaseSignal::WINDOW, m_height) && m_pending == 0;
}

CReleaseSignals::Status CReleaseSignals::GetStatus() const
{
    LOCK(m_mutex);
    Status status;
    status.tip = m_at;
    status.height = m_height;
    if (!Complete()) return status;
    status.complete = true;
    status.state = EvaluateReleaseSignals(m_found, m_height);
    for (auto it{m_found.lower_bound(FirstOf(ReleaseSignal::WINDOW, m_height))}; it != m_found.end(); ++it) {
        for (const FoundReleaseSignal& found : it->second) status.last_sequence = std::max(status.last_sequence, found.signal.sequence);
    }
    return status;
}
} // namespace node
