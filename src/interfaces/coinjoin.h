// Copyright (c) 2024 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_INTERFACES_COINJOIN_H
#define BITCOIN_INTERFACES_COINJOIN_H

#include <functional>
#include <memory>
#include <string>

class CoinJoinWalletManager;
class CWallet;

namespace interfaces {
namespace CoinJoin {
//! What mixing does while it is on
enum class Activity {
    NONE,           //!< the client has said nothing since the start; it never does where its maintenance does not run, as with -blocksonly
    LOCKED,         //!< the wallet is locked, and nothing new is started
    SEARCHING,      //!< none of the others: it makes coins, or looks for a queue
    WAITING,        //!< a masternode has the wallet in a queue that waits for others
    MIXING,         //!< a masternode has a mix with the wallet's coins under way
    TARGET_REACHED, //!< the last attempt found nothing to mix: the target is reached, or the user has locked what is missing
    NO_FUNDS,       //!< the last attempt found too little to mix
    HELPING,        //!< one of these two, and a mixed coin of the wallet takes part in the mixing of others
    NO_BACKUP,      //!< the last attempt ended for want of a backup: the wallet needed one first, or no wallet gets one now
};
//! Interface for the wallet constrained src/coinjoin part of a dash node (dashd process).
class Client
{
public:
    virtual ~Client() {}
    virtual void resetCachedBlocks() = 0;
    virtual void resetPool() = 0;
    virtual int getCachedBlocks() = 0;
    virtual std::string getSessionDenoms() = 0;
    virtual void setCachedBlocks(int nCachedBlocks) = 0;
    virtual void disableAutobackups() = 0;
    virtual bool isMixing() = 0;
    //! About how much of the wallet's staking money the coins to mix take out of staking, in percent
    virtual int getStakeLostPercent() = 0;
    virtual bool startMixing() = 0;
    virtual void stopMixing() = 0;
};
class Loader
{
public:
    virtual ~Loader() {}
    //! Add new wallet to CoinJoin client manager
    virtual void AddWallet(const std::shared_ptr<CWallet>&) = 0;
    //! Remove wallet from CoinJoin client manager
    virtual void RemoveWallet(const std::string&) = 0;
    virtual void FlushWallet(const std::string&) = 0;
    //! Invoke func while the named client is protected from concurrent removal.
    //! References to the client must not escape the callback.
    virtual bool WithClient(const std::string& name, const std::function<void(Client&)>& func) = 0;
    virtual CoinJoinWalletManager& walletman() = 0;
};
} // namespace CoinJoin

std::unique_ptr<CoinJoin::Loader> MakeCoinJoinLoader(CoinJoinWalletManager& walletman);

} // namespace interfaces

#endif // BITCOIN_INTERFACES_COINJOIN_H
