#ifndef BITCOIN_POS_MULTIWALLET_H
#define BITCOIN_POS_MULTIWALLET_H

#include <chainparams.h>
#include <consensus/params.h>
#include <pos/stake.h>

#include <optional>

void MultiwalletInitialize();
void MultiwalletMaintenance();
bool ToggleWalletStaking(const std::string& name);
/** Put a wallet's staking switch into the given position, under the registry's
 *  lock, so a caller acting on what it last saw cannot flip the switch the
 *  wrong way. Returns the switch's position afterwards: false when the wallet
 *  is unknown, or when enabling was refused. */
bool SetWalletStaking(const std::string& name, bool enable);
struct StakingWalletCounts {
    int switched_on{0};
    int staking{0}; //!< of those: the staking thread's last word on them was that they stake (CWallet::m_is_staking)
};
/**
 * For the GUI: looks at the list once and does not wait for it. Nothing if the list is in use: the minter holds its lock
 * while it waits for the wallets' one, and a wallet that is being loaded holds that one while it waits for the GUI.
 */
std::optional<StakingWalletCounts> TryCountStakingWallets();
bool IsWalletStaking(const std::string& name);

#endif // BITCOIN_POS_MULTIWALLET_H
