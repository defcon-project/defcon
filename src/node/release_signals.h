// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_NODE_RELEASE_SIGNALS_H
#define BITCOIN_NODE_RELEASE_SIGNALS_H

#include <script/standard.h>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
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
} // namespace node

#endif // BITCOIN_NODE_RELEASE_SIGNALS_H
