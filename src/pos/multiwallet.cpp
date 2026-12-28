// Copyright (c) 2025 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <pos/multiwallet.h>

#include <memory>
#include <set>
#include <vector>

int stakable_sz;
RecursiveMutex stakable_mutex;
std::vector<CStakeWallet> stakable_wallets;

// The wallets are asked for before the list's lock is taken, here and below. The thread that loads a wallet has the lock of
// all wallets and waits for the window, and the window asks this list which wallets stake: nobody may have the list and wait
// for the wallets.

void MultiwalletInitialize()
{
    const std::vector<std::shared_ptr<CWallet>> loaded_wallets{GetWallets()};
    LOCK(stakable_mutex);

    // The miner re-enters here when ThreadStakeMiner restarts it after an
    // unexpected failure. Rebuilding the list must not cost any wallet its
    // staking switch: nothing downstream ever turns it back on, and RPC
    // cannot show that it went off -- getstakinginfo reads wallet state, not
    // this list.
    std::set<std::string> was_staking;
    for (auto& entry : stakable_wallets) {
        if (entry.CanStake())
            was_staking.insert(entry.GetName());
    }

    stakable_sz = 0;
    stakable_wallets.clear();
    const Consensus::Params& params = Params().GetConsensus();

    for (const auto& p : loaded_wallets)
    {
        CStakeWallet wallet(p, (Consensus::Params&) params);
        if (was_staking.count(wallet.GetName())) {
            wallet.StakingEnabled();
        } else {
            wallet.StakingDisabled();
        }
        stakable_wallets.push_back(wallet);
        stakable_sz++;
    }

    LogPrint(BCLog::POS, "%s - found %d stakable wallets\n", __func__, stakable_sz);
}

void MultiwalletMaintenance()
{
    const std::vector<std::shared_ptr<CWallet>> loaded_wallets{GetWallets()};
    LOCK(stakable_mutex);

    std::vector<CStakeWallet> temp_wallets;
    temp_wallets = stakable_wallets;

    stakable_sz = 0;
    stakable_wallets.clear();
    const Consensus::Params& params = Params().GetConsensus();

    for (const auto& p : loaded_wallets)
    {
        CStakeWallet wallet(p, (Consensus::Params&) params);
        wallet.StakingDisabled();
        //use temporary copy of old wallet list to determine which wallets were staking
        for (size_t i = 0; i < temp_wallets.size(); i++) {
            if (wallet.GetName() == temp_wallets[i].GetName()) {
                if (temp_wallets[i].CanStake()) {
                    wallet.StakingEnabled();
                }
            }
        }
        stakable_wallets.push_back(wallet);
        stakable_sz++;
    }
}

bool ToggleWalletStaking(const std::string& name)
{
    // Read and flip under the one lock: a toggle that read the switch outside
    // it could race another caller into the position neither asked for.
    LOCK(stakable_mutex);
    for (int y = 0; y < stakable_sz; y++) {
        if (name == stakable_wallets[y].GetName()) return SetWalletStaking(name, !stakable_wallets[y].CanStake());
    }
    LogPrintf("%s - wallet '%s' is not in the staking list; its staking switch is unchanged\n", __func__, name);
    return false;
}

bool SetWalletStaking(const std::string& name, bool enable)
{
    LOCK(stakable_mutex);

    for (int y = 0; y < stakable_sz; y++)
    {
        if (name == stakable_wallets[y].GetName()) {
            if (stakable_wallets[y].CanStake() == enable) return enable;
            if (enable) {
                // Every enable ends up here, so this is where the wallet gets
                // its coinstake descriptors: a descriptor wallet otherwise
                // pays its own coinstake to a script it does not track, and
                // watches its balance leave as it produces blocks. Enabling
                // without them would reintroduce exactly that, so a failure
                // keeps the switch off.
                const std::shared_ptr<CWallet> this_wallet = stakable_wallets[y].GetWallet();
                if (this_wallet == nullptr || !EnsureCoinstakeDescriptors(*this_wallet)) {
                    LogPrintf("%s - not enabling staking for wallet '%s': coinstake descriptors unavailable\n", __func__, name);
                    return false;
                }
                stakable_wallets[y].StakingEnabled();
                LogPrint(BCLog::POS, "%s - enabling staking for wallet '%s'\n", __func__, name);
                return true;
            }
            stakable_wallets[y].StakingDisabled();
            LogPrint(BCLog::POS, "%s - disabling staking for wallet '%s'\n", __func__, name);
            return false;
        }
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
        for (CStakeWallet& entry : stakable_wallets) {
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

    for (int y = 0; y < stakable_sz; y++)
    {
        if (name == stakable_wallets[y].GetName()) {
            return stakable_wallets[y].CanStake();
        }
    }

    //uhm?
    return false;
}
