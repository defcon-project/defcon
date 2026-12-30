// Copyright (c) 2025 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <pos/multiwallet.h>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

int stakable_sz;
RecursiveMutex stakable_mutex;
std::vector<CStakeWallet> stakable_wallets;

// The wallets are asked for before the list's lock is taken, here and below. The thread that loads a wallet has the lock of
// all wallets and waits for the window, and the window asks this list which wallets stake: nobody may have the list and wait
// for the wallets.

/**
 * Makes the list anew of the loaded wallets, under its lock. A wallet that is still the same one keeps its switch, and one that
 * was opened since the last time starts with the switch off, also when it has the name of a wallet that staked.
 */
static void ListLoadedWallets(const std::vector<std::shared_ptr<CWallet>>& loaded_wallets) EXCLUSIVE_LOCKS_REQUIRED(stakable_mutex)
{
    AssertLockHeld(stakable_mutex);
    const std::vector<CStakeWallet> before{std::exchange(stakable_wallets, {})};
    const Consensus::Params& params = Params().GetConsensus();

    for (const auto& p : loaded_wallets)
    {
        CStakeWallet wallet(p, (Consensus::Params&) params);
        if (std::any_of(before.begin(), before.end(), [&](const CStakeWallet& entry) { return entry.CanStake() && entry.IsOf(p); })) {
            wallet.StakingEnabled();
        }
        stakable_wallets.push_back(wallet);
    }
    stakable_sz = stakable_wallets.size();
}

//! The entry of the open wallet of this name, or null, under the list's lock. The entry of a wallet that is closed answers for none.
static CStakeWallet* FindListed(const std::string& name) EXCLUSIVE_LOCKS_REQUIRED(stakable_mutex)
{
    AssertLockHeld(stakable_mutex);
    const auto entry = std::find_if(stakable_wallets.begin(), stakable_wallets.end(), [&](const CStakeWallet& one) { return one.GetName() == name && !one.IsGone(); });
    return entry == stakable_wallets.end() ? nullptr : &*entry;
}

void MultiwalletInitialize()
{
    const std::vector<std::shared_ptr<CWallet>> loaded_wallets{GetWallets()};
    LOCK(stakable_mutex);

    // The miner re-enters here when ThreadStakeMiner restarts it after an
    // unexpected failure. Rebuilding the list must not cost any wallet its
    // staking switch: nothing downstream ever turns it back on, and RPC
    // cannot show that it went off -- getstakinginfo reads wallet state, not
    // this list.
    ListLoadedWallets(loaded_wallets);

    LogPrint(BCLog::POS, "%s - found %d stakable wallets\n", __func__, stakable_sz);
}

void MultiwalletMaintenance()
{
    const std::vector<std::shared_ptr<CWallet>> loaded_wallets{GetWallets()};
    LOCK(stakable_mutex);
    ListLoadedWallets(loaded_wallets);
}

bool ToggleWalletStaking(const std::string& name)
{
    // Read and flip under the one lock: a toggle that read the switch outside
    // it could race another caller into the position neither asked for.
    LOCK(stakable_mutex);
    if (const CStakeWallet* listed{FindListed(name)}) return SetWalletStaking(name, !listed->CanStake());
    LogPrintf("%s - wallet '%s' is not in the staking list; its staking switch is unchanged\n", __func__, name);
    return false;
}

bool SetWalletStaking(const std::string& name, bool enable)
{
    LOCK(stakable_mutex);

    if (CStakeWallet* listed{FindListed(name)}) {
        if (listed->CanStake() == enable) return enable;
        if (enable) {
            // Every enable ends up here, so this is where the wallet gets
            // its coinstake descriptors: a descriptor wallet otherwise
            // pays its own coinstake to a script it does not track, and
            // watches its balance leave as it produces blocks. Enabling
            // without them would reintroduce exactly that, so a failure
            // keeps the switch off.
            const std::shared_ptr<CWallet> this_wallet = listed->GetWallet();
            if (this_wallet == nullptr || !EnsureCoinstakeDescriptors(*this_wallet)) {
                LogPrintf("%s - not enabling staking for wallet '%s': coinstake descriptors unavailable\n", __func__, name);
                return false;
            }
            listed->StakingEnabled();
            LogPrint(BCLog::POS, "%s - enabling staking for wallet '%s'\n", __func__, name);
            return true;
        }
        listed->StakingDisabled();
        LogPrint(BCLog::POS, "%s - disabling staking for wallet '%s'\n", __func__, name);
        return false;
    }
    // The list is the minter's: the GUI shows a wallet as soon as it is loaded, the list has it only after the
    // minter's next pass over the wallets. Switching off a wallet that is not there refuses nothing.
    if (enable) {
        LogPrintf("%s - not enabling staking for wallet '%s': it is not in the staking list (a wallet loaded just now is added on the minter's next pass)\n", __func__, name);
    }
    return false;
}

std::optional<StakingWalletCounts> TryCountStakingWallets()
{
    // Let go of without the list's lock: the last reference to a wallet that is being unloaded may be one of these
    std::vector<std::shared_ptr<CWallet>> wallets;
    {
        TRY_LOCK(stakable_mutex, lock);
        if (!lock) return std::nullopt;
        for (const CStakeWallet& entry : stakable_wallets) {
            if (entry.CanStake()) wallets.push_back(entry.GetWallet());
        }
    }
    StakingWalletCounts counts;
    for (const auto& wallet : wallets) {
        if (!wallet) continue;
        ++counts.switched_on;
        if (wallet->m_is_staking == IS_STAKING) ++counts.staking;
    }
    return counts;
}

bool IsWalletStaking(const std::string& name)
{
    LOCK(stakable_mutex);
    const CStakeWallet* listed{FindListed(name)};
    return listed != nullptr && listed->CanStake();
}
