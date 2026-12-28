// Copyright (c) 2024 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_INTERFACES_COINJOIN_H
#define BITCOIN_INTERFACES_COINJOIN_H

#include <consensus/amount.h>
#include <primitives/transaction.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CoinJoinWalletManager;
class CWallet;
struct bilingual_str;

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
//! A plan to turn coins of 10.0001 that were never mixed, and that the target has no use for, back into ordinary money. The user is shown the figures of
//! these very transactions, and each of them is sent as it is or not at all. Those sent before one that is not stay sent.
struct UnmixedCoins {
    size_t coins{0};
    CAmount amount{0};
    CAmount fee{0};
    std::vector<CTransactionRef> transactions; //!< not signed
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
    //! An empty plan if they are too few to be worth it, or while mixing is on
    virtual UnmixedCoins getUnmixedCoins() = 0;
    //! Carries the plan out, as it is. False, with the reason, if not all of it could be: what was done until then stays done.
    virtual bool returnUnmixedCoins(const UnmixedCoins& plan, bilingual_str& error) = 0;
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
    //! Sets the target, which is one for all wallets, unless one of them mixes: that one would make coins for the new target without a question. No wallet
    //! starts between the look and the change. Returns the name of the one that mixes, if it is not set: `name`, if that one does.
    virtual std::optional<std::string> SetAmountUnlessMixing(const std::string& name, int amount) = 0;
    virtual CoinJoinWalletManager& walletman() = 0;
};
} // namespace CoinJoin

std::unique_ptr<CoinJoin::Loader> MakeCoinJoinLoader(CoinJoinWalletManager& walletman);

} // namespace interfaces

#endif // BITCOIN_INTERFACES_COINJOIN_H
