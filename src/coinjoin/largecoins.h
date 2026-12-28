// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_COINJOIN_LARGECOINS_H
#define BITCOIN_COINJOIN_LARGECOINS_H

#include <coinjoin/common.h>
#include <coinjoin/options.h>
#include <consensus/amount.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

/**
 * Which coins of 10000.1, 1000.01 and 100.001 a wallet makes to mix, and of which of its money. The five small amounts of
 * v23.0.0 have only a part of the mixing target then, and their maker and their attempts work as with that part as the target.
 */
namespace CoinJoin {

//! The large amounts, the largest first
static constexpr std::array<CAmount, 3> LARGE_AMOUNTS{DenominationToAmount(1 << 7), DenominationToAmount(1 << 6), DenominationToAmount(1 << 5)};
//! How many coins of each of them
using LargeCoins = std::array<int64_t, 3>;

//! The smallest target that they are made for: more than the default, for which the small amounts are enough
static constexpr CAmount LARGE_COINS_TARGET{2000 * COIN};
//! The target that a wallet with that much money chooses itself: 100000, 10000 or the default of 1000, the largest that is a tenth
//! of it at most, and the default for less, too.
constexpr CAmount GetAutomaticTarget(CAmount money)
{
    return money >= 1000000 * COIN ? 100000 * COIN : money >= 100000 * COIN ? 10000 * COIN : DEFAULT_COINJOIN_AMOUNT * COIN;
}
//! What a transaction that makes them leaves at the address of its coins, at least
static constexpr CAmount LARGE_COINS_REST{COIN / 50};

//! The part of a target from LARGE_COINS_TARGET on that no large coins are made for, in a wallet with that much in small ones.
CAmount GetSmallTarget(CAmount target, CAmount small_coins);

//! The part of a target that coins of the large amounts are, by what they hold together: 10000 for one of 10000.1
constexpr CAmount GetLargePart(CAmount sum) { return sum / 100001 * 100000; }
CAmount GetLargePart(const LargeCoins& coins);

//! What the small amounts have of such a target when no large coin is made now: all that the large coins of the wallet leave.
CAmount GetSmallTarget(CAmount target, CAmount small_coins, const LargeCoins& large_coins);

//! What the small amounts have of an automatic target: what the large coins of the wallet leave of it, or the small coins that are there if
//! those are more, the target at most. The target can have been larger when coins were made, so nothing is asked for beyond these. With nothing
//! left of it, this is one duff less than the small coins: -1 without any.
CAmount GetAutomaticSmallTarget(CAmount target, CAmount small_coins, const LargeCoins& large_coins);

//! Whether money is enough for the maker of the small amounts to make that much, with a last coin that goes past it, a collateral and the fee
constexpr bool IsEnoughForSmallCoins(CAmount money, CAmount missing) { return money >= missing + GetStandardDenominations().front() + LARGE_COINS_REST / 2; }
//! The ordinary coin that is made for that: enough also after the wallet has made a collateral of it before, and then an ordinary coin, too
CAmount MoneyForSmallCoins(CAmount missing);

//! How many coins of each large amount a wallet with these ones lacks for the rest of the target, when a transaction can spend `largest`
//! at most.
LargeCoins PlanLargeCoins(CAmount target, CAmount small_target, CAmount largest, const LargeCoins& have);

//! Coins of one address, the largest first, that all stake or all do not
struct CoinSource {
    bool staking{false};
    bool spared{false}; // whether the address has a coin that stakes, so that the maker of the small amounts takes it last
    std::vector<CAmount> coins;
    size_t address{0}; // the same for all sources of one address
};

//! A transaction that makes coins of the large amounts
struct LargeCoinsTx {
    size_t source{0};     // of which money
    size_t inputs{0};     // how many of its coins, from the first one
    LargeCoins made{};
    CAmount for_small{0}; // an ordinary coin that it makes for the small amounts, or 0
    CAmount stake_lost{0};
};

/**
 * The next transaction for a target of a wallet with `small_coins` in small ones, or none if no large coin is missing or no address has
 * enough for one. It takes coins of one address: of ordinary money first, and of staking money so that the least of it is left idle.
 * The change of coins that stake does so, too, if it is `stake_min` or more. Of an address that is spared it also makes an ordinary
 * coin for all that the small amounts will lack, if there is enough and no other address has it.
 */
std::optional<LargeCoinsTx> ChooseLargeCoinsTx(const std::vector<CoinSource>& sources, const LargeCoins& have, CAmount target, CAmount small_coins,
                                               CAmount stake_min, int64_t max_outputs);

/**
 * How many coins of each group go back to ordinary money, where `stay` of all of them stay, and `least` or more of a group go or none of it. That is as many as
 * can be, in whatever order the groups come. `least` is not below `stay`.
 */
std::vector<size_t> ChooseReturned(std::vector<size_t> groups, size_t stay, size_t least);

/**
 * About how much staking money the coins that a target lacks take out of staking, for good or because what is left of a coin is less than
 * `stake_min` or more than `stake_max`: in all the transactions that make the large ones, if the wallet makes those, and in the one that
 * makes the small ones. Rather too much than too little, with what these can go past the target and the fee. With automatic, the target is
 * an automatic one and the large amounts are open: the small ones then have what GetAutomaticSmallTarget says, which can be nothing.
 */
CAmount GetStakeLost(std::vector<CoinSource> sources, LargeCoins have, CAmount target, CAmount small_coins, CAmount stake_min, CAmount stake_max, bool large_coins, bool automatic);

} // namespace CoinJoin

#endif // BITCOIN_COINJOIN_LARGECOINS_H
