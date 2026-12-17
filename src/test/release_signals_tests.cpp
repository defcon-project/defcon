// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <node/release_signals.h>

#include <arith_uint256.h>
#include <chain.h>
#include <chainparams.h>
#include <chainparamsbase.h>
#include <key.h>
#include <key_io.h>
#include <primitives/block.h>
#include <primitives/transaction.h>
#include <script/script.h>
#include <script/standard.h>
#include <test/util/setup_common.h>
#include <tinyformat.h>
#include <uint256.h>
#include <util/message.h>
#include <util/strencodings.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using node::FoundReleaseSignal;
using node::ReleaseSignal;
using node::ReleaseSigners;
using node::ReleaseState;
using node::SignedReleaseSignal;
using Type = ReleaseSignal::Type;

namespace {
constexpr int WINDOW{ReleaseSignal::WINDOW};
constexpr int UNIT{ReleaseSignal::EXPIRY_UNIT};

/** The regtest release key (WIF cU4zhap7nPJAWeMFu4j6jLrfPmqakDAzy8zn8Fhb3oEevdm4e5Lc) from its bytes: read under any selected chain. */
CKey TestKey()
{
    const std::vector<unsigned char> secret{ParseHex("c1947348ec24f6c966d9582dd6b117ede6445104c45c11145fe69aa7ff720400")};
    CKey key;
    key.Set(secret.begin(), secret.end(), /*fCompressedIn=*/true);
    return key;
}

std::vector<unsigned char> Sign(const ReleaseSignal& signal, const CKey& key = TestKey(), const std::string& network = "regtest")
{
    std::vector<unsigned char> signature;
    BOOST_REQUIRE(key.SignCompact(MessageHash(signal.Text(network)), signature));
    return signature;
}

/** The other valid signature that anyone can make of one: s negated. */
std::vector<unsigned char> Twin(std::vector<unsigned char> signature)
{
    const arith_uint256 order{UintToArith256(uint256S("fffffffffffffffffffffffffffffffebaaedce6af48a03bbfd25e8cd0364141"))};
    uint256 s;
    std::reverse_copy(signature.begin() + 33, signature.end(), s.begin());
    s = ArithToUint256(order - UintToArith256(s));
    std::reverse_copy(s.begin(), s.end(), signature.begin() + 33);
    signature[0] = 27 + ((signature[0] - 27) ^ 1);
    return signature;
}

std::vector<unsigned char> Data(const ReleaseSignal& signal, const std::vector<unsigned char>& signature)
{
    const uint32_t height{signal.mandatory_height};
    std::vector<unsigned char> data{'D', 'R', '1', static_cast<unsigned char>(signal.type), signal.version[0], signal.version[1], signal.version[2],
                                    static_cast<unsigned char>(height >> 24), static_cast<unsigned char>(height >> 16),
                                    static_cast<unsigned char>(height >> 8), static_cast<unsigned char>(height),
                                    static_cast<unsigned char>(signal.sequence >> 8), static_cast<unsigned char>(signal.sequence),
                                    static_cast<unsigned char>(signal.expiry >> 8), static_cast<unsigned char>(signal.expiry)};
    data.insert(data.end(), signature.begin(), signature.end());
    return data;
}

CScript Script(const ReleaseSignal& signal, const std::vector<unsigned char>& signature) { return CScript() << OP_RETURN << Data(signal, signature); }
CScript Script(const ReleaseSignal& signal) { return Script(signal, Sign(signal)); }

ReleaseSignal Recommended(uint16_t sequence, uint16_t expiry, uint8_t patch = 0) { return {Type::RECOMMENDED, {23, 3, patch}, 0, sequence, expiry}; }
ReleaseSignal Mandatory(uint16_t sequence, uint16_t expiry) { return {Type::MANDATORY, {23, 4, 0}, 250000, sequence, expiry}; }
ReleaseSignal Withdrawn(uint16_t sequence, uint16_t expiry, uint8_t patch = 0) { return {Type::WITHDRAWN, {23, 2, patch}, 0, sequence, expiry}; }
ReleaseSignal Cancel(uint16_t sequence) { return {Type::CANCEL, {}, 0, sequence, 0}; }

/** Blocks with outputs, by height, taken as a node takes them: the signals that can count in their block and are signed. */
struct ReleaseSignalsSetup : public BasicTestingSetup {
    //! Index entries that never go through validation: their heights are all that is read of them.
    std::deque<CBlockIndex> index;
    std::map<int, std::vector<FoundReleaseSignal>> found;
    const ReleaseSigners signers;

    ReleaseSignalsSetup() : BasicTestingSetup(CBaseChainParams::REGTEST), signers{Params()} {}

    const CBlockIndex* At(int height)
    {
        while (static_cast<int>(index.size()) <= height) {
            CBlockIndex& block{index.emplace_back()};
            block.nHeight = static_cast<int>(index.size()) - 1;
        }
        return &index[height];
    }

    //! A block with these outputs at this height, in place of the one that was there.
    void Put(int height, const std::vector<CScript>& outputs) { PutTransactions(height, {outputs}); }
    //! The same with a transaction for each list of outputs, in this order.
    void PutTransactions(int height, const std::vector<std::vector<CScript>>& transactions)
    {
        CBlock block;
        for (const auto& outputs : transactions) {
            CMutableTransaction tx;
            for (const CScript& script : outputs) tx.vout.emplace_back(0, script);
            block.vtx.push_back(MakeTransactionRef(tx));
        }
        found.erase(height);
        for (const SignedReleaseSignal& signed_signal : node::FindReleaseSignals(block, height)) {
            if (signers.Signed(signed_signal)) node::AddFound(found[height], {signed_signal.signal, At(height)});
        }
    }

    std::string Status(int height) const
    {
        const ReleaseState state{node::EvaluateReleaseSignals(found, height)};
        const auto one = [](const FoundReleaseSignal& f) { return strprintf(" [%s] in %d", f.signal.Text("regtest"), f.block->nHeight); };
        std::string text{strprintf("height %d", height)};
        if (state.recommended) text += one(*state.recommended);
        if (state.mandatory) text += one(*state.mandatory);
        for (const auto& f : state.withdrawn) text += one(f);
        return text;
    }
    //! The expected text: the tip and the signals with the heights of their blocks.
    static std::string Expect(int height, const std::vector<std::pair<ReleaseSignal, int>>& signals)
    {
        std::string text{strprintf("height %d", height)};
        for (const auto& [signal, at] : signals) text += strprintf(" [%s] in %d", signal.Text("regtest"), at);
        return text;
    }
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(release_signals_tests, ReleaseSignalsSetup)

BOOST_AUTO_TEST_CASE(the_signed_texts_and_a_fixed_signal)
{
    const ReleaseSignal mandatory{Type::MANDATORY, {23, 3, 0}, 250000, 12, 450};
    BOOST_CHECK_EQUAL((ReleaseSignal{Type::RECOMMENDED, {23, 3, 0}, 0, 12, 450}).Text("main"), "DeFCoN release signal 1 main recommended 23.3.0 seq 12 until 259200");
    BOOST_CHECK_EQUAL(mandatory.Text("main"), "DeFCoN release signal 1 main mandatory 23.3.0 height 250000 seq 12 until 259200");
    BOOST_CHECK_EQUAL((ReleaseSignal{Type::WITHDRAWN, {23, 3, 0}, 0, 12, 450}).Text("main"), "DeFCoN release signal 1 main withdrawn 23.3.0 seq 12 until 259200");
    BOOST_CHECK_EQUAL(Cancel(12).Text("main"), "DeFCoN release signal 1 main cancel seq 12");
    BOOST_CHECK_EQUAL((ReleaseSignal{Type::MANDATORY, {255, 0, 255}, 4294967295, 65535, 65535}).Text("devnet"),
                      "DeFCoN release signal 1 devnet mandatory 255.0.255 height 4294967295 seq 65535 until 37748160");

    // The whole script. The signature is the one signmessage gives for the text: the checker of the release manifest
    // (contrib/release-manifest/signed_message.py), which shares no code with this, accepts it for the regtest address.
    const CScript script{Script(mandatory)};
    BOOST_CHECK_EQUAL(HexStr(script),
                      "6a4c50445231" // OP_RETURN, the push of 80 bytes, "DR1"
                      "02170300"         // type, version
                      "0003d090000c01c2" // height, sequence number, expiry
                      "20a40a176328d6eef1736faa6148dc39b5f996195b6df281056b0083f6cf4d76"
                      "be454ba8f44738740a1ad2b87f37c0364e4187e86b1d47e81541fecef2cf52c3e0");
    const auto parsed{node::ParseReleaseSignal(script)};
    BOOST_REQUIRE(parsed);
    BOOST_CHECK(parsed->signal == mandatory);
    BOOST_CHECK(parsed->signature == Sign(mandatory));
    BOOST_CHECK(signers.Signed(*parsed));

    // It counts in a block from which it ends within the window of 20 160 blocks, up to its last height.
    BOOST_CHECK(!node::CanCount(mandatory, 239040));
    BOOST_CHECK(node::CanCount(mandatory, 239041));
    BOOST_CHECK(node::CanCount(mandatory, 259200));
    BOOST_CHECK(!node::CanCount(mandatory, 259201));
    Put(239040, {script});
    BOOST_CHECK_EQUAL(Status(239040), Expect(239040, {}));
    Put(239041, {script});
    BOOST_CHECK_EQUAL(Status(239041), Expect(239041, {{mandatory, 239041}}));
}

BOOST_AUTO_TEST_CASE(only_the_exact_form_counts)
{
    const std::vector<unsigned char> good{Data(Recommended(5, 1), Sign(Recommended(5, 1)))};
    const auto with = [&](size_t position, unsigned char value) {
        std::vector<unsigned char> data{good};
        data.at(position) = value;
        return CScript() << OP_RETURN << data;
    };
    const std::vector<unsigned char> short_by_one(good.begin(), good.end() - 1);
    std::vector<unsigned char> long_by_one{good};
    long_by_one.push_back(OP_TRUE);
    const auto raw = [&](std::vector<unsigned char> front, const std::vector<unsigned char>& data) {
        front.insert(front.end(), data.begin(), data.end());
        return CScript(front.begin(), front.end());
    };
    CKey other_key;
    other_key.MakeNewKey(/*fCompressed=*/true);
    std::vector<CScript> bad{
        raw({OP_RETURN, OP_PUSHDATA1, 79}, short_by_one),
        raw({OP_RETURN, OP_PUSHDATA1, 80}, short_by_one),
        raw({OP_RETURN, OP_PUSHDATA1, 81}, long_by_one),
        raw({OP_RETURN, OP_PUSHDATA1, 80}, long_by_one),
        raw({OP_RETURN, OP_PUSHDATA2, 80, 0}, good),
        raw({OP_TRUE, OP_PUSHDATA1, 80}, good),
        with(0, 'd'), with(1, 'S'), with(2, '2'), with(3, 0), with(3, 5),
        // one byte of the signed fields, and of the signature, changed
        with(3, 3), with(4, 24), with(6, 1), with(12, 6), with(14, 2), with(15, good[15] ^ 1), with(40, good[40] ^ 1), with(79, good[79] ^ 1),
        // signed, but a field that the type does not use is set, or the one it needs is not
        Script(ReleaseSignal{Type::RECOMMENDED, {23, 3, 0}, 1, 5, 1}), Script(ReleaseSignal{Type::WITHDRAWN, {23, 3, 0}, 1, 5, 1}),
        Script(ReleaseSignal{Type::MANDATORY, {23, 3, 0}, 0, 5, 1}),
        Script(ReleaseSignal{Type::CANCEL, {0, 0, 1}, 0, 9, 0}), Script(ReleaseSignal{Type::CANCEL, {}, 1, 9, 0}), Script(ReleaseSignal{Type::CANCEL, {}, 0, 9, 1}),
        // signed by another key, or for another network
        Script(Recommended(5, 1), Sign(Recommended(5, 1), other_key)),
        Script(Recommended(5, 1), Sign(Recommended(5, 1), TestKey(), "main")),
    };
    // Of the right size, with only the push or its length wrong.
    for (const CScript& script : {raw({OP_RETURN, OP_PUSHDATA2, 80}, good), raw({OP_RETURN, OP_PUSHDATA1, 81}, good)}) {
        BOOST_CHECK_EQUAL(script.size(), 83U);
        BOOST_CHECK_MESSAGE(!node::ParseReleaseSignal(script), HexStr(script));
        bad.push_back(script);
    }
    for (const CScript& script : bad) {
        const auto parsed{node::ParseReleaseSignal(script)};
        BOOST_CHECK_MESSAGE(!parsed || !signers.Signed(*parsed), HexStr(script));
    }
    Put(11, bad);
    BOOST_CHECK_EQUAL(Status(11), Expect(11, {}));
    // Beside all of them, the good one is found, wherever it stands.
    bad.insert(bad.begin() + bad.size() / 2, Script(Recommended(5, 1)));
    Put(12, bad);
    BOOST_CHECK_EQUAL(Status(12), Expect(12, {{Recommended(5, 1), 12}}));
}

BOOST_AUTO_TEST_CASE(a_signal_holds_from_its_block_to_its_expiry)
{
    const int until{40 * UNIT};
    Put(until - WINDOW, {Script(Recommended(1, 40))}); // a block too early: it would end after its block left the window
    BOOST_CHECK_EQUAL(Status(until - WINDOW), Expect(until - WINDOW, {}));
    const int first{until - WINDOW + 1};
    Put(first, {Script(Recommended(1, 40))});
    BOOST_CHECK_EQUAL(Status(first - 1), Expect(first - 1, {})); // a block above the tip is not in its chain
    BOOST_CHECK_EQUAL(Status(first), Expect(first, {{Recommended(1, 40), first}}));
    BOOST_CHECK_EQUAL(until - first, WINDOW - 1);
    BOOST_CHECK_EQUAL(Status(until), Expect(until, {{Recommended(1, 40), first}}));
    BOOST_CHECK_EQUAL(Status(until + 1), Expect(until + 1, {}));
    // In a block at its last height, and in one after it.
    Put(until, {Script(Recommended(1, 40))});
    BOOST_CHECK_EQUAL(Status(until), Expect(until, {{Recommended(1, 40), until}}));
    Put(until + 1, {Script(Recommended(1, 40))});
    BOOST_CHECK_EQUAL(Status(until + 1), Expect(until + 1, {}));
}

BOOST_AUTO_TEST_CASE(the_largest_sequence_number_counts_for_each_type)
{
    Put(11, {Script(Recommended(7, 1, 7))});
    Put(12, {Script(Recommended(5, 1, 5)), Script(Mandatory(2, 1))});
    Put(13, {Script(Recommended(6, 1, 6)), Script(Mandatory(1, 1))});
    BOOST_CHECK_EQUAL(Status(13), Expect(13, {{Recommended(7, 1, 7), 11}, {Mandatory(2, 1), 12}}));
    Put(14, {Script(Recommended(7, 1, 8)), Script(Recommended(7, 1, 9))}); // the same number: the last in the chain
    BOOST_CHECK_EQUAL(Status(14), Expect(14, {{Recommended(7, 1, 9), 14}, {Mandatory(2, 1), 12}}));
    // Several versions can be withdrawn at once.
    Put(15, {Script(Withdrawn(3, 1, 1)), Script(Withdrawn(8, 1, 0))});
    Put(16, {Script(Withdrawn(4, 1, 1))});
    Put(17, {Script(Withdrawn(2, 1, 1))});
    BOOST_CHECK_EQUAL(Status(17), Expect(17, {{Recommended(7, 1, 9), 14}, {Mandatory(2, 1), 12}, {Withdrawn(8, 1, 0), 15}, {Withdrawn(4, 1, 1), 16}}));
    // Of the copies of a signal in one block the last valid one is the place of it: A, B, A gives A; A, B and an A with a
    // false signature give B.
    Put(18, {Script(Recommended(9, 1, 1)), Script(Recommended(9, 1, 2)), Script(Recommended(9, 1, 1))});
    BOOST_CHECK_EQUAL(Status(18), Expect(18, {{Recommended(9, 1, 1), 18}, {Mandatory(2, 1), 12}, {Withdrawn(8, 1, 0), 15}, {Withdrawn(4, 1, 1), 16}}));
    Put(19, {Script(Recommended(10, 1, 1)), Script(Recommended(10, 1, 2)), Script(Recommended(10, 1, 1), Sign(Cancel(1)))});
    BOOST_CHECK_EQUAL(Status(19), Expect(19, {{Recommended(10, 1, 2), 19}, {Mandatory(2, 1), 12}, {Withdrawn(8, 1, 0), 15}, {Withdrawn(4, 1, 1), 16}}));
}

BOOST_AUTO_TEST_CASE(a_cancelled_signal_does_not_come_back)
{
    const int until{40 * UNIT};
    const int first{until - WINDOW + 1};
    Put(first, {Script(Mandatory(5, 40)), Script(Withdrawn(6, 40)), Script(Recommended(7, 40))});
    BOOST_CHECK_EQUAL(Status(first), Expect(first, {{Recommended(7, 40), first}, {Mandatory(5, 40), first}, {Withdrawn(6, 40), first}}));
    Put(first + 1, {Script(Cancel(7))}); // not its own number, nor larger ones
    BOOST_CHECK_EQUAL(Status(first + 1), Expect(first + 1, {{Recommended(7, 40), first}}));
    Put(first + 2, {Script(Mandatory(5, 40)), Script(Withdrawn(6, 40))}); // anyone can put the old signals into the chain again
    BOOST_CHECK_EQUAL(Status(first + 2), Expect(first + 2, {{Recommended(7, 40), first}}));
    Put(first + 3, {Script(Mandatory(8, 40))});
    BOOST_CHECK_EQUAL(Status(first + 3), Expect(first + 3, {{Recommended(7, 40), first}, {Mandatory(8, 40), first + 3}}));
    // To the last height at which the cancelled ones could hold, and after the cancellation has left the window.
    Put(until, {Script(Mandatory(5, 40)), Script(Withdrawn(6, 40))});
    BOOST_CHECK_EQUAL(Status(until), Expect(until, {{Recommended(7, 40), first}, {Mandatory(8, 40), first + 3}}));
    const int after{first + 1 + WINDOW};
    Put(after, {Script(Mandatory(5, 40)), Script(Withdrawn(6, 40))});
    BOOST_CHECK_EQUAL(Status(after), Expect(after, {}));
    // A cancellation in the block of the signal (in_one_block_the_order_of_a_cancellation_does_not_matter).
    Put(after + 2, {Script(Recommended(8, 41)), Script(Cancel(9))});
    BOOST_CHECK_EQUAL(Status(after + 2), Expect(after + 2, {}));
    // A cancellation counts while its block is in the window: once the last one has left it, a later signal with a smaller
    // number holds again.
    const int later{after + 1 + WINDOW};
    const ReleaseSignal again{Recommended(8, (later + UNIT) / UNIT)};
    Put(later, {Script(again)});
    BOOST_CHECK_EQUAL(Status(later), Expect(later, {})); // the cancellation in `after + 2` is the lowest block of the window
    BOOST_CHECK_EQUAL(Status(later + 1), Expect(later + 1, {{again, later}}));
}

BOOST_AUTO_TEST_CASE(in_one_block_the_order_of_a_cancellation_does_not_matter)
{
    Put(11, {Script(Cancel(9)), Script(Recommended(8, 1))});
    BOOST_CHECK_EQUAL(Status(11), Expect(11, {}));
    Put(11, {Script(Recommended(8, 1)), Script(Cancel(9))});
    BOOST_CHECK_EQUAL(Status(11), Expect(11, {}));
    Put(11, {Script(Recommended(9, 1)), Script(Cancel(9))});
    BOOST_CHECK_EQUAL(Status(11), Expect(11, {{Recommended(9, 1), 11}}));
}

BOOST_AUTO_TEST_CASE(the_largest_cancelled_number_counts)
{
    // Not the last cancellation in the chain, nor the first.
    Put(11, {Script(Cancel(9))});
    Put(12, {Script(Cancel(7))});
    Put(13, {Script(Recommended(8, 1))});
    BOOST_CHECK_EQUAL(Status(13), Expect(13, {}));
    Put(11, {Script(Cancel(7))});
    Put(12, {Script(Cancel(9))});
    BOOST_CHECK_EQUAL(Status(13), Expect(13, {}));
    Put(14, {Script(Recommended(9, 1))});
    BOOST_CHECK_EQUAL(Status(14), Expect(14, {{Recommended(9, 1), 14}}));
}

BOOST_AUTO_TEST_CASE(of_equal_numbers_the_later_transaction_counts)
{
    PutTransactions(11, {{Script(Recommended(7, 1, 1))}, {Script(Recommended(7, 1, 2))}});
    BOOST_CHECK_EQUAL(Status(11), Expect(11, {{Recommended(7, 1, 2), 11}}));
    PutTransactions(11, {{Script(Recommended(7, 1, 2))}, {Script(Recommended(7, 1, 1))}});
    BOOST_CHECK_EQUAL(Status(11), Expect(11, {{Recommended(7, 1, 1), 11}}));
    // and a copy in a later transaction is the place of the signal
    PutTransactions(11, {{Script(Recommended(7, 1, 1))}, {Script(Recommended(7, 1, 2))}, {Script(Recommended(7, 1, 1))}});
    BOOST_CHECK_EQUAL(Status(11), Expect(11, {{Recommended(7, 1, 1), 11}}));
}

BOOST_AUTO_TEST_CASE(a_rewritten_signature_or_a_second_block_is_the_same_signal)
{
    const ReleaseSignal signal{Recommended(5, 1)};
    const auto twin{Twin(Sign(signal))};
    BOOST_CHECK(twin != Sign(signal));
    BOOST_CHECK(signers.Signed({signal, twin})); // the other signature is valid too
    Put(11, {Script(signal, twin)});
    BOOST_CHECK_EQUAL(Status(11), Expect(11, {{signal, 11}}));
    // and is kept once in a block, so that copies of it take no memory
    std::vector<FoundReleaseSignal> in_block;
    BOOST_CHECK(node::AddFound(in_block, {signal, At(12)}));
    BOOST_CHECK(!node::AddFound(in_block, {signal, At(12)}));
    BOOST_CHECK_EQUAL(in_block.size(), 1U);
    Put(12, {Script(signal), Script(signal, twin), Script(signal)});
    BOOST_CHECK_EQUAL(found.at(12).size(), 1U);
    BOOST_CHECK_EQUAL(Status(12), Expect(12, {{signal, 12}}));
    // It holds while any block with it is in the chain.
    found.erase(12);
    BOOST_CHECK_EQUAL(Status(12), Expect(12, {{signal, 11}}));
    found.erase(11);
    BOOST_CHECK_EQUAL(Status(12), Expect(12, {}));
}

BOOST_AUTO_TEST_CASE(the_release_addresses_are_usable)
{
    for (const std::string& network : {CBaseChainParams::MAIN, CBaseChainParams::TESTNET, CBaseChainParams::REGTEST}) {
        SelectParams(network);
        for (const std::string& address : Params().ReleaseAddresses()) {
            const CTxDestination destination{DecodeDestination(address)};
            BOOST_CHECK_MESSAGE(std::get_if<PKHash>(&destination), network << ": " << address);
        }
    }
    BOOST_CHECK(Params().ReleaseAddresses() == std::vector<std::string>{EncodeDestination(PKHash(TestKey().GetPubKey()))});

    // Without an address no signal counts, signed as it may be.
    const auto main{CreateChainParams(m_args, CBaseChainParams::MAIN)};
    const ReleaseSigners of_main{*main};
    BOOST_CHECK_EQUAL(of_main.Empty(), main->ReleaseAddresses().empty());
    if (of_main.Empty()) BOOST_CHECK(!of_main.Signed({Recommended(5, 1), Sign(Recommended(5, 1), TestKey(), "main")}));
}

BOOST_FIXTURE_TEST_CASE(the_signers_come_from_the_parameters_given, BasicTestingSetup)
{
    // The selected chain is main, whose addresses have other prefixes: the addresses of regtest are still read.
    BOOST_REQUIRE_EQUAL(Params().NetworkIDString(), CBaseChainParams::MAIN);
    const auto regtest{CreateChainParams(m_args, CBaseChainParams::REGTEST)};
    const ReleaseSigners of_regtest{*regtest};
    BOOST_CHECK(!of_regtest.Empty());
    const ReleaseSignal mandatory{Type::MANDATORY, {23, 3, 0}, 250000, 12, 450};
    const auto parsed{node::ParseReleaseSignal(Script(mandatory))};
    BOOST_REQUIRE(parsed);
    BOOST_CHECK(of_regtest.Signed(*parsed));
    BOOST_CHECK(!of_regtest.Signed({mandatory, Sign(mandatory, TestKey(), "main")}));
}

BOOST_AUTO_TEST_SUITE_END()
