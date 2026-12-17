// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_CHAINPARAMS_H
#define BITCOIN_CHAINPARAMS_H

#include <chainparamsbase.h>
#include <consensus/params.h>
#include <llmq/params.h>
#include <netaddress.h>
#include <primitives/block.h>
#include <protocol.h>
#include <util/hash_type.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

typedef std::map<int, uint256> MapCheckpoints;

struct CCheckpointData {
    MapCheckpoints mapCheckpoints;

    int GetHeight() const {
        const auto& final_checkpoint = mapCheckpoints.rbegin();
        return final_checkpoint->first /* height */;
    }
};

struct AssumeutxoHash : public BaseHash<uint256> {
    explicit AssumeutxoHash(const uint256& hash) : BaseHash(hash) {}
};

/**
 * Holds configuration for use during UTXO snapshot load and validation. The contents
 * here are security critical, since they dictate which UTXO snapshots are recognized
 * as valid.
 */
struct AssumeutxoData {
    //! The expected hash of the deserialized UTXO set.
    const AssumeutxoHash hash_serialized;

    //! Used to populate the nChainTx value, which is used during BlockManager::LoadBlockIndex().
    //!
    //! We need to hardcode the value here because this is computed cumulatively using block data,
    //! which we do not necessarily have at the time of snapshot load.
    const unsigned int nChainTx;
};

using MapAssumeutxo = std::map<int, const AssumeutxoData>;

/**
 * Holds various statistics on transactions within a chain. Used to estimate
 * verification progress during chain sync.
 *
 * See also: CChainParams::TxData, GuessVerificationProgress.
 */
struct ChainTxData {
    int64_t nTime;
    int64_t nTxCount;
    double dTxRate;
};

/**
 * CChainParams defines various tweakable parameters of a given instance of the
 * Dash system.
 */
class CChainParams
{
public:
    enum Base58Type {
        PUBKEY_ADDRESS,
        SCRIPT_ADDRESS,
        SECRET_KEY,     // BIP16
        EXT_PUBLIC_KEY, // BIP32
        EXT_SECRET_KEY, // BIP32

        MAX_BASE58_TYPES
    };

    const Consensus::Params& GetConsensus() const { return consensus; }
    const CMessageHeader::MessageStartChars& MessageStart() const { return pchMessageStart; }
    uint16_t GetDefaultPort() const { return nDefaultPort; }
    uint16_t GetDefaultPort(Network net) const
    {
        return net == NET_I2P ? I2P_SAM31_PORT : GetDefaultPort();
    }
    uint16_t GetDefaultPort(const std::string& addr) const
    {
        CNetAddr a;
        return a.SetSpecial(addr) ? GetDefaultPort(a.GetNetwork()) : GetDefaultPort();
    }
    uint16_t GetDefaultPlatformP2PPort() const { return nDefaultPlatformP2PPort; }
    uint16_t GetDefaultPlatformHTTPPort() const { return nDefaultPlatformHTTPPort; }

    const CBlock& GenesisBlock() const { return genesis; }
    const CBlock& DevNetGenesisBlock() const { return devnetGenesis; }
    /** Default value for -checkmempool and -checkblockindex argument */
    bool DefaultConsistencyChecks() const { return fDefaultConsistencyChecks; }
    /** Policy: Filter transactions that do not match well-defined patterns */
    bool RequireStandard() const { return fRequireStandard; }
    /** Require addresses specified with "-externalip" parameter to be routable */
    bool RequireRoutableExternalIP() const { return fRequireRoutableExternalIP; }
    /** If this chain allows time to be mocked */
    bool IsMockableChain() const { return m_is_mockable_chain; }
    /** If this chain is exclusively used for testing */
    bool IsTestChain() const { return m_is_test_chain; }
    uint64_t PruneAfterHeight() const { return nPruneAfterHeight; }
    /** Minimum free space (in GB) needed for data directory */
    uint64_t AssumedBlockchainSize() const { return m_assumed_blockchain_size; }
    /** Minimum free space (in GB) needed for data directory when pruned; Does not include prune target*/
    uint64_t AssumedChainStateSize() const { return m_assumed_chain_state_size; }
    /** Whether it is possible to mine blocks on demand (no retargeting) */
    bool MineBlocksOnDemand() const { return consensus.fPowNoRetargeting; }
    /** Allow multiple addresses to be selected from the same network group (e.g. 192.168.x.x) */
    bool AllowMultipleAddressesFromGroup() const { return fAllowMultipleAddressesFromGroup; }
    /** How long to wait until we allow retrying of a LLMQ connection  */
    int LLMQConnectionRetryTimeout() const { return nLLMQConnectionRetryTimeout; }
    /** Return the network string */
    std::string NetworkIDString() const { return strNetworkID; }
    /** Return the list of hostnames to look up for DNS seeds */
    const std::vector<std::string>& DNSSeeds() const { return vSeeds; }
    const std::vector<unsigned char>& Base58Prefix(Base58Type type) const { return base58Prefixes[type]; }
    int ExtCoinType() const { return nExtCoinType; }
    const std::vector<uint8_t>& FixedSeeds() const { return vFixedSeeds; }
    const CCheckpointData& Checkpoints() const { return checkpointData; }

    //! Get allowed assumeutxo configuration.
    //! @see ChainstateManager
    const MapAssumeutxo& Assumeutxo() const { return m_assumeutxo_data; }

    const ChainTxData& TxData() const { return chainTxData; }
    void UpdateDIP3Parameters(int nActivationHeight, int nEnforcementHeight);
    void UpdateBudgetParameters(int nMasternodePaymentsStartBlock, int nBudgetPaymentsStartBlock, int nSuperblockStartBlock);
    /**
     * Validate params for Masternodes EHF
     *
     * @param[in] nBit The version bit to update
     * @param[in] timePast The block time to validate if release is already time-outed
     * @return Whether params are legit and params are updated (if release is known)
     */
    bool IsValidMNActivation(int nBit, int64_t timePast) const;
    int PoolMinParticipants() const { return nPoolMinParticipants; }
    int PoolMaxParticipants() const { return nPoolMaxParticipants; }
    int FulfilledRequestExpireTime() const { return nFulfilledRequestExpireTime; }
    const std::vector<std::string>& SporkAddresses() const { return vSporkAddresses; }
    int MinSporkKeys() const { return nMinSporkKeys; }
    /** The P2PKH addresses whose signature makes a release signal (node/release_signals.h). With none, no signal counts. */
    const std::vector<std::string>& ReleaseAddresses() const { return vReleaseAddresses; }
    int CreditPoolPeriodBlocks() const { return nCreditPoolPeriodBlocks; }
    [[nodiscard]] std::optional<Consensus::LLMQParams> GetLLMQ(Consensus::LLMQType llmqType) const;

protected:
    CChainParams() {}

    Consensus::Params consensus;
    CMessageHeader::MessageStartChars pchMessageStart;
    uint16_t nDefaultPort;
    uint64_t nPruneAfterHeight;
    uint64_t m_assumed_blockchain_size;
    uint64_t m_assumed_chain_state_size;
    std::vector<std::string> vSeeds;
    std::vector<unsigned char> base58Prefixes[MAX_BASE58_TYPES];
    int nExtCoinType;
    std::string strNetworkID;
    CBlock genesis;
    CBlock devnetGenesis;
    std::vector<uint8_t> vFixedSeeds;
    bool fDefaultConsistencyChecks;
    bool fRequireStandard;
    bool fRequireRoutableExternalIP;
    bool m_is_test_chain;
    bool fAllowMultipleAddressesFromGroup;
    bool m_is_mockable_chain;
    int nLLMQConnectionRetryTimeout;
    CCheckpointData checkpointData;
    MapAssumeutxo m_assumeutxo_data;
    ChainTxData chainTxData;
    int nPoolMinParticipants;
    int nPoolMaxParticipants;
    int nFulfilledRequestExpireTime;
    std::vector<std::string> vSporkAddresses;
    int nMinSporkKeys;
    std::vector<std::string> vReleaseAddresses;
    uint16_t nDefaultPlatformP2PPort;
    uint16_t nDefaultPlatformHTTPPort;
    /// The number of blocks the credit pool tracks; 576 (one day) on mainnet, reduced on regtest
    int nCreditPoolPeriodBlocks;

    void AddLLMQ(Consensus::LLMQType llmqType);
};

/**
 * Creates and returns a std::unique_ptr<CChainParams> of the chosen chain.
 * @returns a CChainParams* of the chosen chain.
 * @throws a std::runtime_error if the chain is not supported.
 */
std::unique_ptr<const CChainParams> CreateChainParams(const ArgsManager& args, const std::string& chain);

/**
 * Refuse a network whose LLMQ roles do not match the profiles it registers.
 *
 * A role naming a type absent from consensus.llmqs does not degrade: GetLLMQ
 * returns nullopt and its consumers assert on it, so the first ChainLock at the
 * switchover height aborts every node at once -- and because ProcessNewChainLock
 * verifies a CLSIG before it looks the block up, any peer can reach that assert
 * remotely. The switchover type and its height are likewise two halves of one
 * decision: a type with no height never activates, a height with no type keeps
 * the legacy profile while every operator believes otherwise. Both are cheap to
 * catch here and expensive to discover in production.
 *
 * Throws std::runtime_error describing the first incoherence found.
 */
void CheckLLMQConfiguration(const CChainParams& params);

/**
 * Schedule the whole v23 consensus bundle at one height: the Q60 ChainLock and
 * InstantSend switchovers (profile and height each), the four proof-of-stake
 * rules, the fee burn, the bad-votes threshold change and the retirement of
 * superblocks. An unset height (std::numeric_limits<int>::max()) is a no-op
 * and leaves every rule on its pre-v23 branch. Throws std::runtime_error for a
 * height that is not positive or not on the Q60 DKG-interval grid. The
 * definition in chainparams.cpp says why the bundle is one number and not nine.
 */
void ApplyV23ActivationBundle(Consensus::Params& consensus, int height);

/**
 * Refuse a mainnet or testnet configuration that schedules part of the v23
 * bundle: all nine heights equal, the two switchover profiles named exactly
 * when they are, and M-02 -- dropped from v23 -- left unset. Other networks
 * schedule their gates one by one and are not checked. Throws
 * std::runtime_error describing the first field out of step.
 */
void CheckV23ActivationBundle(const Consensus::Params& consensus, const std::string& network);

/** Prepare the v23.1 a-d bundle at one H; UNSET is a no-op. The release
 *  heights remain UNSET until the user supplies them in December. */
void ApplyV231ActivationBundle(Consensus::Params& consensus, int height, const std::string& network);
/** Reject a partial v23.1 retirement/activation configuration. Regtest, which
 *  registers neither retired profile, is held only to a positive height. */
void CheckV231ActivationBundle(const Consensus::Params& consensus, const std::string& network);
/**
 * Refuse, on every network but regtest, a height for one of the Dash rule
 * packages DeFCoN's public networks never activate: V19, V20 and MN_RR. They
 * served the Dash Platform and Dash's
 * reward reallocations; DeFCoN has no Platform and schedules its own upgrades
 * by height, so any one of them switched on would run code no DeFCoN network
 * has run. Regtest keeps them for the inherited tests. Throws
 * std::runtime_error naming the first height that is set. SelectParams runs
 * it on the network chosen, once it is chosen.
 */
void CheckNeverActivatedDashRules(const Consensus::Params& consensus, const std::string& network);


/**
 * Return the currently selected parameters. This won't change after app
 * startup, except for unit tests.
 */
const CChainParams &Params();

/**
 * Sets the params returned by Params() to those for the given chain name: the
 * network the node runs on, chosen by the command line and the configuration.
 * @throws std::runtime_error when the chain is not supported, or its
 * parameters are refused (CheckNeverActivatedDashRules among others).
 */
void SelectParams(const std::string& chain);

/**
 * The same, without CheckNeverActivatedDashRules, for a selection made before
 * the configuration has chosen the network: the GUI's data directory dialog
 * reads its sizes from the network the command line names, and a refusal there
 * would stop the GUI on its way to another network. The network finally
 * chosen goes through SelectParams.
 * @throws std::runtime_error when the chain is not supported.
 */
void SelectProvisionalParams(const std::string& chain);

/**
 *Set the arguments for chainparams
 */
void SetupChainParamsOptions(ArgsManager& argsman);

#endif // BITCOIN_CHAINPARAMS_H
