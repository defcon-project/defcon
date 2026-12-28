// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <coinjoin/largecoins.h>

#include <util/check.h>

#include <algorithm>
#include <limits>
#include <map>
#include <numeric>
#include <tuple>
#include <utility>

namespace CoinJoin {
namespace {

constexpr CAmount SMALL_PART{500 * COIN};       // of a target that has large coins
constexpr int64_t COINS_OF_LESSER_AMOUNTS{15};  // of each amount below the largest that is made
constexpr int64_t MAX_COINS{1000};              // of each amount
constexpr size_t MAX_INPUTS{400};               // as the other makers' transactions
constexpr CAmount FEE{COIN / 100};              // kept free for the fee

//! The round amount that a coin stands for: 10000 for 10000.1
constexpr CAmount Round(size_t i) { return GetLargePart(LARGE_AMOUNTS[i]); }
static_assert(Round(0) == 10000 * COIN && Round(1) == 1000 * COIN && Round(2) == 100 * COIN);

CAmount Sum(const LargeCoins& coins)
{
    CAmount sum{0};
    for (size_t i{0}; i < coins.size(); ++i) sum += coins[i] * LARGE_AMOUNTS[i];
    return sum;
}

} // namespace

CAmount GetSmallTarget(CAmount target, CAmount small_coins)
{
    // All small coins that are there are mixed. The old attempt ends when more than its target is mixed, hence one duff less.
    return std::min(target, std::max(SMALL_PART, small_coins - 1));
}

CAmount MoneyForSmallCoins(CAmount missing)
{
    const CAmount money{missing + GetStandardDenominations().front() + GetMaxCollateralAmount() + LARGE_COINS_REST};
    // A coin of 100.001, for example, would be one to mix.
    constexpr CAmount TAKEN{GetMaxCollateralAmount() + FEE};
    for (const CAmount amount : LARGE_AMOUNTS) {
        if (money >= amount && money <= amount + TAKEN) return amount + TAKEN + 1;
    }
    return money;
}

CAmount GetLargePart(const LargeCoins& coins) { return GetLargePart(Sum(coins)); }

CAmount GetSmallTarget(CAmount target, CAmount small_coins, const LargeCoins& large_coins)
{
    return std::max(GetSmallTarget(target, small_coins), target - GetLargePart(large_coins));
}

CAmount GetAutomaticSmallTarget(CAmount target, CAmount small_coins, const LargeCoins& large_coins)
{
    // As above, the old attempt ends when more than its target is mixed, hence one duff less than the small coins.
    const CAmount left{target - GetLargePart(large_coins)};
    return std::min(target, left > 0 ? std::max(left, small_coins - 1) : small_coins - 1);
}

LargeCoins PlanLargeCoins(CAmount target, CAmount small_target, CAmount largest, const LargeCoins& have)
{
    // The largest amount is a tenth of the target at most, and one that the wallet's money makes.
    size_t top{0};
    while (top + 1 < have.size() && (10 * Round(top) > target || LARGE_AMOUNTS[top] + FEE + LARGE_COINS_REST > largest)) ++top;
    LargeCoins missing{};
    CAmount room{std::max<CAmount>(0, target - small_target - GetLargePart(have))};
    const auto add = [&](size_t i, int64_t limit) {
        const int64_t coins{std::clamp<int64_t>(limit - have[i] - missing[i], 0, room / Round(i))};
        missing[i] += coins;
        room -= coins * Round(i);
    };
    for (size_t i{top + 1}; i < have.size(); ++i) add(i, COINS_OF_LESSER_AMOUNTS);
    for (size_t i{top}; i < have.size(); ++i) add(i, MAX_COINS); // what is left
    return missing;
}

std::optional<LargeCoinsTx> ChooseLargeCoinsTx(const std::vector<CoinSource>& sources, const LargeCoins& have, CAmount target, CAmount small_coins,
                                               CAmount stake_min, int64_t max_outputs)
{
    CAmount largest{0};
    for (const CoinSource& source : sources) {
        CAmount sum{0};
        for (size_t i{0}; i < std::min(source.coins.size(), MAX_INPUTS); ++i) sum += source.coins[i];
        largest = std::max(largest, sum);
    }

    const LargeCoins todo{PlanLargeCoins(target, GetSmallTarget(target, small_coins), largest, have)};
    if (GetLargePart(todo) == 0) return std::nullopt;

    // The money for what the small amounts lack then. Their maker takes it at an address without a coin that stakes, if one has enough.
    LargeCoins all{have};
    for (size_t i{0}; i < all.size(); ++i) all[i] += todo[i];
    const CAmount lacking{GetSmallTarget(target, small_coins, all) - small_coins};
    CAmount for_small{lacking > 0 && lacking < SMALL_PART + Round(todo.size() - 1) ? MoneyForSmallCoins(lacking) : 0}; // more is lacking only past MAX_COINS
    for (const CoinSource& source : sources) {
        if (!source.spared && IsEnoughForSmallCoins(std::accumulate(source.coins.begin(), source.coins.end(), CAmount{0}), lacking)) for_small = 0;
    }

    // Ordinary money first. Of staking money, for the largest amount that can be made, what leaves the least of it that is neither made
    // into coins nor stakes any more. Then what makes the most, with the fewest coins.
    using Cost = std::tuple<bool, size_t, CAmount, CAmount, CAmount, size_t>;
    std::optional<LargeCoinsTx> best;
    std::optional<Cost> best_cost;
    for (size_t s{0}; s < sources.size(); ++s) {
        const CoinSource& source{sources[s]};
        // A coin of just what the small amounts lack was made for them by an earlier one of these transactions: it is left to them, also after
        // a collateral was made of it.
        if (!source.spared && lacking > 0 && source.coins.size() == 1 && source.coins.front() <= MoneyForSmallCoins(lacking) &&
            IsEnoughForSmallCoins(source.coins.front(), lacking)) continue;
        const CAmount small{source.spared ? for_small : 0};
        // Of staking money also so that the change stakes: with more coins, or with less made of them
        for (const CAmount keep : {CAmount{0}, stake_min}) {
            if (keep > 0 && !source.staking) break;
            const CAmount need{Sum(todo) + small + FEE + LARGE_COINS_REST + keep};
            LargeCoinsTx tx;
            tx.source = s;
            CAmount total{0};
            while (total < need && tx.inputs < std::min(source.coins.size(), MAX_INPUTS)) total += source.coins[tx.inputs++];
            CAmount left{total - FEE - LARGE_COINS_REST - keep};
            int64_t outputs{max_outputs};
            size_t first_made{todo.size()};
            for (size_t i{0}; i < todo.size(); ++i) {
                tx.made[i] = std::min({todo[i], outputs, std::max<CAmount>(left, 0) / LARGE_AMOUNTS[i]});
                if (tx.made[i] > 0) first_made = std::min(first_made, i);
                left -= tx.made[i] * LARGE_AMOUNTS[i];
                outputs -= tx.made[i];
            }
            if (first_made == todo.size()) continue;
            if (small > 0 && small <= left && outputs > 0) tx.for_small = small;
            // No more coins than these take
            const CAmount used{Sum(tx.made) + tx.for_small + FEE};
            while (tx.inputs > 1 && total - source.coins[tx.inputs - 1] >= used + LARGE_COINS_REST + keep) total -= source.coins[--tx.inputs];
            const CAmount change{total - used}; // less than the last coin and what is kept, so not more than what can stake
            const bool idle{source.staking && change < stake_min};
            if (source.staking) tx.stake_lost = total - (idle ? 0 : change);
            const Cost cost{source.staking, first_made, idle ? change : 0, -GetLargePart(tx.made), -tx.for_small, tx.inputs};
            if (!best_cost || cost < *best_cost) {
                best = tx;
                best_cost = cost;
            }
        }
    }
    return best;
}

std::vector<size_t> ChooseReturned(std::vector<size_t> groups, size_t stay, size_t least)
{
    Assume(least >= stay);
    size_t spare{0}; // what the larger groups can leave, and still be enough
    auto smallest{groups.end()};
    for (auto group{groups.begin()}; group != groups.end(); ++group) {
        if (*group < least) { // these stay in any case
            stay -= std::min(stay, *group);
            *group = 0;
        } else {
            spare += *group - least;
            if (smallest == groups.end() || *group < *smallest) smallest = group;
        }
    }
    if (stay > spare) { // then a whole group has to stay, and that is enough
        if (smallest != groups.end()) *smallest = 0;
        return groups;
    }
    for (size_t& group : groups) {
        const size_t stays{group == 0 ? 0 : std::min(stay, group - least)};
        group -= stays;
        stay -= stays;
    }
    return groups;
}

CAmount GetStakeLost(std::vector<CoinSource> sources, LargeCoins have, CAmount target, CAmount small_coins, CAmount stake_min, CAmount stake_max, bool large_coins, bool automatic)
{
    const auto sum_of = [](const CoinSource& source) { return std::accumulate(source.coins.begin(), source.coins.end(), CAmount{0}); };
    // Whether an address without a coin that stakes has enough for the small coins: their maker, where it spares what stakes, takes that.
    const auto spares_stakes = [&](CAmount missing) {
        return std::any_of(sources.begin(), sources.end(), [&](const CoinSource& source) { return !source.spared && IsEnoughForSmallCoins(sum_of(source), missing); });
    };
    CAmount lost{0};
    if (large_coins) {
        while (const auto tx{ChooseLargeCoinsTx(sources, have, target, small_coins, stake_min, COINJOIN_DENOM_OUTPUTS_THRESHOLD)}) {
            CoinSource& source{sources[tx->source]};
            lost += tx->stake_lost;
            const CAmount change{std::accumulate(source.coins.begin(), source.coins.begin() + tx->inputs, CAmount{0}) - Sum(tx->made) - tx->for_small - FEE};
            for (size_t i{0}; i < have.size(); ++i) have[i] += tx->made[i];
            source.coins.erase(source.coins.begin(), source.coins.begin() + tx->inputs);
            if (source.staking && change < stake_min) {
                sources.push_back({/*staking=*/false, source.spared, {change}, source.address});
            } else {
                source.coins.insert(std::upper_bound(source.coins.begin(), source.coins.end(), change, std::greater<CAmount>()), change);
            }
            if (tx->for_small > 0) sources.push_back({/*staking=*/false, /*spared=*/false, {tx->for_small}, std::numeric_limits<size_t>::max()}); // at an address of its own
        }
    }
    CAmount small_target{large_coins ? GetSmallTarget(target, small_coins, have) : target};
    if (automatic) small_target = GetAutomaticSmallTarget(target, small_coins, have);
    const CAmount missing{small_target - small_coins};
    // As the maker of the small coins, which spares what stakes where large coins are made or count for an automatic target
    const bool spare{large_coins || (automatic && GetLargePart(have) > 0)};
    if (missing <= 0 || (spare && spares_stakes(missing))) return lost;

    // The maker of the small coins spends all coins of the address with the most money.
    std::map<size_t, std::pair<CAmount, CAmount>> addresses; // all of it, and what stakes
    for (const CoinSource& source : sources) {
        auto& [all, staking] = addresses[source.address];
        all += sum_of(source);
        if (source.staking) staking += sum_of(source);
    }
    if (addresses.empty()) return lost;
    const auto [all, staking] = std::max_element(addresses.begin(), addresses.end(), [](const auto& a, const auto& b) { return a.second.first < b.second.first; })->second;
    const CAmount change{all - missing - GetStandardDenominations().front() - LARGE_COINS_REST};
    return lost + std::max<CAmount>(0, staking - (change >= stake_min && change <= stake_max ? change : 0));
}

} // namespace CoinJoin
