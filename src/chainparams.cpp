// Copyright (c) 2010 Satoshi Nakamoto
// Copyright (c) 2009-2020 The Bitcoin Core developers
// Copyright (c) 2014-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <chainparams.h>

#include <chainparamsseeds.h>
#include <consensus/merkle.h>
#include <deploymentinfo.h>
#include <llmq/params.h>
#include <util/ranges.h>
#include <util/system.h>
#include <util/underlying.h>
#include <versionbits.h>

#include <arith_uint256.h>

#include <assert.h>

static CBlock CreateGenesisBlock(const char* pszTimestamp, const CScript& genesisOutputScript, uint32_t nTime, uint32_t nNonce, uint32_t nBits, int32_t nVersion, const CAmount& genesisReward)
{
    CMutableTransaction txNew;
    txNew.nVersion = 1;
    txNew.vin.resize(1);
    txNew.vout.resize(1);
    txNew.vin[0].scriptSig = CScript() << 486604799 << CScriptNum(4) << std::vector<unsigned char>((const unsigned char*)pszTimestamp, (const unsigned char*)pszTimestamp + strlen(pszTimestamp));
    txNew.vout[0].nValue = genesisReward;
    txNew.vout[0].scriptPubKey = genesisOutputScript;

    CBlock genesis;
    genesis.nTime    = nTime;
    genesis.nBits    = nBits;
    genesis.nNonce   = nNonce;
    genesis.nVersion = nVersion;
    genesis.vtx.push_back(MakeTransactionRef(std::move(txNew)));
    genesis.hashPrevBlock.SetNull();
    genesis.hashMerkleRoot = BlockMerkleRoot(genesis);
    return genesis;
}

static CBlock CreateDevNetGenesisBlock(const uint256 &prevBlockHash, const std::string& devNetName, uint32_t nTime, uint32_t nNonce, uint32_t nBits, const CAmount& genesisReward)
{
    assert(!devNetName.empty());

    CMutableTransaction txNew;
    txNew.nVersion = 1;
    txNew.vin.resize(1);
    txNew.vout.resize(1);
    // put height (BIP34) and devnet name into coinbase
    txNew.vin[0].scriptSig = CScript() << 1 << std::vector<unsigned char>(devNetName.begin(), devNetName.end());
    txNew.vout[0].nValue = genesisReward;
    txNew.vout[0].scriptPubKey = CScript() << OP_RETURN;

    CBlock genesis;
    genesis.nTime    = nTime;
    genesis.nBits    = nBits;
    genesis.nNonce   = nNonce;
    genesis.nVersion = 4;
    genesis.vtx.push_back(MakeTransactionRef(std::move(txNew)));
    genesis.hashPrevBlock = prevBlockHash;
    genesis.hashMerkleRoot = BlockMerkleRoot(genesis);
    return genesis;
}

/**
 * Build the genesis block. Note that the output of its generation
 * transaction cannot be spent since it did not originally exist in the
 * database.
 *
 * CBlock(hash=00000ffd590b14, ver=1, hashPrevBlock=00000000000000, hashMerkleRoot=e0028e, nTime=1390095618, nBits=1e0ffff0, nNonce=28917698, vtx=1)
 *   CTransaction(hash=e0028e, ver=1, vin.size=1, vout.size=1, nLockTime=0)
 *     CTxIn(COutPoint(000000, -1), coinbase 04ffff001d01044c5957697265642030392f4a616e2f3230313420546865204772616e64204578706572696d656e7420476f6573204c6976653a204f76657273746f636b2e636f6d204973204e6f7720416363657074696e6720426974636f696e73)
 *     CTxOut(nValue=50.00000000, scriptPubKey=0xA9037BAC7050C479B121CF)
 *   vMerkleTree: e0028e
 */
static CBlock CreateGenesisBlock(uint32_t nTime, uint32_t nNonce, uint32_t nBits, int32_t nVersion, const CAmount& genesisReward)
{
    const char* pszTimestamp = "DeFCoN 2026";
    const CScript genesisOutputScript = CScript() << ParseHex("040184710fa689ad5023690c80f3a49c8f13f8d45b8c857fbcbc8bc4a8e4d3eb4b10f4d4604fa08dce601aaf0f470216fe1b51850b4acf21b179c45070ac7b03a9") << OP_CHECKSIG;
    return CreateGenesisBlock(pszTimestamp, genesisOutputScript, nTime, nNonce, nBits, nVersion, genesisReward);
}

static CBlock FindDevNetGenesisBlock(const CBlock &prevBlock, const CAmount& reward)
{
    std::string devNetName = gArgs.GetDevNetName();
    assert(!devNetName.empty());

    CBlock block = CreateDevNetGenesisBlock(prevBlock.GetHash(), devNetName, prevBlock.nTime + 1, 0, prevBlock.nBits, reward);

    arith_uint256 bnTarget;
    bnTarget.SetCompact(block.nBits);

    for (uint32_t nNonce = 0; nNonce < UINT32_MAX; nNonce++) {
        block.nNonce = nNonce;

        uint256 hash = block.GetHash();
        if (UintToArith256(hash) <= bnTarget)
            return block;
    }

    // This is very unlikely to happen as we start the devnet with a very low difficulty. In many cases even the first
    // iteration of the above loop will give a result already
    error("FindDevNetGenesisBlock: could not find devnet genesis block for %s", devNetName);
    assert(false);
}

bool CChainParams::IsValidMNActivation(int nBit, int64_t timePast) const
{
    assert(nBit < VERSIONBITS_NUM_BITS);

    for (int index = 0; index < Consensus::MAX_VERSION_BITS_DEPLOYMENTS; ++index) {
        if (consensus.vDeployments[index].bit == nBit) {
            auto& deployment = consensus.vDeployments[index];
            if (timePast > deployment.nTimeout || timePast < deployment.nStartTime) {
                LogPrintf("%s: activation by bit=%d deployment='%s' is out of time range start=%lld timeout=%lld\n", __func__, nBit, VersionBitsDeploymentInfo[Consensus::DeploymentPos(index)].name, deployment.nStartTime, deployment.nTimeout);
                continue;
            }
            if (!deployment.useEHF) {
                LogPrintf("%s: trying to set MnEHF for non-masternode activation fork bit=%d\n", __func__, nBit);
                return false;
            }
            LogPrintf("%s: set MnEHF for bit=%d is valid\n", __func__, nBit);
            return true;
        }
    }
    LogPrintf("%s: WARNING: unknown MnEHF fork bit=%d\n", __func__, nBit);
    return true;
}

void CChainParams::AddLLMQ(Consensus::LLMQType llmqType)
{
    assert(!GetLLMQ(llmqType).has_value());
    for (const auto& llmq_param : Consensus::available_llmqs) {
        if (llmq_param.type == llmqType) {
            consensus.llmqs.push_back(llmq_param);
            return;
        }
    }
    error("CChainParams::%s: unknown LLMQ type %d", __func__, static_cast<uint8_t>(llmqType));
    assert(false);
}

std::optional<Consensus::LLMQParams> CChainParams::GetLLMQ(Consensus::LLMQType llmqType) const
{
    for (const auto& llmq_param : consensus.llmqs) {
        if (llmq_param.type == llmqType) {
            return std::make_optional(llmq_param);
        }
    }
    return std::nullopt;
}

/**
 * The v23 activation bundle.
 *
 * Every consensus change gated on this chain since v22.1.4 activates on mainnet
 * and on testnet at ONE height, in ONE commit, and the two constants below are
 * that commit's whole surface. ApplyV23ActivationBundle is the only place the
 * nine gated fields are written for those two networks, so the release sets a
 * number and nothing else. The Sentinel layer is scheduled from the same
 * number: it starts observing at H + V23_DSL_ACTIVATION_OFFSET, and its
 * enforcing half (nDSLEnforcementHeight) gets no height from v23 at all --
 * punishment is a later release's decision, taken after the shadow window has
 * been measured on these networks (owner, 2026-09-20), and
 * CheckV23ActivationBundle refuses a value for it until that release edits
 * the refusal on purpose, exactly as it does for M-02. The offset being
 * positive is not only readability: a service commitment must be attested by
 * the ChainLock quorum type resolved at its own height (pose_service.cpp,
 * bad-dsl-quorum-type), and that type becomes Q60 only at H, so a layer
 * starting at or below H would demand a quorum it never attests with. The
 * check's exact equality is what keeps H1 above H.
 * Devnet keeps its own history -- the rules shipped
 * there one at a time, each at the height it was measured at -- and regtest
 * schedules them by name; neither goes through here.
 *
 * Unset (std::numeric_limits<int>::max(), "never") keeps every rule on its
 * pre-v23 branch. The Q60 profile is registered on both networks regardless,
 * so that the activating commit changes numbers and not code: a registered
 * profile with no switchover height is dormant, because
 * IsQuorumTypeEnabledInternal reads an unset height as "never"
 * (llmq/options.cpp:176-178). That is not a new state for mainnet -- it has
 * registered LLMQ_100_67, which never forms, all along.
 *
 * The height has to sit on a Q60 DKG-interval boundary. Formation opens
 * (signingActiveQuorumCount + 1) intervals before it, and a height off the
 * grid loses part of the first of those.
 *
 * CheckV23ActivationBundle, run at startup for mainnet and testnet, refuses a
 * configuration that sets some of the nine and not the others, so a partial
 * edit fails in the first unit-test run rather than at the first block after
 * it.
 */
//! The one number the DAO sets for mainnet. Unset keeps the bundle dormant.
static constexpr int V23_MAINNET_ACTIVATION_HEIGHT = 144888;
//! Testnet's height. The v23 release leaves testnet unscheduled.
static constexpr int V23_TESTNET_ACTIVATION_HEIGHT = std::numeric_limits<int>::max();
//! The v23.1 height of mainnet, set by the release decision: a multiple of 576,
//! about 21 December 2026 at the measured block time.
static constexpr int V231_MAINNET_ACTIVATION_HEIGHT = 191232;
//! Testnet and devnet stay unscheduled in v23.1.0; devnet takes -v231activationheight.
static constexpr int V231_TESTNET_ACTIVATION_HEIGHT = std::numeric_limits<int>::max();
static constexpr int V231_DEVNET_ACTIVATION_HEIGHT = std::numeric_limits<int>::max();

//! Blocks between H and the Sentinel layer's first observed epoch: one day of
//! Q60 intervals (24 x 24), so the hour the switchover itself lands in is not
//! also the layer's first recorded hour, and a fault at H is told apart from a
//! fault in the layer. A multiple of the epoch interval, so H1 sits on the
//! same grid as H.
static constexpr int V23_DSL_ACTIVATION_OFFSET = 24 * 24;

void ApplyV23ActivationBundle(Consensus::Params& consensus, int height)
{
    static constexpr int UNSET = std::numeric_limits<int>::max();
    if (height == UNSET) return;
    if (height <= 0) {
        throw std::runtime_error(strprintf("%s: the v23 activation height must be positive, got %d", __func__, height));
    }
    const auto q60 = ranges::find_if(Consensus::available_llmqs,
                                     [](const auto& p) { return p.type == Consensus::LLMQType::LLMQ_DEFCON; });
    assert(q60 != Consensus::available_llmqs.end());
    if (height % q60->dkgInterval != 0) {
        throw std::runtime_error(strprintf("%s: the v23 activation height %d is not a multiple of the Q60 DKG interval %d",
                                           __func__, height, q60->dkgInterval));
    }
    if (height > UNSET - V23_DSL_ACTIVATION_OFFSET) {
        throw std::runtime_error(strprintf("%s: the v23 activation height %d leaves no room for the Sentinel offset %d",
                                           __func__, height, V23_DSL_ACTIVATION_OFFSET));
    }
    // The layer's first epoch has to start on the epoch grid, and that grid is
    // the DSL's own interval, not the Q60 one: both are 24 today and nothing
    // ties them together. The sum cannot overflow past the check above, and an
    // interval that is not positive is refused rather than divided by.
    if (consensus.nDSLEpochInterval <= 0 ||
        (height + V23_DSL_ACTIVATION_OFFSET) % consensus.nDSLEpochInterval != 0) {
        throw std::runtime_error(strprintf("%s: the Sentinel start %d is not a multiple of the DSL epoch interval %d",
                                           __func__, height + V23_DSL_ACTIVATION_OFFSET, consensus.nDSLEpochInterval));
    }

    consensus.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
    consensus.nChainLocksV2ActivationHeight = height;
    consensus.llmqTypeDIP0024InstantSendV2 = Consensus::LLMQType::LLMQ_DEFCON;
    consensus.nInstantSendV2ActivationHeight = height;
    consensus.nPosKernelV2ActivationHeight = height;
    consensus.nPosCoinbaseBoundActivationHeight = height;
    consensus.nPosStakeModifierV2ActivationHeight = height;
    consensus.nPosBlockTimeBoundActivationHeight = height;
    consensus.nPosFeeBurnActivationHeight = height;
    consensus.nDkgBadVotesV2ActivationHeight = height;
    // Superblocks are retired at the same height: the reward schedule has no
    // governance share, so the feature is unused (AreSuperblocksEnabled).
    consensus.nSuperblocksRetiredHeight = height;

    // H1: the Sentinel layer observes from one day after H, attesting with the
    // Q60 quorums the same number brings into being. H2, the enforcing half
    // (nDSLEnforcementHeight), is deliberately NOT written here -- see the
    // bundle's comment above for the decision.
    consensus.nDSLActivationHeight = height + V23_DSL_ACTIVATION_OFFSET;
}

/**
 * Main network on which people trade goods and services.
 */
class CMainParams : public CChainParams {
public:
    CMainParams() {
        strNetworkID = CBaseChainParams::MAIN;
        consensus.nSubsidyHalvingInterval = 210240; // Note: actual number of blocks per calendar year with DGW v3 is ~200700 (for example 449750 - 249050)
        consensus.BIP16Height = 0;
        consensus.nMasternodePaymentsStartBlock = 240;
        consensus.nMasternodePaymentsIncreaseBlock = 350;
        consensus.nMasternodePaymentsIncreasePeriod = 10;
        consensus.nInstantSendConfirmationsRequired = 2;
        consensus.nInstantSendKeepLock = 6;
        consensus.nBudgetPaymentsStartBlock = 1000;
        consensus.nBudgetPaymentsCycleBlocks = 50;
        consensus.nBudgetPaymentsWindowBlocks = 10;
        consensus.nSuperblockStartBlock = 1500;
        consensus.nSuperblockStartHash = uint256();
        consensus.nSuperblockCycle = 16616;
        consensus.nSuperblockMaturityWindow = 1662;
        consensus.nGovernanceMinQuorum = 10;
        consensus.nGovernanceFilterElements = 500;
        consensus.nMasternodeMinimumConfirmations = 1;
        consensus.BIP34Height = 1;
        consensus.BIP34Hash = uint256();
        consensus.BIP65Height = 1;
        consensus.BIP66Height = 1;
        consensus.BIP147Height = 1;
        consensus.CSVHeight = 1;
        consensus.DIP0001Height = 2;
        consensus.DIP0003Height = 1000;
        consensus.DIP0003EnforcementHeight = 1100;
        consensus.DIP0003EnforcementHash = uint256();
        consensus.DIP0008Height = 1200;
        consensus.V19Height = std::numeric_limits<int>::max();
        consensus.V20Height = std::numeric_limits<int>::max();
        consensus.MN_RRHeight = std::numeric_limits<int>::max();
        consensus.MinBIP9WarningHeight = 2 + 2016;
        consensus.powLimit = uint256S("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"); // ~uint256(0) >> 20
        consensus.nPowTargetTimespan = 24 * 60 * 60; // Dash: 1 day
        consensus.nPowTargetSpacing = 2.5 * 60; // Dash: 2.5 minutes
        consensus.fPowAllowMinDifficultyBlocks = false;
        consensus.fPowNoRetargeting = false;
        consensus.nPowKGWHeight = 4002; // nPowKGWHeight >= nPowDGWHeight means "no KGW"
        consensus.nPowDGWHeight = 4002; // TODO: make sure to drop all spork6 related code on next testnet reset
        consensus.nRuleChangeActivationThreshold = 1512; // 75% for testchains
        consensus.nMinerConfirmationWindow = 2016; // nPowTargetTimespan / nPowTargetSpacing
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = Consensus::BIP9Deployment::NEVER_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].bit = 11;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nStartTime = 1728864000;   // October 14, 2024
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nWindowSize = 100;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nThresholdStart = 80;     // 80% of 100
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nThresholdMin = 60;       // 60% of 100
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nFalloffCoeff = 5;          // this corresponds to 10 periods
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].useEHF = true;

        consensus.nForkRecoveryAnchorHeight = 103536;
        consensus.hashForkRecoveryAnchor = uint256S("0x7b9b767a13d10f2ffa012f8ca05aa80ad9df0719ae3f47cd66251c2a2044d863");
        consensus.nForkRecoveryActivationHeight = 113117;

        consensus.premineAddress = CScript() << ParseHex("867e79565f4443e588e3d11997215df2c4d181495eba1db35714ecc4a743b906e24636de1d2104635ca6056afbb4d9f0") << OP_CHECKSIG;
        consensus.lastPowBlock = 999;
        consensus.posTargetTimespan = consensus.nPowTargetTimespan;
        consensus.posTargetSpacing = consensus.nPowTargetSpacing;
        consensus.posTimestampMask = 5;
        consensus.stakeValueRange = { 10000 * COIN, 12500000 * COIN };
        consensus.stakeAgeRange = { 60 * 60, 60 * 60 * 24 * 60 };
        // Gated consensus activations are not assigned here one by one. They
        // flip together, at V23_MAINNET_ACTIVATION_HEIGHT, through
        // ApplyV23ActivationBundle below the LLMQ registrations -- and while
        // that constant is unset every one of them keeps its unreachable
        // default. UNTIL THEN THE PoS KERNEL RUNS THE PRE-#109 RULES ON
        // MAINNET: the weighted-target multiply that truncates at 256 bits,
        // and the stakeAgeRange upper bound just above.
        //
        // The bundle: nChainLocksV2ActivationHeight (Q60) with its InstantSend
        // counterpart, nPosKernelV2ActivationHeight,
        // nPosCoinbaseBoundActivationHeight, nPosStakeModifierV2ActivationHeight,
        // nPosBlockTimeBoundActivationHeight, nPosFeeBurnActivationHeight,
        // nDkgBadVotesV2ActivationHeight and nSuperblocksRetiredHeight -- and,
        // from the same number,
        // nDSLActivationHeight = H + V23_DSL_ACTIVATION_OFFSET, the Sentinel
        // layer's first observed hour. nDSLEnforcementHeight stays unset: the
        // punishing half is a later release's decision (see the bundle above).
        // CheckV23ActivationBundle refuses to start a node that sets any of
        // them in isolation, or that gives enforcement a height here.
        //
        // Two candidates were deliberately DROPPED from that set and get no
        // height here or anywhere else. M-02 (nStrictBLSSigSizeActivationHeight,
        // 2026-09-05): it can render a currently-valid unspent output
        // unspendable, and whether any such output exists on this chain was
        // never measured -- scantxoutset cannot filter by type. The K-03
        // chainwork reweighting (2026-09-04): never implemented at all, because
        // LoadBlockIndex recomputes nChainWork from GetBlockProof at every
        // startup, so changing the formula demands re-deriving nMinimumChainWork
        // in the same commit, and getting that wrong freezes every restarted
        // node in permanent IBD.
        //
        // The filter both failed, and it is the one to apply to any future
        // candidate: a rule that can TAKE something away does not ride a bundle
        // whose other members only constrain what a block producer may do from
        // the height onward. Those were measured history-compatible before being
        // scheduled; these two could not be.
        // (Testnet is in the same state and gets its heights in the same pass.)
        consensus.posLimit = uint256S("0000000fffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
        consensus.regularMnCollateral = 1000000 * COIN;
        consensus.regularVoteWeight = 1;
        consensus.regularPaymentWeight = 1;
        consensus.evoMnCollateral = 4000000 * COIN;
        consensus.evoVoteWeight = 4;
        consensus.evoPaymentWeight = 4;
        consensus.computeMnCollateral = 4000000 * COIN;
        consensus.computeVoteWeight = 1;
        consensus.computePaymentWeight = 5;
        consensus.minStaticCollateral = 8064;

        // The best chain should have at least this much work: the chain work of block 177408.
        consensus.nMinimumChainWork = uint256S("0x0000000000000000000000000000000000000000000012cc290cd86d36d5230e");

        // By default assume that the signatures in ancestors of this block are valid: block 177408.
        consensus.defaultAssumeValid = uint256S("0xb1cc57b2ab3863976420b5d4d0fc1c97c22b313d406bc35a4e92aa39a05eb977");

        /**
         * The message start string is designed to be unlikely to occur in normal data.
         * The characters are rarely used upper ASCII, not valid as UTF-8, and produce
         * a large 32-bit integer with any alignment.
         */
        pchMessageStart[0] = 0xa1;
        pchMessageStart[1] = 0xb2;
        pchMessageStart[2] = 0xc3;
        pchMessageStart[3] = 0xd4;
        nDefaultPort = 8192;
        nDefaultPlatformP2PPort = 22000;
        nDefaultPlatformHTTPPort = 22001;
        nPruneAfterHeight = 1000;
        m_assumed_blockchain_size = 5;
        m_assumed_chain_state_size = 1;

        genesis = CreateGenesisBlock(1768110000, 4, 0x207ffff0, 1, 50 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256S("0x2291f606f0402347e5d8b86fa2d4cea7408ded6071b1120cf8364101b5d5d712"));
        assert(genesis.hashMerkleRoot == uint256S("0xd33bdead03ad4b3a51a25c984ae0ea4cb278a5cb7a9f5a56f9f94ad4109bcdda"));

        vFixedSeeds.clear();
        vFixedSeeds = std::vector<uint8_t>(std::begin(chainparams_seed_main), std::end(chainparams_seed_main));

        vSeeds.clear();
        vSeeds.emplace_back("dnsseed.deftrack.xyz"); // Primary DeFCoN DNS seeder
        vSeeds.emplace_back("dns.dfcn.io"); // Backup DeFCoN DNS seeder (future-ready)

        // Dash addresses start with 'P'
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1,30);
        // Dash script addresses start with '5'
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1,22);
        // Dash private keys start with '7' or 'X'
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1,158);
        // Dash BIP32 pubkeys start with 'pacp'
        base58Prefixes[EXT_PUBLIC_KEY] = {0x03, 0xdd, 0x3e, 0x31};
        // Dash BIP32 prvkeys start with 'pacv'
        base58Prefixes[EXT_SECRET_KEY] = {0x03, 0xdd, 0x3e, 0x5a};

        // Dash BIP44 coin type is '5'
        nExtCoinType = 5;

        // long living quorum params
        AddLLMQ(Consensus::LLMQType::LLMQ_50_60);
        AddLLMQ(Consensus::LLMQType::LLMQ_60_75);
        AddLLMQ(Consensus::LLMQType::LLMQ_400_60);
        AddLLMQ(Consensus::LLMQType::LLMQ_400_85);
        AddLLMQ(Consensus::LLMQType::LLMQ_100_67);
        consensus.llmqTypeChainLocks = Consensus::LLMQType::LLMQ_400_60;
        consensus.llmqTypeDIP0024InstantSend = Consensus::LLMQType::LLMQ_60_75;
        consensus.llmqTypePlatform = Consensus::LLMQType::LLMQ_100_67;
        consensus.llmqTypeMnhf = Consensus::LLMQType::LLMQ_400_85;
        // Registered now, enabled only by the bundle; see ApplyV23ActivationBundle.
        AddLLMQ(Consensus::LLMQType::LLMQ_DEFCON);
        ApplyV23ActivationBundle(consensus, V23_MAINNET_ACTIVATION_HEIGHT);
        ApplyV231ActivationBundle(consensus, V231_MAINNET_ACTIVATION_HEIGHT, CBaseChainParams::MAIN);

        fDefaultConsistencyChecks = false;
        fRequireStandard = true;
        fRequireRoutableExternalIP = true;
        m_is_test_chain = false;
        fAllowMultipleAddressesFromGroup = false;
        nLLMQConnectionRetryTimeout = 60;
        m_is_mockable_chain = false;

        nPoolMinParticipants = 3;
        nPoolMaxParticipants = 20;
        nFulfilledRequestExpireTime = 60*60; // fulfilled requests expire in 1 hour

        vSporkAddresses = {"DM4Pn9f5CGzgoPprjS6CLLHFyWmv7DAgbX"};
        nMinSporkKeys = 1;

        nCreditPoolPeriodBlocks = 576;

        checkpointData = {
            {
                {0,    genesis.GetHash()},
                {103536, consensus.hashForkRecoveryAnchor},
                {177408, uint256S("0xb1cc57b2ab3863976420b5d4d0fc1c97c22b313d406bc35a4e92aa39a05eb977")},
            }
        };

        m_assumeutxo_data = MapAssumeutxo{
         // TODO to be specified in a future patch.
        };

        // getchaintxstats 17280 b1cc57b2ab3863976420b5d4d0fc1c97c22b313d406bc35a4e92aa39a05eb977
        chainTxData = ChainTxData{
                1795765640, // * UNIX timestamp of last known number of transactions (Block 177408)
                380363,     // * total number of transactions between genesis and that timestamp
                            //   (the tx=... number in the ChainStateFlushed debug.log lines)
                0.01490746352722219, // * estimated number of transactions per second after that timestamp
        };
    }
};

/**
 * Testnet (v3): public test network which is reset from time to time.
 */
class CTestNetParams : public CChainParams {
public:
    CTestNetParams() {
        strNetworkID = CBaseChainParams::TESTNET;
        consensus.nSubsidyHalvingInterval = 210240;
        consensus.BIP16Height = 0;
        consensus.nMasternodePaymentsStartBlock = 240;
        consensus.nMasternodePaymentsIncreaseBlock = 350;
        consensus.nMasternodePaymentsIncreasePeriod = 10;
        consensus.nInstantSendConfirmationsRequired = 2;
        consensus.nInstantSendKeepLock = 6;
        consensus.nBudgetPaymentsStartBlock = 1000;
        consensus.nBudgetPaymentsCycleBlocks = 50;
        consensus.nBudgetPaymentsWindowBlocks = 10;
        consensus.nSuperblockStartBlock = 1500;
        consensus.nSuperblockStartHash = uint256();
        consensus.nSuperblockCycle = 20;
        consensus.nSuperblockMaturityWindow = 10;
        consensus.nGovernanceMinQuorum = 1;
        consensus.nGovernanceFilterElements = 500;
        consensus.nMasternodeMinimumConfirmations = 1;
        consensus.BIP34Height = 1;
        consensus.BIP34Hash = uint256();
        consensus.BIP65Height = 1;
        consensus.BIP66Height = 1;
        consensus.BIP147Height = 1;
        consensus.CSVHeight = 1;
        consensus.DIP0001Height = 2;
        consensus.DIP0003Height = 1000;
        consensus.DIP0003EnforcementHeight = 1100;
        consensus.DIP0003EnforcementHash = uint256();
        consensus.DIP0008Height = 1200;
        consensus.V19Height = std::numeric_limits<int>::max();
        consensus.V20Height = std::numeric_limits<int>::max();
        consensus.MN_RRHeight = std::numeric_limits<int>::max();
        consensus.MinBIP9WarningHeight = 2 + 2016;
        consensus.powLimit = uint256S("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"); // ~uint256(0) >> 20
        consensus.nPowTargetTimespan = 24 * 60 * 60; // Dash: 1 day
        consensus.nPowTargetSpacing = 2.5 * 60; // Dash: 2.5 minutes
        consensus.fPowAllowMinDifficultyBlocks = true;
        consensus.fPowNoRetargeting = false;
        consensus.nPowKGWHeight = 4002; // nPowKGWHeight >= nPowDGWHeight means "no KGW"
        consensus.nPowDGWHeight = 4002; // TODO: make sure to drop all spork6 related code on next testnet reset
        consensus.nRuleChangeActivationThreshold = 1512; // 75% for testchains
        consensus.nMinerConfirmationWindow = 2016; // nPowTargetTimespan / nPowTargetSpacing
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = Consensus::BIP9Deployment::NEVER_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay

        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].bit = 11;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nStartTime = 1728864000;   // October 14, 2024
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nWindowSize = 100;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nThresholdStart = 80;     // 80% of 100
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nThresholdMin = 60;       // 60% of 100
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nFalloffCoeff = 5;          // this corresponds to 10 periods
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].useEHF = true;

        consensus.premineAddress = CScript() << ParseHex("867e79565f4443e588e3d11997215df2c4d181495eba1db35714ecc4a743b906e24636de1d2104635ca6056afbb4d9f0") << OP_CHECKSIG;
        consensus.lastPowBlock = 999;
        consensus.posTargetTimespan = consensus.nPowTargetTimespan;
        consensus.posTargetSpacing = consensus.nPowTargetSpacing;
        consensus.posTimestampMask = 5;
        consensus.stakeValueRange = { 0 * COIN, MAX_MONEY };
        consensus.stakeAgeRange = { 0 * 60, 60 * 60 * 24 * 30 * 6};
        consensus.posLimit = uint256S("0000000fffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
        consensus.regularMnCollateral = 1000000 * COIN;
        consensus.regularVoteWeight = 1;
        consensus.regularPaymentWeight = 1;
        consensus.evoMnCollateral = 4000000 * COIN;
        consensus.evoVoteWeight = 4;
        consensus.evoPaymentWeight = 4;
        consensus.computeMnCollateral = 4000000 * COIN;
        consensus.computeVoteWeight = 1;
        consensus.computePaymentWeight = 5;
        consensus.minStaticCollateral = 8064;

        // The best chain should have at least this much work.
        consensus.nMinimumChainWork = uint256S("0x0000000000000000000000000000000000000000000000000000000000000000");

        // By default assume that the signatures in ancestors of this block are valid.
        consensus.defaultAssumeValid = uint256S("0x0000000000000000000000000000000000000000000000000000000000000000");

        pchMessageStart[0] = 0xaa;
        pchMessageStart[1] = 0xbb;
        pchMessageStart[2] = 0xcc;
        pchMessageStart[3] = 0xdd;
        nDefaultPort = 19999;
        nDefaultPlatformP2PPort = 22000;
        nDefaultPlatformHTTPPort = 22001;
        nPruneAfterHeight = 1000;
        m_assumed_blockchain_size = 5;
        m_assumed_chain_state_size = 1;

        // This is a NEW testnet chain identity, not a repair of the previous one.
        //
        // The 2025 testnet genesis (c9f4f024fe, 2025-09-26) was nonce 1 with
        // the Bitcoin coinbase text, hash 3fac4535..., and it was asserted
        // here. The mainnet genesis change (1c50d3d604, 2026-01-11) rewrote
        // the coinbase text shared by every network to "DeFCoN 2026", which
        // changed this merkle root, left nonce 1 above the target, and dropped
        // the assert that would have said so -- from that commit on no binary
        // could start a testnet node: ReadBlockFromDisk re-checks proof of work
        // on the genesis it has just written and refuses it. The network magic
        // changed in the same era, so the 2025 chain has been unreachable ever
        // since regardless of the genesis. Reviving it would take the old
        // coinbase text and magic for testnet alone, for a network nothing has
        // joined in eight months; the reset is chosen instead, and said here.
        //
        // Consequences: datadirs from the 2025 testnet are to be discarded.
        // Fixed seeds remain empty until the DeFCoN testnet launch.
        // Nonce 0 is the first that satisfies nBits with the current text
        // (exhaustive search from 0; the merkle root below is unchanged).
        // Same defect class as the devnet's stale genesis (#53/#54).
        genesis = CreateGenesisBlock(1758849000, 0, 0x207ffff0, 1, 50 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256S("0x3be31465acfb0e9a46563864a8e33f8867a3ae01fae21aba34d17ee748b4ec4d"));
        assert(genesis.hashMerkleRoot == uint256S("0xd33bdead03ad4b3a51a25c984ae0ea4cb278a5cb7a9f5a56f9f94ad4109bcdda"));

        vFixedSeeds.clear();

        vSeeds.clear();
        // nodes with support for servicebits filtering should be at the top
        //vSeeds.emplace_back("testnet-seed.dashdot.io"); // Just a static list of stable node(s), only supports x9

        // Dash addresses start with 'P'
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1,30);
        // Dash script addresses start with '5'
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1,22);
        // Dash private keys start with '7' or 'X'
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1,158);
        // Dash BIP32 pubkeys start with 'pacp'
        base58Prefixes[EXT_PUBLIC_KEY] = {0x03, 0xdd, 0x3e, 0x31};
        // Dash BIP32 prvkeys start with 'pacv'
        base58Prefixes[EXT_SECRET_KEY] = {0x03, 0xdd, 0x3e, 0x5a};

        // Testnet Dash BIP44 coin type is '1' (All coin's testnet default)
        nExtCoinType = 1;

        // long living quorum params
        //
        // Exactly mainnet's table, roles and order. Testnet is where the DAO
        // rehearses the v23 switchover before mainnet takes it, and until this
        // change it rehearsed a different network: ChainLocks and MNHF on
        // llmq_50_60, Platform on llmq_25_67, no llmq_400_60 at all -- so the
        // switchover it exercised started from a profile mainnet does not use,
        // and the DKG rounds punishing after it were not mainnet's rounds. The
        // table is taken whole rather than trimmed because a partial copy is how
        // it drifted. It needs no height: this chain identity has never run.
        //
        // What that means on a small testnet, by design: llmq_50_60 and
        // llmq_60_75 are registered and never form (llmq/options.cpp), so there
        // is no InstantSend below the v23 height, and llmq_400_85 (minSize 350)
        // and llmq_100_67 (never enabled) do not form either -- mainnet's state,
        // not a fault of the rehearsal.
        AddLLMQ(Consensus::LLMQType::LLMQ_50_60);
        AddLLMQ(Consensus::LLMQType::LLMQ_60_75);
        AddLLMQ(Consensus::LLMQType::LLMQ_400_60);
        AddLLMQ(Consensus::LLMQType::LLMQ_400_85);
        AddLLMQ(Consensus::LLMQType::LLMQ_100_67);
        consensus.llmqTypeChainLocks = Consensus::LLMQType::LLMQ_400_60;
        consensus.llmqTypeDIP0024InstantSend = Consensus::LLMQType::LLMQ_60_75;
        consensus.llmqTypePlatform = Consensus::LLMQType::LLMQ_100_67;
        consensus.llmqTypeMnhf = Consensus::LLMQType::LLMQ_400_85;
        // Registered now, enabled only by the bundle; see ApplyV23ActivationBundle.
        AddLLMQ(Consensus::LLMQType::LLMQ_DEFCON);
        ApplyV23ActivationBundle(consensus, V23_TESTNET_ACTIVATION_HEIGHT);
        ApplyV231ActivationBundle(consensus, V231_TESTNET_ACTIVATION_HEIGHT, CBaseChainParams::TESTNET);

        fDefaultConsistencyChecks = false;
        fRequireStandard = false;
        fRequireRoutableExternalIP = true;
        m_is_test_chain = true;
        fAllowMultipleAddressesFromGroup = false;
        nLLMQConnectionRetryTimeout = 60;
        m_is_mockable_chain = false;

        nPoolMinParticipants = 2;
        nPoolMaxParticipants = 20;
        nFulfilledRequestExpireTime = 5*60; // fulfilled requests expire in 5 minutes

        vSporkAddresses = {"D5qvHCyJfE5uU2TYykYAj4q9ZNTcrSWQ1e"};
        nMinSporkKeys = 1;

        nCreditPoolPeriodBlocks = 576;

        checkpointData = {
            {
                {0,    genesis.GetHash()},
            }
        };

        m_assumeutxo_data = MapAssumeutxo{
            // TODO to be specified in a future patch.
        };

        // getchaintxstats 17280 000000eef20eb0062abd4e799967e98bdebb165dd1c567ab4118c1c86c6e948f
        chainTxData = ChainTxData{
                1758849000,
                1,
                0.01,
        };
    }
};

/**
 * Devnet: The Development network intended for developers use.
 */
class CDevNetParams : public CChainParams {
public:
    explicit CDevNetParams(const ArgsManager& args) {
        strNetworkID = CBaseChainParams::DEVNET;
        consensus.nSubsidyHalvingInterval = 210240;
        consensus.BIP16Height = 0;
        consensus.nMasternodePaymentsStartBlock = 240;
        consensus.nMasternodePaymentsIncreaseBlock = 350;
        consensus.nMasternodePaymentsIncreasePeriod = 10;
        consensus.nInstantSendConfirmationsRequired = 2;
        consensus.nInstantSendKeepLock = 6;
        consensus.nBudgetPaymentsStartBlock = 1000;
        consensus.nBudgetPaymentsCycleBlocks = 50;
        consensus.nBudgetPaymentsWindowBlocks = 10;
        consensus.nSuperblockStartBlock = 1500;
        consensus.nSuperblockStartHash = uint256(); // do not check this on devnet
        consensus.nSuperblockCycle = 16616;
        consensus.nSuperblockMaturityWindow = 1662;
        consensus.nGovernanceMinQuorum = 10;
        consensus.nGovernanceFilterElements = 500;
        consensus.nMasternodeMinimumConfirmations = 1;
        consensus.BIP34Height = 1;   // BIP34 activated immediately on devnet
        consensus.BIP65Height = 1;   // BIP65 activated immediately on devnet
        consensus.BIP66Height = 1;   // BIP66 activated immediately on devnet
        consensus.BIP147Height = 1;  // BIP147 activated immediately on devnet
        consensus.CSVHeight = 1;     // BIP68 activated immediately on devnet
        consensus.DIP0001Height = 2; // DIP0001 activated immediately on devnet
        consensus.DIP0003Height = 1000;
        consensus.DIP0003EnforcementHeight = 1100;
        consensus.DIP0003EnforcementHash = uint256();
        consensus.DIP0008Height = 1200;
        consensus.V19Height = std::numeric_limits<int>::max();
        consensus.V20Height = std::numeric_limits<int>::max();
        consensus.MN_RRHeight = std::numeric_limits<int>::max();
        consensus.MinBIP9WarningHeight = 2 + 2016; // v19 activation height + miner confirmation window
        consensus.powLimit = uint256S("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"); // ~uint256(0) >> 1
        consensus.nPowTargetTimespan = 24 * 60 * 60; // Dash: 1 day
        consensus.nPowTargetSpacing = 2.5 * 60; // Dash: 2.5 minutes
        consensus.fPowAllowMinDifficultyBlocks = false;
        consensus.fPowNoRetargeting = false;
        consensus.nPowKGWHeight = 4002;
        consensus.nPowDGWHeight = 4002;
        consensus.nRuleChangeActivationThreshold = 1512; // 75% for testchains
        consensus.nMinerConfirmationWindow = 2016; // nPowTargetTimespan / nPowTargetSpacing
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = Consensus::BIP9Deployment::NEVER_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay

        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].bit = 11;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nStartTime = 1728864000;   // October 14, 2024
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nWindowSize = 100;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nThresholdStart = 80;     // 80% of 100
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nThresholdMin = 60;       // 60% of 100
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nFalloffCoeff = 5;          // this corresponds to 10 periods
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].useEHF = true;

        consensus.premineAddress = CScript() << ParseHex("867e79565f4443e588e3d11997215df2c4d181495eba1db35714ecc4a743b906e24636de1d2104635ca6056afbb4d9f0") << OP_CHECKSIG;
        consensus.lastPowBlock = 999;
        consensus.posTargetTimespan = consensus.nPowTargetTimespan;
        consensus.posTargetSpacing = consensus.nPowTargetSpacing;
        consensus.posTimestampMask = 5;
        consensus.stakeValueRange = { 10000 * COIN, 12500000 * COIN };
        consensus.stakeAgeRange = { 60 * 60, 60 * 60 * 24 * 60 };
        consensus.nPosKernelV2ActivationHeight = 4000;
        // Placed after the bad-votes gate at 7416 rather than at tip+100, so
        // that gate's effect is readable before this one lands: two consensus
        // activations inside one measurement window would make both unreadable.
        consensus.nPosCoinbaseBoundActivationHeight = 7560;
        consensus.nPosStakeModifierV2ActivationHeight = 7560;
        consensus.nPosBlockTimeBoundActivationHeight = 7560;
        consensus.nPosFeeBurnActivationHeight = 7920;
        // Superblocks are retired from genesis on this devnet, so it runs what
        // ships.
        consensus.nSuperblocksRetiredHeight = 0;
        // M-02 is dropped from the v23 release (2026-09-05), so it now has a
        // height on no network at all -- devnet included, deliberately, so that
        // what this network tests is what ships. It was 5250 here and active
        // from that height; unsetting it is a RELAXATION, so every block already
        // on the chain stays valid under the looser rule and no reindex is
        // needed. The rule, its gate and its tests are kept -- regtest holds it
        // at 0 -- so a later release can schedule it without rebuilding the
        // analysis.
        consensus.posLimit = uint256S("0000000fffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
        consensus.regularMnCollateral = 1000000 * COIN;
        consensus.regularVoteWeight = 1;
        consensus.regularPaymentWeight = 1;
        consensus.evoMnCollateral = 4000000 * COIN;
        consensus.evoVoteWeight = 4;
        consensus.evoPaymentWeight = 4;
        consensus.computeMnCollateral = 4000000 * COIN;
        consensus.computeVoteWeight = 1;
        consensus.computePaymentWeight = 5;
        consensus.minStaticCollateral = 8064;

        // The best chain should have at least this much work.
        consensus.nMinimumChainWork = uint256S("0x000000000000000000000000000000000000000000000000000000000000000");

        // By default assume that the signatures in ancestors of this block are valid.
        consensus.defaultAssumeValid = uint256S("0x000000000000000000000000000000000000000000000000000000000000000");

        pchMessageStart[0] = 0xe2;
        pchMessageStart[1] = 0xca;
        pchMessageStart[2] = 0xff;
        pchMessageStart[3] = 0xce;
        nDefaultPort = 19799;
        nDefaultPlatformP2PPort = 22100;
        nDefaultPlatformHTTPPort = 22101;
        nPruneAfterHeight = 1000;
        m_assumed_blockchain_size = 0;
        m_assumed_chain_state_size = 0;

        UpdateDevnetSubsidyAndDiffParametersFromArgs(args);
        genesis = CreateGenesisBlock(1417713337, 0, 0x207fffff, 1, 50 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256S("0x61f3bbd088aae875f47d0fd08bf45a395c9741669b759f27fbc0fbf9229ce591"));
        assert(genesis.hashMerkleRoot == uint256S("0xd33bdead03ad4b3a51a25c984ae0ea4cb278a5cb7a9f5a56f9f94ad4109bcdda"));

        devnetGenesis = FindDevNetGenesisBlock(genesis, 50 * COIN);
        consensus.hashDevnetGenesisBlock = devnetGenesis.GetHash();

        vFixedSeeds.clear();
        vSeeds.clear();
        //vSeeds.push_back(CDNSSeedData("dashevo.org",  "devnet-seed.dashevo.org"));

        // Dash addresses start with 'P'
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1,55);
        // Dash script addresses start with '5'
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1,10);
        // Dash private keys start with '7' or 'X'
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1,204);
        // Dash BIP32 pubkeys start with 'pacp'
        base58Prefixes[EXT_PUBLIC_KEY] = {0x03, 0xdd, 0x3e, 0x31};
        // Dash BIP32 prvkeys start with 'pacv'
        base58Prefixes[EXT_SECRET_KEY] = {0x03, 0xdd, 0x3e, 0x5a};

        // Testnet Dash BIP44 coin type is '1' (All coin's testnet default)
        nExtCoinType = 1;

        // long living quorum params
        AddLLMQ(Consensus::LLMQType::LLMQ_50_60);
        AddLLMQ(Consensus::LLMQType::LLMQ_60_75);
        AddLLMQ(Consensus::LLMQType::LLMQ_400_60);
        AddLLMQ(Consensus::LLMQType::LLMQ_400_85);
        AddLLMQ(Consensus::LLMQType::LLMQ_DEFCON);
        AddLLMQ(Consensus::LLMQType::LLMQ_100_67);
        consensus.llmqTypeChainLocks = Consensus::LLMQType::LLMQ_400_60;
        consensus.llmqTypeDIP0024InstantSend = Consensus::LLMQType::LLMQ_60_75;
        consensus.llmqTypePlatform = Consensus::LLMQType::LLMQ_100_67;
        consensus.llmqTypeMnhf = Consensus::LLMQType::LLMQ_400_85;
        // The Q60 switchover: CLSIGs signed at or above this height use
        // llmq_defcon (60/44/41); everything below stays llmq_400_60 and
        // remains verifiable. Quorum formation is gated to a few intervals
        // before this height (see IsQuorumTypeEnabledInternal), which is also
        // the deadline for every node to run a binary that knows the type.
        consensus.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
        consensus.nChainLocksV2ActivationHeight = 3240;
        // Re-check this against the tip before shipping the binary that
        // carries it. A gate already in the past is worse than none: every
        // node that takes the binary flips the moment it starts, so a rollout
        // that is not instantaneous leaves the fleet resolving two different
        // thresholds with no synchronised moment at all. 6336 went stale
        // exactly that way while the rollout waited on host access.
        consensus.nDkgBadVotesV2ActivationHeight = 7416;
        // InstantSend moves onto the same Q60 quorum as ChainLocks. Below this
        // height locks are signed by llmq_60_75 as today; at and above it by
        // llmq_defcon, which has been forming since 3120 so the resolver finds
        // four active quorums the moment it flips. Not a block-validity rule --
        // an ISLOCK is never mined -- but the fleet must resolve the same
        // profile at the same block or it rejects each other's locks, so it is
        // keyed on height like the ChainLock switchover. Re-check against the
        // tip before shipping the binary that carries it (see above).
        consensus.llmqTypeDIP0024InstantSendV2 = Consensus::LLMQType::LLMQ_DEFCON;
        consensus.nInstantSendV2ActivationHeight = 7200;
        // Mainnet registers llmq_50_60 and llmq_60_75 and never forms them;
        // since 7200 nothing on this devnet signs with either (ChainLocks and
        // InstantSend are on llmq_defcon), yet both kept running DKG rounds and
        // punishing members, so every PoSe figure measured here was a round
        // pessimistic against mainnet. They stop forming at this height and stay
        // registered, so their history still verifies. A multiple of 48: the last
        // cycle of either profile below it mines its commitment before it. It is
        // also the rehearsal for retiring a profile on mainnet. Re-check against
        // the tip before shipping (tip + 100, on the grid): every node must run
        // the binary before this height, and an old one past it forks off.
        consensus.llmqFormationEndHeights = {
            {Consensus::LLMQType::LLMQ_50_60, 13488},
            {Consensus::LLMQType::LLMQ_60_75, 13488},
        };

        UpdateDevnetLLMQChainLocksFromArgs(args);
        UpdateDevnetLLMQInstantSendFromArgs(args);
        UpdateDevnetLLMQPlatformFromArgs(args);
        UpdateDevnetLLMQMnhfFromArgs(args);
        UpdateLLMQDevnetParametersFromArgs(args);
        UpdateDevnetPowTargetSpacingFromArgs(args);
        UpdateDevnetComputeActivationHeightFromArgs(args);
        UpdateDevnetDSLActivationHeightFromArgs(args);
        UpdateDevnetDSLEnforcementHeightFromArgs(args);
        UpdateDevnetDSLCommitmentV2HeightFromArgs(args);
        ApplyV231ActivationBundle(consensus, V231_DEVNET_ACTIVATION_HEIGHT, CBaseChainParams::DEVNET);
        UpdateDevnetV231ActivationHeightFromArgs(args);
        UpdateDevnetInstantSendLockedMempoolHeightFromArgs(args);

        fDefaultConsistencyChecks = false;
        fRequireStandard = false;
        fRequireRoutableExternalIP = true;
        m_is_test_chain = true;
        fAllowMultipleAddressesFromGroup = true;
        nLLMQConnectionRetryTimeout = 60;
        m_is_mockable_chain = false;

        nPoolMinParticipants = 3; // as on mainnet: a trial there shows how long a mix takes
        nPoolMaxParticipants = 20;
        nFulfilledRequestExpireTime = 5*60; // fulfilled requests expire in 5 minutes

        // The same key the inherited default named, re-encoded from Dash's
        // prefix 140 to this devnet's 55 (the regtest copy keeps the y form,
        // where 140 is correct): the old form failed DecodeDestination here,
        // so a fresh devnet refused to start until -sporkaddr overrode it.
        vSporkAddresses = {"PXQnTYfyvmGkC6EvopuzGhbADZZQ5PTZve"};
        nMinSporkKeys = 1;

        nCreditPoolPeriodBlocks = 576;

        checkpointData = (CCheckpointData) {
            {
                // The base genesis was re-mined for this chain; the old hash
                // here named a block no devnet ever had.
                { 0, uint256S("0x61f3bbd088aae875f47d0fd08bf45a395c9741669b759f27fbc0fbf9229ce591")},
                { 1, devnetGenesis.GetHash() },
            }
        };

        chainTxData = ChainTxData{
            devnetGenesis.GetBlockTime(), // * UNIX timestamp of devnet genesis block
            2,                            // * we only have 2 coinbase transactions when a devnet is started up
            0.01                          // * estimated number of transactions per second
        };
    }

    /**
     * Allows modifying the subsidy and difficulty devnet parameters.
     */
    void UpdateDevnetSubsidyAndDiffParameters(int nMinimumDifficultyBlocks, int nHighSubsidyBlocks, int nHighSubsidyFactor)
    {
        consensus.nMinimumDifficultyBlocks = nMinimumDifficultyBlocks;
        consensus.nHighSubsidyBlocks = nHighSubsidyBlocks;
        consensus.nHighSubsidyFactor = nHighSubsidyFactor;
    }
    void UpdateDevnetSubsidyAndDiffParametersFromArgs(const ArgsManager& args);

    /**
     * Allows bringing the Compute-type activation height into reach on a
     * devnet without rebuilding the binary.
     */
    void UpdateDevnetComputeActivationHeight(int nActivationHeight)
    {
        consensus.nComputeNodeActivationHeight = nActivationHeight;
    }
    void UpdateDevnetComputeActivationHeightFromArgs(const ArgsManager& args);

    /**
     * Allows bringing the DSL activation height into reach on a devnet
     * without rebuilding the binary.
     */
    void UpdateDevnetDSLActivationHeight(int nActivationHeight)
    {
        consensus.nDSLActivationHeight = nActivationHeight;
    }
    void UpdateDevnetDSLActivationHeightFromArgs(const ArgsManager& args);

    /**
     * And the second, separate height: the one at which the service layer
     * stops merely recording and starts suspending rewards and banning. Kept
     * apart from the activation height on purpose -- the gap between them is
     * the shadow window, where the verdict is computed and can be compared
     * against reality before anything acts on it.
     */
    void UpdateDevnetDSLEnforcementHeight(int nEnforcementHeight)
    {
        consensus.nDSLEnforcementHeight = nEnforcementHeight;
    }
    void UpdateDevnetDSLEnforcementHeightFromArgs(const ArgsManager& args);

    /**
     * The height from which this devnet's commitments carry the observed
     * bitfield (format version 2). The defcon-q60 devnet has version-1
     * commitments on chain from its activation, and they must stay valid, so
     * the flip is a height its whole fleet is upgraded before -- exactly like
     * every other gated rule here. Left at the default 0, a devnet requires
     * version 2 from its first commitment, which refuses that history.
     */
    void UpdateDevnetDSLCommitmentV2Height(int nHeight)
    {
        consensus.nDSLCommitmentV2Height = nHeight;
    }
    void UpdateDevnetDSLCommitmentV2HeightFromArgs(const ArgsManager& args);

    /**
     * Schedules the v23.1 bundle on a devnet without rebuilding the binary, so
     * the rehearsal runs on the binary that ships. It takes the one path the
     * release constant takes, so it sets the same fields and passes the same
     * checks.
     */
    void UpdateDevnetV231ActivationHeightFromArgs(const ArgsManager& args);

    /**
     * Sets the height from which a devnet's nodes keep InstantSend-locked
     * transactions (nInstantSendLockedMempoolHeight) without rebuilding the
     * binary, so the rehearsal runs on the binary that ships.
     */
    void UpdateDevnetInstantSendLockedMempoolHeightFromArgs(const ArgsManager& args);

    /**
     * Allows modifying the LLMQ type for ChainLocks.
     */
    void UpdateDevnetLLMQChainLocks(Consensus::LLMQType llmqType)
    {
        consensus.llmqTypeChainLocks = llmqType;
    }
    void UpdateDevnetLLMQChainLocksFromArgs(const ArgsManager& args);

    /**
     * Allows modifying the LLMQ type for InstantSend (the role keeps its old DIP0024 name).
     */
    void UpdateDevnetLLMQDIP0024InstantSend(Consensus::LLMQType llmqType)
    {
        consensus.llmqTypeDIP0024InstantSend = llmqType;
    }

    /**
     * Allows modifying the LLMQ type for Platform.
     */
    void UpdateDevnetLLMQPlatform(Consensus::LLMQType llmqType)
    {
        consensus.llmqTypePlatform = llmqType;
    }

    /**
     * Allows modifying the LLMQ type for Mnhf.
     */
    void UpdateDevnetLLMQMnhf(Consensus::LLMQType llmqType)
    {
        consensus.llmqTypeMnhf = llmqType;
    }

    /**
     * Allows modifying PowTargetSpacing
     */
    void UpdateDevnetPowTargetSpacing(int64_t nPowTargetSpacing)
    {
        consensus.nPowTargetSpacing = nPowTargetSpacing;
    }

    /**
     * Allows modifying parameters of the devnet LLMQ
     */
    void UpdateLLMQDevnetParameters(int size, int threshold)
    {
        auto params = ranges::find_if(consensus.llmqs, [](const auto& llmq){ return llmq.type == Consensus::LLMQType::LLMQ_DEVNET;});
        // Devnet registers the mainnet quorum set, which does not include
        // LLMQ_DEVNET, so this override has nothing to act on. Say so instead
        // of asserting: a stale command line should not abort the node.
        if (params == consensus.llmqs.end()) {
            throw std::runtime_error("-llmqdevnetparams: LLMQ_DEVNET is not registered on this network");
        }
        params->size = size;
        params->minSize = threshold;
        params->threshold = threshold;
        params->dkgBadVotesThreshold = threshold;
    }
    void UpdateLLMQDevnetParametersFromArgs(const ArgsManager& args);
    void UpdateDevnetLLMQInstantSendFromArgs(const ArgsManager& args);
    void UpdateDevnetLLMQPlatformFromArgs(const ArgsManager& args);
    void UpdateDevnetLLMQMnhfFromArgs(const ArgsManager& args);
    void UpdateDevnetPowTargetSpacingFromArgs(const ArgsManager& args);
};

/**
 * Regression test: intended for private networks only. Has minimal difficulty to ensure that
 * blocks can be found instantly.
 */
class CRegTestParams : public CChainParams {
public:
    explicit CRegTestParams(const ArgsManager& args) {
        strNetworkID =  CBaseChainParams::REGTEST;
        consensus.nSubsidyHalvingInterval = 150;
        consensus.BIP16Height = 0; // always enforce P2SH BIP16 on regtest
        consensus.nMasternodePaymentsStartBlock = 240;
        consensus.nMasternodePaymentsIncreaseBlock = 350;
        consensus.nMasternodePaymentsIncreasePeriod = 10;
        consensus.nInstantSendConfirmationsRequired = 2;
        consensus.nInstantSendKeepLock = 6;
        // In force from the start; -testactivationheight=islockkeep@N moves it. Unset on the other networks.
        consensus.nInstantSendLockedMempoolHeight = 0;
        consensus.nBudgetPaymentsStartBlock = 1000;
        consensus.nBudgetPaymentsCycleBlocks = 50;
        consensus.nBudgetPaymentsWindowBlocks = 10;
        consensus.nSuperblockStartBlock = 1500;
        consensus.nSuperblockStartHash = uint256(); // do not check this on regtest
        consensus.nSuperblockCycle = 20;
        consensus.nSuperblockMaturityWindow = 10;
        consensus.nGovernanceMinQuorum = 1;
        consensus.nGovernanceFilterElements = 100;
        consensus.nMasternodeMinimumConfirmations = 1;
        consensus.BIP34Height = 1;   // Always active unless overridden
        consensus.BIP34Hash = uint256();
        consensus.BIP65Height = 1;   // Always active unless overridden
        consensus.BIP66Height = 1;   // Always active unless overridden
        consensus.BIP147Height = 1;  // Always active unless overridden
        consensus.CSVHeight = 1;     // Always active unless overridden
        consensus.DIP0001Height = 1; // Always active unless overridden
        consensus.DIP0003Height = 432; // Always active for DashTestFramework in functional tests (see dip3params)
                                       // For unit tests and for BitcoinTestFramework is disabled due to missing quorum commitment for blocks created by helpers such as create_blocks
        consensus.DIP0003EnforcementHeight = 500;
        consensus.DIP0003EnforcementHash = uint256();
        consensus.DIP0008Height = 1; // Always active unless overridden
        consensus.V19Height = 1; // Always active unless overriden
        consensus.V20Height = 900;
        consensus.MN_RRHeight = 900;
        consensus.MinBIP9WarningHeight = 0;
        consensus.powLimit = uint256S("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"); // ~uint256(0) >> 1
        consensus.nPowTargetTimespan = 24 * 60 * 60; // Dash: 1 day
        consensus.nPowTargetSpacing = 2.5 * 60; // Dash: 2.5 minutes
        consensus.fPowAllowMinDifficultyBlocks = true;
        consensus.fPowNoRetargeting = true;
        consensus.nPowKGWHeight = 15200; // same as mainnet
        consensus.nPowDGWHeight = 34140; // same as mainnet
        consensus.nRuleChangeActivationThreshold = 108; // 75% for testchains
        consensus.nMinerConfirmationWindow = 144; // Faster than normal for regtest (144 instead of 2016)

        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = 0;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay

        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].bit = 11;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nStartTime = 0;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nWindowSize = 200;
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nThresholdStart = 200 / 5 * 4;     // 80% of window size
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nThresholdMin = 200 / 5 * 3;       // 60% of window size
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].nFalloffCoeff = 5;          // this corresponds to 10 periods
        consensus.vDeployments[Consensus::DEPLOYMENT_WITHDRAWALS].useEHF = true;

        consensus.premineAddress = CScript() << ParseHex("867e79565f4443e588e3d11997215df2c4d181495eba1db35714ecc4a743b906e24636de1d2104635ca6056afbb4d9f0") << OP_CHECKSIG;
        consensus.lastPowBlock = 5000;
        consensus.posTargetTimespan = consensus.nPowTargetTimespan;
        consensus.posTargetSpacing = consensus.nPowTargetSpacing;
        consensus.posTimestampMask = 5;
        consensus.stakeValueRange = { 0 * COIN, MAX_MONEY };
        consensus.stakeAgeRange = { 10 * 60, 60 * 60 * 24 * 30 };
        consensus.nPosKernelV2ActivationHeight = 0;
        consensus.nPosCoinbaseBoundActivationHeight = 0;
        consensus.nPosStakeModifierV2ActivationHeight = 0;
        consensus.nPosBlockTimeBoundActivationHeight = 0;
        consensus.nPosFeeBurnActivationHeight = 0;
        consensus.nStrictBLSSigSizeActivationHeight = 0;
        consensus.posLimit = uint256S("00000000ffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
        consensus.regularMnCollateral = 1000 * COIN;
        consensus.regularVoteWeight = 1;
        consensus.regularPaymentWeight = 1;
        consensus.evoMnCollateral = 4000 * COIN;
        consensus.evoVoteWeight = 4;
        consensus.evoPaymentWeight = 4;
        consensus.computeMnCollateral = 4000 * COIN;
        consensus.computeVoteWeight = 1;
        consensus.computePaymentWeight = 5;
        consensus.minStaticCollateral = 8064;

        // The best chain should have at least this much work.
        consensus.nMinimumChainWork = uint256S("0x00");

        // By default assume that the signatures in ancestors of this block are valid.
        consensus.defaultAssumeValid = uint256S("0x00");

        pchMessageStart[0] = 0xfc;
        pchMessageStart[1] = 0xc1;
        pchMessageStart[2] = 0xb7;
        pchMessageStart[3] = 0xdc;
        nDefaultPort = 19899;
        nDefaultPlatformP2PPort = 22200;
        nDefaultPlatformHTTPPort = 22201;
        nPruneAfterHeight = args.GetBoolArg("-fastprune", false) ? 100 : 1000;
        m_assumed_blockchain_size = 0;
        m_assumed_chain_state_size = 0;

        UpdateActivationParametersFromArgs(args);
        UpdateDIP3ParametersFromArgs(args);
        UpdateBudgetParametersFromArgs(args);
        UpdateMinStaticCollateralFromArgs(args);

        const char* pszRegtestTimestamp = "Wired 09/Jan/2014 The Grand Experiment Goes Live: Overstock.com Is Now Accepting Bitcoins";
        const CScript regtestGenesisOutputScript = CScript() << ParseHex("040184710fa689ad5023690c80f3a49c8f13f8d45b8c857fbcbc8bc4a8e4d3eb4b10f4d4604fa08dce601aaf0f470216fe1b51850b4acf21b179c45070ac7b03a9") << OP_CHECKSIG;
        genesis = CreateGenesisBlock(pszRegtestTimestamp, regtestGenesisOutputScript, 1417713337, 1096447, 0x207fffff, 1, 50 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256S("0x000008ca1832a4baf228eb1553c03d3a2c8e02399550dd6ea8d65cec3ef23d2e"));
        assert(genesis.hashMerkleRoot == uint256S("0xe0028eb9648db56b1ac77cf090b99048a8007e2bb64b68f092c03c7f56a662c7"));

        vFixedSeeds.clear(); //!< Regtest mode doesn't have any fixed seeds.
        vSeeds.clear();      //!< Regtest mode doesn't have any DNS seeds.

        fDefaultConsistencyChecks = true;
        fRequireStandard = true;
        fRequireRoutableExternalIP = false;
        m_is_test_chain = true;
        fAllowMultipleAddressesFromGroup = true;
        nLLMQConnectionRetryTimeout = 1; // must be lower then the LLMQ signing session timeout so that tests have control over failing behavior
        m_is_mockable_chain = true;

        nFulfilledRequestExpireTime = 5*60; // fulfilled requests expire in 5 minutes
        nPoolMinParticipants = 2;
        nPoolMaxParticipants = 20;

        vSporkAddresses = {"yj949n1UH6fDhw6HtVE5VMj2iSTaSWBMcW"};
        nMinSporkKeys = 1;

        // The key is public: cU4zhap7nPJAWeMFu4j6jLrfPmqakDAzy8zn8Fhb3oEevdm4e5Lc
        vReleaseAddresses = {"yeMpGzMj3rhtnz48XsfpB8itPHhHtgxLc3"};

        nCreditPoolPeriodBlocks = 100;

        checkpointData = {
            {
                {0, uint256S("0x000008ca1832a4baf228eb1553c03d3a2c8e02399550dd6ea8d65cec3ef23d2e")},
            }
        };

        m_assumeutxo_data = MapAssumeutxo{
            {
                110,
                {AssumeutxoHash{uint256S("0x82bdae8123cfc23f3b0413f69a7c1019d04dd5fe66207d7aeb6b19c3e9428456")}, 110},
            },
            {
                200,
                {AssumeutxoHash{uint256S("0x8a5bdd92252fc6b24663244bbe958c947bb036dc1f94ccd15439f48d8d1cb4e3")}, 200},
            },
        };

        chainTxData = ChainTxData{
            0,
            0,
            0
        };

        // Regtest Dash addresses start with 'y'
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1,140);
        // Regtest Dash script addresses start with '8' or '9'
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1,19);
        // Regtest private keys start with '9' or 'c' (Bitcoin defaults)
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1,239);
        // Regtest Dash BIP32 pubkeys start with 'tpub' (Bitcoin defaults)
        base58Prefixes[EXT_PUBLIC_KEY] = {0x04, 0x35, 0x87, 0xCF};
        // Regtest Dash BIP32 prvkeys start with 'tprv' (Bitcoin defaults)
        base58Prefixes[EXT_SECRET_KEY] = {0x04, 0x35, 0x83, 0x94};

        // Regtest Dash BIP44 coin type is '1' (All coin's testnet default)
        nExtCoinType = 1;

        // long living quorum params
        AddLLMQ(Consensus::LLMQType::LLMQ_TEST);
        AddLLMQ(Consensus::LLMQType::LLMQ_TEST_INSTANTSEND);
        AddLLMQ(Consensus::LLMQType::LLMQ_TEST_V17);
        AddLLMQ(Consensus::LLMQType::LLMQ_TEST_PLATFORM);
        consensus.llmqTypeChainLocks = Consensus::LLMQType::LLMQ_TEST;
        // InstantSend on regtest is signed by a quorum that does not rotate, as on every network of
        // this chain (DIP0024 rotation, which no public network activated, is gone).
        consensus.llmqTypeDIP0024InstantSend = Consensus::LLMQType::LLMQ_TEST_INSTANTSEND;
        consensus.llmqTypePlatform = Consensus::LLMQType::LLMQ_TEST_PLATFORM;
        consensus.llmqTypeMnhf = Consensus::LLMQType::LLMQ_TEST;

        UpdateLLMQTestParametersFromArgs(args, Consensus::LLMQType::LLMQ_TEST);
        UpdateLLMQTestParametersFromArgs(args, Consensus::LLMQType::LLMQ_TEST_INSTANTSEND);
        UpdateLLMQInstantSendDIP0024FromArgs(args);
        UpdateLLMQFormationEndHeightsFromArgs(args);
    }

    /**
     * Allows modifying the Version Bits regtest parameters.
     */
    void UpdateVersionBitsParameters(Consensus::DeploymentPos d, int64_t nStartTime, int64_t nTimeout, int min_activation_height, int64_t nWindowSize, int64_t nThresholdStart, int64_t nThresholdMin, int64_t nFalloffCoeff, int64_t nUseEHF)
    {
        consensus.vDeployments[d].nStartTime = nStartTime;
        consensus.vDeployments[d].nTimeout = nTimeout;
        consensus.vDeployments[d].min_activation_height = min_activation_height;
        if (nWindowSize != -1) {
            consensus.vDeployments[d].nWindowSize = nWindowSize;
        }
        if (nThresholdStart != -1) {
            consensus.vDeployments[d].nThresholdStart = nThresholdStart;
        }
        if (nThresholdMin != -1) {
            consensus.vDeployments[d].nThresholdMin = nThresholdMin;
        }
        if (nFalloffCoeff != -1) {
            consensus.vDeployments[d].nFalloffCoeff = nFalloffCoeff;
        }
        if (nUseEHF != -1) {
            consensus.vDeployments[d].useEHF = nUseEHF > 0;
        }
    }
    void UpdateActivationParametersFromArgs(const ArgsManager& args);

    /**
     * Allows modifying the DIP3 activation and enforcement height
     */
    void UpdateDIP3Parameters(int nActivationHeight, int nEnforcementHeight)
    {
        consensus.DIP0003Height = nActivationHeight;
        consensus.DIP0003EnforcementHeight = nEnforcementHeight;
    }
    void UpdateDIP3ParametersFromArgs(const ArgsManager& args);

    /**
     * Allows modifying the budget regtest parameters.
     */
    void UpdateBudgetParameters(int nMasternodePaymentsStartBlock, int nBudgetPaymentsStartBlock, int nSuperblockStartBlock)
    {
        consensus.nMasternodePaymentsStartBlock = nMasternodePaymentsStartBlock;
        consensus.nBudgetPaymentsStartBlock = nBudgetPaymentsStartBlock;
        consensus.nSuperblockStartBlock = nSuperblockStartBlock;
    }
    void UpdateBudgetParametersFromArgs(const ArgsManager& args);

    /**
     * Allows modifying how long a registered collateral must age before it may
     * be spent.
     *
     * Ships at 8064 on every network. That is a consensus rule and it stays
     * one; this override exists because 8064 blocks are out of reach for a
     * functional test on this fork. Reaching that depth would need the chain
     * past `lastPowBlock` (5000 on regtest), and beyond it a block must be
     * staked -- which no test generator can produce, so the wall is absolute
     * rather than merely slow. Without the argument regtest is byte-identical.
     */
    void UpdateMinStaticCollateral(int nBlocks)
    {
        consensus.minStaticCollateral = nBlocks;
    }
    void UpdateMinStaticCollateralFromArgs(const ArgsManager& args);

    /**
     * Allows modifying parameters of the test LLMQ
     */
    void UpdateLLMQTestParameters(int size, int threshold, const Consensus::LLMQType llmqType)
    {
        auto params = ranges::find_if(consensus.llmqs, [llmqType](const auto& llmq){ return llmq.type == llmqType;});
        assert(params != consensus.llmqs.end());
        params->size = size;
        params->minSize = threshold;
        params->threshold = threshold;
        params->dkgBadVotesThreshold = threshold;
    }

    /**
     * Allows modifying the LLMQ type for InstantSend (the role keeps its old DIP0024 name).
     */
    void UpdateLLMQDIP0024InstantSend(Consensus::LLMQType llmqType)
    {
        consensus.llmqTypeDIP0024InstantSend = llmqType;
    }

    void UpdateLLMQTestParametersFromArgs(const ArgsManager& args, const Consensus::LLMQType llmqType);
    void UpdateLLMQInstantSendDIP0024FromArgs(const ArgsManager& args);
    void UpdateLLMQFormationEndHeightsFromArgs(const ArgsManager& args);
};

static void MaybeUpdateHeights(const ArgsManager& args, Consensus::Params& consensus)
{
    for (const std::string& arg : args.GetArgs("-testactivationheight")) {
        const auto found{arg.find('@')};
        if (found == std::string::npos) {
            throw std::runtime_error(strprintf("Invalid format (%s) for -testactivationheight=name@height.", arg));
        }
        const auto name{arg.substr(0, found)};
        const auto value{arg.substr(found + 1)};
        int32_t height;
        // The largest value stands for never: it is what an unset gate holds,
        // and the only way to push a gate regtest turns on by itself, such as
        // mn_rr at 900, out of every run.
        if (!ParseInt32(value, &height) || height < 0) {
            throw std::runtime_error(strprintf("Invalid height value (%s) for -testactivationheight=name@height.", arg));
        }
        if (name == "bip147") {
            consensus.BIP147Height = int{height};
        } else if (name == "bip34") {
            consensus.BIP34Height = int{height};
        } else if (name == "dersig") {
            consensus.BIP66Height = int{height};
        } else if (name == "cltv") {
            consensus.BIP65Height = int{height};
        } else if (name == "csv") {
            consensus.CSVHeight = int{height};
        } else if (name == "dip0001") {
            consensus.DIP0001Height = int{height};
        } else if (name == "dip0008") {
            consensus.DIP0008Height = int{height};
        } else if (name == "v19") {
            consensus.V19Height = int{height};
        } else if (name == "v20") {
            consensus.V20Height = int{height};
        } else if (name == "mn_rr") {
            consensus.MN_RRHeight = int{height};
        } else if (name == "posv2") {
            consensus.nPosKernelV2ActivationHeight = int{height};
        } else if (name == "poscoinbase") {
            consensus.nPosCoinbaseBoundActivationHeight = int{height};
        } else if (name == "posmodifier") {
            consensus.nPosStakeModifierV2ActivationHeight = int{height};
        } else if (name == "postime") {
            consensus.nPosBlockTimeBoundActivationHeight = int{height};
        } else if (name == "posfeeburn") {
            consensus.nPosFeeBurnActivationHeight = int{height};
        } else if (name == "compute") {
            consensus.nComputeNodeActivationHeight = int{height};
        } else if (name == "superblocksretired") {
            consensus.nSuperblocksRetiredHeight = int{height};
        } else if (name == "chainlocksv2") {
            consensus.nChainLocksV2ActivationHeight = int{height};
        } else if (name == "instantsendv2") {
            consensus.nInstantSendV2ActivationHeight = int{height};
        } else if (name == "v23") {
            // The whole mainnet bundle at one height, exactly as the release
            // sets it -- including the profile pairing and the grid check.
            ApplyV23ActivationBundle(consensus, int{height});
        } else if (name == "dsl") {
            consensus.nDSLActivationHeight = int{height};
        } else if (name == "dslenforcement") {
            consensus.nDSLEnforcementHeight = int{height};
        } else if (name == "dslcommitmentv2") {
            consensus.nDSLCommitmentV2Height = int{height};
        } else if (name == "v231") {
            // The height the masternode payment and the superblock ceiling read.
            // Regtest registers neither profile the release retires at H, so a
            // test names the profile it retires with -llmqformationendheight.
            consensus.nV231ActivationHeight = int{height};
        } else if (name == "cj4use") {
            // U, the height from which the mixing client may mix the DFCN-scale amounts, in place of H + 576.
            consensus.nDfcnScaleMixingHeightOverride = int{height};
        } else if (name == "islockkeep") {
            // The height from which a full mempool keeps InstantSend-locked transactions and their locks.
            consensus.nInstantSendLockedMempoolHeight = int{height};
        } else {
            throw std::runtime_error(strprintf("Invalid name (%s) for -testactivationheight=name@height.", arg));
        }
    }
}

void CRegTestParams::UpdateActivationParametersFromArgs(const ArgsManager& args)
{
    MaybeUpdateHeights(args, consensus);

    // The Q60 ChainLock profile is registered on regtest ONLY when a
    // switchover height is given. Two reasons it is not unconditional:
    // CheckLLMQConfiguration requires llmqTypeChainLocksV2 and its height to be
    // set together, and registering a 60-member profile would start a DKG
    // handler for it in every regtest test, where the list is a handful of
    // masternodes and the session could only ever fail. With no argument,
    // regtest is byte-identical to what it was.
    if (consensus.nChainLocksV2ActivationHeight != std::numeric_limits<int>::max()) {
        AddLLMQ(Consensus::LLMQType::LLMQ_DEFCON);
        consensus.llmqTypeChainLocksV2 = Consensus::LLMQType::LLMQ_DEFCON;
    }

    // The InstantSend half of the switchover, same shape and the same profile:
    // a height alone is not a switchover, so the type is paired with it here
    // exactly as the ChainLock half is. Deliberately NOT registering the
    // profile in this branch -- that is the ChainLock half's job, and letting
    // instantsendv2 register it on its own would turn the two guards that
    // catch a half-configured switchover into no-ops: CheckLLMQConfiguration
    // would find the type registered, and the IS >= CL rule would compare
    // against an unset ChainLock height. Given alone, instantsendv2 therefore
    // refuses to start, which is the intended answer.
    if (consensus.nInstantSendV2ActivationHeight != std::numeric_limits<int>::max()) {
        consensus.llmqTypeDIP0024InstantSendV2 = Consensus::LLMQType::LLMQ_DEFCON;
    }

    // Checked after the whole list is parsed, so the two DSL heights may be
    // given in either order. Same reasoning as on devnet: enforcement below
    // activation has nothing to act on.
    if (consensus.nDSLEnforcementHeight < consensus.nDSLActivationHeight) {
        throw std::runtime_error(strprintf(
            "-testactivationheight=dslenforcement@%d is below dsl@%d: there is nothing to enforce before the layer is active",
            consensus.nDSLEnforcementHeight, consensus.nDSLActivationHeight));
    }

    // Also after the whole list (CJ4-B): U needs H, and the clients may not mix the DFCN-scale amounts before the
    // masternodes open them.
    if (const auto& mixing_height{consensus.nDfcnScaleMixingHeightOverride}) {
        if (consensus.nV231ActivationHeight == std::numeric_limits<int>::max()) {
            throw std::runtime_error(strprintf(
                "-testactivationheight=cj4use@%d needs v231: there is no DFCN-scale mixing without H", *mixing_height));
        }
        if (*mixing_height < consensus.nV231ActivationHeight) {
            throw std::runtime_error(strprintf(
                "-testactivationheight=cj4use@%d is below v231@%d: the masternodes open the DFCN-scale amounts at H",
                *mixing_height, consensus.nV231ActivationHeight));
        }
    }

    if (!args.IsArgSet("-vbparams")) return;

    for (const std::string& strDeployment : args.GetArgs("-vbparams")) {
        std::vector<std::string> vDeploymentParams = SplitString(strDeployment, ':');
        if (vDeploymentParams.size() != 3 && vDeploymentParams.size() != 4 && vDeploymentParams.size() != 6 && vDeploymentParams.size() != 9) {
            throw std::runtime_error("Version bits parameters malformed, expecting "
                    "<deployment>:<start>:<end> or "
                    "<deployment>:<start>:<end>:<min_activation_height> or "
                    "<deployment>:<start>:<end>:<min_activation_height>:<window>:<threshold> or "
                    "<deployment>:<start>:<end>:<min_activation_height>:<window>:<thresholdstart>:<thresholdmin>:<falloffcoeff>:<useehf>");
        }
        int64_t nStartTime, nTimeout, nWindowSize = -1, nThresholdStart = -1, nThresholdMin = -1, nFalloffCoeff = -1, nUseEHF = -1;
        int min_activation_height = 0;
        if (!ParseInt64(vDeploymentParams[1], &nStartTime)) {
            throw std::runtime_error(strprintf("Invalid nStartTime (%s)", vDeploymentParams[1]));
        }
        if (!ParseInt64(vDeploymentParams[2], &nTimeout)) {
            throw std::runtime_error(strprintf("Invalid nTimeout (%s)", vDeploymentParams[2]));
        }
        if (vDeploymentParams.size() >= 4 && !ParseInt32(vDeploymentParams[3], &min_activation_height)) {
            throw std::runtime_error(strprintf("Invalid min_activation_height (%s)", vDeploymentParams[3]));
        }
        if (vDeploymentParams.size() >= 6) {
            if (!ParseInt64(vDeploymentParams[4], &nWindowSize)) {
                throw std::runtime_error(strprintf("Invalid nWindowSize (%s)", vDeploymentParams[4]));
            }
            if (!ParseInt64(vDeploymentParams[5], &nThresholdStart)) {
                throw std::runtime_error(strprintf("Invalid nThresholdStart (%s)", vDeploymentParams[5]));
            }
        }
        if (vDeploymentParams.size() == 9) {
            if (!ParseInt64(vDeploymentParams[6], &nThresholdMin)) {
                throw std::runtime_error(strprintf("Invalid nThresholdMin (%s)", vDeploymentParams[6]));
            }
            if (!ParseInt64(vDeploymentParams[7], &nFalloffCoeff)) {
                throw std::runtime_error(strprintf("Invalid nFalloffCoeff (%s)", vDeploymentParams[7]));
            }
            if (!ParseInt64(vDeploymentParams[8], &nUseEHF)) {
                throw std::runtime_error(strprintf("Invalid nUseEHF (%s)", vDeploymentParams[8]));
            }
        }
        bool found = false;
        for (int j=0; j < (int)Consensus::MAX_VERSION_BITS_DEPLOYMENTS; ++j) {
            if (vDeploymentParams[0] == VersionBitsDeploymentInfo[j].name) {
                UpdateVersionBitsParameters(Consensus::DeploymentPos(j), nStartTime, nTimeout, min_activation_height, nWindowSize, nThresholdStart, nThresholdMin, nFalloffCoeff, nUseEHF);
                found = true;
                LogPrintf("Setting version bits activation parameters for %s to start=%ld, timeout=%ld, min_activation_height=%ld, window=%ld, thresholdstart=%ld, thresholdmin=%ld, falloffcoeff=%ld, useehf=%ld\n",
                          vDeploymentParams[0], nStartTime, nTimeout, min_activation_height, nWindowSize, nThresholdStart, nThresholdMin, nFalloffCoeff, nUseEHF);
                break;
            }
        }
        if (!found) {
            throw std::runtime_error(strprintf("Invalid deployment (%s)", vDeploymentParams[0]));
        }
    }
}

void CRegTestParams::UpdateDIP3ParametersFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-dip3params")) return;

    std::string strParams = args.GetArg("-dip3params", "");
    std::vector<std::string> vParams = SplitString(strParams, ':');
    if (vParams.size() != 2) {
        throw std::runtime_error("DIP3 parameters malformed, expecting <activation>:<enforcement>");
    }
    int nDIP3ActivationHeight, nDIP3EnforcementHeight;
    if (!ParseInt32(vParams[0], &nDIP3ActivationHeight)) {
        throw std::runtime_error(strprintf("Invalid activation height (%s)", vParams[0]));
    }
    if (!ParseInt32(vParams[1], &nDIP3EnforcementHeight)) {
        throw std::runtime_error(strprintf("Invalid enforcement height (%s)", vParams[1]));
    }
    LogPrintf("Setting DIP3 parameters to activation=%ld, enforcement=%ld\n", nDIP3ActivationHeight, nDIP3EnforcementHeight);
    UpdateDIP3Parameters(nDIP3ActivationHeight, nDIP3EnforcementHeight);
}

void CRegTestParams::UpdateBudgetParametersFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-budgetparams")) return;

    std::string strParams = args.GetArg("-budgetparams", "");
    std::vector<std::string> vParams = SplitString(strParams, ':');
    if (vParams.size() != 3) {
        throw std::runtime_error("Budget parameters malformed, expecting <masternode>:<budget>:<superblock>");
    }
    int nMasternodePaymentsStartBlock, nBudgetPaymentsStartBlock, nSuperblockStartBlock;
    if (!ParseInt32(vParams[0], &nMasternodePaymentsStartBlock)) {
        throw std::runtime_error(strprintf("Invalid masternode start height (%s)", vParams[0]));
    }
    if (!ParseInt32(vParams[1], &nBudgetPaymentsStartBlock)) {
        throw std::runtime_error(strprintf("Invalid budget start block (%s)", vParams[1]));
    }
    if (!ParseInt32(vParams[2], &nSuperblockStartBlock)) {
        throw std::runtime_error(strprintf("Invalid superblock start height (%s)", vParams[2]));
    }
    LogPrintf("Setting budget parameters to masternode=%ld, budget=%ld, superblock=%ld\n", nMasternodePaymentsStartBlock, nBudgetPaymentsStartBlock, nSuperblockStartBlock);
    UpdateBudgetParameters(nMasternodePaymentsStartBlock, nBudgetPaymentsStartBlock, nSuperblockStartBlock);
}

void CRegTestParams::UpdateMinStaticCollateralFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-minstaticcollateral")) return;

    const std::string strBlocks{args.GetArg("-minstaticcollateral", "")};
    int nBlocks;
    if (!ParseInt32(strBlocks, &nBlocks) || nBlocks < 0) {
        throw std::runtime_error(strprintf(
            "Invalid collateral maturity (%s) for -minstaticcollateral=<blocks>; expecting a whole number of blocks, 0 or more",
            strBlocks));
    }
    LogPrintf("Setting minimum collateral maturity to %d block(s)\n", nBlocks);
    UpdateMinStaticCollateral(nBlocks);
}

void CRegTestParams::UpdateLLMQTestParametersFromArgs(const ArgsManager& args, const Consensus::LLMQType llmqType)
{
    assert(llmqType == Consensus::LLMQType::LLMQ_TEST || llmqType == Consensus::LLMQType::LLMQ_TEST_INSTANTSEND);

    std::string cmd_param{"-llmqtestparams"}, llmq_name{"LLMQ_TEST"};
    if (llmqType == Consensus::LLMQType::LLMQ_TEST_INSTANTSEND) {
        cmd_param = "-llmqtestinstantsendparams";
        llmq_name = "LLMQ_TEST_INSTANTSEND";
    }

    if (!args.IsArgSet(cmd_param)) return;

    std::string strParams = args.GetArg(cmd_param, "");
    std::vector<std::string> vParams = SplitString(strParams, ':');
    if (vParams.size() != 2) {
        throw std::runtime_error(strprintf("%s parameters malformed, expecting <size>:<threshold>", llmq_name));
    }
    int size, threshold;
    if (!ParseInt32(vParams[0], &size)) {
        throw std::runtime_error(strprintf("Invalid %s size (%s)", llmq_name, vParams[0]));
    }
    if (!ParseInt32(vParams[1], &threshold)) {
        throw std::runtime_error(strprintf("Invalid %s threshold (%s)", llmq_name, vParams[1]));
    }
    if (size > Consensus::MAX_LLMQ_SIZE) {
        throw std::runtime_error(strprintf("Invalid %s size (%d), must not exceed the maximum supported quorum size (%d)",
                                           llmq_name, size, Consensus::MAX_LLMQ_SIZE));
    }
    // Only the upper bound was checked: 0:0 was accepted and params.size is a
    // divisor in the DKG phase arithmetic, while a negative size turns into an
    // enormous unsigned allocation.
    if (size < 1 || threshold < 1 || threshold > size) {
        throw std::runtime_error(strprintf("Invalid %s parameters (size=%d, threshold=%d): size must be at least 1 and 1 <= threshold <= size",
                                           llmq_name, size, threshold));
    }
    LogPrintf("Setting %s parameters to size=%ld, threshold=%ld\n", llmq_name, size, threshold);
    UpdateLLMQTestParameters(size, threshold, llmqType);
}

void CRegTestParams::UpdateLLMQInstantSendDIP0024FromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-llmqtestinstantsenddip0024")) return;

    const auto& llmq_params_opt = GetLLMQ(consensus.llmqTypeDIP0024InstantSend);
    assert(llmq_params_opt.has_value());

    std::string strLLMQType = gArgs.GetArg("-llmqtestinstantsenddip0024", std::string(llmq_params_opt->name));

    Consensus::LLMQType llmqType = Consensus::LLMQType::LLMQ_NONE;
    for (const auto& params : consensus.llmqs) {
        if (params.name == strLLMQType) {
            llmqType = params.type;
        }
    }
    if (llmqType == Consensus::LLMQType::LLMQ_NONE) {
        throw std::runtime_error("Invalid LLMQ type specified for -llmqtestinstantsenddip0024.");
    }
    LogPrintf("Setting llmqtestinstantsenddip0024 to %ld\n", ToUnderlying(llmqType));
    UpdateLLMQDIP0024InstantSend(llmqType);
}

void CRegTestParams::UpdateLLMQFormationEndHeightsFromArgs(const ArgsManager& args)
{
    for (const std::string& entry : args.GetArgs("-llmqformationendheight")) {
        const auto sep = entry.find(':');
        if (sep == std::string::npos) {
            throw std::runtime_error(strprintf("Invalid -llmqformationendheight=%s: expected <quorum name>:<height>", entry));
        }
        const std::string name = entry.substr(0, sep);
        int32_t height{0};
        if (!ParseInt32(entry.substr(sep + 1), &height) || height <= 0) {
            throw std::runtime_error(strprintf("Invalid -llmqformationendheight=%s: the height must be a positive integer", entry));
        }
        const auto it = ranges::find_if(consensus.llmqs, [&](const auto& p) { return p.name == name; });
        if (it == consensus.llmqs.end()) {
            throw std::runtime_error(strprintf("Invalid -llmqformationendheight=%s: regtest registers no quorum named %s", entry, name));
        }
        consensus.llmqFormationEndHeights[it->type] = height;
        LogPrintf("Setting formation end height of %s to %d\n", name, height);
    }
}

void CDevNetParams::UpdateDevnetSubsidyAndDiffParametersFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-minimumdifficultyblocks") && !args.IsArgSet("-highsubsidyblocks") && !args.IsArgSet("-highsubsidyfactor")) return;

    int nMinimumDifficultyBlocks = gArgs.GetArg("-minimumdifficultyblocks", consensus.nMinimumDifficultyBlocks);
    int nHighSubsidyBlocks = gArgs.GetArg("-highsubsidyblocks", consensus.nHighSubsidyBlocks);
    int nHighSubsidyFactor = gArgs.GetArg("-highsubsidyfactor", consensus.nHighSubsidyFactor);
    LogPrintf("Setting minimumdifficultyblocks=%ld, highsubsidyblocks=%ld, highsubsidyfactor=%ld\n", nMinimumDifficultyBlocks, nHighSubsidyBlocks, nHighSubsidyFactor);
    UpdateDevnetSubsidyAndDiffParameters(nMinimumDifficultyBlocks, nHighSubsidyBlocks, nHighSubsidyFactor);
}

void CDevNetParams::UpdateDevnetLLMQChainLocksFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-llmqchainlocks")) return;

    const auto& llmq_params_opt = GetLLMQ(consensus.llmqTypeChainLocks);
    assert(llmq_params_opt.has_value());

    std::string strLLMQType = gArgs.GetArg("-llmqchainlocks", std::string(llmq_params_opt->name));

    Consensus::LLMQType llmqType = Consensus::LLMQType::LLMQ_NONE;
    for (const auto& params : consensus.llmqs) {
        if (params.name == strLLMQType) {
            llmqType = params.type;
        }
    }
    if (llmqType == Consensus::LLMQType::LLMQ_NONE) {
        throw std::runtime_error("Invalid LLMQ type specified for -llmqchainlocks.");
    }
    LogPrintf("Setting llmqchainlocks to size=%ld\n", static_cast<uint8_t>(llmqType));
    UpdateDevnetLLMQChainLocks(llmqType);
}

void CDevNetParams::UpdateDevnetLLMQInstantSendFromArgs(const ArgsManager& args)
{
    // The old name is a hidden alias; the new one wins when both are given.
    const char* option = args.IsArgSet("-llmqinstantsend") ? "-llmqinstantsend" :
                         args.IsArgSet("-llmqinstantsenddip0024") ? "-llmqinstantsenddip0024" : nullptr;
    if (option == nullptr) return;

    const auto& llmq_params_opt = GetLLMQ(consensus.llmqTypeDIP0024InstantSend);
    assert(llmq_params_opt.has_value());

    std::string strLLMQType = args.GetArg(option, std::string(llmq_params_opt->name));

    Consensus::LLMQType llmqType = Consensus::LLMQType::LLMQ_NONE;
    // Any registered profile will do: none of them rotates (DIP0024 rotation is
    // gone from this chain).
    for (const auto& params : consensus.llmqs) {
        if (params.name == strLLMQType) {
            llmqType = params.type;
        }
    }
    if (llmqType == Consensus::LLMQType::LLMQ_NONE) {
        throw std::runtime_error(strprintf("Invalid LLMQ type specified for %s.", option));
    }
    LogPrintf("Setting the InstantSend LLMQ type (%s) to %d\n", option, ToUnderlying(llmqType));
    UpdateDevnetLLMQDIP0024InstantSend(llmqType);
}

void CDevNetParams::UpdateDevnetLLMQPlatformFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-llmqplatform")) return;

    const auto& llmq_params_opt = GetLLMQ(consensus.llmqTypePlatform);
    assert(llmq_params_opt.has_value());

    std::string strLLMQType = gArgs.GetArg("-llmqplatform", std::string(llmq_params_opt->name));

    Consensus::LLMQType llmqType = Consensus::LLMQType::LLMQ_NONE;
    for (const auto& params : consensus.llmqs) {
        if (params.name == strLLMQType) {
            llmqType = params.type;
        }
    }
    if (llmqType == Consensus::LLMQType::LLMQ_NONE) {
        throw std::runtime_error("Invalid LLMQ type specified for -llmqplatform.");
    }
    LogPrintf("Setting llmqplatform to size=%ld\n", static_cast<uint8_t>(llmqType));
    UpdateDevnetLLMQPlatform(llmqType);
}

void CDevNetParams::UpdateDevnetLLMQMnhfFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-llmqmnhf")) return;

    const auto& llmq_params_opt = GetLLMQ(consensus.llmqTypeMnhf);
    assert(llmq_params_opt.has_value());

    std::string strLLMQType = gArgs.GetArg("-llmqmnhf", std::string(llmq_params_opt->name));

    Consensus::LLMQType llmqType = Consensus::LLMQType::LLMQ_NONE;
    for (const auto& params : consensus.llmqs) {
        if (params.name == strLLMQType) {
            llmqType = params.type;
        }
    }
    if (llmqType == Consensus::LLMQType::LLMQ_NONE) {
        throw std::runtime_error("Invalid LLMQ type specified for -llmqmnhf.");
    }
    LogPrintf("Setting llmqmnhf to size=%ld\n", static_cast<uint8_t>(llmqType));
    UpdateDevnetLLMQMnhf(llmqType);
}

void CDevNetParams::UpdateDevnetPowTargetSpacingFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-powtargetspacing")) return;

    std::string strPowTargetSpacing = gArgs.GetArg("-powtargetspacing", "");

    int64_t powTargetSpacing;
    if (!ParseInt64(strPowTargetSpacing, &powTargetSpacing)) {
        throw std::runtime_error(strprintf("Invalid parsing of powTargetSpacing (%s)", strPowTargetSpacing));
    }

    if (powTargetSpacing < 1) {
        throw std::runtime_error(strprintf("Invalid value of powTargetSpacing (%s)", strPowTargetSpacing));
    }

    LogPrintf("Setting powTargetSpacing to %ld\n", powTargetSpacing);
    UpdateDevnetPowTargetSpacing(powTargetSpacing);
}

void CDevNetParams::UpdateDevnetComputeActivationHeightFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-computeactivationheight")) return;

    int64_t nHeight = args.GetArg("-computeactivationheight", 0);
    if (nHeight < 1 || nHeight > std::numeric_limits<int>::max()) {
        throw std::runtime_error(strprintf("Invalid value of computeactivationheight (%d)", nHeight));
    }

    LogPrintf("Setting computeactivationheight to %ld\n", nHeight);
    UpdateDevnetComputeActivationHeight(int(nHeight));
}

void CDevNetParams::UpdateDevnetDSLActivationHeightFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-dslactivationheight")) return;

    int64_t nHeight = args.GetArg("-dslactivationheight", 0);
    if (nHeight < 1 || nHeight > std::numeric_limits<int>::max()) {
        throw std::runtime_error(strprintf("Invalid value of dslactivationheight (%d)", nHeight));
    }

    LogPrintf("Setting dslactivationheight to %ld\n", nHeight);
    UpdateDevnetDSLActivationHeight(int(nHeight));
}

void CDevNetParams::UpdateDevnetDSLEnforcementHeightFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-dslenforcementheight")) return;

    int64_t nHeight = args.GetArg("-dslenforcementheight", 0);
    if (nHeight < 1 || nHeight > std::numeric_limits<int>::max()) {
        throw std::runtime_error(strprintf("Invalid value of dslenforcementheight (%d)", nHeight));
    }
    // Enforcing below the activation height would be a configuration that
    // cannot mean anything: no commitment exists to enforce, because none may
    // be mined below the activation. Refuse it rather than run a network whose
    // two heights disagree about when the layer began.
    if (int(nHeight) < consensus.nDSLActivationHeight) {
        throw std::runtime_error(strprintf(
            "dslenforcementheight (%d) is below dslactivationheight (%d): there is nothing to enforce before the layer is active",
            nHeight, consensus.nDSLActivationHeight));
    }

    LogPrintf("Setting dslenforcementheight to %ld\n", nHeight);
    UpdateDevnetDSLEnforcementHeight(int(nHeight));
}

void CDevNetParams::UpdateDevnetDSLCommitmentV2HeightFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-dslcommitmentv2height")) return;

    int64_t nHeight = args.GetArg("-dslcommitmentv2height", 0);
    if (nHeight < 1 || nHeight > std::numeric_limits<int>::max()) {
        throw std::runtime_error(strprintf("Invalid value of dslcommitmentv2height (%d)", nHeight));
    }

    LogPrintf("Setting dslcommitmentv2height to %ld\n", nHeight);
    UpdateDevnetDSLCommitmentV2Height(int(nHeight));
}

void CDevNetParams::UpdateDevnetV231ActivationHeightFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-v231activationheight")) return;

    // Parsed strictly, unlike its neighbours: a whole devnet forks at this
    // height, and the largest int would silently mean "not scheduled".
    const std::string value{args.GetArg("-v231activationheight", "")};
    int32_t nHeight{0};
    if (!ParseInt32(value, &nHeight) || nHeight < 1 || nHeight == std::numeric_limits<int>::max()) {
        throw std::runtime_error(strprintf("Invalid value of v231activationheight (%s)", value));
    }

    LogPrintf("Setting v231activationheight to %d\n", nHeight);
    ApplyV231ActivationBundle(consensus, nHeight, CBaseChainParams::DEVNET);
}

void CDevNetParams::UpdateDevnetInstantSendLockedMempoolHeightFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-islockkeepheight")) return;

    // Parsed strictly, as -v231activationheight is: the largest int would
    // silently mean "never".
    const std::string value{args.GetArg("-islockkeepheight", "")};
    int32_t nHeight{0};
    if (!ParseInt32(value, &nHeight) || nHeight < 0 || nHeight == std::numeric_limits<int>::max()) {
        throw std::runtime_error(strprintf("Invalid value of islockkeepheight (%s)", value));
    }

    LogPrintf("Setting islockkeepheight to %d\n", nHeight);
    consensus.nInstantSendLockedMempoolHeight = nHeight;
}

void CDevNetParams::UpdateLLMQDevnetParametersFromArgs(const ArgsManager& args)
{
    if (!args.IsArgSet("-llmqdevnetparams")) return;

    std::string strParams = args.GetArg("-llmqdevnetparams", "");
    std::vector<std::string> vParams = SplitString(strParams, ':');
    if (vParams.size() != 2) {
        throw std::runtime_error("LLMQ_DEVNET parameters malformed, expecting <size>:<threshold>");
    }
    int size, threshold;
    if (!ParseInt32(vParams[0], &size)) {
        throw std::runtime_error(strprintf("Invalid LLMQ_DEVNET size (%s)", vParams[0]));
    }
    if (!ParseInt32(vParams[1], &threshold)) {
        throw std::runtime_error(strprintf("Invalid LLMQ_DEVNET threshold (%s)", vParams[1]));
    }
    if (size > Consensus::MAX_LLMQ_SIZE) {
        throw std::runtime_error(strprintf("Invalid LLMQ_DEVNET size (%d), must not exceed the maximum supported quorum size (%d)",
                                           size, Consensus::MAX_LLMQ_SIZE));
    }
    if (size < 1 || threshold < 1 || threshold > size) {
        throw std::runtime_error(strprintf("Invalid LLMQ_DEVNET parameters (size=%d, threshold=%d): size must be at least 1 and 1 <= threshold <= size",
                                           size, threshold));
    }
    LogPrintf("Setting LLMQ_DEVNET parameters to size=%ld, threshold=%ld\n", size, threshold);
    UpdateLLMQDevnetParameters(size, threshold);
}

static std::unique_ptr<const CChainParams> globalChainParams;

const CChainParams &Params() {
    assert(globalChainParams);
    return *globalChainParams;
}

void CheckLLMQConfiguration(const CChainParams& params)
{
    const Consensus::Params& consensus = params.GetConsensus();
    const std::string& network = params.NetworkIDString();

    const auto require_registered = [&](Consensus::LLMQType type, const std::string& role) {
        if (type == Consensus::LLMQType::LLMQ_NONE) return;
        if (!params.GetLLMQ(type).has_value()) {
            throw std::runtime_error(strprintf(
                "%s: %s names LLMQ type %d, which %s does not register", __func__, role,
                static_cast<int>(type), network));
        }
    };

    require_registered(consensus.llmqTypeChainLocks, "llmqTypeChainLocks");
    require_registered(consensus.llmqTypeDIP0024InstantSend, "llmqTypeDIP0024InstantSend");
    require_registered(consensus.llmqTypePlatform, "llmqTypePlatform");
    require_registered(consensus.llmqTypeMnhf, "llmqTypeMnhf");
    require_registered(consensus.llmqTypeChainLocksV2, "llmqTypeChainLocksV2");
    require_registered(consensus.llmqTypeDIP0024InstantSendV2, "llmqTypeDIP0024InstantSendV2");

    static constexpr int UNSET = std::numeric_limits<int>::max();
    const auto require_paired = [&](Consensus::LLMQType type, int height, const std::string& type_name,
                                    const std::string& height_name) {
        if ((type == Consensus::LLMQType::LLMQ_NONE) != (height == UNSET)) {
            throw std::runtime_error(strprintf(
                "%s: %s and %s must be set together on %s; a switchover needs both a profile and "
                "a height to switch at", __func__, type_name, height_name, network));
        }
    };

    require_paired(consensus.llmqTypeChainLocksV2, consensus.nChainLocksV2ActivationHeight,
                   "llmqTypeChainLocksV2", "nChainLocksV2ActivationHeight");
    require_paired(consensus.llmqTypeDIP0024InstantSendV2, consensus.nInstantSendV2ActivationHeight,
                   "llmqTypeDIP0024InstantSendV2", "nInstantSendV2ActivationHeight");

    // InstantSend rides the quorums the ChainLock switchover forms, and those
    // start forming a fixed lead before its height and not a block earlier. An
    // InstantSend switchover below it would resolve to a profile with no quorum
    // to sign on, so locks would stop instead of moving.
    if (consensus.nInstantSendV2ActivationHeight != UNSET &&
        consensus.nInstantSendV2ActivationHeight < consensus.nChainLocksV2ActivationHeight) {
        throw std::runtime_error(strprintf(
            "%s: nInstantSendV2ActivationHeight (%d) is below nChainLocksV2ActivationHeight (%d) on %s",
            __func__, consensus.nInstantSendV2ActivationHeight, consensus.nChainLocksV2ActivationHeight,
            network));
    }

    // A retired profile. Each of these is a configuration that stops a profile
    // somebody still depends on, or stops it in the middle of a cycle, and each
    // fails where the chain would otherwise report it: locks or signals that
    // simply stop, or a commitment mined past the end that one binary requires
    // and another refuses.
    for (const auto& [type, end] : consensus.llmqFormationEndHeights) {
        const auto profile = params.GetLLMQ(type);
        if (!profile.has_value()) {
            throw std::runtime_error(strprintf("%s: a formation end height is set for LLMQ type %d, which %s does not register",
                                               __func__, static_cast<int>(type), network));
        }
        if (end <= 0) {
            throw std::runtime_error(strprintf("%s: the formation end height of %s on %s must be positive, got %d",
                                               __func__, profile->name, network, end));
        }
        // On the grid, and with the mining window inside the cycle, the last
        // cycle below the end mines its commitment before the end: no commitment
        // is ever required on one side of the height and refused on the other.
        if (end % profile->dkgInterval != 0 || profile->dkgMiningWindowEnd >= profile->dkgInterval) {
            throw std::runtime_error(strprintf("%s: the formation end height %d of %s on %s is not on its DKG grid (interval %d, mining window ends at +%d)",
                                               __func__, end, profile->name, network, profile->dkgInterval, profile->dkgMiningWindowEnd));
        }
        const auto refuse_role = [&](const std::string& role) {
            throw std::runtime_error(strprintf("%s: %s is %s on %s and cannot stop forming at %d",
                                               __func__, profile->name, role, network, end));
        };
        if (type == consensus.llmqTypePlatform) refuse_role("llmqTypePlatform");
        if (type == consensus.llmqTypeMnhf &&
            !(type == Consensus::LLMQType::LLMQ_400_85 && consensus.nV231ActivationHeight != UNSET &&
              end == consensus.nV231ActivationHeight && consensus.V20Height == UNSET)) {
            refuse_role("llmqTypeMnhf");
        }
        if (type == consensus.llmqTypeChainLocksV2) refuse_role("llmqTypeChainLocksV2");
        if (type == consensus.llmqTypeDIP0024InstantSendV2) refuse_role("llmqTypeDIP0024InstantSendV2");
        // A pre-switchover role may stop only once its successor has taken over,
        // and strictly after the switchover, not at it. Its resolver still names
        // the old profile one block below the switchover -- InstantSend by the
        // tip height (GetInstantSendLLMQType), ChainLocks by the height signed
        // (GetChainLocksLLMQType) -- while the gate above reads the block after
        // the tip, so an end equal to the switchover disables the profile for
        // exactly that tip, and IsQuorumActive, which scans at the tip, then
        // refuses the sig shares and recovered sigs its quorums still produce.
        // ChainLocks happen to pause signing over the formation lead before
        // their switchover, which kept the equal end harmless there; this check
        // does not lean on that.
        if (type == consensus.llmqTypeChainLocks && end <= consensus.nChainLocksV2ActivationHeight) {
            refuse_role("llmqTypeChainLocks at or below its switchover");
        }
        if (type == consensus.llmqTypeDIP0024InstantSend && end <= consensus.nInstantSendV2ActivationHeight) {
            refuse_role("llmqTypeDIP0024InstantSend at or below its switchover");
        }
    }
}

void CheckV231ActivationBundle(const Consensus::Params& consensus, const std::string& network)
{
    constexpr int UNSET = std::numeric_limits<int>::max();
    const int height = consensus.nV231ActivationHeight;
    if (height == UNSET) return;
    if (height <= 0) throw std::runtime_error("v23.1 activation height must be positive");
    // From H a staked block with no payable masternode holds only its empty
    // first coinbase output, so no other rule may ask that coinbase for an
    // output of its own: superblocks must be retired by then. The release
    // networks retire them with the v23 bundle, devnet from its genesis, and
    // a regtest that schedules H names the retirement too.
    if (consensus.nSuperblocksRetiredHeight > height) {
        throw std::runtime_error("v23.1 must not precede the retirement of superblocks");
    }
    // Nor may the platform share of mn_rr be scheduled with it: the producer
    // adds that share even when no masternode is paid, and the credit pool
    // counts it, so it has no place in a coinbase that must stay empty.
    if (consensus.MN_RRHeight != UNSET) {
        throw std::runtime_error("v23.1 cannot be scheduled together with mn_rr");
    }
    // Regtest registers neither legacy profile and sets its gates one by one.
    if (network == CBaseChainParams::REGTEST) return;
    for (const auto type : {Consensus::LLMQType::LLMQ_400_60, Consensus::LLMQType::LLMQ_400_85}) {
        const auto end = consensus.llmqFormationEndHeights.find(type);
        if (end == consensus.llmqFormationEndHeights.end() || end->second != height) {
            throw std::runtime_error("v23.1 must end both legacy quorum formations at H");
        }
    }
    if (consensus.nChainLocksV2ActivationHeight == UNSET || height <= consensus.nChainLocksV2ActivationHeight ||
        consensus.llmqTypeChainLocksV2 != Consensus::LLMQType::LLMQ_DEFCON) {
        throw std::runtime_error("v23.1 must follow the Q60 ChainLocks switchover");
    }
    // Below the coinbase bound a staked block may add outputs of its own beside
    // the required payee, so the lower masternode payment would bind nobody.
    if (height < consensus.nPosCoinbaseBoundActivationHeight) {
        throw std::runtime_error("v23.1 must not precede the proof-of-stake coinbase bound");
    }
    // Retiring the EHF profile is safe only while no EHF signing is requested.
    if (consensus.V20Height != UNSET) {
        throw std::runtime_error("v23.1 cannot retire the EHF quorum while V20 is scheduled");
    }
    if (network == CBaseChainParams::MAIN && consensus.nComputeNodeActivationHeight != UNSET) {
        throw std::runtime_error("v23.1 keeps mainnet Compute registration dormant");
    }
    if (network == CBaseChainParams::TESTNET && consensus.nComputeNodeActivationHeight != height) {
        throw std::runtime_error("v23.1 testnet Compute activation must equal H");
    }
}

void ApplyV231ActivationBundle(Consensus::Params& consensus, int height, const std::string& network)
{
    constexpr int UNSET = std::numeric_limits<int>::max();
    if (height == UNSET) return;
    // Validate a copy before publishing any field: a rejected bundle must not
    // leave a partially scheduled configuration behind.
    auto candidate = consensus;
    candidate.nV231ActivationHeight = height;
    candidate.llmqFormationEndHeights[Consensus::LLMQType::LLMQ_400_60] = height;
    candidate.llmqFormationEndHeights[Consensus::LLMQType::LLMQ_400_85] = height;
    if (network == CBaseChainParams::TESTNET) candidate.nComputeNodeActivationHeight = height;
    CheckV231ActivationBundle(candidate, network);
    // Existing profile-specific DKG-grid checks still run at startup. The final
    // release-grid decision is not replaced with a fabricated numeric H here.
    consensus = std::move(candidate);
}

void CheckV23ActivationBundle(const Consensus::Params& consensus, const std::string& network)
{
    // Devnet and regtest schedule the gates one by one, each at the height a
    // rule was measured at; the all-or-nothing rule belongs to the two networks
    // that activate them in one release.
    if (network != CBaseChainParams::MAIN && network != CBaseChainParams::TESTNET) return;

    static constexpr int UNSET = std::numeric_limits<int>::max();
    const auto describe = [](int h) { return h == UNSET ? std::string{"unset"} : strprintf("%d", h); };

    const struct { const char* name; int height; } gates[] = {
        {"nChainLocksV2ActivationHeight", consensus.nChainLocksV2ActivationHeight},
        {"nInstantSendV2ActivationHeight", consensus.nInstantSendV2ActivationHeight},
        {"nPosKernelV2ActivationHeight", consensus.nPosKernelV2ActivationHeight},
        {"nPosCoinbaseBoundActivationHeight", consensus.nPosCoinbaseBoundActivationHeight},
        {"nPosStakeModifierV2ActivationHeight", consensus.nPosStakeModifierV2ActivationHeight},
        {"nPosBlockTimeBoundActivationHeight", consensus.nPosBlockTimeBoundActivationHeight},
        {"nPosFeeBurnActivationHeight", consensus.nPosFeeBurnActivationHeight},
        {"nDkgBadVotesV2ActivationHeight", consensus.nDkgBadVotesV2ActivationHeight},
        {"nSuperblocksRetiredHeight", consensus.nSuperblocksRetiredHeight},
    };
    const int first = gates[0].height;
    for (const auto& gate : gates) {
        if (gate.height != first) {
            throw std::runtime_error(strprintf(
                "%s: %s is %s on %s while %s is %s; the v23 bundle activates all of its heights together or not at all",
                __func__, gate.name, describe(gate.height), network, gates[0].name, describe(first)));
        }
    }

    // The number itself. ApplyV23ActivationBundle refuses a height that is not
    // positive or sits off the grid, but a hand edit writes the nine fields
    // directly and never passes through it -- and every other check here only
    // compares the fields with each other, where nine equal wrong numbers
    // agree. In 64 bits for the same reason as the Sentinel comparison below.
    if (first != UNSET) {
        const auto q60 = ranges::find_if(Consensus::available_llmqs,
                                         [](const auto& p) { return p.type == Consensus::LLMQType::LLMQ_DEFCON; });
        assert(q60 != Consensus::available_llmqs.end());
        if (first <= 0 || first % q60->dkgInterval != 0) {
            throw std::runtime_error(strprintf(
                "%s: the v23 activation height %d on %s is not a positive multiple of the Q60 DKG interval %d",
                __func__, first, network, q60->dkgInterval));
        }
        if (consensus.nDSLEpochInterval <= 0 ||
            (int64_t{first} + V23_DSL_ACTIVATION_OFFSET) % consensus.nDSLEpochInterval != 0) {
            throw std::runtime_error(strprintf(
                "%s: the Sentinel start %d on %s is not a multiple of the DSL epoch interval %d",
                __func__, int64_t{first} + V23_DSL_ACTIVATION_OFFSET, network, consensus.nDSLEpochInterval));
        }
    }

    // The two profile halves follow the heights: named exactly when scheduled.
    const auto expected_type = first == UNSET ? Consensus::LLMQType::LLMQ_NONE : Consensus::LLMQType::LLMQ_DEFCON;
    if (consensus.llmqTypeChainLocksV2 != expected_type || consensus.llmqTypeDIP0024InstantSendV2 != expected_type) {
        throw std::runtime_error(strprintf(
            "%s: the v23 bundle is %s on %s but the switchover profiles do not match it",
            __func__, first == UNSET ? "unset" : "scheduled", network));
    }

    // The Sentinel layer follows the bundle: its observing height is H plus the
    // fixed offset when the bundle is scheduled and unset when it is not, so a
    // release can neither start the layer without the quorum it attests with
    // nor schedule the quorum and forget the layer.
    // Computed in 64 bits: this check exists for hand edits, and a hand-edited
    // height just below the unset value would overflow the int sum that the
    // Apply path never lets be formed.
    const int64_t expected_dsl = first == UNSET ? int64_t{UNSET} : int64_t{first} + V23_DSL_ACTIVATION_OFFSET;
    if (int64_t{consensus.nDSLActivationHeight} != expected_dsl) {
        throw std::runtime_error(strprintf(
            "%s: nDSLActivationHeight is %s on %s while the v23 bundle is %s; the Sentinel layer starts %d blocks after the bundle or not at all",
            __func__, describe(consensus.nDSLActivationHeight), network, describe(first), V23_DSL_ACTIVATION_OFFSET));
    }
    // Enforcement is not part of v23: the punishing half is a later release's
    // decision (see the bundle's comment), taken here, deliberately, when that
    // release edits this refusal -- the same discipline as M-02 below.
    if (consensus.nDSLEnforcementHeight != UNSET) {
        throw std::runtime_error(strprintf(
            "%s: nDSLEnforcementHeight is set on %s; Sentinel enforcement is not part of v23",
            __func__, network));
    }
    // Version 2 from the first commitment: these networks have no version-1
    // history, and a devnet flip height copied here would require the healing
    // format below it.
    if (consensus.nDSLCommitmentV2Height != 0) {
        throw std::runtime_error(strprintf(
            "%s: nDSLCommitmentV2Height is %d on %s; a release network requires format version 2 from its first commitment",
            __func__, consensus.nDSLCommitmentV2Height, network));
    }

    // M-02 was dropped from v23 (see CMainParams) and gets no height on these
    // networks until a release decides otherwise, deliberately and here.
    if (consensus.nStrictBLSSigSizeActivationHeight != UNSET) {
        throw std::runtime_error(strprintf(
            "%s: nStrictBLSSigSizeActivationHeight is set on %s; M-02 is not part of the v23 bundle",
            __func__, network));
    }

    // Two devnet instruments a release network does not carry. Neither can be
    // reached from the command line here, only by editing the source, and that
    // edit is what this refuses: the ComputeNode layer has no height outside
    // devnet, and ending a profile's formation is a later release's decision,
    // taken here and on purpose like the two above.
    if (consensus.nComputeNodeActivationHeight != UNSET &&
        !(network == CBaseChainParams::TESTNET && consensus.nV231ActivationHeight != UNSET &&
          consensus.nComputeNodeActivationHeight == consensus.nV231ActivationHeight)) {
        throw std::runtime_error(strprintf(
            "%s: nComputeNodeActivationHeight is set on %s; the ComputeNode layer is not part of v23",
            __func__, network));
    }
    const bool complete_v231_retirements = consensus.nV231ActivationHeight != UNSET &&
        consensus.llmqFormationEndHeights.size() == 2 &&
        consensus.llmqFormationEndHeights.count(Consensus::LLMQType::LLMQ_400_60) &&
        consensus.llmqFormationEndHeights.count(Consensus::LLMQType::LLMQ_400_85);
    if (!consensus.llmqFormationEndHeights.empty() && !complete_v231_retirements) {
        throw std::runtime_error(strprintf(
            "%s: llmqFormationEndHeights names %d profile(s) on %s; ending a profile's formation is not part of v23",
            __func__, consensus.llmqFormationEndHeights.size(), network));
    }
}

void CheckNeverActivatedDashRules(const Consensus::Params& consensus, const std::string& network)
{
    // Regtest switches them on for the tests inherited from Dash, one by one.
    if (network == CBaseChainParams::REGTEST) return;
    constexpr int UNSET = std::numeric_limits<int>::max();
    const struct { const char* name; int height; } rules[] = {
        {"V19Height", consensus.V19Height},
        {"V20Height", consensus.V20Height},
        {"MN_RRHeight", consensus.MN_RRHeight},
    };
    for (const auto& rule : rules) {
        if (rule.height != UNSET) {
            throw std::runtime_error(strprintf(
                "%s: %s is %d on %s; DeFCoN never activates this Dash rule package, so it must stay unset outside regtest",
                __func__, rule.name, rule.height, network));
        }
    }
}

std::unique_ptr<const CChainParams> CreateChainParams(const ArgsManager& args, const std::string& chain)
{
    std::unique_ptr<const CChainParams> params = [&]() -> std::unique_ptr<const CChainParams> {
        if (chain == CBaseChainParams::MAIN) {
            return std::unique_ptr<CChainParams>(new CMainParams());
        } else if (chain == CBaseChainParams::TESTNET) {
            return std::unique_ptr<CChainParams>(new CTestNetParams());
        } else if (chain == CBaseChainParams::DEVNET) {
            return std::unique_ptr<CChainParams>(new CDevNetParams(args));
        } else if (chain == CBaseChainParams::REGTEST) {
            return std::unique_ptr<CChainParams>(new CRegTestParams(args));
        }
        throw std::runtime_error(strprintf("%s: Unknown chain %s.", __func__, chain));
    }();
    // After the devnet argument overrides have had their say, so a -llmq*
    // override cannot name a profile the network does not carry either.
    CheckLLMQConfiguration(*params);
    CheckV23ActivationBundle(params->GetConsensus(), params->NetworkIDString());
    CheckV231ActivationBundle(params->GetConsensus(), params->NetworkIDString());
    return params;
}

void SelectParams(const std::string& network)
{
    SelectBaseParams(network);
    auto params = CreateChainParams(gArgs, network);
    // Only on the network chosen, and not in CreateChainParams: the help text builds mainnet's, testnet's and
    // regtest's parameters before the command line has chosen a network, and the GUI's data directory dialog selects
    // one before the configuration is read (SelectProvisionalParams); a refusal there would stop the node on its way
    // to another network. Every caller of SelectParams turns the exception into a startup error.
    CheckNeverActivatedDashRules(params->GetConsensus(), params->NetworkIDString());
    globalChainParams = std::move(params);
}

void SelectProvisionalParams(const std::string& network)
{
    SelectBaseParams(network);
    globalChainParams = CreateChainParams(gArgs, network);
}

void SetupChainParamsOptions(ArgsManager& argsman)
{
    SetupChainParamsBaseOptions(argsman);

    argsman.AddArg("-budgetparams=<masternode>:<budget>:<superblock>", "Override masternode, budget and superblock start heights (regtest-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-dip3params=<activation>:<enforcement>", "Override DIP3 activation and enforcement heights (regtest-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-minstaticcollateral=<blocks>", "Override how long a registered masternode collateral must age before it may be spent, in blocks (default: 8064; regtest-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-highsubsidyblocks=<n>", "The number of blocks with a higher than normal subsidy to mine at the start of a chain. Block after that height will have fixed subsidy base. (default: 0, devnet-only)", ArgsManager::ALLOW_ANY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-highsubsidyfactor=<n>", "The factor to multiply the normal block subsidy by while in the highsubsidyblocks window of a chain (default: 1, devnet-only)", ArgsManager::ALLOW_ANY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-llmqchainlocks=<quorum name>", "Override the LLMQ type that signs ChainLocks below the Q60 switchover height; at and above it llmq_defcon signs regardless. Allows ChainLocks with smaller LLMQs. (default: llmq_400_60, devnet-only)", ArgsManager::ALLOW_ANY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-llmqdevnetparams=<size>:<threshold>", "Override the default LLMQ size for the LLMQ_DEVNET quorum (devnet-only). Rejected when LLMQ_DEVNET is not registered on the network, which the mainnet-parity devnet profile set does not do", ArgsManager::ALLOW_ANY, OptionsCategory::CHAINPARAMS);
    // DIP0024 (quorum rotation) never activated on this chain and is gone, so the option
    // that used to carry its name now says what it does: pick the InstantSend
    // profile used below the Q60 switchover height. The old name is still
    // accepted, hidden.
    argsman.AddArg("-llmqinstantsend=<quorum name>", "Override the LLMQ type that signs InstantSend locks below the Q60 switchover height; at and above it llmq_defcon signs regardless. (default: llmq_60_75, devnet-only)", ArgsManager::ALLOW_ANY, OptionsCategory::CHAINPARAMS);
    argsman.AddHiddenArgs({"-llmqinstantsenddip0024"});
    // Two profiles that cannot form on any network of this chain: llmq_100_67
    // is never enabled, and llmq_400_85 needs 340
    // signers. The overrides keep working for anyone who reads the source,
    // but a help page should not offer knobs that turn nothing.
    argsman.AddArg("-llmqplatform=<quorum name>", "Override the LLMQ type recorded for the (unused) platform role. (default: llmq_100_67, devnet-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-llmqmnhf=<quorum name>", "Override the LLMQ type recorded for EHF signalling, which no deployment on this chain uses. (default: llmq_400_85, devnet-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-llmqtestinstantsenddip0024=<quorum name>", "Override the LLMQ type that signs InstantSend locks on regtest. (default: llmq_test_instantsend, regtest-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-llmqformationendheight=<quorum name>:<height>", "Stop the named quorum profile forming new quorums from this height; may be given once per profile (regtest-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-llmqtestinstantsendparams=<size>:<threshold>", "Override the default LLMQ size for the LLMQ_TEST_INSTANTSEND quorums (default: 3:2, regtest-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-llmqtestparams=<size>:<threshold>", "Override the default LLMQ size for the LLMQ_TEST quorum (default: 3:2, regtest-only)", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-minimumdifficultyblocks=<n>", "The number of blocks that can be mined with the minimum difficulty at the start of a chain (default: 0, devnet-only)", ArgsManager::ALLOW_ANY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-powtargetspacing=<n>", "Override the default PowTargetSpacing value in seconds (default: 2.5 minutes, devnet-only)", ArgsManager::ALLOW_INT, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-computeactivationheight=<n>", "Height from which the Compute masternode type may register (default: unreachable, devnet-only)", ArgsManager::ALLOW_INT, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-dslactivationheight=<n>", "Height from which the DSL service-commitment protocol runs, recording missed epochs without acting on them (default: unreachable, devnet-only)", ArgsManager::ALLOW_INT, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-dslenforcementheight=<n>", "Height from which a DSL verdict suspends rewards and bans, instead of only being recorded. Must not be below -dslactivationheight; the gap between them is the shadow window (default: unreachable, devnet-only)", ArgsManager::ALLOW_INT, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-dslcommitmentv2height=<n>", "Height from which DSL service commitments must carry the observed bitfield (format version 2); below it version 1 stays required, so a devnet that already carries version-1 commitments keeps its history valid. Every node must run a binary that knows the format before this height (default: 0, i.e. version 2 from the first commitment; devnet-only)", ArgsManager::ALLOW_INT, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-v231activationheight=<n>", "Height from which the v23.1 bundle applies: the masternode payment falls to 5000, llmq_400_60 and llmq_400_85 stop forming, and no superblock path skips the coinstake ceiling. Must be a multiple of 576, above the Q60 ChainLocks switchover and not below the proof-of-stake coinbase bound. Every node must run with the same value before this height, and a node without it forks off there (default: unreachable, devnet-only)", ArgsManager::ALLOW_INT, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-islockkeepheight=<n>", "Height from which a node keeps InstantSend-locked transactions and their locks when its mempool makes room, takes in a transaction a quorum has committed to below its mempool's minimum fee, and, as a masternode, limits which ordinary transactions in its mempool it signs locks for while the transactions it pins for locks (instantsendusage) fill it. Not a consensus rule, but a node that keeps a lock refuses a block that conflicts with it: every node should run with the same value before this height (default: unreachable, devnet-only)", ArgsManager::ALLOW_INT, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-testactivationheight=name@height.", strprintf("Set the activation height of 'name' (bip147, bip34, dersig, cltv, csv, dip0001, dip0008, v19, v20, mn_rr, posv2, poscoinbase, posmodifier, postime, posfeeburn, compute, superblocksretired, chainlocksv2, instantsendv2, v23, v231, cj4use, islockkeep, dsl, dslenforcement, dslcommitmentv2). v23 schedules the whole mainnet bundle at one height, exactly as the release does, including the Sentinel layer's start at v23+%d; dslenforcement stays unset, as the release leaves it. v231 sets only the height the masternode payment and the superblock ceiling read. cj4use sets the height from which the mixing client may mix the DFCN-scale amounts, in place of a fixed delay after v231; it needs v231 and may not be below it. islockkeep sets the height from which a full mempool keeps InstantSend-locked transactions and their locks (regtest: 0). (regtest-only)", V23_DSL_ACTIVATION_OFFSET), ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
    argsman.AddArg("-vbparams=<deployment>:<start>:<end>(:min_activation_height(:<window>:<threshold/thresholdstart>(:<thresholdmin>:<falloffcoeff>:<mnactivation>)))",
                 "Use given start/end times and min_activation_height for specified version bits deployment (regtest-only). "
                 "Specifying window, threshold/thresholdstart, thresholdmin, falloffcoeff and mnactivation is optional.", ArgsManager::ALLOW_ANY | ArgsManager::DEBUG_ONLY, OptionsCategory::CHAINPARAMS);
}
