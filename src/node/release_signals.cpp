// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <node/release_signals.h>

#include <chainparams.h>
#include <crypto/common.h>
#include <key_io.h>
#include <primitives/block.h>
#include <pubkey.h>
#include <script/script.h>
#include <tinyformat.h>
#include <util/check.h>
#include <util/message.h>

#include <algorithm>
#include <cassert>
#include <variant>

namespace node {
namespace {
constexpr size_t DATA_SIZE{80};
constexpr size_t SIGNAL_SIZE{15};
} // namespace

std::string ReleaseSignal::Text(const std::string& network) const
{
    const std::string start{strprintf("DeFCoN release signal 1 %s ", network)};
    const std::string release{strprintf("%d.%d.%d", version[0], version[1], version[2])};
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
} // namespace node
