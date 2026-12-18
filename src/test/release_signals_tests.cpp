// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <node/release_signals.h>

#include <arith_uint256.h>
#include <chain.h>
#include <chainparams.h>
#include <chainparamsbase.h>
#include <clientversion.h>
#include <consensus/validation.h>
#include <flatfile.h>
#include <fs.h>
#include <key.h>
#include <key_io.h>
#include <node/blockstorage.h>
#include <node/release_warnings.h>
#include <primitives/block.h>
#include <primitives/transaction.h>
#include <script/script.h>
#include <script/standard.h>
#include <span.h>
#include <streams.h>
#include <sync.h>
#include <test/util/logging.h>
#include <test/util/setup_common.h>
#include <tinyformat.h>
#include <uint256.h>
#include <util/check.h>
#include <util/message.h>
#include <util/strencodings.h>
#include <util/string.h>
#include <validation.h>
#include <validationinterface.h>
#include <warnings.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

using node::CReleaseSignals;
using node::FoundReleaseSignal;
using node::ReleaseSignal;
using node::ReleaseSigners;
using node::ReleaseState;
using node::SignedReleaseSignal;
using ReadResult = CReleaseSignals::ReadResult;
using Type = ReleaseSignal::Type;

namespace {
constexpr int WINDOW{ReleaseSignal::WINDOW};
constexpr int MARGIN{CReleaseSignals::MARGIN};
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

std::string Describe(const CReleaseSignals::Status& status)
{
    const auto one = [](const FoundReleaseSignal& f) {
        return strprintf(" [%s] in %d %s", f.signal.Text("regtest"), f.block->nHeight, f.block->GetBlockHash().ToString());
    };
    std::string text{strprintf("height %d%s", status.height, status.complete ? "" : " incomplete")};
    if (status.state.recommended) text += one(*status.state.recommended);
    if (status.state.mandatory) text += one(*status.state.mandatory);
    for (const auto& f : status.state.withdrawn) text += one(f);
    return text;
}

/** A chain of index entries and blocks that never goes through validation, so that it can be longer than the window,
 *  and a follower of it that is told of its blocks as a node tells it. */
struct ReleaseFollowerSetup : public ChainTestingSetup {
    std::deque<CBlockIndex> index;
    std::deque<uint256> hashes;
    //! Read in the notification queue while the test adds to it.
    Mutex contents_mutex;
    std::map<const CBlockIndex*, std::shared_ptr<const CBlock>> contents GUARDED_BY(contents_mutex);
    const std::shared_ptr<const CBlock> empty{std::make_shared<CBlock>()};
    const CBlockIndex* tip{nullptr};

    std::shared_ptr<CReleaseSignals> signals;
    //! Given the status, in the notification queue (the next Register() takes it).
    CReleaseSignals::OnStatus on_status;
    //! Called before a block is read back, in the notification queue: what it sends to the queue comes before the next step.
    std::function<void(const CBlockIndex&)> on_read;
    //! Blocks below this height are not stored.
    int stored_from{0};
    ReadResult not_stored{ReadResult::NOT_STORED};
    //! The block at this height cannot be read.
    int lost{-1};
    int reads{0};

    ReleaseFollowerSetup() : ChainTestingSetup(CBaseChainParams::REGTEST) {}
    ~ReleaseFollowerSetup() { Unregister(); }

    void Unregister()
    {
        if (!signals) return;
        signals->Stop();
        UnregisterSharedValidationInterface(signals);
        SyncWithValidationInterfaceQueue();
        signals.reset();
    }

    //! An empty chain.
    void Reset()
    {
        Unregister();
        on_read = nullptr;
        on_status = nullptr;
        reads = 0;
        lost = -1;
        tip = nullptr;
        WITH_LOCK(contents_mutex, contents.clear());
        index.clear();
        hashes.clear();
    }

    void Register(std::chrono::microseconds slice = std::chrono::milliseconds{20}, size_t max_queued = CReleaseSignals::MAX_QUEUED)
    {
        Unregister();
        signals = std::make_shared<CReleaseSignals>(Params(), [this](const CBlockIndex& block, CBlock& out) {
            ++reads;
            if (on_read) on_read(block);
            if (block.nHeight < stored_from) return not_stored;
            if (block.nHeight == lost) return ReadResult::FAILED;
            out = *Content(&block);
            return ReadResult::OK;
        }, slice, on_status, max_queued);
        RegisterSharedValidationInterface(signals);
    }
    //! Declared after what on_status and on_read use: at the end of its scope the notifications end before that does.
    struct Unregistering {
        ReleaseFollowerSetup& setup;
        ~Unregistering() { setup.Unregister(); }
    };

    std::shared_ptr<const CBlock> Content(const CBlockIndex* block)
    {
        LOCK(contents_mutex);
        const auto it{contents.find(block)};
        return it == contents.end() ? empty : it->second;
    }

    //! A block on the tip that nobody is told of.
    void Mine(const std::vector<CScript>& outputs = {})
    {
        CBlockIndex& block{index.emplace_back()};
        block.pprev = const_cast<CBlockIndex*>(tip);
        block.nHeight = tip ? tip->nHeight + 1 : 0;
        block.phashBlock = &hashes.emplace_back(ArithToUint256(arith_uint256{index.size()}));
        block.BuildSkip();
        if (!outputs.empty()) {
            CMutableTransaction tx;
            for (const CScript& script : outputs) tx.vout.emplace_back(0, script);
            CBlock content;
            content.vtx.push_back(MakeTransactionRef(tx));
            WITH_LOCK(contents_mutex, contents.emplace(&block, std::make_shared<const CBlock>(content)));
        }
        tip = &block;
    }
    void MineTo(int height)
    {
        while (!tip || tip->nHeight < height) Mine();
    }

    void Connect(const std::vector<CScript>& outputs = {})
    {
        Mine(outputs);
        GetMainSignals().BlockConnected(Content(tip), tip);
    }
    void ConnectTo(int height)
    {
        while (tip->nHeight < height) Connect();
    }
    void Disconnect(int count = 1)
    {
        while (count-- > 0) {
            GetMainSignals().BlockDisconnected(Content(tip), tip);
            tip = tip->pprev;
        }
    }

    void Tip(bool initial_download = false) { GetMainSignals().UpdatedBlockTip(tip, tip->pprev, initial_download); }

    //! Until the queue is empty and the follower idle: what a step queues (a test's block or tip, in on_read) comes after
    //! the mark that SyncWithValidationInterfaceQueue() waits for, and it can queue more. Asked in the queue itself: the
    //! scheduler takes a callback off the queue before it runs it, so from outside, an empty queue and an idle follower can
    //! be seen while a callback still runs; in the queue, no other one runs.
    static void Drain(const CReleaseSignals& of)
    {
        for (bool idle{false}; !idle;) {
            std::promise<bool> asked;
            CallFunctionInValidationInterfaceQueue([&] { asked.set_value(!of.Busy() && GetMainSignals().CallbacksPending() == 0); });
            idle = asked.get_future().get();
        }
    }
    std::string Status()
    {
        Drain(*signals);
        return Describe(signals->GetStatus());
    }
    //! In the queue: a read can have queued more work (a block, a reorg), whose reads would use on_read while this
    //! thread changed it.
    void ClearOnRead()
    {
        CallFunctionInValidationInterfaceQueue([&] { on_read = nullptr; });
        Drain(*signals);
    }

    //! What a node that starts at this tip finds.
    std::string FreshStatus()
    {
        const auto fresh{std::make_shared<CReleaseSignals>(Params(), [this](const CBlockIndex& block, CBlock& out) {
            out = *Content(&block);
            return ReadResult::OK;
        })};
        WITH_LOCK(::cs_main, fresh->Start(*tip));
        Drain(*fresh);
        BOOST_CHECK(fresh->GetStatus().complete);
        return Describe(fresh->GetStatus());
    }
    //! What the rules give at this tip for the blocks of the window, without a follower.
    std::string Evaluated()
    {
        const ReleaseSigners signers{Params()};
        std::map<int, std::vector<FoundReleaseSignal>> found;
        for (const CBlockIndex* block{tip}; block && block->nHeight > tip->nHeight - WINDOW; block = block->pprev) {
            for (const SignedReleaseSignal& signed_signal : node::FindReleaseSignals(*Content(block), block->nHeight)) {
                if (signers.Signed(signed_signal)) node::AddFound(found[block->nHeight], {signed_signal.signal, block});
            }
        }
        CReleaseSignals::Status status;
        status.complete = true;
        status.height = tip->nHeight;
        status.state = node::EvaluateReleaseSignals(found, tip->nHeight);
        return Describe(status);
    }
    //! The expected text: the tip and the signals with the heights of their blocks on the active chain.
    std::string Expect(const std::vector<std::pair<ReleaseSignal, int>>& found) const
    {
        std::string text{strprintf("height %d", tip->nHeight)};
        for (const auto& [signal, height] : found) {
            text += strprintf(" [%s] in %d %s", signal.Text("regtest"), height, tip->GetAncestor(height)->GetBlockHash().ToString());
        }
        return text;
    }
    void Check(const std::vector<std::pair<ReleaseSignal, int>>& found)
    {
        const std::string status{Status()};
        BOOST_CHECK_EQUAL(status, Expect(found));
        BOOST_CHECK_EQUAL(status, FreshStatus());
        BOOST_CHECK_EQUAL(status, Evaluated());
    }
};

std::vector<CScript> SignalsOf(int count, uint16_t sequence, uint16_t expiry = 1)
{
    std::vector<CScript> outputs;
    for (int patch = 0; patch < count; ++patch) outputs.push_back(Script(Recommended(sequence, expiry, patch)));
    return outputs;
}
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

BOOST_FIXTURE_TEST_CASE(nothing_is_done_in_the_initial_download_or_without_an_address, ReleaseFollowerSetup)
{
    MineTo(10);
    Register();
    Connect({Script(Recommended(5, 1))});
    Tip(/*initial_download=*/true);
    BOOST_CHECK_EQUAL(Status(), "height -1 incomplete");
    BOOST_CHECK_EQUAL(reads, 0);
    Connect();
    Tip();
    Check({{Recommended(5, 1), 11}});
    BOOST_CHECK_EQUAL(reads, 13);
    Tip(); // later tips do not start it again
    Check({{Recommended(5, 1), 11}});
    BOOST_CHECK_EQUAL(reads, 13);

    const auto params{CreateChainParams(m_args, CBaseChainParams::MAIN)};
    if (params->ReleaseAddresses().empty()) {
        const auto without{std::make_shared<CReleaseSignals>(*params, [](const CBlockIndex&, CBlock&) {
            BOOST_ERROR("a block is read without a release address");
            return ReadResult::FAILED;
        })};
        WITH_LOCK(::cs_main, without->Start(*tip));
        Drain(*without);
        BOOST_CHECK_EQUAL(Describe(without->GetStatus()), "height -1 incomplete");
    }
}

BOOST_FIXTURE_TEST_CASE(copies_of_a_signal_are_logged_once_and_a_disconnect_takes_its_block, ReleaseFollowerSetup)
{
    MineTo(10);
    Register();
    Tip();
    const ReleaseSignal signal{Recommended(5, 1)};
    const auto twin{Twin(Sign(signal))};
    Connect({Script(signal, twin)});
    Check({{signal, 11}});
    {
        int logged{0};
        DebugLogHelper log(signal.Text("regtest"), [&](const std::string* line) {
            logged += line != nullptr;
            return false;
        });
        Connect({Script(signal), Script(signal, twin), Script(signal)});
        BOOST_CHECK_EQUAL(Status(), Expect({{signal, 12}}));
        BOOST_CHECK_EQUAL(logged, 1);
    }
    Check({{signal, 12}});
    // It holds while any block with it is in the chain.
    Disconnect();
    Check({{signal, 11}});
    Connect({Script(signal)});
    Disconnect();
    Connect();
    Check({{signal, 11}});
    Disconnect(2);
    Check({});
    Connect();
    Check({});
}

BOOST_FIXTURE_TEST_CASE(nothing_is_reported_until_the_window_is_read, ReleaseFollowerSetup)
{
    const int height{WINDOW + MARGIN + 1000};
    MineTo(height - WINDOW);
    Mine({Script(Cancel(6))}); // the lowest block of the window
    MineTo(height - 10);
    Mine({Script(Recommended(5, (height + UNIT) / UNIT))});
    MineTo(height);

    Register(/*slice=*/std::chrono::microseconds{0});
    std::vector<std::string> seen;
    on_read = [&](const CBlockIndex& block) {
        if (block.nHeight == height - WINDOW + 1 || block.nHeight == height - WINDOW || block.nHeight == height - WINDOW - MARGIN + 1) {
            seen.push_back(Describe(signals->GetStatus()));
        }
        BOOST_CHECK(block.nHeight > height - WINDOW - MARGIN);
    };
    Tip();
    Check({});
    const std::string incomplete{strprintf("height %d incomplete", height)};
    BOOST_CHECK(seen == (std::vector<std::string>{incomplete, Expect({}), Expect({})}));
    BOOST_CHECK_EQUAL(reads, WINDOW + MARGIN);

    // The cancellation leaves the window with the next block: what it voids has to have ended by then, or to be in a later
    // block than it. This signal is in one, and was never in the chain before: the one case the sender has to avoid.
    Connect();
    Check({{Recommended(5, (height + UNIT) / UNIT), height - 9}});
}

BOOST_FIXTURE_TEST_CASE(the_tip_steps_back_at_the_lower_edge_of_the_window, ReleaseFollowerSetup)
{
    const int height{WINDOW + 2 * MARGIN + 2000};
    const uint16_t expiry{static_cast<uint16_t>(height / UNIT)}; // until `height` at most
    MineTo(height - WINDOW - MARGIN);
    const int edge{tip->nHeight + 1};
    Mine({Script(Cancel(6))}); // the lowest of the blocks that are kept
    MineTo(edge + MARGIN);
    Mine({Script(Mandatory(5, expiry)), Script(Recommended(7, expiry))});
    MineTo(height);
    Register();
    Tip();
    BOOST_CHECK_EQUAL(Status(), FreshStatus());
    const int first_reads{reads};
    BOOST_CHECK_EQUAL(first_reads, WINDOW + MARGIN);

    // A step back of up to MARGIN blocks is answered from what is kept. The mandatory signal has expired at the first tip,
    // holds again some blocks lower, and is cancelled at the last step, where the window reaches the cancellation.
    int answered{0}, mandatory{0};
    for (int step = 1; step <= MARGIN; ++step) {
        Disconnect();
        Tip();
        CallFunctionInValidationInterfaceQueue([&] {
            const CReleaseSignals::Status status{signals->GetStatus()};
            answered += status.complete && status.height == height - step;
            mandatory += status.state.mandatory.has_value();
            BOOST_CHECK_EQUAL(status.state.recommended.has_value(), height - step <= expiry * UNIT);
        });
        SyncWithValidationInterfaceQueue();
    }
    BOOST_CHECK_EQUAL(answered, MARGIN);
    BOOST_CHECK_EQUAL(mandatory, expiry * UNIT - (height - MARGIN));
    BOOST_CHECK_EQUAL(Status(), FreshStatus());
    BOOST_CHECK_EQUAL(reads - first_reads, MARGIN); // for the steps after these
    // Further than that at once: not known until the blocks are read.
    std::vector<bool> complete;
    on_read = [&](const CBlockIndex&) { complete.push_back(signals->GetStatus().complete); };
    {
        std::promise<void> go;
        CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
        Disconnect(MARGIN + 100);
        Tip();
        CallFunctionInValidationInterfaceQueue([&] { complete.push_back(signals->GetStatus().complete); });
        go.set_value();
        BOOST_CHECK_EQUAL(Status(), FreshStatus());
    }
    BOOST_CHECK(!complete.front());
    BOOST_CHECK(complete.back());
    ClearOnRead();
    // And forward again, past the place where it was.
    ConnectTo(height + 100);
    BOOST_CHECK_EQUAL(Status(), FreshStatus());
    // What it left below on the way is read again when the tip steps back as far: the cancellation among it.
    const int forward_reads{reads};
    Disconnect(MARGIN + 100);
    Tip();
    BOOST_CHECK_EQUAL(tip->nHeight, height - MARGIN);
    BOOST_CHECK_EQUAL(Status(), FreshStatus());
    BOOST_CHECK(!signals->GetStatus().state.mandatory);
    BOOST_CHECK_EQUAL(reads - forward_reads, MARGIN + 100);
}

BOOST_FIXTURE_TEST_CASE(a_block_that_left_the_kept_ones_is_read_whole_when_it_comes_back, ReleaseFollowerSetup)
{
    // Block 1 is the lowest of the kept ones. While it is read back, after its first signal is checked and before the
    // second, a block connects and takes it out of them; then the tip steps back until block 1 is in the window again.
    const ReleaseSignal first{Recommended(5, WINDOW / UNIT)}, second{Withdrawn(5, WINDOW / UNIT)};
    Mine();
    Mine({Script(first), Script(second)});
    MineTo(WINDOW + MARGIN);
    Register(/*slice=*/std::chrono::microseconds{0});
    bool connected{false};
    on_read = [&](const CBlockIndex& block) {
        if (block.nHeight != 1 || connected) return;
        connected = true;
        // This runs after the step that checks the first signal is queued, and queues the block before the next one.
        CallFunctionInValidationInterfaceQueue([&] { Connect(); });
    };
    Tip();
    const std::string status{Status()}; // the block connects while it runs: Expect() has to see it afterwards
    BOOST_CHECK(connected);
    BOOST_CHECK_EQUAL(tip->nHeight, WINDOW + MARGIN + 1);
    BOOST_CHECK_EQUAL(status, Expect({}));
    ClearOnRead();
    Disconnect(1 + MARGIN);
    BOOST_CHECK_EQUAL(tip->nHeight, WINDOW);
    Check({{first, 1}, {second, 1}});
}

BOOST_FIXTURE_TEST_CASE(reorgs_while_the_blocks_are_read_back, ReleaseFollowerSetup)
{
    // The chain changes after the block at `at` has been read, before its signals are checked: the reorg ends above the
    // block, at it (it goes, or it stays the tip), or below it.
    for (const int depth : {1, 49, 50, 51, 52, 80}) {
        Reset();
        MineTo(99);
        Mine({Script(Recommended(3, 1, 3)), Script(Withdrawn(3, 1))});
        MineTo(149);
        const int at{tip->nHeight + 1}; // 150
        Mine({Script(Recommended(5, 1, 5)), Script(Mandatory(5, 1)), Script(Recommended(6, 1, 6))});
        MineTo(200);
        Register(/*slice=*/std::chrono::microseconds{0});
        bool done{false};
        on_read = [&](const CBlockIndex& block) {
            if (done || block.nHeight != at) return;
            done = true;
            Disconnect(depth);
            Connect({Script(Recommended(4, 1, 4))});
            Connect();
        };
        Tip();
        const std::string status{Status()};
        BOOST_CHECK(done);
        BOOST_CHECK_EQUAL(tip->nHeight, 202 - depth);
        BOOST_CHECK_EQUAL(status, FreshStatus());
        BOOST_CHECK_EQUAL(status, Evaluated());
        BOOST_CHECK_EQUAL(signals->GetStatus().state.mandatory.has_value(), depth <= 50);
        BOOST_CHECK_EQUAL(signals->GetStatus().state.recommended->signal.sequence, depth <= 50 ? 6 : 4);
    }
}

BOOST_FIXTURE_TEST_CASE(random_reorgs, ReleaseFollowerSetup)
{
    const auto random_outputs = [] {
        std::vector<CScript> outputs;
        while (InsecureRandRange(3) == 0) {
            const uint16_t sequence = InsecureRandRange(12);
            const uint16_t expiry = 1 + InsecureRandRange(2);
            const uint8_t patch = InsecureRandRange(3);
            switch (InsecureRandRange(8)) {
            case 0: outputs.push_back(Script(Cancel(sequence / 2))); break;
            case 1: case 2: outputs.push_back(Script(Mandatory(sequence, expiry))); break;
            case 3: case 4: outputs.push_back(Script(Withdrawn(sequence, expiry, patch))); break;
            case 5: outputs.push_back(Script(Recommended(sequence, expiry), Sign(Cancel(1)))); break;
            default: outputs.push_back(Script(Recommended(sequence, expiry, patch)));
            }
        }
        return outputs;
    };
    const auto reorg = [&](int most) {
        Disconnect(std::min<int>(InsecureRandRange(most), tip->nHeight - 1));
        for (int blocks = InsecureRandRange(most); blocks > 0; --blocks) Connect(random_outputs());
    };
    for (int run = 0; run < 20; ++run) {
        Reset();
        Mine();
        const int start = 520 + InsecureRandRange(80); // around the expiry of some of the signals
        while (tip->nHeight < start) Mine(tip->nHeight > start - 60 ? random_outputs() : std::vector<CScript>{});
        // A limit of a few signals, or none to speak of: blocks wait on the disk, or never.
        Register(/*slice=*/std::chrono::microseconds{InsecureRandBool() ? 0 : 200}, InsecureRandBool() ? 1 + InsecureRandRange(4) : CReleaseSignals::MAX_QUEUED);
        on_read = [&](const CBlockIndex&) {
            if (InsecureRandRange(25) == 0) reorg(40);
        };
        Tip();
        Drain(*signals);
        ClearOnRead();
        for (int round = 0; round < 10; ++round) {
            const std::string status{Status()};
            BOOST_REQUIRE_EQUAL(status, FreshStatus());
            BOOST_REQUIRE_EQUAL(status, Evaluated());
            reorg(round % 2 ? 4 : 100);
        }
        BOOST_REQUIRE_EQUAL(Status(), FreshStatus());
        BOOST_REQUIRE_EQUAL(Status(), Evaluated());
    }
}

BOOST_FIXTURE_TEST_CASE(a_pruned_or_unreadable_block_leaves_the_window_unknown, ReleaseFollowerSetup)
{
    for (const ReadResult result : {ReadResult::NOT_STORED, ReadResult::FAILED}) {
        Reset();
        not_stored = result;
        const int height{WINDOW + MARGIN + 100};
        MineTo(height);
        stored_from = height - WINDOW + 4; // three blocks of the window are missing
        Register();
        Tip();
        BOOST_CHECK_EQUAL(Status(), strprintf("height %d incomplete", height));
        Connect({Script(Recommended(5, (height + 2 * UNIT) / UNIT))});
        Connect();
        BOOST_CHECK_EQUAL(Status(), strprintf("height %d incomplete", height + 2));
        BOOST_CHECK_EQUAL(reads, WINDOW - 2); // it is not tried again
        Connect();
        Check({{Recommended(5, (height + 2 * UNIT) / UNIT), height + 1}});
        Disconnect();
        BOOST_CHECK_EQUAL(Status(), strprintf("height %d incomplete", height + 2));
    }
}

BOOST_FIXTURE_TEST_CASE(a_block_that_could_not_be_read_is_tried_again_when_the_cursor_comes_back, ReleaseFollowerSetup)
{
    // The first read of block 10 fails. The block is disconnected and connected again, the same one, and the tip rises
    // until the cursor waits at it below the kept blocks; then the tip steps back until it is in the window again.
    const ReleaseSignal signal{Recommended(5, WINDOW / UNIT)};
    MineTo(9);
    Mine({Script(signal)});
    const CBlockIndex* const block{tip};
    lost = block->nHeight;
    Register();
    Tip();
    BOOST_CHECK_EQUAL(Status(), "height 10 incomplete");
    lost = -1;
    Disconnect();
    GetMainSignals().BlockConnected(Content(block), block);
    tip = block;
    Check({{signal, 10}});
    ConnectTo(10 + WINDOW + MARGIN); // block 10 is the highest below the kept ones
    Disconnect(tip->nHeight - WINDOW);
    BOOST_CHECK_EQUAL(tip->nHeight, WINDOW);
    Check({{signal, 10}});
}

BOOST_FIXTURE_TEST_CASE(an_error_of_the_file_system_is_a_read_that_failed, ReleaseFollowerSetup)
{
    // ReadBlockFromDisk() opens the file before its own try block: an error of the file system there comes as an
    // exception, in the notification queue. On both ways a block is read it is a read that failed, and the notifications
    // after it are handled.
    const auto throwing = [&](std::set<int>& failing) {
        return [&failing](const CBlockIndex& block) {
            if (failing.erase(block.nHeight)) throw fs::filesystem_error{"release signals test", std::make_error_code(std::errc::io_error)};
        };
    };
    // Back from the tip: it stops at the block.
    MineTo(10);
    Register();
    std::set<int> failing{5};
    on_read = throwing(failing);
    Tip();
    BOOST_CHECK_EQUAL(Status(), "height 10 incomplete");
    BOOST_CHECK(failing.empty());
    Connect({Script(Recommended(5, 1))});
    BOOST_CHECK_EQUAL(Status(), "height 11 incomplete");
    // In its turn after it connected: a hole, which goes with its block.
    Reset();
    MineTo(10);
    Register(std::chrono::milliseconds{20}, /*max_queued=*/1);
    Tip();
    Drain(*signals);
    failing = {12};
    on_read = throwing(failing);
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(Recommended(5, 1))}); // kept
    Connect({Script(Mandatory(5, 1))});   // read back
    go.set_value();
    BOOST_CHECK_EQUAL(Status(), "height 12 incomplete");
    BOOST_CHECK(failing.empty());
    Disconnect();
    Check({{Recommended(5, 1), 11}});
}

BOOST_FIXTURE_TEST_CASE(a_notification_out_of_order_starts_it_again, ReleaseFollowerSetup)
{
    MineTo(50);
    Register();
    Tip();
    Connect({Script(Recommended(5, 1))});
    Check({{Recommended(5, 1), 51}});
    Mine({Script(Recommended(6, 1))}); // connected without a notification
    Connect();
    Check({{Recommended(6, 1), 52}});
    tip = tip->pprev; // disconnected without a notification
    Disconnect();
    Check({{Recommended(5, 1), 51}});

    // A block that could not be read in its turn is read again with the rest.
    Reset();
    MineTo(10);
    Register(std::chrono::milliseconds{20}, /*max_queued=*/1);
    Tip();
    Drain(*signals);
    lost = 12;
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(Recommended(5, 1))}); // kept
    Connect({Script(Recommended(6, 1))}); // read back in its turn, which fails
    go.set_value();
    BOOST_CHECK_EQUAL(Status(), "height 12 incomplete");
    lost = -1;
    Mine(); // connected without a notification
    Connect();
    Check({{Recommended(6, 1), 12}});
}

BOOST_FIXTURE_TEST_CASE(a_tip_other_than_the_one_followed_starts_it_again, ReleaseFollowerSetup)
{
    // The signal holds in its own block alone: the next block would come too late to find it.
    MineTo(UNIT - 1);
    Register();
    Tip();
    Check({});
    Mine({Script(Mandatory(5, 1))}); // connected without a notification
    BOOST_REQUIRE_EQUAL(tip->nHeight, UNIT);
    Tip();
    Check({{Mandatory(5, 1), UNIT}});
}

BOOST_FIXTURE_TEST_CASE(a_new_block_is_known_once_its_signals_are_checked, ReleaseFollowerSetup)
{
    MineTo(10);
    Register();
    Tip();
    Connect({Script(Mandatory(5, 1))});
    Check({{Mandatory(5, 1), 11}});
    // Between the notification of the next block and the check of the cancellation in it, nothing is known.
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(Cancel(6))});
    std::string between;
    CallFunctionInValidationInterfaceQueue([&] { between = Describe(signals->GetStatus()); });
    go.set_value();
    Check({});
    BOOST_CHECK_EQUAL(between, "height 12 incomplete");
}

BOOST_FIXTURE_TEST_CASE(a_long_queue_is_read_back_from_the_disk, ReleaseFollowerSetup)
{
    // At most two signals wait in memory; the blocks connected beyond that are read back when their turn comes.
    for (const bool readable : {true, false}) {
        Reset();
        MineTo(10);
        Register(std::chrono::milliseconds{20}, /*max_queued=*/2);
        Tip();
        Drain(*signals);
        const int before{reads};
        if (!readable) lost = 14;
        std::promise<void> go;
        CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
        Connect({Script(Recommended(5, 1)), Script(Withdrawn(5, 1))}); // kept
        Connect({Script(Mandatory(5, 1))});                              // read back
        Connect();                                                        // nothing in it
        Connect({Script(Cancel(6)), Script(Recommended(6, 1))});          // read back
        go.set_value();
        if (readable) {
            Check({{Recommended(6, 1), 14}});
            BOOST_CHECK_EQUAL(reads - before, 2);
        } else {
            // Its cancellation is unknown, so nothing is known; what was read of the others is kept, and the window is
            // whole again when the block goes.
            BOOST_CHECK_EQUAL(Status(), "height 14 incomplete");
            BOOST_CHECK_EQUAL(reads - before, 2);
            Disconnect();
            Check({{Recommended(5, 1), 11}, {Mandatory(5, 1), 12}, {Withdrawn(5, 1), 11}});
            BOOST_CHECK_EQUAL(reads - before, 2);
        }
    }
}

BOOST_FIXTURE_TEST_CASE(a_connected_block_that_cannot_be_read_is_unknown_until_the_window_passes_it, ReleaseFollowerSetup)
{
    // Block 576 holds a cancellation of the signal in block 577, which holds until the window has passed block 576.
    MineTo(574);
    Register(std::chrono::milliseconds{20}, /*max_queued=*/1);
    Tip();
    Drain(*signals);
    lost = 576;
    const ReleaseSignal signal{Recommended(7, 36)};
    BOOST_REQUIRE_EQUAL(signal.Until(), 576 + WINDOW);
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(Recommended(5, 1))}); // 575: kept
    Connect({Script(Cancel(8))});         // 576: read back in its turn, which fails
    Connect({Script(signal)});            // 577: read back after it
    go.set_value();
    BOOST_CHECK_EQUAL(Status(), "height 577 incomplete");
    ConnectTo(576 + WINDOW - 1);
    BOOST_CHECK_EQUAL(Status(), strprintf("height %d incomplete", 576 + WINDOW - 1));
    BOOST_CHECK_EQUAL(FreshStatus(), Expect({})); // where the cancellation is read, it holds
    Connect();
    Check({{signal, 577}});
}

BOOST_FIXTURE_TEST_CASE(a_waiting_block_in_the_margin_that_cannot_be_read_hides_nothing, ReleaseFollowerSetup)
{
    // The queue falls behind while block 577 waits in it, until the block is the lowest of the kept ones, below the
    // window; then it cannot be read. Nothing in it can count at the tip. The lowest blocks of the window are pruned
    // meanwhile, so they could not be read again: what was read of them is kept.
    MineTo(575);
    Register(std::chrono::milliseconds{20}, /*max_queued=*/1);
    Tip();
    Drain(*signals);
    const int before{reads};
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(Recommended(5, 1))}); // 576: kept
    Connect({Script(Recommended(6, 2))}); // 577: to be read back
    const int height{577 + WINDOW + MARGIN - 1};
    ConnectTo(height - 1);
    const ReleaseSignal last{Mandatory(5, static_cast<uint16_t>(height / UNIT))};
    BOOST_REQUIRE_EQUAL(last.Until(), height); // it holds at this tip only
    Connect({Script(last)});
    stored_from = height - WINDOW + 2;
    go.set_value();
    Check({{last, height}});
    BOOST_CHECK_EQUAL(reads - before, 2); // block 577, which fails, and the last block in its turn: nothing again
}

BOOST_FIXTURE_TEST_CASE(a_hole_below_the_kept_ones_is_read_again_when_the_tip_steps_back, ReleaseFollowerSetup)
{
    // Block 12 cannot be read in its turn. The tip rises until it is the highest below the kept blocks, and steps back
    // until it is in the window again: then it is read back from the tip, as any block below the kept ones.
    const ReleaseSignal first{Recommended(5, WINDOW / UNIT)}, second{Recommended(6, WINDOW / UNIT)};
    MineTo(10);
    Register(std::chrono::milliseconds{20}, /*max_queued=*/1);
    Tip();
    Drain(*signals);
    lost = 12;
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(first)});  // kept
    Connect({Script(second)}); // read back in its turn, which fails
    go.set_value();
    BOOST_CHECK_EQUAL(Status(), "height 12 incomplete");
    lost = -1;
    ConnectTo(12 + WINDOW + MARGIN);
    Disconnect(tip->nHeight - WINDOW);
    BOOST_CHECK_EQUAL(tip->nHeight, WINDOW);
    Check({{second, 12}});
}

BOOST_FIXTURE_TEST_CASE(the_signals_held_stay_within_the_limit_with_blocks_of_mixed_size, ReleaseFollowerSetup)
{
    // At most four signals wait in memory. The signals of a block are counted before they are taken from it: those that
    // cannot count in it are not counted, and those of a block that does not fit are not taken. Such a block is read
    // back in its turn, and so are the ones after it, even those that would fit: a block read back is checked alone.
    MineTo(10);
    Register(std::chrono::milliseconds{20}, /*max_queued=*/4);
    Tip();
    Drain(*signals);
    const int before{reads};
    std::vector<CScript> first{SignalsOf(1, 5)};
    for (const CScript& expired : SignalsOf(4, 9, /*expiry=*/0)) first.push_back(expired);
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect(first);           // kept: one signal that counts
    Connect(SignalsOf(4, 6)); // does not fit beside the first: read back
    Connect(SignalsOf(3, 7)); // would fit beside the first, but comes after a block that is read back: read back
    Connect(SignalsOf(2, 8)); // likewise
    go.set_value();
    Check({{Recommended(8, 1, 1), 14}});
    BOOST_CHECK_EQUAL(reads - before, 3);
    BOOST_CHECK_EQUAL(signals->MostHeld(), 4U);
    // A block with more than the limit by itself is read back, and held alone.
    Connect(SignalsOf(5, 9));
    Check({{Recommended(9, 1, 4), 15}});
    BOOST_CHECK_EQUAL(reads - before, 4);
    BOOST_CHECK_EQUAL(signals->MostHeld(), 5U);
}

BOOST_FIXTURE_TEST_CASE(the_block_read_back_from_the_tip_is_held_besides_the_queue, ReleaseFollowerSetup)
{
    // The three signals of block 10 are taken from it as it is read back from the tip; before the first is checked, block
    // 12 connects with two, as many as the limit. Both are held: the limit is that of the queue.
    MineTo(9);
    Mine({Script(Withdrawn(3, 1, 0)), Script(Withdrawn(3, 1, 1)), Script(Withdrawn(3, 1, 2))});
    Mine();
    Register(/*slice=*/std::chrono::microseconds{0}, /*max_queued=*/2);
    bool connected{false};
    on_read = [&](const CBlockIndex& block) {
        if (block.nHeight != 11 || connected) return;
        connected = true;
        // This runs after the step that reads block 11, and queues the block after the step that reads block 10.
        CallFunctionInValidationInterfaceQueue([&] { Connect({Script(Recommended(4, 1)), Script(Mandatory(4, 1))}); });
    };
    Tip();
    const std::string status{Status()};
    BOOST_CHECK(connected);
    ClearOnRead();
    Check({{Recommended(4, 1), 12}, {Mandatory(4, 1), 12}, {Withdrawn(3, 1, 0), 10}, {Withdrawn(3, 1, 1), 10}, {Withdrawn(3, 1, 2), 10}});
    BOOST_CHECK_EQUAL(status, Status());
    BOOST_CHECK_EQUAL(signals->MostHeld(), 2U + 3U);
}

BOOST_FIXTURE_TEST_CASE(a_waiting_block_below_the_kept_ones_is_let_go, ReleaseFollowerSetup)
{
    // The queue falls behind by more than the kept blocks: the blocks that wait in it are let go once they are below them,
    // and not read back. The lower blocks of the window are pruned meanwhile, so nothing below them can be read again.
    MineTo(10);
    Register(std::chrono::milliseconds{20}, /*max_queued=*/1);
    Tip();
    Drain(*signals);
    const int before{reads};
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(Recommended(5, 1))}); // kept
    Connect({Script(Recommended(6, 1))}); // to be read back
    ConnectTo(12 + WINDOW + MARGIN);       // both are below the kept blocks now
    const int height{tip->nHeight + 1};
    const ReleaseSignal last{Mandatory(5, static_cast<uint16_t>(height / UNIT + 1))};
    Connect({Script(last)});
    stored_from = height - WINDOW + 10;
    go.set_value();
    Check({{last, height}});
    BOOST_CHECK_EQUAL(reads, before);
}

BOOST_FIXTURE_TEST_CASE(a_stop_in_a_step_ends_the_work, ReleaseFollowerSetup)
{
    MineTo(10);
    Register(/*slice=*/std::chrono::microseconds{0});
    std::optional<bool> busy;
    on_read = [&](const CBlockIndex&) {
        signals->Stop();
        // Queued in the step: this runs after the work function has returned, before any call of it it queued.
        CallFunctionInValidationInterfaceQueue([&] { busy = signals->Busy(); });
    };
    Tip();
    Drain(*signals);
    SyncWithValidationInterfaceQueue();
    BOOST_REQUIRE(busy.has_value());
    BOOST_CHECK(!*busy);
    BOOST_CHECK_EQUAL(reads, 1);
}

BOOST_FIXTURE_TEST_CASE(a_block_full_of_false_signals_does_not_hold_up_the_queue, ReleaseFollowerSetup)
{
    MineTo(10);
    Register();
    Tip();
    Drain(*signals);
    // As many as fit in a block. The signature fits none of the texts, and a key is recovered from it for each all the same.
    const auto signature{Sign(Cancel(1))};
    std::vector<CScript> outputs;
    for (int i = 0; i < 20000; ++i) outputs.push_back(Script(Recommended(i, 1), signature));
    outputs.push_back(Script(Recommended(1, 1)));

    using Clock = std::chrono::steady_clock;
    const auto milliseconds = [](Clock::duration time) { return std::chrono::duration_cast<std::chrono::milliseconds>(time).count(); };
    const auto start{Clock::now()};
    Connect(outputs);
    int waits{0};
    Clock::duration longest{0};
    do {
        const auto before{Clock::now()};
        SyncWithValidationInterfaceQueue(); // another subscriber's turn
        longest = std::max(longest, Clock::now() - before);
        ++waits;
    } while (signals->Busy());
    // A call of the work function is a slice and the one step (a signature) in which its time ran out.
    const auto work{signals->LongestWork()};
    BOOST_TEST_MESSAGE(strprintf("%d outputs in %d ms, %d turns for the others, the longest wait %d ms, the longest work %d us", outputs.size(),
                                 milliseconds(Clock::now() - start), waits, milliseconds(longest), work.count()));
    BOOST_CHECK(waits > 5);
    BOOST_CHECK(work >= std::chrono::milliseconds{20});
    BOOST_CHECK(work < std::chrono::milliseconds{500});
    BOOST_CHECK_EQUAL(Status(), Expect({{Recommended(1, 1), 11}}));

    // Stopped in the middle, it leaves the rest. A signal on each side of the false ones: the first one checked stops
    // the work from the queue, whenever this thread runs again, and the other one is not checked.
    Disconnect();
    const ReleaseSignal first{Recommended(2, 1)};
    const ReleaseSignal last{Recommended(3, 1)};
    std::vector<CScript> both{Script(first)};
    both.insert(both.end(), outputs.begin(), outputs.end() - 1);
    both.push_back(Script(last));
    int logged{0};
    const auto stop_at_the_first = [&](const std::string* line) {
        if (line && logged++ == 0) signals->Stop();
        return false;
    };
    {
        DebugLogHelper log_first(first.Text("regtest"), stop_at_the_first);
        DebugLogHelper log_last(last.Text("regtest"), stop_at_the_first);
        Connect(both);
        Drain(*signals);
    }
    BOOST_CHECK_EQUAL(logged, 1);
    BOOST_CHECK(!signals->GetStatus().complete);
}

BOOST_FIXTURE_TEST_CASE(a_status_is_given_at_each_new_tip_and_once_more_when_it_is_complete, ReleaseFollowerSetup)
{
    MineTo(20);
    Mine({Script(Recommended(5, 1))});
    MineTo(30);
    std::vector<std::string> given;
    std::vector<const CBlockIndex*> tips;
    on_status = [&](const CReleaseSignals::Status& status) {
        given.push_back(Describe(status));
        tips.push_back(status.tip);
        return true;
    };
    const Unregistering unregistering{*this};
    Register(/*slice=*/std::chrono::microseconds{0});
    std::vector<std::string> expected;
    const auto check = [&](const std::vector<std::string>& more) {
        Drain(*signals);
        expected.insert(expected.end(), more.begin(), more.end());
        BOOST_CHECK(given == expected);
        if (!more.empty()) {
            BOOST_REQUIRE(!tips.empty());
            BOOST_CHECK(tips.back() == tip);
        }
    };
    const auto incomplete = [&] { return strprintf("height %d incomplete", tip->nHeight); };

    Tip(/*initial_download=*/true);
    check({});
    // At once, and again when the blocks have been read.
    Tip();
    check({incomplete(), Expect({{Recommended(5, 1), 21}})});
    // A block without a signal is known at once.
    Connect();
    Tip();
    check({Expect({{Recommended(5, 1), 21}})});
    // A block with signals, its tip told before they are checked: nothing is known until they are.
    std::promise<void> go;
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(Mandatory(6, 1)), Script(Recommended(7, 1)), Script(Recommended(8, 1), Sign(Cancel(1)))});
    Tip();
    go.set_value();
    check({incomplete(), Expect({{Recommended(7, 1), 32}, {Mandatory(6, 1), 32}})});
    // The same, checked before the tip is told: once.
    Connect({Script(Recommended(9, 1))});
    Drain(*signals);
    Tip();
    check({Expect({{Recommended(9, 1), 33}, {Mandatory(6, 1), 32}})});
    // On the way to another tip of the same height the signals come and go: nothing is given until the chain is there.
    Disconnect(4);
    check({});
    Connect({Script(Withdrawn(6, 1)), Script(Mandatory(6, 1))});
    check({});
    ConnectTo(33);
    check({});
    Tip();
    check({Expect({{Recommended(5, 1), 21}, {Mandatory(6, 1), 30}, {Withdrawn(6, 1), 30}})});
    // Stopped, it gives nothing.
    signals->Stop();
    Connect();
    Tip();
    check({});
}

BOOST_FIXTURE_TEST_CASE(a_status_complete_while_the_margin_is_read_is_given_at_once, ReleaseFollowerSetup)
{
    // A mandatory release that holds up to this tip and no further, so that no later tip has it.
    const int height{36 * UNIT};
    BOOST_REQUIRE_EQUAL(height, WINDOW + MARGIN);
    MineTo(height - 1);
    Mine({Script(Mandatory(5, 36))});
    const std::string at_tip{Expect({{Mandatory(5, 36), height}})};
    std::vector<std::string> given;
    on_status = [&](const CReleaseSignals::Status& status) {
        given.push_back(Describe(status));
        return true;
    };
    // The window is read once the cursor is below it. The status is given before the first block of the margin is read,
    // in the same slice; the next block comes while the margin is read.
    std::vector<std::string> before_the_margin;
    on_read = [&](const CBlockIndex& block) {
        if (block.nHeight != height - WINDOW) return;
        before_the_margin = given;
        CallFunctionInValidationInterfaceQueue([&] { Connect(); });
    };
    const Unregistering unregistering{*this};
    Register(/*slice=*/std::chrono::minutes{1});
    Tip();
    Drain(*signals);
    BOOST_REQUIRE_EQUAL(tip->nHeight, height + 1);
    const auto list = [](const std::vector<std::string>& items) { return Join(items, " | "); };
    const std::string incomplete{strprintf("height %d incomplete", height)};
    BOOST_CHECK_EQUAL(list(before_the_margin), list({incomplete, at_tip}));
    BOOST_CHECK_EQUAL(list(given), list({incomplete, at_tip}));
    Tip();
    Drain(*signals);
    BOOST_CHECK_EQUAL(list(given), list({incomplete, at_tip, Expect({})}));
}

BOOST_FIXTURE_TEST_CASE(a_step_back_is_given_before_the_margin_is_read, ReleaseFollowerSetup)
{
    // The tip has a whole window and the blocks kept below it, but for the lowest of them, which a step back reaches. A
    // mandatory release holds at the tip below this one and no further.
    const int height{36 * UNIT + 1};
    BOOST_REQUIRE_EQUAL(height, WINDOW + MARGIN + 1);
    MineTo(height - 2);
    Mine({Script(Mandatory(5, 36))});
    MineTo(height);
    std::vector<std::string> given;
    on_status = [&](const CReleaseSignals::Status& status) {
        given.push_back(Describe(status));
        return true;
    };
    std::vector<size_t> given_before_a_read;
    on_read = [&](const CBlockIndex&) { given_before_a_read.push_back(given.size()); };
    const Unregistering unregistering{*this};
    Register();
    Tip();
    Drain(*signals);
    BOOST_CHECK_EQUAL(reads, WINDOW + MARGIN);
    given.clear();
    given_before_a_read.clear();
    // The step back, its tip not told yet: its window is whole, and the block below the kept ones waits.
    Disconnect();
    Drain(*signals);
    BOOST_CHECK_EQUAL(reads, WINDOW + MARGIN);
    BOOST_CHECK(given.empty());
    // Told, its status is given first, and then the block is read.
    Tip();
    Drain(*signals);
    BOOST_CHECK_EQUAL(Join(given, " | "), Expect({{Mandatory(5, 36), height - 1}}));
    BOOST_CHECK_EQUAL(reads, WINDOW + MARGIN + 1);
    BOOST_CHECK(given_before_a_read == std::vector<size_t>{1});
}

BOOST_FIXTURE_TEST_CASE(a_tip_connected_again_without_being_told_gives_its_status, ReleaseFollowerSetup)
{
    // The tip steps back, and the same block is connected again, as when a competing branch turns out invalid: the chain
    // is back at the tip it was told of, and validation tells a new tip only. Once at a tip whose window reaches the first
    // block, and once at a tip whose window is whole, with the blocks kept below it read next. One read in a slice: the step
    // back comes after the read of the second lowest block of the window. At the first tip the block comes again once the
    // follower is idle (connected in a read, work queued before it would give the status anyway); at the second, after
    // the read of the lowest block, before those kept below.
    for (const int height : {UNIT, WINDOW + MARGIN}) {
        Reset();
        const uint16_t expiry{static_cast<uint16_t>(height / UNIT)}; // up to this tip and no further
        MineTo(height - 2);
        Mine({Script(Mandatory(5, expiry))});
        Mine();
        const CBlockIndex* const told{tip};
        const std::string at_tip{Expect({{Mandatory(5, expiry), height - 1}})};
        const int lowest{std::max(0, height - WINDOW + 1)};
        std::vector<std::string> given;
        on_status = [&](const CReleaseSignals::Status& status) {
            given.push_back(Describe(status));
            return true;
        };
        const bool when_idle{lowest == 0};
        const auto connect_again{[&] {
            GetMainSignals().BlockConnected(Content(told), told);
            tip = told;
        }};
        std::vector<size_t> given_before_a_kept_read;
        on_read = [&](const CBlockIndex& block) {
            if (block.nHeight == lowest + 1) Disconnect();
            if (block.nHeight == lowest && !when_idle) connect_again();
            if (block.nHeight < lowest) given_before_a_kept_read.push_back(given.size());
        };
        const Unregistering unregistering{*this};
        Register(/*slice=*/std::chrono::microseconds{0});
        Tip();
        Drain(*signals);
        if (when_idle) {
            // Stepped back, nothing is given: the tip followed is not the one told.
            BOOST_CHECK_EQUAL(Join(given, " | "), strprintf("height %d incomplete", height));
            connect_again();
            Drain(*signals);
        }
        BOOST_REQUIRE(tip == told);
        BOOST_CHECK_EQUAL(Join(given, " | "), Join(std::vector<std::string>{strprintf("height %d incomplete", height), at_tip}, " | "));
        // The blocks kept below the window are read after the status.
        BOOST_CHECK_EQUAL(given_before_a_kept_read.empty(), lowest == 0);
        for (const size_t count : given_before_a_kept_read) BOOST_CHECK_EQUAL(count, 2U);
    }
}

BOOST_FIXTURE_TEST_CASE(a_warning_goes_while_the_signals_of_a_new_tip_wait_for_their_check, ReleaseFollowerSetup)
{
    // As the node has it (init.cpp): it runs 23.3.1, and 23.4.0 is mandatory.
    struct Clear {
        ~Clear() { SetReleaseWarning({}, nullptr); }
    } clear;
    // The active tip is the test's tip: the tip the test has told of, or will tell of next.
    node::CReleaseWarnings warnings{{23, 3, 1}, [](const std::string&) {}, [&] { return tip; }};
    // The statuses given: their tip, and whether they are complete.
    using Given = std::pair<const CBlockIndex*, bool>;
    std::vector<Given> given;
    on_status = [&](const CReleaseSignals::Status& status) {
        given.emplace_back(status.tip, status.complete);
        return warnings.Update(status);
    };
    const auto warned_at = [](const CBlockIndex* at) { return GetWarnings(/*verbose=*/true, at).original.find("23.4.0") != std::string::npos; };
    const auto warned = [&] { return warned_at(tip); };
    const Unregistering unregistering{*this};
    MineTo(20);
    Mine({Script(Mandatory(5, 1))});
    MineTo(30);
    Register();
    Tip();
    Drain(*signals);
    BOOST_CHECK(warned());
    // A block with a signal, its tip told before the signal is checked.
    std::promise<void> go;
    bool between{true};
    CallFunctionInValidationInterfaceQueue([&] { go.get_future().wait(); });
    Connect({Script(Recommended(6, 1))});
    Tip();
    // Before the notifications reach the new tip, the warning is not given with it: it holds at the tip before.
    BOOST_CHECK(!warned());
    BOOST_CHECK(warned_at(tip->pprev));
    Given given_between{nullptr, true};
    CallFunctionInValidationInterfaceQueue([&] {
        between = warned();
        if (!given.empty()) given_between = given.back();
    });
    go.set_value();
    Drain(*signals);
    BOOST_CHECK(!between);
    // The status of the new tip was given at once, not complete, before its signal was checked.
    BOOST_CHECK(given_between == Given(tip, false));
    BOOST_CHECK(warned());
    // A cancellation takes it away.
    Connect({Script(Cancel(6))});
    Tip();
    Drain(*signals);
    BOOST_CHECK(!warned());
}

BOOST_FIXTURE_TEST_CASE(a_status_the_active_chain_has_moved_on_from_gives_no_warning_and_no_alert, ReleaseFollowerSetup)
{
    // As the node has it (init.cpp): it runs 23.3.1, and 23.4.0 is mandatory up to this tip and no further.
    struct Clear {
        ~Clear() { SetReleaseWarning({}, nullptr); }
    } clear;
    MineTo(10);
    Mine({Script(Mandatory(5, 1))});
    MineTo(UNIT);
    const CBlockIndex* const last{tip};
    std::vector<std::string> alerts;
    const CBlockIndex* active{last};
    node::CReleaseWarnings warnings{{23, 3, 1}, [&](const std::string& text) { alerts.push_back(text); }, [&] { return active; }};
    on_status = [&](const CReleaseSignals::Status& status) { return warnings.Update(status); };
    // While the window is read, the next block becomes the active tip: its notifications come after the slice, in which
    // the status at the last tip of the signal becomes complete.
    bool moved{false};
    on_read = [&](const CBlockIndex& block) {
        if (moved || &block != last) return;
        moved = true;
        Mine();
        active = tip;
        CallFunctionInValidationInterfaceQueue([&] {
            GetMainSignals().BlockConnected(Content(tip), tip);
            Tip();
        });
    };
    const Unregistering unregistering{*this};
    Register(/*slice=*/std::chrono::minutes{1});
    WITH_LOCK(::cs_main, signals->Start(*last));
    Drain(*signals);
    BOOST_REQUIRE(moved);
    BOOST_REQUIRE_EQUAL(tip->nHeight, UNIT + 1);
    BOOST_CHECK_EQUAL(Status(), Expect({}));
    BOOST_CHECK(alerts.empty());
    BOOST_CHECK(GetWarnings(/*verbose=*/true, tip).original.find("23.4.0") == std::string::npos);
    // The chain steps back to the last tip of the signal: the alert was not used up.
    Disconnect();
    active = tip;
    Tip();
    Drain(*signals);
    BOOST_REQUIRE(alerts.size() == 1);
    BOOST_CHECK(alerts[0].find("23.4.0") != std::string::npos);
    BOOST_CHECK(GetWarnings(/*verbose=*/true, tip).original.find("23.4.0") != std::string::npos);
}

BOOST_FIXTURE_TEST_CASE(the_last_sequence_number_is_that_of_any_signal_in_the_window, ReleaseFollowerSetup)
{
    const auto last = [&] {
        Drain(*signals);
        const CReleaseSignals::Status status{signals->GetStatus()};
        BOOST_CHECK(status.complete);
        return status.last_sequence;
    };
    MineTo(10);
    Register();
    Tip();
    BOOST_CHECK_EQUAL(last(), 0);
    Connect({Script(Recommended(5, 1)), Script(Recommended(9, 1), Sign(Recommended(8, 1)))});
    BOOST_CHECK_EQUAL(last(), 5);
    Connect({Script(Cancel(7)), Script(Withdrawn(6, 1))});
    BOOST_CHECK_EQUAL(last(), 7);
    Connect({Script(Mandatory(8, 1))});
    ConnectTo(UNIT + 1); // it has expired
    BOOST_CHECK_EQUAL(last(), 8);
    Check({});
    ConnectTo(13 + WINDOW - 1);
    BOOST_CHECK_EQUAL(last(), 8);
    Connect(); // the block of the signal is below the window now, still kept
    BOOST_CHECK_EQUAL(last(), 0);
}

BOOST_FIXTURE_TEST_CASE(signals_in_validated_blocks, TestChain100Setup)
{
    const auto started = [&] {
        auto signals{std::make_shared<CReleaseSignals>(Params())};
        RegisterSharedValidationInterface(signals);
        LOCK(::cs_main);
        signals->Start(*Assert(m_node.chainman->ActiveTip()));
        return signals;
    };
    const auto status = [](const CReleaseSignals& signals) {
        ReleaseFollowerSetup::Drain(signals);
        return Describe(signals.GetStatus());
    };
    const auto following{started()};
    BOOST_CHECK_EQUAL(status(*following), "height 100");

    const ReleaseSignal signal{Mandatory(5, 1)};
    const CMutableTransaction tx{CreateValidMempoolTransaction(m_coinbase_txns[0], 0, 1, coinbaseKey, Script(signal), /*output_amount=*/0, /*submit=*/false)};
    const uint256 hash{CreateAndProcessBlock({tx}, coinbaseKey).GetHash()};
    const std::string expected{strprintf("height 101 [%s] in 101 %s", signal.Text("regtest"), hash.ToString())};
    BOOST_CHECK_EQUAL(status(*following), expected);
    const auto reading{started()}; // the same from the disk
    BOOST_CHECK_EQUAL(status(*reading), expected);

    // A cancellation in the next block. Then its stored copy is damaged where the header does not see it: a node that
    // reads it back has to take the block as unreadable, not as one without the cancellation.
    const CScript cancel{Script(Cancel(6))};
    const CMutableTransaction cancel_tx{CreateValidMempoolTransaction(m_coinbase_txns[1], 0, 2, coinbaseKey, cancel, /*output_amount=*/0, /*submit=*/false)};
    const uint256 next{CreateAndProcessBlock({cancel_tx}, coinbaseKey).GetHash()};
    BOOST_CHECK_EQUAL(status(*following), "height 102");
    BOOST_CHECK_EQUAL(status(*reading), "height 102");
    CBlockIndex* stored{WITH_LOCK(::cs_main, return m_node.chainman->m_blockman.LookupBlockIndex(next))};
    BOOST_REQUIRE(stored);
    {
        // Read with another count of transactions than the node took it with, it is unreadable too.
        WITH_LOCK(::cs_main, ++stored->nTx);
        const auto miscounted{started()};
        BOOST_CHECK_EQUAL(status(*miscounted), "height 102 incomplete");
        WITH_LOCK(::cs_main, --stored->nTx);
        UnregisterSharedValidationInterface(miscounted);
    }
    {
        const FlatFilePos pos{WITH_LOCK(::cs_main, return stored->GetBlockPos())};
        CBlock copy;
        BOOST_REQUIRE(ReadBlockFromDisk(copy, stored, Params().GetConsensus()));
        CDataStream bytes{SER_DISK, CLIENT_VERSION};
        bytes << copy;
        const std::vector<unsigned char> script(cancel.begin(), cancel.end());
        const unsigned char* begin{UCharCast(bytes.data())};
        const unsigned char* at{std::search(begin, begin + bytes.size(), script.begin(), script.end())};
        BOOST_REQUIRE(at != begin + bytes.size());
        FILE* file{OpenBlockFile(pos)};
        BOOST_REQUIRE(file);
        BOOST_REQUIRE_EQUAL(std::fseek(file, pos.nPos + (at - begin) + 3, SEEK_SET), 0); // "DR1" becomes "XR1"
        BOOST_REQUIRE_EQUAL(std::fputc('X', file), 'X');
        BOOST_REQUIRE_EQUAL(std::fclose(file), 0);
        CBlock damaged;
        BOOST_REQUIRE(ReadBlockFromDisk(damaged, stored, Params().GetConsensus())); // the header is the same
        BOOST_CHECK(damaged.vtx.back()->GetHash() != cancel_tx.GetHash());
    }
    const auto damaged{started()};
    BOOST_CHECK_EQUAL(status(*damaged), "height 102 incomplete");

    BlockValidationState state;
    CBlockIndex* block{WITH_LOCK(::cs_main, return m_node.chainman->m_blockman.LookupBlockIndex(hash))};
    BOOST_REQUIRE(block);
    BOOST_REQUIRE(m_node.chainman->ActiveChainstate().InvalidateBlock(state, block));
    BOOST_CHECK_EQUAL(status(*following), "height 100");
    BOOST_CHECK_EQUAL(status(*reading), "height 100");
    BOOST_CHECK_EQUAL(status(*damaged), "height 100");
    UnregisterSharedValidationInterface(following);
    UnregisterSharedValidationInterface(reading);
    UnregisterSharedValidationInterface(damaged);
    SyncWithValidationInterfaceQueue();
}

BOOST_FIXTURE_TEST_CASE(an_invalidation_that_stops_on_the_way_tells_the_tip_it_left, TestChain100Setup)
{
    CreateAndProcessBlock({}, coinbaseKey);
    CreateAndProcessBlock({}, coinbaseKey);
    std::vector<std::string> given;
    const auto signals{std::make_shared<CReleaseSignals>(Params(), CReleaseSignals::Reader{}, CReleaseSignals::DEFAULT_SLICE,
                                                         [&](const CReleaseSignals::Status& status) {
                                                             given.push_back(Describe(status));
                                                             return true;
                                                         })};
    struct Unregister {
        const std::shared_ptr<CReleaseSignals>& signals;
        ~Unregister()
        {
            signals->Stop();
            UnregisterSharedValidationInterface(signals);
            SyncWithValidationInterfaceQueue();
        }
    } unregister{signals};
    RegisterSharedValidationInterface(signals);
    WITH_LOCK(::cs_main, signals->Start(*Assert(m_node.chainman->ActiveTip())));
    ReleaseFollowerSetup::Drain(*signals);
    BOOST_REQUIRE(!given.empty());
    BOOST_CHECK_EQUAL(given.back(), "height 102");
    given.clear();

    // The block below the tip cannot be read: an invalidation of it disconnects the tip, and stops at it.
    CBlockIndex* const below{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain()[101])};
    {
        const FlatFilePos pos{WITH_LOCK(::cs_main, return below->GetBlockPos())};
        FILE* file{OpenBlockFile(pos)};
        BOOST_REQUIRE(file);
        BOOST_REQUIRE_EQUAL(std::fseek(file, pos.nPos, SEEK_SET), 0);
        const int first{std::fgetc(file)}; // of the version: the block has another hash then
        BOOST_REQUIRE(first != EOF);
        BOOST_REQUIRE_EQUAL(std::fseek(file, pos.nPos, SEEK_SET), 0);
        BOOST_REQUIRE_EQUAL(std::fputc(first ^ 0xff, file), first ^ 0xff);
        BOOST_REQUIRE_EQUAL(std::fclose(file), 0);
        CBlock damaged;
        BOOST_REQUIRE(!ReadBlockFromDisk(damaged, below, Params().GetConsensus()));
    }
    // What the listeners are told: the tip is its own fork, which PeerManager takes for no block to announce and ZMQ for
    // none to publish (either would read the block that cannot be read). The synchronous notification has no fork, so
    // the masternode list follows the tip (CDSNotificationInterface).
    using TipAndFork = std::pair<const CBlockIndex*, const CBlockIndex*>;
    struct Told final : public CValidationInterface {
        std::vector<TipAndFork> synchronous, queued;
        void SynchronousUpdatedBlockTip(const CBlockIndex* tip, const CBlockIndex* fork, bool) override { synchronous.emplace_back(tip, fork); }
        void UpdatedBlockTip(const CBlockIndex* tip, const CBlockIndex* fork, bool) override { queued.emplace_back(tip, fork); }
    };
    const auto told{std::make_shared<Told>()};
    RegisterSharedValidationInterface(told);
    BlockValidationState state;
    BOOST_CHECK(!m_node.chainman->ActiveChainstate().InvalidateBlock(state, below));
    BOOST_REQUIRE(WITH_LOCK(::cs_main, return m_node.chainman->ActiveTip()) == below);
    // The tip that is left is told: the follower gives the status there.
    ReleaseFollowerSetup::Drain(*signals);
    UnregisterSharedValidationInterface(told);
    BOOST_CHECK_EQUAL(Join(given, " | "), "height 101");
    BOOST_CHECK((told->synchronous == std::vector<TipAndFork>{{below, nullptr}}));
    BOOST_CHECK((told->queued == std::vector<TipAndFork>{{below, below}}));
}

BOOST_AUTO_TEST_SUITE_END()
