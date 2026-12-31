// Copyright (c) 2025 The Pacplatform Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_POS_STAKE_H
#define BITCOIN_POS_STAKE_H

#include <consensus/tx_verify.h>
#include <index/disktxpos.h>
#include <index/txindex.h>
#include <node/miner.h>
#include <pos/kernel.h>
#include <wallet/coincontrol.h>
#include <wallet/wallet.h>

using valtype = std::vector<unsigned char>;

/** The most inputs one coinstake spends: the kernel and the outputs it combines. */
static constexpr size_t MAX_STAKE_COMBINE_INPUTS{20};
/** The normal split limit; up to two extra pieces avoid collateral amounts. */
static constexpr size_t MAX_STAKE_SPLIT_OUTPUTS{10};
/**
 * Upper bounds used to fit a coinstake to the room left in its block.
 *
 * An input: outpoint (36), script length (1), a push of the largest DER
 * signature with its hash type (1 + 73) and of an uncompressed public key
 * (1 + 65), sequence (4) -- 181 bytes. An output: value (8), script length (1)
 * and a pay-to-pubkey script with an uncompressed key (1 + 65 + 1) -- 76
 * bytes. The kernel's key can be uncompressed, and every piece of a split
 * pays to the kernel's own script.
 */
static constexpr size_t COINSTAKE_INPUT_BYTES{181};
static constexpr size_t COINSTAKE_OUTPUT_BYTES{76};
/** Version and type, lock time and the counts of an otherwise empty transaction. */
static constexpr size_t COINSTAKE_FIXED_BYTES{16};
/** The smallest target size, where the network's own floor is lower or absent. */
static constexpr CAmount MIN_STAKE_TARGET{20000 * COIN};
/**
 * How much of a wallet's value may sit resting after its wins, in parts per ten
 * thousand, when the target size is derived automatically.
 *
 * A winning coin and everything spent with it cannot stake again for about
 * COINBASE_MATURITY blocks. A wallet wins in proportion to its share of the
 * network's weight, so the value resting at any moment is close to
 * rest_blocks * target / network_weight whatever the wallet's own balance:
 * the target is sized from the network, not from the wallet.
 */
static constexpr int64_t STAKE_REST_BUDGET_BPS{100};
/** Only optional consolidation is held back when 5% of this wallet's staking
 * pool is resting. The winning kernel is never rejected for this policy. */
static constexpr int64_t STAKE_COMBINE_REST_BUDGET_BPS{500};

/**
 * Why optional consolidation left outputs out of a win, by count.
 *
 * Only outputs consolidation would otherwise take are counted: the wallet's
 * own, mature, of a signable type and in scope, not a masternode collateral
 * amount, not a CoinJoin denomination or collateral amount, and not already a
 * full-size stake. Which of the brakes holds on a given wallet was visible
 * nowhere; this is what the K01 tuning is decided from.
 */
struct CombineSkips
{
    size_t budget{0};    //!< over what may still be spent, or over the resting-value budget
    size_t size{0};      //!< over the inputs the block or the coinstake has room for
    size_t split{0};     //!< taking it would not reduce the wallet's outputs
    size_t signature{0}; //!< no key to sign it, or its signature failed

    size_t Total() const { return budget + size + split + signature; }
    CombineSkips& operator+=(const CombineSkips& other)
    {
        budget += other.budget;
        size += other.size;
        split += other.split;
        signature += other.signature;
        return *this;
    }
};

struct CoinstakePlan
{
    std::vector<size_t> extra_inputs;
    std::vector<CAmount> output_values;
    CAmount extra_resting_value{0};
    CombineSkips skipped;
    int UtxoDelta() const { return static_cast<int>(output_values.size()) - 1 - static_cast<int>(extra_inputs.size()); }
};

/**
 * Convenience class allowing stake functions to have easy access to the wallet,
 * without the linking issues that come with later bitcoin releases.
 */
/**
 * Register the pay-to-pubkey form of a descriptor wallet's keys, so the wallet
 * recognises the coinstake outputs it produces. A no-op for legacy wallets.
 */
bool EnsureCoinstakeDescriptors(CWallet& wallet);

/**
 * Whether the wallet knows the script that a coinstake with this kernel pays to as its own. If not, the stake would leave its balance, as a
 * payment to somebody else. A descriptor wallet gets these scripts when its staking is switched on, for the keys that it has then; those of the
 * addresses that it has given out since are added here.
 */
bool KnowsCoinstakeScript(CWallet& wallet, const CScript& kernel_script, const CScript& coinstake_script) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet);

/** Why a coin is, or is not, available to the staking loop. */
enum class StakeEligibility {
    Eligible,
    Immature,    //!< not yet COINBASE_MATURITY + 1 deep in the kernel's terms
    BLSAddress,  //!< held at a BLS address, which cannot stake
    BelowMin,    //!< under stakeValueRange[0]
    AboveMax,    //!< over stakeValueRange[1]
    Collateral,  //!< exactly a masternode collateral amount
    CoinJoinAmount, //!< exactly one of the eight CoinJoin denomination amounts (CJ4-B; on mainnet 10 000.1 DFCN)
    TooYoung,    //!< under stakeAgeRange[0]
    TooOld,      //!< over stakeAgeRange[1], where that bound still applies
};

/**
 * What a wallet's coins were held back for, by value.
 *
 * A wallet can show a full balance and stake nothing at all, and until now the
 * only trace of why was a coin's absence from a loop: no message, no log line,
 * no count. Eight rules can each remove a coin silently and several of them remove
 * it for good, so the reason is worth reporting.
 */
struct StakeSkipReport
{
    CAmount immature{0};
    CAmount bls{0};
    CAmount below_min{0};
    CAmount above_max{0};
    CAmount collateral{0};
    CAmount coinjoin{0};
    CAmount too_young{0};
    CAmount too_old{0};
    //! Held at an address the user keeps out of staking (setstakingexclusion).
    //! Counted before the rules above and never as a permanent exclusion.
    CAmount staking_exclusion{0};

    void Add(StakeEligibility why, CAmount value);
    CAmount Total() const;
};

struct StakeWalletInfo
{
    uint64_t weight{0};
    uint64_t spendable_outputs{0};
    StakeSkipReport excluded;
};

/**
 * The part of a report that will not resolve on its own.
 *
 * `immature` clears with depth and `too_young` with time, so both describe
 * coins that are on their way in. The rest do not move: an amount under the
 * floor, over the ceiling, equal to a masternode collateral or to a CoinJoin
 * denomination, or held at a BLS address stays out until someone spends it into
 * a different shape, and
 * `too_old` only ever drifts further out of range.
 */
CAmount PermanentlyExcluded(const StakeSkipReport& report);

/**
 * Whether a wallet holds enough permanently-excluded value to be worth saying
 * so unprompted.
 *
 * The line is one whole stake's worth, taken from the network's own
 * stakeValueRange floor rather than invented: under it there is nothing a
 * consolidating transaction could turn back into a working stake, and at or
 * over it there is at least one.
 *
 * Deliberately not a percentage. The case this exists for was 700,800 DFCN
 * held permanently outside the rules by a wallet carrying 567 million -- worth
 * seventy stakes, and 0.12% of the balance. Any share-based threshold loose
 * enough to catch it would fire on almost anything.
 *
 * Pure, so the decision can be exercised without a wallet, a chain or a clock.
 */
bool ShouldWarnAboutExcludedValue(const StakeSkipReport& report, CAmount min_stake_value);

/** Names the non-zero permanent reasons, for the warning's text. */
std::string DescribePermanentExclusions(const StakeSkipReport& report);

/**
 * A coin's staking age, measured the way CheckProofOfStake measures it.
 *
 * Consensus takes the time of the block being mined and subtracts the time of
 * the block that contains the coin (`pos/kernel.cpp`: `nTime - nBlockFromTime`).
 * The wallet used to subtract its own bookkeeping time from the wall clock
 * instead, which is a different quantity on both sides: `GetTxTime()` falls
 * back to when the wallet first saw a transaction, and the wall clock is not
 * the timestamp the block would carry.
 *
 * Near `stakeAgeRange[0]` the two disagree about which coins qualify, and every
 * coin the wallet offers that the kernel then refuses is an attempt spent for
 * nothing, in a loop that runs every round (2.5 seconds at the production pace).
 * Nothing reports it either: a
 * refused input looks exactly like one that did not win.
 *
 * `wallet_time` is used only when the coin has no block time to read. Such a
 * coin is unconfirmed, so the depth rule excludes it regardless -- the fallback
 * exists to keep the answer defined, not to decide anything.
 */
int64_t StakeInputAge(int64_t candidate_time, int64_t coin_block_time, int64_t wallet_time);

/**
 * Why a staking attempt ended.
 *
 * The miner has to tell an ordinary miss from a wallet that has nothing to
 * stake, and it could not: both left SignBlock returning a plain false. Every
 * failed attempt was therefore read as a maturity problem and the wallet was
 * paused, when a failed kernel search is the normal outcome of nearly all of
 * them.
 */
enum class StakeAttempt {
    //! A coinstake was built and the block is signed.
    BlockFound,
    //! Coins were eligible and none won at this timestamp. The common case.
    NoKernelFound,
    //! Nothing this wallet holds can be staked at present.
    NoEligibleCoins,
    //! Shutdown was requested during the search.
    Stopped,
    //! A malformed template, one the tip has moved away from, an unusable reward, or an oversized coinstake.
    Error,
};

/**
 * Whether an attempt with this outcome should rest the wallet rather than move
 * straight on to the next search time.
 *
 * Only a wallet that has nothing stakeable gains anything from waiting. A
 * kernel that did not win is the ordinary result of an attempt, and resting
 * after it costs the wallet the search times it would have tried -- which is
 * exactly what the miner did for every failure while it read a member that was
 * never assigned.
 */
constexpr bool StakeAttemptWarrantsPause(StakeAttempt attempt)
{
    return attempt == StakeAttempt::NoEligibleCoins;
}

class CStakeWallet
{
    private:
        bool staking;
        /**
         * Weak by design.
         *
         * An entry outlives the wallet it names: the registry is rebuilt when a
         * toggle arrives, the miner works from a copy of it for seconds at a
         * time, and unloadwallet can free the wallet in between. Holding a raw
         * pointer contributed nothing to the wallet's refcount, so UnloadWallet's
         * wait for the last owner could not see this reference at all and
         * returned at exactly the moment the wallet was deleted.
         */
        std::weak_ptr<CWallet> m_wallet;
        std::string name;
        Consensus::Params params;

        uint64_t GetStakeWeight(int64_t nTime, int nHeight, const std::vector<COutput>* coins) const;
        /**
         * Holds cs_wallet for the whole scan: `coins`, when given, and the list
         * it collects otherwise point into mapWallet, and only the lock keeps
         * those entries alive from the first coin to the last.
         */
        StakeSkipReport ExplainExcludedCoins(int64_t nTime, int nHeight, const std::vector<COutput>* coins) const;
        bool SelectCoinsForStaking(CAmount nTargetValue, int64_t nTime, int nHeight,
                                  std::set<std::pair<const CWalletTx*, unsigned int>>& setCoinsRet,
                                  CAmount& nValueRet, const std::vector<COutput>* coins) const;

    public:
        static constexpr int SHORTDELAY = 2500;
        static constexpr int LARGEDELAY = 10000;

        CStakeWallet(const std::shared_ptr<CWallet>& walletIn, Consensus::Params& paramsIn) {
            staking = false;
            m_wallet = walletIn;
            name = walletIn ? walletIn->GetName() : std::string{};
            params = paramsIn;
        }

        bool CanStake() const { return staking; }
        void StakingEnabled() { staking = true; }
        void StakingDisabled() { staking = false; }

        /**
         * A strong reference, or null when the wallet is gone.
         *
         * The caller must keep the returned pointer for the whole of whatever it
         * does with the wallet; that is the entire point of returning one. There
         * is deliberately no accessor that hands back a bare CWallet*.
         *
         * This replaces a RemoveWallet() that set the pointer to null and had no
         * caller anywhere in the tree -- the hazard was known and the guard was
         * never wired up.
         */
        std::shared_ptr<CWallet> GetWallet() const {
            return m_wallet.lock();
        }

        /**
         * Whether the entry is of this very wallet. Its name does not say so: a
         * wallet that was closed and opened again, or another one of that name,
         * is a new wallet, whose staking nobody has switched on.
         *
         * Compares who owns the wallet, which is safe after it is gone, and
         * takes no reference: the last one would release the wallet here, under
         * the lock of the staking list.
         */
        bool IsOf(const std::shared_ptr<CWallet>& wallet) const {
            return !m_wallet.owner_before(wallet) && !wallet.owner_before(m_wallet);
        }

        //! The wallet is closed; the entry stays until the list is made anew.
        bool IsGone() const { return m_wallet.expired(); }

        // Captured at construction: an entry can outlive the wallet it points
        // to, and is still listed under its name then.
        const std::string& GetName() const { return name; }

        /**
         * The single answer to "may this coin stake", used by the selection loop
         * and by the report below. One implementation, so the two cannot drift
         * apart and start describing different rules.
         */
        StakeEligibility ClassifyForStaking(CAmount value, int depth,
                                            TxoutType type, int64_t inputAge, int nHeight) const;

        /**
         * Tally every coin the wallet holds that the rules keep out.
         *
         * Takes the candidate block's time for the same reason the selection
         * loop does: age is measured against it, not against the wall clock.
         */
        StakeSkipReport ExplainExcludedCoins(int64_t nTime, int nHeight) const;

        /** Weight and exclusions from one available-coin list, in its original
         * order. The list is local to this call, not a cached or atomic chain
         * snapshot. The standalone selection/report entry points are unchanged.
         */
        StakeWalletInfo GetStakingInfo(int64_t nTime, int nHeight) const;

        /**
         * The time of the block that contains `coin`, or 0 when there is none
         * to read -- an unconfirmed coin, or one whose block the node no longer
         * has.
         */
        int64_t CoinBlockTime(const CWalletTx& coin) const;

        /**
         * The base size used by the coinstake layout policy.
         *
         * `configured` is -staketarget; zero derives the size from
         * `network_weight` (getstakinginfo's netstakeweight, in satoshis) so
         * that the original layout resting value stays near STAKE_REST_BUDGET_BPS.
         * Continuous mode derives larger pieces from this base; see the compact
         * target and split threshold. Either way
         * the result lies between twice the lowest stakeable amount (at least
         * MIN_STAKE_TARGET) and half the highest, so that every piece of a
         * split and every combined credit can stake again.
         */
        CAmount StakeTargetSize(double network_weight, CAmount configured) const;

        /**
         * How a coinstake's credit is laid out: whole while it is under twice
         * `target`, otherwise in equal pieces of about `target` -- at most
         * MAX_STAKE_SPLIT_OUTPUTS plus two collateral-avoidance pieces. An empty
         * result means none of the layouts it tries (whole, or n to n + 2 pieces
         * of equal whole cents with the remainder on the first) is eligible; the
         * caller must not publish it.
         * Takes the target rather than reading it from the wallet so the
         * decision can be exercised on its own.
         */
        std::vector<CAmount> SplitStakeCredit(CAmount nCredit, CAmount target, CAmount split_above = 0) const;

        /** Joint input/output plan, including the reward. Candidates have passed
         * ownership, script, lock and depth checks, and the CoinJoin amount rule:
         * PlanCombine leaves out denominations and collateral amounts, and this
         * function does not repeat that check. No wallet-count thresholds.
         * Amounts below the staking floor consume no eligible-value budget. */
        CoinstakePlan PlanCoinstake(CAmount kernel, CAmount reward,
                                   const std::vector<CAmount>& candidates, CAmount base_target,
                                   size_t max_extra, CAmount allowance, CAmount rest_allowance) const;
        CAmount CompactStakeTarget(CAmount base_target) const;
        CAmount CompactSplitThreshold(CAmount base_target) const;
        static CAmount CombineRestAllowance(CAmount eligible, CAmount resting, CAmount kernel);

        /** Unspent outputs the wallet can spend, for getstakinginfo. */
        size_t CountSpendableOutputs() const;

        uint64_t GetStakeWeight(int64_t nTime, int nHeight) const;
        bool SelectCoinsForStaking(CAmount nTargetValue, int64_t nTime, int nHeight, std::set<std::pair<const CWalletTx*, unsigned int>>& setCoinsRet, CAmount& nValueRet) const;
        /** What optional consolidation takes for a win, and why it leaves the rest out. */
        struct CombineChoice {
            CoinstakePlan plan; //!< plan.extra_inputs index refs
            std::vector<std::pair<const CWalletTx*, unsigned int>> refs;
        };
        /**
         * Scan `wallet` for the outputs a win could combine with its kernel and
         * lay out the coinstake (PlanCoinstake). `max_extra` is how many more
         * inputs the block has room for; the scan runs whatever it is, so a full
         * block's size brake is counted. The kernel itself is never a candidate,
         * nor, in either scope, a CoinJoin denomination or collateral amount or
         * an output at an address kept out of staking (setstakingexclusion);
         * neither is counted. A kernel of a CoinJoin amount takes no other
         * input, and nothing is counted.
         */
        CombineChoice PlanCombine(CWallet& wallet, const COutPoint& kernel_outpoint, const CPubKey& kernel_key,
                                  CAmount kernel_value, CAmount reward, CAmount target, size_t max_extra,
                                  CAmount allowance, CAmount rest_allowance) const EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet);
        /**
         * `max_coinstake_bytes` is the room left in the block being signed. A
         * coinstake that combines outputs grows by an input each, and the block
         * template reserves only a little for it, so the combining is fitted to
         * this bound rather than to a fixed count.
         */
        StakeAttempt CreateCoinStake(CChainState& chain_state, CBlockIndex* pindexPrev, unsigned int nBits, int64_t nTime, int nBlockHeight, int64_t nFees, CMutableTransaction& txNew, CKey& key, size_t max_coinstake_bytes);
        StakeAttempt SignBlock(CChainState& chain_state, CBlockTemplate* pblocktemplate, int nHeight, int64_t nSearchTime);
};

#endif // BITCOIN_POS_STAKE_H
