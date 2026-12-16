// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// The fee of a payment when it is taken from the recipients' amounts: who pays it, how often, and what the wallet
// reports of it.

#include <consensus/amount.h>
#include <key.h>
#include <policy/feerate.h>
#include <policy/fees.h>
#include <primitives/transaction.h>
#include <script/standard.h>
#include <test/util/setup_common.h>
#include <tinyformat.h>
#include <util/error.h>
#include <util/fees.h>
#include <util/translation.h>
#include <validation.h>
#include <wallet/coincontrol.h>
#include <wallet/test/forwarding_chain.h>
#include <wallet/wallet.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
/** The node's chain with a fee estimate of the test's own, which may change between two queries of one payment. */
class EstimatingChain final : public ForwardingChain
{
public:
    using ForwardingChain::ForwardingChain;

    static inline const CFeeRate LOW{5000};
    static inline const CFeeRate HIGH{10000};

    //! The estimate is LOW (reason HALF_ESTIMATE) for this many queries, then HIGH (reason FULL_ESTIMATE). With `falling`
    //! it is HIGH first, then LOW.
    int first_queries{std::numeric_limits<int>::max()};
    bool falling{false};

    CFeeRate estimateSmartFee(int, bool, FeeCalculation* calc) override
    {
        // The discard rate is asked for without a FeeCalculation: no estimate, so the wallet's own rate stands.
        if (!calc) return CFeeRate(0);
        const bool first{first_queries > 0};
        if (first) --first_queries;
        const bool low{first != falling};
        calc->reason = low ? FeeReason::HALF_ESTIMATE : FeeReason::FULL_ESTIMATE;
        return low ? LOW : HIGH;
    }
};

struct WalletFeeSetup : public TestChain100Setup {
    EstimatingChain chain{*m_node.chain};
    std::shared_ptr<CWallet> wallet{std::make_shared<CWallet>(&chain, m_node.coinjoin_loader.get(), "fees", CreateMockWalletDatabase())};
    CScript own;
    int coins{0};

    WalletFeeSetup()
    {
        wallet->LoadWallet();
        CKey key;
        key.MakeNewKey(true);
        own = GetScriptForDestination(PKHash(key.GetPubKey()));
        auto* manager = wallet->GetOrCreateLegacyScriptPubKeyMan();
        const CBlockIndex* tip = WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Tip());
        LOCK2(wallet->cs_wallet, manager->cs_KeyStore);
        BOOST_REQUIRE(manager->AddKeyPubKey(key, key.GetPubKey()));
        wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }

    //! A confirmed coin of the wallet's own key.
    COutPoint AddCoin(CAmount value)
    {
        CMutableTransaction tx;
        tx.vin.emplace_back(COutPoint(uint256S(strprintf("%x", ++coins)), 0));
        tx.vout.emplace_back(value, own);
        const auto ref = MakeTransactionRef(tx);
        const CBlockIndex* tip = WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Tip());
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->LoadToWallet(ref->GetHash(), [&](CWalletTx& wtx, bool) {
            wtx.tx = ref;
            wtx.m_confirm = {CWalletTx::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 0};
            return true;
        }));
        wallet->AutoLockMasternodeCollaterals(); // rebuilds the index of spendable outputs, which loading leaves alone
        return {ref->GetHash(), 0};
    }

    static CScript NewRecipient()
    {
        CKey key;
        key.MakeNewKey(true);
        return GetScriptForDestination(PKHash(key.GetPubKey()));
    }

    //! What the transaction pays: its inputs, all the wallet's, less its outputs.
    CAmount FeePaid(const CTransaction& tx) const
    {
        LOCK(wallet->cs_wallet);
        CAmount fee{0};
        for (const auto& txin : tx.vin) fee += wallet->GetWalletTx(txin.prevout.hash)->tx->vout.at(txin.prevout.n).nValue;
        for (const auto& txout : tx.vout) fee -= txout.nValue;
        return fee;
    }

    static CAmount PaidTo(const std::vector<CTxOut>& outputs, const CScript& script)
    {
        CAmount value{0};
        for (const auto& txout : outputs) {
            if (txout.scriptPubKey == script) value += txout.nValue;
        }
        return value;
    }

    struct Payment {
        CTransactionRef tx;
        CAmount fee{0};
        int change_pos{-1};
        FeeCalculation fee_calc;
    };

    Payment Pay(CAmount amount, bool subtract_fee, const CCoinControl& coin_control = {})
    {
        Payment payment;
        bilingual_str error;
        const bool created{wallet->CreateTransaction({CRecipient{NewRecipient(), amount, subtract_fee}}, payment.tx, payment.fee,
                                                     payment.change_pos, error, coin_control, payment.fee_calc)};
        BOOST_REQUIRE_MESSAGE(created, error.original);
        return payment;
    }
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(wallet_fee_tests, WalletFeeSetup)

BOOST_AUTO_TEST_CASE(a_rest_too_small_for_change_is_paid_to_the_fee_once)
{
    const CAmount coin{5 * COIN};
    AddCoin(coin);
    const Payment exact{Pay(coin, /*subtract_fee=*/true)};
    BOOST_REQUIRE_EQUAL(exact.tx->vout.size(), 1U);
    const CAmount needed{exact.fee}; // the fee of one input and one output
    BOOST_CHECK(needed > 0);
    BOOST_CHECK_EQUAL(FeePaid(*exact.tx), needed);
    for (const CAmount rest : {CAmount{1}, CAmount{1000}, CAmount{1800}}) {
        const Payment payment{Pay(coin - rest, /*subtract_fee=*/true)};
        BOOST_REQUIRE_EQUAL(payment.tx->vout.size(), 1U);
        BOOST_CHECK_EQUAL(payment.change_pos, -1);
        // The recipient pays the fee the transaction needs, the rest of the coin goes to the fee beside it.
        BOOST_CHECK_EQUAL(payment.tx->vout[0].nValue, coin - rest - needed);
        BOOST_CHECK_EQUAL(FeePaid(*payment.tx), needed + rest);
        BOOST_CHECK_EQUAL(payment.fee, needed + rest);
    }
}

BOOST_AUTO_TEST_CASE(a_fee_equal_to_the_change_is_still_taken_from_the_recipient)
{
    const CAmount coin{5 * COIN};
    AddCoin(coin);
    CCoinControl coin_control;
    coin_control.m_feerate = CFeeRate(20000);
    const CAmount needed{Pay(COIN, /*subtract_fee=*/true, coin_control).fee}; // the fee of one input, the recipient and the change
    // Change of a duff less than the fee, of exactly the fee, and of a duff more.
    for (const CAmount change : {needed - 1, needed, needed + 1}) {
        const Payment payment{Pay(coin - change, /*subtract_fee=*/true, coin_control)};
        BOOST_REQUIRE_EQUAL(payment.tx->vout.size(), 2U);
        BOOST_REQUIRE(payment.change_pos != -1);
        BOOST_CHECK_EQUAL(payment.tx->vout[payment.change_pos].nValue, change);
        BOOST_CHECK_EQUAL(payment.tx->vout[1 - payment.change_pos].nValue, coin - change - needed);
        BOOST_CHECK_EQUAL(FeePaid(*payment.tx), needed);
        BOOST_CHECK_EQUAL(payment.fee, needed);
    }
}

BOOST_AUTO_TEST_CASE(the_reported_fee_and_reason_are_those_of_the_payment)
{
    // The estimate doubles after the first, the second, ... query of the payment: whichever pass, and whichever of the
    // two attempts, worked out the fee that is paid, the wallet reports that fee and its reason. The second attempt groups
    // the coins of an address. It is dropped when it costs more, unless the wallet may pay that much more for it.
    const CAmount coin{5 * COIN};
    AddCoin(coin);
    constexpr int QUERIES{16}; // more than a payment makes
    for (const CAmount more_for_groups : {CAmount{0}, COIN}) {
        wallet->m_max_aps_fee = more_for_groups;
        for (const auto& [amount, rest] : {std::pair<CAmount, CAmount>{COIN, 0}, {coin, 0}, {coin - 1000, 1000}}) {
            for (const bool subtract_fee : {true, false}) {
                if (!subtract_fee && amount != COIN) continue; // the coin does not hold the amount and the fee
                chain.first_queries = std::numeric_limits<int>::max();
                const CAmount low{Pay(amount, subtract_fee).fee - rest};
                bool paid_low{false}, paid_high{false};
                for (int queries = 0; queries <= QUERIES; ++queries) {
                    chain.first_queries = queries;
                    const Payment payment{Pay(amount, subtract_fee)};
                    const std::string when{strprintf("%d duffs, fee subtracted: %d, %d more for groups, the estimate doubles after query %d", amount, subtract_fee, more_for_groups, queries)};
                    const CAmount paid{FeePaid(*payment.tx)};
                    BOOST_CHECK_MESSAGE(payment.fee == paid, when << ": reports " << payment.fee << ", pays " << paid);
                    const bool at_low{paid - rest == low};
                    BOOST_CHECK_MESSAGE(at_low || paid - rest == 2 * low, when << ": pays " << paid);
                    BOOST_CHECK_MESSAGE(payment.fee_calc.reason == (at_low ? FeeReason::HALF_ESTIMATE : FeeReason::FULL_ESTIMATE),
                                        when << ": the reason is " << StringForFeeReason(payment.fee_calc.reason));
                    (at_low ? paid_low : paid_high) = true;
                }
                BOOST_CHECK(paid_low && paid_high);
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(the_fee_ceiling_is_held_against_the_fee_that_is_paid)
{
    // The estimate changes between two queries of one payment, up or down, across the ceiling: the payment is refused if,
    // and only if, the fee that it would pay is above it.
    const CAmount coin{5 * COIN};
    AddCoin(coin);
    wallet->m_max_aps_fee = -1; // a single attempt, so that the same estimates give the same payment
    const CAmount no_ceiling{wallet->m_default_max_tx_fee};
    for (const auto& [amount, subtract_fee] : {std::pair<CAmount, bool>{COIN, true}, {COIN, false}, {coin, true}}) {
        chain.falling = false;
        chain.first_queries = std::numeric_limits<int>::max();
        wallet->m_default_max_tx_fee = no_ceiling;
        const CAmount ceiling{Pay(amount, subtract_fee).fee * 3 / 2};
        for (const bool falling : {false, true}) {
            chain.falling = falling;
            int made{0}, refused{0};
            for (int queries = 0; queries <= 8; ++queries) {
                wallet->m_default_max_tx_fee = no_ceiling;
                chain.first_queries = queries;
                const CAmount fee{FeePaid(*Pay(amount, subtract_fee).tx)};

                wallet->m_default_max_tx_fee = ceiling;
                chain.first_queries = queries;
                Payment payment;
                bilingual_str error;
                const bool created{wallet->CreateTransaction({CRecipient{NewRecipient(), amount, subtract_fee}}, payment.tx, payment.fee,
                                                             payment.change_pos, error, {}, payment.fee_calc)};
                const std::string when{strprintf("%d duffs, fee subtracted: %d, the estimate %s after query %d", amount, subtract_fee, falling ? "falls" : "rises", queries)};
                BOOST_CHECK_MESSAGE(created == (fee <= ceiling), when << ": a fee of " << fee << " under a ceiling of " << ceiling << " is " << (created ? "paid" : "refused"));
                if (!created) BOOST_CHECK_EQUAL(error.original, TransactionErrorString(TransactionError::MAX_FEE_EXCEEDED).original);
                ++(created ? made : refused);
            }
            BOOST_CHECK(made > 0 && refused > 0);
        }
    }
}

BOOST_AUTO_TEST_CASE(funding_takes_the_fee_from_the_output_it_was_told_to)
{
    const CAmount coin{5 * COIN};
    AddCoin(coin);
    const CScript first{NewRecipient()}, second{NewRecipient()};
    CCoinControl coin_control;
    coin_control.m_feerate = CFeeRate(1000);
    // The outputs' order by amount (BIP69) is the other one; it is the given one; and it changes when the fee is taken:
    // the first output is larger by less than the fee.
    for (const auto& [to_first, to_second] : {std::pair<CAmount, CAmount>{2 * COIN, COIN}, {COIN, 2 * COIN}, {COIN + 100, COIN}}) {
        for (const int payer : {0, 1}) {
            for (const int change_request : {-1, 0, 1, 2}) {
                CMutableTransaction tx;
                tx.vout = {CTxOut(to_first, first), CTxOut(to_second, second)};
                CAmount fee{0};
                int change_pos{change_request};
                bilingual_str error;
                const bool funded{wallet->FundTransaction(tx, fee, change_pos, error, /*lockUnspents=*/false, {payer}, coin_control)};
                BOOST_REQUIRE_MESSAGE(funded, error.original);
                const std::string when{strprintf("%d and %d duffs, output %d pays, change position %d", to_first, to_second, payer, change_request)};
                BOOST_CHECK_MESSAGE(fee > 100 && fee == FeePaid(CTransaction(tx)), when << ": fee " << fee);
                BOOST_CHECK_MESSAGE(PaidTo(tx.vout, first) == to_first - (payer == 0 ? fee : 0), when << ": the first gets " << PaidTo(tx.vout, first));
                BOOST_CHECK_MESSAGE(PaidTo(tx.vout, second) == to_second - (payer == 1 ? fee : 0), when << ": the second gets " << PaidTo(tx.vout, second));
                BOOST_REQUIRE(tx.vout.size() == 3 && change_pos >= 0 && change_pos < 3);
                BOOST_CHECK_MESSAGE(tx.vout[change_pos].nValue == coin - to_first - to_second, when << ": the change is not at the returned position");
                if (change_request == -1) {
                    BOOST_CHECK_MESSAGE(std::is_sorted(tx.vout.begin(), tx.vout.end(), CompareOutputBIP69()), when << ": the outputs are not sorted");
                } else {
                    BOOST_CHECK_EQUAL(change_pos, change_request);
                    tx.vout.erase(tx.vout.begin() + change_pos);
                    BOOST_CHECK_MESSAGE(tx.vout[0].scriptPubKey == first && tx.vout[1].scriptPubKey == second, when << ": the outputs changed places");
                }
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(funding_adds_a_coin_chosen_by_coin_control)
{
    // A coin that the caller chose by coin control only, and one that the transaction spends already: both are among the
    // inputs the fee was worked out for, so both are in the transaction, once.
    const COutPoint given{AddCoin(2 * COIN)}, chosen{AddCoin(3 * COIN)};
    CMutableTransaction tx;
    tx.vin.emplace_back(given);
    tx.vout.emplace_back(COIN, NewRecipient());
    CCoinControl coin_control;
    coin_control.m_feerate = CFeeRate(1000);
    coin_control.Select(chosen);
    CAmount fee{0};
    int change_pos{-1};
    bilingual_str error;
    BOOST_REQUIRE_MESSAGE(wallet->FundTransaction(tx, fee, change_pos, error, /*lockUnspents=*/false, {}, coin_control), error.original);
    std::set<COutPoint> inputs;
    for (const auto& txin : tx.vin) inputs.insert(txin.prevout);
    BOOST_CHECK_EQUAL(tx.vin.size(), 2U);
    BOOST_CHECK(inputs == (std::set<COutPoint>{given, chosen}));
    BOOST_CHECK_EQUAL(FeePaid(CTransaction(tx)), fee);
}

BOOST_AUTO_TEST_SUITE_END()
