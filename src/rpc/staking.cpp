// Copyright (c) 2025 The DeFCoN Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <chainparams.h>
#include <consensus/amount.h>
#include <core_io.h>
#include <consensus/params.h>
#include <consensus/validation.h>
#include <node/context.h>
#include <pos/kernel.h>
#include <pos/minter.h>
#include <pos/multiwallet.h>
#include <pos/stake.h>
#include <primitives/transaction.h>
#include <rpc/register.h>
#include <rpc/server.h>
#include <rpc/server_util.h>
#include <rpc/util.h>
#include <univalue.h>
#include <util/strencodings.h>
#include <util/string.h>
#include <validation.h>
#include <warnings.h>

#ifdef ENABLE_WALLET
extern int stakable_sz;
extern RecursiveMutex stakable_mutex;
extern std::vector<CStakeWallet> stakable_wallets;
#endif

static RPCHelpMan getstakinginfo()
{
    return RPCHelpMan{"getstakinginfo",
                "\nReturns staking information for each wallet in the node's staking list (see liststakingwallets), keyed\n"
                "by its wallet id, whichever wallet the call names. Empty when the list is: with no wallet loaded, with\n"
                "-staking=0, and in a build without the wallet.",
                {},
                RPCResult{
                    RPCResult::Type::OBJ_DYN, "", "",
                    {
                        {RPCResult::Type::OBJ, "id", "One staking wallet",
                        {
                            {RPCResult::Type::STR, "name", "The wallet's name"},
                            {RPCResult::Type::BOOL, "staking", "Whether this wallet's staking switch is on"},
                            {RPCResult::Type::BOOL, "minter_running", "Whether the staking thread is inside its loop right now. Node-wide, not per wallet: one minter serves every staking wallet, so a false here means nothing is being staked whatever the fields above report."},
                            {RPCResult::Type::NUM_TIME, "minter_running_since", /*optional=*/true, "When the minter's current uninterrupted run began (UNIX epoch seconds). Absent when it is not running."},
                            {RPCResult::Type::STR, "last_error", /*optional=*/true, "The minter's last failure. Node-wide, absent when it has never failed, and a HIGH-WATER MARK rather than a live status: nothing clears it, so that a fault which recurs stays visible instead of disappearing between failures. To tell a live fault from one already survived, compare last_error_time against minter_running_since -- an error stamped before the current run began has been recovered from."},
                            {RPCResult::Type::NUM_TIME, "last_error_time", /*optional=*/true, "When that failure happened (UNIX epoch seconds). Present only with last_error."},
                            {RPCResult::Type::STR, "errors", "Error messages"},
                            {RPCResult::Type::NUM, "pooledtx", "The size of the mempool"},
                            {RPCResult::Type::NUM, "difficulty", "The current difficulty"},
                            {RPCResult::Type::NUM, "search-interval", "Despite the name, a time (UNIX epoch seconds), not a duration: the staking thread searches this wallet only at block times later than this. It is set to the time of a search that found no stake, or to 60 seconds past it when a search is skipped for too low a balance or no eligible outputs; a search that finds a stake leaves it as it was. 0 until first set"},
                            {RPCResult::Type::NUM, "weight", "The staker weight"},
                            {RPCResult::Type::NUM, "netstakeweight", "Network stake weight"},
                            {RPCResult::Type::NUM, "expectedtime", /*optional=*/true, "Expected time to earn a reward, in seconds: an estimate from this wallet's weight and the network's. Absent when the weight is 0"},
                            {RPCResult::Type::STR_AMOUNT, "stake_target", "Base size used by the staking layout policy. With consolidation enabled see stake_compact_target and stake_split_threshold. Derived from netstakeweight unless -staketarget is set"},
                            {RPCResult::Type::BOOL, "stake_target_configured", "Whether stake_target comes from -staketarget rather than from the network"},
                            {RPCResult::Type::BOOL, "stake_combine", "Whether continuous stake consolidation is enabled (-stakecombine)"},
                            {RPCResult::Type::STR, "stake_combine_scope", "key (the default) stays within the winning key; wallet links own addresses on chain"},
                            {RPCResult::Type::STR_AMOUNT, "stake_compact_target", "Target piece size when consolidation is enabled"},
                            {RPCResult::Type::STR_AMOUNT, "stake_split_threshold", "Splitting boundary when consolidation is enabled; collateral avoidance and stake limits take precedence"},
                            {RPCResult::Type::NUM, "stake_combine_rest_budget_bps", "Optional consolidation pauses when the wallet resting-value budget is exhausted; 100 basis points is one percent"},
                            {RPCResult::Type::STR_AMOUNT, "stake_combine_rest_allowance", "What is left of that budget now: the stakeable value optional consolidation may still set resting, after the value already resting (immature and too_young). A win first takes its own coin off this and rests at most stake_target more; 0 means only outputs under the minimum stakeable amount are still combined"},
                            {RPCResult::Type::NUM, "stake_outputs", "Spendable outputs, including outputs that are not eligible to stake; this is not a count of combined outputs"},
                            {RPCResult::Type::OBJ, "excluded", /*optional=*/true, "Coins kept out of staking, by reason: a staking rule, or an exclusion the user set. Absent when none are.",
                            {
                                {RPCResult::Type::STR_AMOUNT, "immature", /*optional=*/true, "Rewards not yet deep enough to spend"},
                                {RPCResult::Type::STR_AMOUNT, "bls", /*optional=*/true, "Held at a BLS address, which cannot stake"},
                                {RPCResult::Type::STR_AMOUNT, "too_small", /*optional=*/true, "Under the minimum stakeable amount"},
                                {RPCResult::Type::STR_AMOUNT, "too_large", /*optional=*/true, "Over the maximum stakeable amount"},
                                {RPCResult::Type::STR_AMOUNT, "collateral_amount", /*optional=*/true, "Exactly a masternode collateral amount"},
                                {RPCResult::Type::STR_AMOUNT, "coinjoin", /*optional=*/true, "Exactly a CoinJoin denomination amount (one of the eight), which does not stake"},
                                {RPCResult::Type::STR_AMOUNT, "too_young", /*optional=*/true, "Not yet old enough to stake"},
                                {RPCResult::Type::STR_AMOUNT, "too_old", /*optional=*/true, "Older than the stake age limit"},
                                {RPCResult::Type::STR_AMOUNT, "staking_exclusion", /*optional=*/true, "Available to spend at an address excluded with setstakingexclusion, counted here instead of under any reason above. Never part of the warning about value the staking rules will not release"},
                            }},
                        }},
                    }
                },
                RPCExamples{
                    HelpExampleCli("getstakinginfo", "")
            + HelpExampleRpc("getstakinginfo", "")
                },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
#ifdef ENABLE_WALLET
    ChainstateManager& chainman = EnsureAnyChainman(request.context);
    CTxMemPool& mempool = EnsureAnyMemPool(request.context);
    const Consensus::Params& consensusParams = Params().GetConsensus();

    // Everything the chain has to answer, taken in one short lock and copied
    // out; nothing below this block touches cs_main again.
    //
    // This RPC used to hold cs_main across its whole body, which put it on the
    // wrong side of the tree's lock order. Everywhere else the wallet lock is
    // taken first and the chain lock from underneath it -- rpc/evo.cpp:1386
    // writes that order out as LOCK2(wallet->cs_wallet, cs_main), and the
    // wallet reaches the chain only through interfaces::Chain, which takes
    // cs_main at the bottom. This was the single site that inverted it, and
    // both halves of the resulting AB-BA pair shipped: this call held cs_main
    // and then wanted cs_wallet inside GetStakeWeight, while listunspent holds
    // cs_wallet and wants cs_main inside checkFinalTx. Two plain blocking locks
    // with no timeout, on a window wide enough to meet in practice -- and the
    // outcome of meeting is a node that stops, not one that slows down.
    //
    // The duration mattered too, though it was the milder half. On a wallet
    // with a few thousand unspent outputs the body measured 227-286 ms against
    // a 10 ms baseline, and ConnectTip, ActivateBestChainStep and AcceptBlock
    // all require cs_main, so a block arriving mid-call waited that long.
    int tip_height;
    int64_t tip_time;
    double tip_difficulty;
    std::string warnings; // read with the tip: the release warning holds at a tip, and the chain can move on while the wallets are read
    uint64_t nNetworkWeight;
    {
        LOCK(cs_main);
        CBlockIndex* pindex = chainman.ActiveChainstate().m_chain.Tip();
        if (pindex == nullptr) {
            throw JSONRPCError(RPC_IN_WARMUP, "Chain tip not available yet");
        }
        tip_height = pindex->nHeight;
        tip_time = pindex->GetBlockTime();
        tip_difficulty = GetDifficulty(pindex);
        warnings = GetWarnings("statusbar", pindex).original;
        nNetworkWeight = NetworkStakeWeightForRpc(GetPoSKernelPS(pindex, consensusParams));
    }

    uint64_t nWeight;
    uint64_t nExpectedTime;
    uint64_t lastCoinStakeSearchInterval;
    UniValue obj(UniValue::VOBJ);

    // Copy the registry as the minter does: balance/coin scans can wait on a
    // wallet, and must not hold up maintenance or another staking toggle.
    std::vector<CStakeWallet> wallets_snapshot;
    {
        LOCK(stakable_mutex);
        wallets_snapshot = stakable_wallets;
    }

    //multiwallet loop
    for (size_t y = 0; y < wallets_snapshot.size(); y++)
    {
        const std::shared_ptr<CWallet> this_wallet = wallets_snapshot[y].GetWallet();
        if (!this_wallet)
            continue;

        // Resolved from the height being mined, which is the one after the
        // tip and the same height the exclusion report uses. Read a
        // block apart, the two halves of this answer could describe different
        // rules across an activation height -- which is why both are given the
        // one snapshot taken above rather than each reading the tip again.
        //
        // No cs_main here: GetStakingInfo takes cs_wallet and reaches the chain
        // from underneath it, which is the order the rest of the tree keeps.
        const StakeWalletInfo info = wallets_snapshot[y].GetStakingInfo(tip_time, tip_height + 1);
        nWeight = info.weight;
        {
            LOCK(this_wallet->cs_wallet);
            lastCoinStakeSearchInterval = this_wallet->nLastCoinStakeSearchTime;
        }

        int64_t nTargetSpacing = consensusParams.posTargetSpacing;
        // In 256-bit arithmetic: the 64-bit product of spacing and network
        // weight was within two per cent of wrapping on the devnet, and would
        // have wrapped to a small, believable number rather than an error.
        nExpectedTime = ExpectedStakeTime(nTargetSpacing, nNetworkWeight, nWeight);

        UniValue obj2(UniValue::VOBJ);
        obj2.pushKV("name", this_wallet->GetName());
        // A real JSON boolean: the help has always documented BOOL here, while
        // the ternary produced const char* and so a quoted string.
        obj2.pushKV("staking", wallets_snapshot[y].CanStake());

        // Node-wide, and repeated on every wallet on purpose: one minter serves
        // them all, so a wallet's own switch says nothing about whether anything
        // is trying to stake it. Reported here rather than as a sibling key so
        // the response stays a map of wallet ids and no existing reader breaks.
        //
        // "errors" below is GetWarnings("statusbar") -- the node's general
        // warning text, which never carried the minter's failure and still
        // does not. last_error is where that now lives.
        obj2.pushKV("minter_running", fMinterRunning.load());
        const int64_t running_since = MinterRunningSince();
        if (running_since != 0) {
            obj2.pushKV("minter_running_since", running_since);
        }
        const std::string minter_error = MinterLastError();
        if (!minter_error.empty()) {
            obj2.pushKV("last_error", minter_error);
            obj2.pushKV("last_error_time", MinterLastErrorTime());
        }

        obj2.pushKV("errors", warnings);
        obj2.pushKV("pooledtx", (uint64_t)mempool.size());
        obj2.pushKV("difficulty", tip_difficulty);
        obj2.pushKV("search-interval", (int)lastCoinStakeSearchInterval);
        obj2.pushKV("weight", (uint64_t)nWeight);
        obj2.pushKV("netstakeweight", (uint64_t)nNetworkWeight);
        if (nWeight > 0) {
            obj2.pushKV("expectedtime", nExpectedTime);
        }
        // The same function and the same network estimate a win would use, so
        // the size shown is the size the next coinstake writes.
        obj2.pushKV("stake_target", ValueFromAmount(wallets_snapshot[y].StakeTargetSize(static_cast<double>(nNetworkWeight), this_wallet->m_stake_target)));
        obj2.pushKV("stake_target_configured", this_wallet->m_stake_target > 0);
        obj2.pushKV("stake_combine", this_wallet->m_stake_combine);
        obj2.pushKV("stake_combine_scope", this_wallet->m_stake_combine_wallet ? "wallet" : "key");
        const CAmount base_target = wallets_snapshot[y].StakeTargetSize(nNetworkWeight, this_wallet->m_stake_target);
        obj2.pushKV("stake_compact_target", ValueFromAmount(wallets_snapshot[y].CompactStakeTarget(base_target)));
        obj2.pushKV("stake_split_threshold", ValueFromAmount(wallets_snapshot[y].CompactSplitThreshold(base_target)));
        obj2.pushKV("stake_combine_rest_budget_bps", STAKE_COMBINE_REST_BUDGET_BPS);
        // The same budget a win computes (CreateCoinStake), before the winning
        // coin is known: the kernel's own value comes off it at the win.
        obj2.pushKV("stake_combine_rest_allowance", ValueFromAmount(CStakeWallet::CombineRestAllowance(
            info.weight, info.excluded.immature + info.excluded.too_young, 0)));
        obj2.pushKV("stake_outputs", info.spendable_outputs);

        // A full balance next to a weight of zero used to have no explanation
        // anywhere. Report what the rules or the user's exclusion held back,
        // and only that, so an empty field means there is nothing to explain.
        // The tip's time and the height after it, matching the weight above:
        // age is measured against a candidate block, and the tip's timestamp is
        // the closest one the node can state rather than guess.
        const StakeSkipReport& skipped = info.excluded;
        if (skipped.Total() > 0) {
            UniValue excluded(UniValue::VOBJ);
            if (skipped.immature > 0)   excluded.pushKV("immature", ValueFromAmount(skipped.immature));
            if (skipped.bls > 0)        excluded.pushKV("bls", ValueFromAmount(skipped.bls));
            if (skipped.below_min > 0)  excluded.pushKV("too_small", ValueFromAmount(skipped.below_min));
            if (skipped.above_max > 0)  excluded.pushKV("too_large", ValueFromAmount(skipped.above_max));
            if (skipped.collateral > 0) excluded.pushKV("collateral_amount", ValueFromAmount(skipped.collateral));
            if (skipped.coinjoin > 0)   excluded.pushKV("coinjoin", ValueFromAmount(skipped.coinjoin));
            if (skipped.too_young > 0)  excluded.pushKV("too_young", ValueFromAmount(skipped.too_young));
            if (skipped.too_old > 0)    excluded.pushKV("too_old", ValueFromAmount(skipped.too_old));
            if (skipped.staking_exclusion > 0) excluded.pushKV("staking_exclusion", ValueFromAmount(skipped.staking_exclusion));
            obj2.pushKV("excluded", excluded);
        }

        obj.pushKV(ToString(y), obj2);
    }

    return obj;
#else
    ChainstateManager& chainman = EnsureAnyChainman(request.context);
    EnsureAnyMemPool(request.context);
    LOCK(cs_main);
    if (chainman.ActiveChainstate().m_chain.Tip() == nullptr) {
        throw JSONRPCError(RPC_IN_WARMUP, "Chain tip not available yet");
    }
    return UniValue(UniValue::VOBJ);
#endif
},
    };
}

static RPCHelpMan liststakingwallets()
{
    return RPCHelpMan{"liststakingwallets",
        "\nReturns the node's staking list, keyed by wallet id: the id that setstaking takes. The staking thread fills\n"
        "the list with the loaded wallets when it starts and keeps it up to date while it runs, so the list is empty\n"
        "when the node runs with -staking=0. Being listed does not mean a wallet can stake; a wallet without private\n"
        "keys is listed too.",
        {},
        RPCResult{
            RPCResult::Type::OBJ_DYN, "", "",
            {
                {RPCResult::Type::OBJ, "id", "One staking wallet",
                {
                    {RPCResult::Type::STR, "name", "Wallet name"},
                    {RPCResult::Type::BOOL, "enabled", "Wallet staking status"},
                    {RPCResult::Type::STR, "balance", "The wallet's available balance less its reserve balance, as a decimal string"}
                }},
            }},
        RPCExamples{
            HelpExampleCli("liststakingwallets", "")
    + HelpExampleRpc("liststakingwallets", "")
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
#ifdef ENABLE_WALLET
    UniValue obj(UniValue::VOBJ);

    // Keep slow wallet balance reads outside the shared registry lock.
    std::vector<CStakeWallet> wallets_snapshot;
    {
        LOCK(stakable_mutex);
        wallets_snapshot = stakable_wallets;
    }

    //multiwallet loop
    for (size_t y = 0; y < wallets_snapshot.size(); y++)
    {
        UniValue obj2(UniValue::VOBJ);
        const std::shared_ptr<CWallet> this_wallet = wallets_snapshot[y].GetWallet();
        if (!this_wallet)
            continue;
        obj2.pushKV("name", this_wallet->GetName());
        obj2.pushKV("enabled", wallets_snapshot[y].CanStake());
        obj2.pushKV("balance", FormatMoney(this_wallet->GetAvailableBalance() - this_wallet->nReserveBalance));
        obj.pushKV(ToString(y), obj2);
    }

    return obj;
#else
    return UniValue(UniValue::VOBJ);
#endif
},
    };
}

static RPCHelpMan setstaking()
{
    return RPCHelpMan{"setstaking",
        "\nToggles the staking switch of a wallet: a call turns it off if it was on, and tries to turn it on if it was off.\n"
        "Turning it on can fail, and the reply is then false: for example for a descriptor wallet that is locked (an\n"
        "unlock for mixing only is enough) or holds no private keys, whose coinstake descriptors cannot be prepared.\n"
        "A legacy wallet that is locked is turned on, and stakes once it is unlocked.\n"
        "There is no argument to choose the position; read it first with liststakingwallets.",
        {
            {"id", RPCArg::Type::NUM, RPCArg::Optional::NO, "The walletid (as shown by liststakingwallets)."},
        },
        {
            RPCResult{"for a wallet id that exists", RPCResult::Type::BOOL, "enabled", "Whether the switch is on after the call"},
            RPCResult{"for a wallet id that is not in the staking list", RPCResult::Type::NONE, "", ""},
        },
        RPCExamples{
            HelpExampleCli("setstaking", "1")
    + HelpExampleRpc("setstaking", "1")
        },
    [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
#ifdef ENABLE_WALLET
    int walletid = 0;
    if (!request.params[0].isNull())
        walletid = request.params[0].get_int();

    std::string name;
    {
        LOCK(stakable_mutex);
        // The old bound let walletid == stakable_sz fall through the loop and
        // answer "disabled" for a wallet that does not exist.
        if (walletid < 0 || walletid >= stakable_sz)
            return NullUniValue;
        name = stakable_wallets[walletid].GetName();
    }

    // One enable path for RPC and GUI alike; the coinstake-descriptor
    // preparation lives inside the toggle.
    return ToggleWalletStaking(name);
#else
    if (!request.params[0].isNull()) {
        request.params[0].get_int();
    }
    return NullUniValue;
#endif
},
    };
}

static RPCHelpMan getnetworkstakeinfo()
{
    return RPCHelpMan{"getnetworkstakeinfo",
        "\nReturns the network's staking figures at the chain tip. Needs no wallet: every node gives the same\n"
        "figures for the same tip, whether it stakes or not.\n",
        {
            {"blocks", RPCArg::Type::NUM, RPCArg::DefaultHint{"one day of blocks: 86400 / targetspacing, 576 on mainnet"}, "The number of blocks up to the tip that avgblocktime is averaged over: a number, whole, from 1 to 9223372036854775807, written without a decimal point or an exponent. A count above the chain's height averages over all of its blocks"},
        },
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::NUM, "height", "The height of the chain tip the figures are for"},
                {RPCResult::Type::STR_HEX, "blockhash", "The hash of that block"},
                {RPCResult::Type::NUM, "difficulty", "The difficulty of that block, as getblockheader gives it"},
                {RPCResult::Type::NUM, "netstakeweight", "The network stake weight, estimated from up to 72 intervals between the last proof-of-stake blocks (blocks with a zero nonce; on some networks the genesis block is one): the netstakeweight getstakinginfo gives each staking wallet. 0 while there is no such interval, and for an estimate that is not positive"},
                {RPCResult::Type::NUM, "targetspacing", "The block interval the chain aims at, in seconds"},
                {RPCResult::Type::NUM, "blocks", "The number of blocks avgblocktime is averaged over: the number asked for, or fewer on a shorter chain. 0 at the genesis block"},
                {RPCResult::Type::NUM, "avgblocktime", /*optional=*/true, "The average seconds per block over those blocks: the time from the block that many below the tip to the tip, divided by their number. Block times need not rise from one block to the next, so over a few blocks it can be small or negative. Absent when blocks is 0"},
            }},
        RPCExamples{
            HelpExampleCli("getnetworkstakeinfo", "")
    + HelpExampleCli("getnetworkstakeinfo", "1440")
    + HelpExampleRpc("getnetworkstakeinfo", "576")
        },
    [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const Consensus::Params& params = Params().GetConsensus();
    const int64_t spacing{params.posTargetSpacing};
    int blocks{static_cast<int>(spacing > 0 ? std::max<int64_t>(1, 86400 / spacing) : 1)};
    if (!request.params[0].isNull()) {
        // A JSON number that is whole, from 1 to the largest int64: a count beyond the chain, or beyond an int, averages
        // over all of its blocks. A string or a boolean is not a count, whatever it would read as.
        int64_t requested{0};
        if (!request.params[0].isNum() || !ParseInt64(request.params[0].getValStr(), &requested) || requested < 1) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "blocks must be a whole number from 1 to 9223372036854775807");
        }
        blocks = static_cast<int>(std::min<int64_t>(requested, std::numeric_limits<int>::max()));
    }

    ChainstateManager& chainman = EnsureAnyChainman(request.context);
    // One snapshot of the tip: every figure below is for the same block.
    LOCK(cs_main);
    CBlockIndex* tip = chainman.ActiveChain().Tip();
    if (tip == nullptr) {
        throw JSONRPCError(RPC_IN_WARMUP, "Chain tip not available yet");
    }
    UniValue obj(UniValue::VOBJ);
    obj.pushKV("height", tip->nHeight);
    obj.pushKV("blockhash", tip->GetBlockHash().GetHex());
    obj.pushKV("difficulty", GetDifficulty(tip));
    // The conversion getstakinginfo makes, so the two give the same number for the same tip
    obj.pushKV("netstakeweight", NetworkStakeWeightForRpc(GetPoSKernelPS(tip, params)));
    obj.pushKV("targetspacing", spacing);
    const std::optional<BlockSpacing> average{AverageBlockSpacing(tip, blocks)};
    obj.pushKV("blocks", average ? average->blocks : 0);
    if (average) {
        obj.pushKV("avgblocktime", average->seconds);
    }
    return obj;
},
    };
}


void RegisterStakingRPCCommands(CRPCTable &t)
{
// clang-format off
static const CRPCCommand commands[] =
{ //  category              actor (function)
  //  --------------------- ------------------------
    { "staking",            &getstakinginfo,                     },
    { "staking",            &liststakingwallets,                 },
    { "staking",            &setstaking,                         },
    { "staking",            &getnetworkstakeinfo,                },
};
// clang-format on
    for (const auto& c : commands) {
        t.appendCommand(c.name, &c);
    }
}
