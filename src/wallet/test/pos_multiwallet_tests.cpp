// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <chainparams.h>
#include <context.h>
#include <interfaces/wallet.h>
#include <key_io.h>
#include <logging.h>
#include <pos/minter.h>
#include <pos/stake.h>
#include <pos/multiwallet.h>
#include <psbt.h>
#include <rpc/server.h>
#include <script/standard.h>
#include <support/allocators/secure.h>
#include <tinyformat.h>
#include <univalue.h>
#include <util/system.h>
#include <util/time.h>
#include <util/translation.h>
#include <wallet/crypter.h>
#include <wallet/hdchain.h>
#include <wallet/test/wallet_test_fixture.h>
#include <wallet/wallet.h>
#include <wallet/walletdb.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

extern RecursiveMutex stakable_mutex;
extern RecursiveMutex cs_wallets;

RPCHelpMan listdescriptors();

namespace {
UniValue CallStakingRPC(NodeContext& node, const char* method)
{
    JSONRPCRequest request;
    request.context = CoreContext{node};
    request.strMethod = method;
    request.params.setArray();
    return tableRPC.execute(request);
}

// Hold only the wallet lock, on a separate thread so the test can probe the
// registry without introducing a reverse lock order on its own thread.
class BusyWallet {
    std::promise<void> m_locked;
    std::promise<void> m_release;
    std::future<void> m_thread;
public:
    explicit BusyWallet(CWallet& wallet) : m_thread(std::async(std::launch::async, [&] {
        LOCK(wallet.cs_wallet);
        m_locked.set_value();
        m_release.get_future().wait();
    }))
    {
        m_locked.get_future().wait();
    }
    ~BusyWallet() { m_release.set_value(); m_thread.wait(); }
};

constexpr const char* PASSPHRASE{"pos-mixingonly-test"};

// An encrypted descriptor wallet, locked, and an unsigned spend of a coin it owns, as a PSBT that
// carries the coin.
struct EncryptedWalletWithCoin {
    std::shared_ptr<CWallet> wallet;
    PartiallySignedTransaction psbt;
};

EncryptedWalletWithCoin MakeEncryptedWalletWithCoin(NodeContext& node, const std::string& name)
{
    auto wallet = std::make_shared<CWallet>(node.chain.get(), node.coinjoin_loader.get(), name, CreateDummyWalletDatabase());
    wallet->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    {
        LOCK(wallet->cs_wallet);
        wallet->SetupDescriptorScriptPubKeyMans();
    }
    CTxDestination dest;
    bilingual_str error;
    BOOST_REQUIRE(wallet->GetNewDestination("", dest, error));
    BOOST_REQUIRE(wallet->EncryptWallet(PASSPHRASE));
    BOOST_REQUIRE(wallet->Lock());

    CMutableTransaction funding;
    funding.vin.emplace_back(COutPoint(uint256::ONE, 0));
    funding.vout.emplace_back(COIN, GetScriptForDestination(dest));
    const CTransactionRef funding_tx = MakeTransactionRef(funding);

    CMutableTransaction spend;
    spend.vin.emplace_back(COutPoint(funding_tx->GetHash(), 0));
    spend.vout.emplace_back(COIN / 2, GetScriptForDestination(dest));
    PartiallySignedTransaction psbt(spend);
    psbt.inputs[0].non_witness_utxo = funding_tx;
    return {wallet, psbt};
}

bool Signed(const PartiallySignedTransaction& psbt)
{
    return !psbt.inputs[0].final_script_sig.empty() || !psbt.inputs[0].partial_sigs.empty();
}

// Takes the wallet lock on a thread of its own, waits until the test has started a call that needs
// that lock, changes the wallet's lock mode while still holding it, then lets go: the waiting call
// sees the wallet only after the change. The pause gives that call time to reach the lock; on the
// fixed code the outcome does not depend on it. No Boost check runs off the test thread.
class ChangeWhileHeld {
    std::promise<void> m_locked;
    std::promise<void> m_go;
    std::future<bool> m_thread;
public:
    ChangeWhileHeld(CWallet& wallet, std::function<bool()> change)
        : m_thread(std::async(std::launch::async, [this, &wallet, change] {
              LOCK(wallet.cs_wallet);
              m_locked.set_value();
              m_go.get_future().wait();
              return change();
          }))
    {
        m_locked.get_future().wait();
    }
    bool Go()
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{300});
        m_go.set_value();
        return m_thread.get();
    }
    ~ChangeWhileHeld()
    {
        if (m_thread.valid()) {
            m_go.set_value();
            m_thread.wait();
        }
    }
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(pos_multiwallet_tests, WalletTestingSetup)

BOOST_AUTO_TEST_CASE(staking_rpc_does_not_hold_registry_while_waiting_for_wallet)
{
    if (RPCIsInWarmup(nullptr)) SetRPCWarmupFinished();
    auto wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                           "pos-rpc-lock-test", CreateDummyWalletDatabase());
    AddWallet(wallet);
    struct Cleanup {
        std::shared_ptr<CWallet>& wallet;
        ~Cleanup() { RemoveWallet(wallet, std::nullopt); MultiwalletInitialize(); }
    } cleanup{wallet};
    MultiwalletInitialize();

    for (const char* method : {"getstakinginfo", "liststakingwallets"}) {
        BOOST_REQUIRE(ToggleWalletStaking(wallet->GetName()));
        const auto owners = wallet.use_count();
        std::future<UniValue> result;
        {
            BusyWallet busy(*wallet);
            result = std::async(std::launch::async, [&] { return CallStakingRPC(m_node, method); });
            // Both the old and new RPC implementations acquire a strong wallet
            // reference before asking for its balance. Wait for that reference,
            // not an arbitrary sleep, to know the RPC has reached this wallet.
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
            while (wallet.use_count() <= owners && std::chrono::steady_clock::now() < deadline &&
                   result.wait_for(std::chrono::milliseconds{0}) != std::future_status::ready) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            BOOST_CHECK_GT(wallet.use_count(), owners);
            TRY_LOCK(stakable_mutex, registry);
            BOOST_CHECK_MESSAGE(bool(registry), method << " kept the registry locked while waiting for a wallet");
            if (registry) {
                BOOST_CHECK(!ToggleWalletStaking(wallet->GetName()));
                MultiwalletMaintenance();
            }
        }
        const UniValue response = result.get();
        BOOST_REQUIRE_EQUAL(response.size(), 1U);
        BOOST_CHECK_EQUAL(response["0"]["name"].get_str(), wallet->GetName());
        const char* enabled = std::string{method} == "getstakinginfo" ? "staking" : "enabled";
        // This response describes the list captured before the concurrent
        // toggle. The next call must see the updated switch.
        BOOST_CHECK(response["0"][enabled].get_bool());
        BOOST_CHECK(!CallStakingRPC(m_node, method)["0"][enabled].get_bool());
        if (IsWalletStaking(wallet->GetName())) ToggleWalletStaking(wallet->GetName());
    }
}

BOOST_AUTO_TEST_CASE(staking_rpc_skips_expired_registry_entries)
{
    if (RPCIsInWarmup(nullptr)) SetRPCWarmupFinished();
    auto gone = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                         "pos-rpc-gone", CreateDummyWalletDatabase());
    auto live = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                         "pos-rpc-live", CreateDummyWalletDatabase());
    AddWallet(gone);
    AddWallet(live);
    struct Cleanup {
        std::shared_ptr<CWallet>& gone;
        std::shared_ptr<CWallet>& live;
        ~Cleanup() {
            if (gone) RemoveWallet(gone, std::nullopt);
            RemoveWallet(live, std::nullopt);
            MultiwalletInitialize();
        }
    } cleanup{gone, live};
    MultiwalletInitialize();
    RemoveWallet(gone, std::nullopt);
    std::weak_ptr<CWallet> observer = gone;
    gone.reset();
    BOOST_REQUIRE(observer.expired());

    // Maintenance has not run yet. The stale entry must be skipped without
    // renumbering the surviving wallet within this snapshot.
    for (const char* method : {"getstakinginfo", "liststakingwallets"}) {
        const UniValue response = CallStakingRPC(m_node, method);
        BOOST_REQUIRE_EQUAL(response.size(), 1U);
        BOOST_CHECK_EQUAL(response["1"]["name"].get_str(), live->GetName());
    }
    MultiwalletMaintenance();
    for (const char* method : {"getstakinginfo", "liststakingwallets"}) {
        const UniValue response = CallStakingRPC(m_node, method);
        BOOST_REQUIRE_EQUAL(response.size(), 1U);
        BOOST_CHECK_EQUAL(response["0"]["name"].get_str(), live->GetName());
    }
}

// ThreadStakeMiner restarts PoSMiner after an unexpected failure, and PoSMiner
// begins by rebuilding the stakable-wallet list. That rebuild used to hand
// every wallet back a cleared staking switch, so the first exception anywhere
// in the miner silently ended staking for the life of the process: the thread
// survived, getstakinginfo kept answering staking:true, and no block was ever
// staked again. The rebuild has to preserve the switch, in both positions.
// The thread that loads a wallet has the lock of all wallets and waits for the window, which asks the staking list for a
// wallet's switch. So the staking thread does not keep the list while it waits for the wallets.
BOOST_AUTO_TEST_CASE(the_staking_list_can_be_read_while_a_wallet_loads)
{
    for (void (*const rebuild)() : {&MultiwalletInitialize, &MultiwalletMaintenance}) {
        std::promise<void> locked, release;
        auto loading = std::async(std::launch::async, [&] {
            LOCK(cs_wallets);
            locked.set_value();
            release.get_future().wait_for(std::chrono::seconds{20});
        });
        locked.get_future().wait();
        auto rebuilding = std::async(std::launch::async, rebuild);
        BOOST_CHECK(rebuilding.wait_for(std::chrono::milliseconds{300}) == std::future_status::timeout); // it waits for the wallets
        auto asking = std::async(std::launch::async, [] { return IsWalletStaking("no such wallet"); });
        BOOST_CHECK(asking.wait_for(std::chrono::seconds{10}) == std::future_status::ready);
        release.set_value();
        loading.get();
        rebuilding.get();
        BOOST_CHECK(!asking.get());
    }
}

BOOST_AUTO_TEST_CASE(reinitialize_preserves_staking_switch)
{
    std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                                "pos-multiwallet-test", CreateDummyWalletDatabase());
    AddWallet(wallet);

    MultiwalletInitialize();
    BOOST_CHECK(!IsWalletStaking("pos-multiwallet-test"));

    BOOST_CHECK(ToggleWalletStaking("pos-multiwallet-test"));
    BOOST_CHECK(IsWalletStaking("pos-multiwallet-test"));

    // A name nothing carries answers false rather than touching anything.
    BOOST_CHECK(!ToggleWalletStaking("no-such-wallet"));
    BOOST_CHECK(IsWalletStaking("pos-multiwallet-test"));

    // The failure-retry path: a second initialize over a live list.
    MultiwalletInitialize();
    BOOST_CHECK(IsWalletStaking("pos-multiwallet-test"));

    // The periodic rebuild inside the miner loop preserves it too.
    MultiwalletMaintenance();
    BOOST_CHECK(IsWalletStaking("pos-multiwallet-test"));

    BOOST_CHECK(!ToggleWalletStaking("pos-multiwallet-test"));
    BOOST_CHECK(!IsWalletStaking("pos-multiwallet-test"));

    // Off stays off across a rebuild.
    MultiwalletInitialize();
    BOOST_CHECK(!IsWalletStaking("pos-multiwallet-test"));

    RemoveWallet(wallet, std::nullopt);
    // Leave clean process-global state for whatever test runs next.
    MultiwalletInitialize();
}

// A wallet that is closed and opened again, or another one of its name, is a new wallet: its switch is off, though the staking
// list still has the entry of the one that is gone when it is opened. Before, the switch went over by the name, to a descriptor
// wallet even without the descriptors that a switch by hand registers, so that it did not know its own coinstakes.
BOOST_AUTO_TEST_CASE(a_new_wallet_of_the_same_name_does_not_stake)
{
    const std::string name{"pos-same-name"};
    const auto open = [&] {
        auto wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), name, CreateDummyWalletDatabase());
        AddWallet(wallet);
        return wallet;
    };
    const auto close = [](std::shared_ptr<CWallet>& wallet) {
        RemoveWallet(wallet, std::nullopt);
        const std::weak_ptr<CWallet> observer{wallet};
        wallet.reset();
        BOOST_REQUIRE(observer.expired());
    };
    for (void (*const pass)() : {&MultiwalletMaintenance, &MultiwalletInitialize}) {
        for (const bool pass_while_closed : {false, true}) {
            auto wallet = open();
            MultiwalletMaintenance();
            BOOST_REQUIRE(SetWalletStaking(name, /*enable=*/true));
            pass();
            BOOST_CHECK(IsWalletStaking(name)); // the same wallet keeps it
            close(wallet);
            BOOST_CHECK(!IsWalletStaking(name)); // the entry is still there, and answers for no wallet
            if (pass_while_closed) pass();

            wallet = open();
            BOOST_CHECK(!IsWalletStaking(name));
            // Not listed yet: refused, as for any wallet that was opened just now
            BOOST_CHECK(!SetWalletStaking(name, /*enable=*/true));
            BOOST_CHECK(!ToggleWalletStaking(name));
            pass();
            BOOST_CHECK(!IsWalletStaking(name));
            BOOST_CHECK(SetWalletStaking(name, /*enable=*/true));
            BOOST_CHECK(IsWalletStaking(name));
            close(wallet);
            pass();
        }
    }
}

// Why a staking switch stays off is in the log at the default level, also for a wallet the staking list does not
// carry: the GUI shows a wallet as soon as it is loaded and points to the log when the switch is refused, while the
// list has the wallet only after the minter's next pass. With the pos category off, only lines logged without it show.
BOOST_AUTO_TEST_CASE(refused_switch_for_an_unlisted_wallet_is_logged_by_default)
{
    MultiwalletInitialize();
    const bool pos_was_on{LogInstance().WillLogCategory(BCLog::POS)};
    LogInstance().DisableCategory(BCLog::POS);
    std::mutex mutex;
    std::vector<std::string> lines;
    const auto connection = LogInstance().PushBackCallback([&](const std::string& line) {
        const std::lock_guard<std::mutex> lock{mutex};
        lines.push_back(line);
    });
    // Whether a line with the text was logged since the last call.
    const auto logged = [&](const std::string& text) {
        const std::lock_guard<std::mutex> lock{mutex};
        const bool found{std::any_of(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; })};
        lines.clear();
        return found;
    };

    BOOST_CHECK(!SetWalletStaking("no-such-wallet", /*enable=*/true));
    BOOST_CHECK(logged("SetWalletStaking - not enabling staking for wallet 'no-such-wallet': it is not in the staking list"));

    BOOST_CHECK(!ToggleWalletStaking("no-such-wallet"));
    BOOST_CHECK(logged("ToggleWalletStaking - wallet 'no-such-wallet' is not in the staking list"));

    // Switching off a wallet that is not there refuses nothing: no line.
    BOOST_CHECK(!SetWalletStaking("no-such-wallet", /*enable=*/false));
    BOOST_CHECK(!logged("no-such-wallet"));

    LogInstance().DeleteCallback(connection);
    if (pos_was_on) LogInstance().EnableCategory(BCLog::POS);
}

// Whether a wallet is switched on for staking and whether anything is actually
// staking it are different facts, and the reason getstakinginfo now reports both
// is that they can disagree. When the minter thread died on its first attempt,
// eight nodes went on answering staking:true with a full weight; every field the
// RPC had described the wallet, and the wallet was fine. Nothing in it could
// have said that the thread was gone.
//
// So the assertion that matters is not that the flag has some value -- it is
// that the flag and the wallet's switch move independently of each other.
BOOST_AUTO_TEST_CASE(minter_liveness_is_independent_of_wallet_state)
{
    std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                                "pos-minter-liveness-test", CreateDummyWalletDatabase());
    AddWallet(wallet);
    MultiwalletInitialize();

    // No minter thread runs in a unit test, which is exactly the state the old
    // RPC could not describe.
    BOOST_CHECK(!fMinterRunning);

    BOOST_CHECK(ToggleWalletStaking("pos-minter-liveness-test"));
    BOOST_CHECK(IsWalletStaking("pos-minter-liveness-test"));

    // The wallet says it is staking. Nothing is staking it, and now that is
    // visible rather than merely true.
    BOOST_CHECK(!fMinterRunning);

    // And the other direction: a live minter says nothing about any one wallet's
    // switch, so turning the wallet off must not move the flag.
    fMinterRunning = true;
    BOOST_CHECK(!ToggleWalletStaking("pos-minter-liveness-test"));
    BOOST_CHECK(!IsWalletStaking("pos-minter-liveness-test"));
    BOOST_CHECK(fMinterRunning);
    fMinterRunning = false;

    RemoveWallet(wallet, std::nullopt);
    MultiwalletInitialize();
}

// The minter's failure has to survive the throw that caused it, because the one
// that started this could not even be printed: JSONRPCError throws a UniValue,
// which is not a std::exception, so the handler had no what() to log and wrote
// "Exception: <null>". Recording the message under its own lock is what lets the
// RPC answer with something a reader can act on.
BOOST_AUTO_TEST_CASE(minter_last_error_round_trips)
{
    SetMinterLastError("no signing provider for the kernel script");
    BOOST_CHECK_EQUAL(MinterLastError(), "no signing provider for the kernel script");

    const int64_t first = MinterLastErrorTime();
    BOOST_CHECK(first > 0);

    // A later failure replaces the earlier one. Keeping only the most recent is
    // deliberate: a node failing every retry would otherwise grow an unbounded
    // list of identical messages, and the newest is the one worth reporting.
    SetMinterLastError("second failure");
    BOOST_CHECK_EQUAL(MinterLastError(), "second failure");
    BOOST_CHECK(MinterLastErrorTime() >= first);

    // Empty means "has not failed", and getstakinginfo omits the field entirely
    // in that state -- so an empty string has to be storable, not just initial.
    SetMinterLastError("");
    BOOST_CHECK(MinterLastError().empty());
}

// last_error is never cleared, on purpose: a fault that recurs has to stay
// visible instead of vanishing between failures. What makes that readable rather
// than permanently alarming is comparing it against when the current run began --
// an error stamped before that has already been survived.
//
// The safety-critical half of the rule is this one. If the timestamp were left
// behind when the minter is NOT running, a reader would compare a live failure
// against a stale start time and conclude the node had recovered from the very
// fault that stopped it. Zero cannot be greater than any error time, so the
// comparison fails closed.
BOOST_AUTO_TEST_CASE(minter_running_since_is_zero_while_stopped)
{
    BOOST_CHECK_EQUAL(MinterRunningSince(), 0);

    SetMinterLastError("a failure with the minter stopped");
    BOOST_CHECK(MinterLastErrorTime() > 0);
    BOOST_CHECK(MinterRunningSince() < MinterLastErrorTime());

    SetMinterLastError("");
}

// A registry entry outlives the wallet it names -- the list is rebuilt on every
// toggle, the miner works from a copy of it for seconds at a time, and
// unloadwallet can free the wallet in between. The entry used to hold a raw
// CWallet*, which contributed nothing to the wallet's refcount: UnloadWallet's
// wait for the last owner could not see this reference at all, and returned at
// the moment the wallet was deleted. The one guard that existed for it,
// RemoveWallet(), had no caller anywhere in the tree.
BOOST_AUTO_TEST_CASE(a_registry_entry_cannot_hand_out_a_freed_wallet)
{
    Consensus::Params params = Params().GetConsensus();

    std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                                "pos-lifetime-test", CreateDummyWalletDatabase());
    std::weak_ptr<CWallet> observer = wallet;
    CStakeWallet entry(wallet, params);

    {
        // Asking for the wallet gives a reference that is strong for as long as
        // the caller keeps it. That is the contract the miner relies on: it
        // dereferences for the length of a staking attempt.
        std::shared_ptr<CWallet> held = entry.GetWallet();
        BOOST_REQUIRE(held != nullptr);

        wallet.reset();
        BOOST_CHECK(!observer.expired());
    }

    // Every strong reference is gone. The entry is still here, because nothing
    // removes it -- so it has to say the wallet is gone rather than hand back a
    // pointer to freed memory, which is exactly what it did before.
    BOOST_CHECK(observer.expired());
    BOOST_CHECK(entry.GetWallet() == nullptr);
}

// Enabling staking registers the pk() twin a descriptor wallet needs, because
// a coinstake pays vout[1] to pay-to-pubkey and a wallet tracking only pkh()
// does not recognise its own coinstake -- it books the staked amount and the
// reward as an outgoing send. The registration could not happen on a wallet
// whose private descriptors will not render, and it reported success anyway,
// so the switch went on and the wallet staked into exactly that state.
// Unlocking afterwards did not repair it: this runs on the off->on edge alone.
BOOST_AUTO_TEST_CASE(coinstake_descriptors_refuse_a_wallet_that_cannot_provide_them)
{
    // A watch-only wallet holds no key that could sign a coinstake at all.
    {
        std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                                    "pos-watchonly-test", CreateDummyWalletDatabase());
        wallet->SetWalletFlag(WALLET_FLAG_DESCRIPTORS | WALLET_FLAG_DISABLE_PRIVATE_KEYS);
        BOOST_CHECK(!EnsureCoinstakeDescriptors(*wallet));
    }

    // An encrypted wallet that is locked renders no private descriptor, so the
    // loop finds nothing to mirror and used to call that success.
    {
        std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                                    "pos-locked-test", CreateDummyWalletDatabase());
        wallet->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
        {
            LOCK(wallet->cs_wallet);
            wallet->SetupDescriptorScriptPubKeyMans();
        }
        BOOST_REQUIRE(wallet->EncryptWallet("pos-descriptor-test"));
        BOOST_REQUIRE(wallet->Lock());
        BOOST_REQUIRE(wallet->IsLocked());

        BOOST_CHECK(!EnsureCoinstakeDescriptors(*wallet));

        // The guard refuses a state, not a wallet. Unlocked, the same wallet
        // must be served -- otherwise the fix would cost every encrypted wallet
        // its staking rather than making it safe.
        BOOST_REQUIRE(wallet->Unlock("pos-descriptor-test"));
        BOOST_CHECK(EnsureCoinstakeDescriptors(*wallet));
    }

    // Unlocked for mixing only, the wallet still counts as locked for sending,
    // but its keys are there and its private descriptors render. That is the
    // unlock a staking wallet is meant to run under, so it must be served.
    {
        std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(),
                                                                    "pos-mixingonly-test", CreateDummyWalletDatabase());
        wallet->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
        {
            LOCK(wallet->cs_wallet);
            wallet->SetupDescriptorScriptPubKeyMans();
        }
        BOOST_REQUIRE(wallet->EncryptWallet("pos-descriptor-test"));
        BOOST_REQUIRE(wallet->Lock());
        BOOST_REQUIRE(wallet->Unlock("pos-descriptor-test", /*fForMixingOnly=*/true));
        BOOST_REQUIRE(wallet->IsLocked());
        BOOST_REQUIRE(!wallet->IsLocked(/*fForMixing=*/true));

        BOOST_CHECK(EnsureCoinstakeDescriptors(*wallet));
    }
}

// Switching staking on teaches a descriptor wallet what its coinstakes pay to, for the keys that it has then. It gives out more addresses afterwards than it
// had made, and a coin at one of them wins: the scripts follow, for addresses that are given out and for change, and no address comes twice. Before, the
// stake left the balance. A key whose descriptor came since then, by an import or with the encryption of the wallet, waits until staking is switched on again.
BOOST_AUTO_TEST_CASE(coinstake_scripts_follow_the_addresses)
{
    struct ForcedKeyPool {
        ForcedKeyPool() { gArgs.ForceSetArg("-keypool", "5"); }
        ~ForcedKeyPool() { gArgs.ForceRemoveArg("keypool"); }
    } forced_key_pool;
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "pos-late-keys", CreateDummyWalletDatabase());
    wallet.SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    LOCK(wallet.cs_wallet);
    wallet.SetupDescriptorScriptPubKeyMans();

    using Scripts = std::pair<CScript, CScript>; // of the coin, and of what its coinstake pays to
    const auto next = [&](bool change) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet) {
        CTxDestination destination;
        bilingual_str error;
        BOOST_REQUIRE(change ? wallet.GetNewChangeDestination(destination, error) : wallet.GetNewDestination("", destination, error));
        const CScript script{GetScriptForDestination(destination)};
        CPubKey key;
        BOOST_REQUIRE(wallet.GetSolvingProvider(script)->GetPubKey(ToKeyID(std::get<PKHash>(destination)), key));
        return Scripts{script, GetScriptForRawPubKey(key)};
    };
    const auto knows = [&](const Scripts& scripts) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet) { return KnowsCoinstakeScript(wallet, scripts.first, scripts.second); };
    const auto is_mine = [&](const Scripts& scripts) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet) { return (wallet.IsMine(scripts.second) & ISMINE_SPENDABLE) != 0; };
    const auto managers = [&]() EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet) { return wallet.GetAllScriptPubKeyMans().size(); };

    // Staking was never switched on: asking adds nothing
    std::vector<Scripts> coins{next(/*change=*/false), next(/*change=*/true)};
    for (const Scripts& coin : coins) BOOST_CHECK(!knows(coin));
    BOOST_CHECK_EQUAL(managers(), 2U);

    BOOST_REQUIRE(EnsureCoinstakeDescriptors(wallet));
    BOOST_CHECK_EQUAL(managers(), 4U);
    for (const Scripts& coin : coins) BOOST_CHECK(is_mine(coin) && knows(coin));
    for (const bool change : {false, true}) {
        for (int i{0}; i < 12; ++i) coins.push_back(next(change));
        BOOST_CHECK(!is_mine(coins.back()));
        BOOST_CHECK(knows(coins.back()));
        for (const Scripts& coin : coins) BOOST_CHECK(is_mine(coin));
        const Scripts fresh{next(change)};
        BOOST_CHECK(std::find(coins.begin(), coins.end(), fresh) == coins.end());
        coins.push_back(fresh);
    }
    BOOST_CHECK_EQUAL(managers(), 4U);

    // A key that is imported while staking is on
    CKey key;
    key.MakeNewKey(/*fCompressed=*/true);
    const Scripts imported{GetScriptForDestination(PKHash(key.GetPubKey())), GetScriptForRawPubKey(key.GetPubKey())};
    BOOST_CHECK(!knows(imported)); // somebody else's
    FlatSigningProvider keys;
    std::string error;
    WalletDescriptor descriptor(Parse("pkh(" + EncodeSecret(key) + ")", keys, error, /*require_checksum=*/false), /*creation_time=*/0, 0, 0, 0);
    BOOST_REQUIRE(wallet.AddWalletDescriptor(descriptor, keys, /*label=*/"", /*internal=*/false) != nullptr);
    BOOST_CHECK(!knows(imported));
    BOOST_CHECK_EQUAL(managers(), 5U);
    BOOST_REQUIRE(EnsureCoinstakeDescriptors(wallet));
    BOOST_CHECK(knows(imported));
    BOOST_CHECK_EQUAL(managers(), 6U);

    // Encryption gives the wallet new keys, and the old ones stay
    BOOST_REQUIRE(wallet.EncryptWallet("pos-late-keys"));
    BOOST_REQUIRE(wallet.Unlock("pos-late-keys", /*fForMixingOnly=*/true));
    BOOST_CHECK_EQUAL(managers(), 8U);
    const Scripts encrypted{next(/*change=*/false)};
    BOOST_CHECK(!knows(encrypted));
    BOOST_CHECK_EQUAL(managers(), 8U);
    BOOST_REQUIRE(EnsureCoinstakeDescriptors(wallet));
    BOOST_CHECK(knows(encrypted));
    BOOST_CHECK_EQUAL(managers(), 10U);
    for (const Scripts& coin : coins) BOOST_CHECK(knows(coin));
    BOOST_CHECK(knows(imported));
}

// A wallet unlocked for mixing only holds its keys, so whatever asks it to sign a spend -- the send
// RPC, walletprocesspsbt, the desktop wallet's PSBT and multisig windows after their unlock prompt
// was cancelled -- gets the transaction back filled in but unsigned. The windows sign through
// interfaces::Wallet::fillPSBT, as here.
BOOST_AUTO_TEST_CASE(mixing_only_unlock_signs_no_psbt)
{
    const EncryptedWalletWithCoin setup = MakeEncryptedWalletWithCoin(m_node, "pos-fillpsbt-test");
    CWallet& wallet = *setup.wallet;
    const std::unique_ptr<interfaces::Wallet> iwallet = interfaces::MakeWallet(setup.wallet);
    const auto fill_and_sign = [&] {
        PartiallySignedTransaction psbt{setup.psbt};
        bool complete{true};
        size_t n_signed{99};
        BOOST_CHECK(iwallet->fillPSBT(SIGHASH_ALL, /*sign=*/true, /*bip32derivs=*/false, &n_signed, psbt, complete) == TransactionError::OK);
        BOOST_CHECK_EQUAL(complete, Signed(psbt));
        // The count the PSBT and multisig windows report: none, unless the input was signed (r2/R8).
        BOOST_CHECK_EQUAL(n_signed > 0, Signed(psbt));
        return Signed(psbt);
    };
    // Asked not to sign, the wallet still says it could: the estimate the PSBT window shows is the base's.
    const auto could_sign = [&] {
        PartiallySignedTransaction psbt{setup.psbt};
        bool complete{true};
        size_t n_could_sign{0};
        BOOST_CHECK(iwallet->fillPSBT(SIGHASH_ALL, /*sign=*/false, /*bip32derivs=*/false, &n_could_sign, psbt, complete) == TransactionError::OK);
        BOOST_CHECK(!Signed(psbt));
        return n_could_sign > 0;
    };

    BOOST_CHECK(!fill_and_sign()); // locked
    BOOST_CHECK(could_sign());

    BOOST_REQUIRE(wallet.Unlock(PASSPHRASE, /*fForMixingOnly=*/true));
    BOOST_CHECK(!fill_and_sign()); // unlocked for mixing only
    BOOST_CHECK(could_sign());

    BOOST_REQUIRE(wallet.Lock());
    BOOST_REQUIRE(wallet.Unlock(PASSPHRASE));
    BOOST_CHECK(fill_and_sign()); // fully unlocked: signed, so the checks above can tell
}

// A passphrase change keeps the unlock mode, through the interface the GUI calls (WalletModel::changePassphrase
// forwards to it and no longer locks first): locked, unlocked for mixing and staking only, or fully unlocked, after a
// change and after a wrong old passphrase alike. Before, the second came out fully unlocked from a change and locked
// from a wrong old passphrase.
BOOST_AUTO_TEST_CASE(passphrase_change_keeps_the_unlock_mode)
{
    const EncryptedWalletWithCoin setup = MakeEncryptedWalletWithCoin(m_node, "pos-passphrase-change-test");
    CWallet& wallet = *setup.wallet;
    const std::unique_ptr<interfaces::Wallet> iwallet = interfaces::MakeWallet(setup.wallet);
    enum Mode { LOCKED, MIXING_ONLY, FULL };
    const auto mode = [&] { return wallet.IsLocked(/*fForMixing=*/true) ? LOCKED : wallet.IsLocked() ? MIXING_ONLY : FULL; };
    const SecureString first{PASSPHRASE};
    const SecureString second{"another passphrase"};
    SecureString current{first};
    for (const Mode start : {LOCKED, MIXING_ONLY, FULL}) {
        BOOST_REQUIRE(wallet.Lock());
        if (start != LOCKED) BOOST_REQUIRE(wallet.Unlock(current, /*fForMixingOnly=*/start == MIXING_ONLY));
        BOOST_REQUIRE_EQUAL(mode(), start);
        // A wrong old passphrase: refused, the mode as it was.
        BOOST_CHECK(!iwallet->changeWalletPassphrase(SecureString{"not the passphrase"}, second));
        BOOST_CHECK_EQUAL(mode(), start);
        // The change: made, the mode as it was.
        const SecureString next{current == first ? second : first};
        BOOST_CHECK(iwallet->changeWalletPassphrase(current, next));
        BOOST_CHECK_EQUAL(mode(), start);
        // The new passphrase unlocks, the old one no longer does.
        BOOST_REQUIRE(wallet.Lock());
        BOOST_CHECK(!wallet.Unlock(current, /*fForMixingOnly=*/true));
        BOOST_CHECK(wallet.Unlock(next, /*fForMixingOnly=*/true));
        current = next;
    }
}

// The upgrade to HD keeps the unlock mode, after a wrong passphrase, after a mnemonic that is not valid, and when it is
// made. Before, a wallet unlocked for mixing and staking only came out of it locked, a wrong passphrase locked any
// wallet, and an invalid mnemonic left a locked one fully unlocked.
BOOST_AUTO_TEST_CASE(the_hd_upgrade_keeps_the_unlock_mode)
{
    gArgs.ForceSetArg("-keypool", "2");
    enum Mode { LOCKED, MIXING_ONLY, FULL };
    const SecureString passphrase{PASSPHRASE};
    for (const Mode start : {LOCKED, MIXING_ONLY, FULL}) {
        CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "hd-upgrade-test", CreateDummyWalletDatabase());
        WITH_LOCK(wallet.cs_wallet, wallet.SetupLegacyScriptPubKeyMan());
        BOOST_REQUIRE(wallet.EncryptWallet(passphrase));
        BOOST_REQUIRE(!wallet.IsHDEnabled());
        const auto mode = [&] { return wallet.IsLocked(/*fForMixing=*/true) ? LOCKED : wallet.IsLocked() ? MIXING_ONLY : FULL; };
        if (start != LOCKED) BOOST_REQUIRE(wallet.Unlock(passphrase, /*fForMixingOnly=*/start == MIXING_ONLY));
        BOOST_REQUIRE_EQUAL(mode(), start);
        bilingual_str error;
        BOOST_CHECK_THROW(wallet.UpgradeToHD("", "", SecureString{"not the passphrase"}, error), std::runtime_error);
        BOOST_CHECK_EQUAL(mode(), start);
        BOOST_CHECK_THROW(wallet.UpgradeToHD(SecureString{"not a mnemonic"}, "", passphrase, error), std::runtime_error);
        BOOST_CHECK_EQUAL(mode(), start);
        BOOST_CHECK(!wallet.IsHDEnabled());
        BOOST_CHECK(wallet.UpgradeToHD("", "", passphrase, error));
        BOOST_CHECK_EQUAL(mode(), start);
        BOOST_CHECK(wallet.IsHDEnabled());
    }
}

// A new HD chain's arguments: beside a seed the mnemonic and its passphrase are not read, and without one, a mnemonic or a
// passphrase longer than any chain takes is refused, not kept in secure memory, whose largest allocation (256 KiB) it
// could exceed. A seed that is not hex is refused by the check that a legacy wallet created without a passphrase gets
// before its database is made.
BOOST_AUTO_TEST_CASE(a_new_hd_chains_arguments_are_read_in_sizes_secure_memory_takes)
{
    const auto read = [](const ArgsManager& args, NewHDChainArgs& ret) {
        try {
            ret = NewHDChainArgs::Read(args);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    };
    const std::string seed{"000102030405060708090a0b0c0d0e0f"};
    // over secure memory's largest allocation
    const std::string huge(256 * 1024 + 1, 'a');
    NewHDChainArgs ret;
    {
        ArgsManager args;
        args.ForceSetArg("-hdseed", seed);
        args.ForceSetArg("-mnemonic", "abandon");
        args.ForceSetArg("-mnemonicpassphrase", "a passphrase");
        BOOST_REQUIRE(read(args, ret));
        BOOST_CHECK(ret.hd_seed == seed);
        BOOST_CHECK_MESSAGE(ret.mnemonic.empty() && ret.mnemonic_passphrase.empty(),
                            "beside a seed, the mnemonic and its passphrase are read");
        BOOST_CHECK(!ret.Error());
        args.ForceSetArg("-mnemonicpassphrase", huge);
        BOOST_CHECK_MESSAGE(read(args, ret), "beside a seed, a passphrase over secure memory's largest allocation throws");
        BOOST_CHECK(!ret.Error());
        args.ForceSetArg("-hdseed", "not hex");
        BOOST_REQUIRE(read(args, ret));
        BOOST_CHECK_EQUAL(ret.Error().value_or("none"), "Incorrect seed, it should be a hex string");
    }
    {
        ArgsManager args;
        args.ForceSetArg("-mnemonicpassphrase", huge);
        BOOST_CHECK_MESSAGE(read(args, ret), "a passphrase over secure memory's largest allocation throws");
        BOOST_CHECK(ret.mnemonic_passphrase.empty());
        BOOST_CHECK_EQUAL(ret.Error().value_or("none").rfind("Mnemonic passphrase is too long", 0), 0U);
        // the longest a chain takes (with -allow-deprecated-long-mnemonics) is kept as it is, up to the first NUL
        args.ForceSetArg("-mnemonicpassphrase", std::string(256, 'b') + '\0' + "c");
        BOOST_REQUIRE(read(args, ret));
        BOOST_CHECK(ret.mnemonic_passphrase == SecureString(256, 'b'));
        args.ForceSetArg("-mnemonicpassphrase", "");
        args.ForceSetArg("-mnemonic", huge);
        BOOST_CHECK_MESSAGE(read(args, ret), "a mnemonic over secure memory's largest allocation throws");
        BOOST_CHECK(ret.mnemonic.empty());
        BOOST_CHECK_EQUAL(ret.Error().value_or("none"), "Invalid mnemonic");
    }
}

// A wrong passphrase leaves the unlock mode as it is, a full unlock too. Before, a fully unlocked wallet took any
// passphrase, so walletpassphrase extended its unlock without the passphrase. The right passphrase asking for mixing
// only unlocks a locked wallet for mixing only, and leaves an unlocked wallet as it is, for mixing only or fully.
BOOST_AUTO_TEST_CASE(a_wrong_passphrase_leaves_the_unlock_mode)
{
    enum Mode { LOCKED, MIXING_ONLY, FULL };
    const SecureString passphrase{PASSPHRASE};
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "wrong-passphrase-test", CreateDummyWalletDatabase());
    WITH_LOCK(wallet.cs_wallet, wallet.SetupLegacyScriptPubKeyMan());
    BOOST_REQUIRE(wallet.EncryptWallet(passphrase));
    const auto mode = [&] { return wallet.IsLocked(/*fForMixing=*/true) ? LOCKED : wallet.IsLocked() ? MIXING_ONLY : FULL; };
    for (const Mode start : {LOCKED, MIXING_ONLY, FULL}) {
        BOOST_REQUIRE(wallet.Lock());
        if (start != LOCKED) BOOST_REQUIRE(wallet.Unlock(passphrase, /*fForMixingOnly=*/start == MIXING_ONLY));
        BOOST_REQUIRE_EQUAL(mode(), start);
        for (const bool for_mixing_only : {false, true}) {
            BOOST_CHECK_MESSAGE(!wallet.Unlock(SecureString{"not the passphrase"}, for_mixing_only),
                                "a wrong passphrase unlocks: mode " << start << " for mixing only " << for_mixing_only);
            BOOST_CHECK_EQUAL(mode(), start);
        }
        BOOST_CHECK(wallet.Unlock(passphrase, /*fForMixingOnly=*/true));
        BOOST_CHECK_EQUAL(mode(), start == FULL ? FULL : MIXING_ONLY);
        BOOST_CHECK(wallet.Unlock(passphrase));
        BOOST_CHECK_EQUAL(mode(), FULL);
    }
}

// A master key is WALLET_CRYPTO_KEY_SIZE bytes: a passphrase that decrypts a master key record to another size unlocks
// nothing, in neither mode, and changes no passphrase; a fully unlocked wallet stays unlocked with its own key. That is what
// a wrong passphrase gives when its decryption passes the padding check (about one time in 256). Before, a wallet with no
// encrypted key took such a key, for mixing only too, and a passphrase change stored it.
BOOST_AUTO_TEST_CASE(a_master_key_of_another_size_unlocks_nothing)
{
    const SecureString passphrase{PASSPHRASE};
    const SecureString other{"another passphrase"};
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "master-key-size-test", CreateDummyWalletDatabase());
    WITH_LOCK(wallet.cs_wallet, wallet.SetupLegacyScriptPubKeyMan());
    // blank: no key is made, and no chain
    wallet.SetWalletFlag(WALLET_FLAG_BLANK_WALLET);
    BOOST_REQUIRE(wallet.EncryptWallet(passphrase));
    BOOST_REQUIRE(wallet.Lock());
    for (const size_t size : {size_t{WALLET_CRYPTO_KEY_SIZE - 1}, size_t{WALLET_CRYPTO_KEY_SIZE + 15}}) {
        // a record, tried first, that the other passphrase decrypts to a key of this size
        CMasterKey record;
        record.vchSalt.assign(WALLET_CRYPTO_SALT_SIZE, 0x11);
        CCrypter crypter;
        BOOST_REQUIRE(crypter.SetKeyFromPassphrase(other, record.vchSalt, record.nDeriveIterations, record.nDerivationMethod));
        BOOST_REQUIRE(crypter.Encrypt(CKeyingMaterial(size, 0x5a), record.vchCryptedKey));
        WITH_LOCK(wallet.cs_wallet, wallet.mapMasterKeys[0] = record);
        for (const bool for_mixing_only : {true, false}) {
            BOOST_CHECK_MESSAGE(!wallet.Unlock(other, for_mixing_only),
                                "a master key of " << size << " bytes unlocks: for mixing only " << for_mixing_only);
            BOOST_CHECK(wallet.IsLocked(/*fForMixing=*/true));
        }
        BOOST_CHECK_MESSAGE(!wallet.ChangeWalletPassphrase(other, SecureString{"a new passphrase"}),
                            "a master key of " << size << " bytes changes the passphrase");
        BOOST_CHECK(WITH_LOCK(wallet.cs_wallet, return wallet.mapMasterKeys[0].vchCryptedKey == record.vchCryptedKey));
        BOOST_CHECK(wallet.Unlock(passphrase));
        BOOST_CHECK(!wallet.IsLocked());
        // fully unlocked, the wallet keeps its own key: the other passphrase's key is not the one it is unlocked with
        for (const bool for_mixing_only : {true, false}) {
            BOOST_CHECK_MESSAGE(!wallet.Unlock(other, for_mixing_only),
                                "fully unlocked, a master key of " << size << " bytes is taken: for mixing only " << for_mixing_only);
            BOOST_CHECK(!wallet.IsLocked());
        }
        BOOST_REQUIRE(wallet.Lock());
        BOOST_CHECK(wallet.Unlock(passphrase));
        BOOST_REQUIRE(wallet.Lock());
    }
}

// The same of an encrypted HD wallet with no other encrypted key: its keys are derived from the chain, none is kept as
// an encrypted key, and the key manager's check of a master key does not try the encrypted chain, so a wrong
// passphrase's key of another size unlocked it for mixing.
BOOST_AUTO_TEST_CASE(a_master_key_of_another_size_unlocks_no_encrypted_hd_wallet)
{
    gArgs.ForceSetArg("-keypool", "2");
    const SecureString passphrase{PASSPHRASE};
    const SecureString other{"another passphrase"};
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "hd-master-key-size-test", CreateDummyWalletDatabase());
    WITH_LOCK(wallet.cs_wallet, wallet.SetupLegacyScriptPubKeyMan());
    // HD before it is encrypted
    bilingual_str error;
    BOOST_REQUIRE(wallet.UpgradeToHD("", "", "", error));
    BOOST_REQUIRE(wallet.EncryptWallet(passphrase));
    BOOST_REQUIRE(wallet.Lock());
    // a record, tried first, that the other passphrase decrypts to a key of 47 bytes
    const size_t size{WALLET_CRYPTO_KEY_SIZE + 15};
    CMasterKey record;
    record.vchSalt.assign(WALLET_CRYPTO_SALT_SIZE, 0x11);
    CCrypter crypter;
    BOOST_REQUIRE(crypter.SetKeyFromPassphrase(other, record.vchSalt, record.nDeriveIterations, record.nDerivationMethod));
    BOOST_REQUIRE(crypter.Encrypt(CKeyingMaterial(size, 0x5a), record.vchCryptedKey));
    WITH_LOCK(wallet.cs_wallet, wallet.mapMasterKeys[0] = record);
    BOOST_CHECK_MESSAGE(!wallet.Unlock(other, /*fForMixingOnly=*/true),
                        "a master key of " << size << " bytes unlocks an encrypted HD wallet for mixing");
    BOOST_CHECK(wallet.IsLocked(/*fForMixing=*/true));
    BOOST_CHECK(wallet.Unlock(passphrase));
    BOOST_CHECK(!wallet.IsLocked());
}

// Such a wrong passphrase as a user may type it, one in about 256: it is looked for with the wallet's own master key
// record. It opens the wallet in neither mode, and it changes no passphrase: the record stays, and the wallet still opens
// with its passphrase and reads its seed.
BOOST_AUTO_TEST_CASE(a_wrong_passphrase_changes_no_passphrase_of_an_encrypted_hd_wallet)
{
    gArgs.ForceSetArg("-keypool", "2");
    const SecureString passphrase{PASSPHRASE};
    const SecureString next{"a new passphrase"};
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "hd-wrong-passphrase-test", CreateDummyWalletDatabase());
    WITH_LOCK(wallet.cs_wallet, wallet.SetupLegacyScriptPubKeyMan());
    bilingual_str error;
    BOOST_REQUIRE(wallet.UpgradeToHD("", "", "", error));
    LegacyScriptPubKeyMan& spk_man{*Assert(wallet.GetLegacyScriptPubKeyMan())};
    CHDChain chain;
    BOOST_REQUIRE(spk_man.GetHDChain(chain));
    const SecureVector seed{chain.GetSeed()};
    BOOST_REQUIRE(!seed.empty());
    const auto reads_its_seed = [&] {
        LOCK(wallet.cs_wallet); // before the key manager's own lock, as everywhere
        CHDChain decrypted;
        return spk_man.GetDecryptedHDChain(decrypted) && decrypted.GetSeed() == seed;
    };
    BOOST_REQUIRE(wallet.EncryptWallet(passphrase));
    BOOST_REQUIRE(wallet.Lock());

    // The wallet's master key encrypted again with one round of key derivation, to try many passphrases in a moment
    CMasterKey original, record;
    {
        LOCK(wallet.cs_wallet);
        BOOST_REQUIRE_EQUAL(wallet.mapMasterKeys.size(), 1U);
        CMasterKey& own{wallet.mapMasterKeys.begin()->second};
        original = own;
        CCrypter crypter;
        CKeyingMaterial master_key;
        BOOST_REQUIRE(crypter.SetKeyFromPassphrase(passphrase, own.vchSalt, own.nDeriveIterations, own.nDerivationMethod));
        BOOST_REQUIRE(crypter.Decrypt(own.vchCryptedKey, master_key));
        own.nDeriveIterations = 1;
        BOOST_REQUIRE(crypter.SetKeyFromPassphrase(passphrase, own.vchSalt, own.nDeriveIterations, own.nDerivationMethod));
        BOOST_REQUIRE(crypter.Encrypt(master_key, own.vchCryptedKey));
        record = own;
    }
    SecureString wrong;
    for (int i{0}; i < 20000 && wrong.empty(); ++i) { // none found: a chance of 10^-34
        const SecureString candidate{strprintf("wrong passphrase %d", i).c_str()};
        CCrypter crypter;
        CKeyingMaterial key;
        BOOST_REQUIRE(crypter.SetKeyFromPassphrase(candidate, record.vchSalt, record.nDeriveIterations, record.nDerivationMethod));
        if (crypter.Decrypt(record.vchCryptedKey, key)) wrong = candidate;
    }
    BOOST_REQUIRE(!wrong.empty());

    for (const bool for_mixing_only : {true, false}) {
        BOOST_CHECK_MESSAGE(!wallet.Unlock(wrong, for_mixing_only), "a wrong passphrase unlocks: for mixing only " << for_mixing_only);
        BOOST_CHECK(wallet.IsLocked(/*fForMixing=*/true));
    }
    BOOST_CHECK_MESSAGE(!wallet.ChangeWalletPassphrase(wrong, next), "a wrong passphrase changes the passphrase");
    const bool record_stays{WITH_LOCK(wallet.cs_wallet, return wallet.mapMasterKeys.begin()->second.vchCryptedKey == record.vchCryptedKey)};
    BOOST_CHECK(record_stays);
    BOOST_CHECK(wallet.IsLocked(/*fForMixing=*/true));
    BOOST_CHECK(!wallet.Unlock(next));
    BOOST_REQUIRE(wallet.Unlock(passphrase));
    BOOST_CHECK(reads_its_seed());

    // With the right passphrase the change is made (of the original record: the new number of rounds is reckoned from the
    // time the old one takes)
    BOOST_REQUIRE(wallet.Lock());
    WITH_LOCK(wallet.cs_wallet, wallet.mapMasterKeys.begin()->second = original);
    BOOST_REQUIRE(wallet.ChangeWalletPassphrase(passphrase, next));
    BOOST_CHECK(!wallet.Unlock(passphrase));
    BOOST_REQUIRE(wallet.Unlock(next));
    BOOST_CHECK(reads_its_seed());
}

// Unlocked for mixing only with a key that no check could refuse (a wallet with no encrypted key, and another master key
// record that a passphrase decrypts to a key of the right size), the wallet takes the right passphrase's key and is fully
// unlocked, as before; fully unlocked, it keeps its own key. Compared for an unlock for mixing only too (as Dash #7838
// does), the key the wallet is unlocked with would refuse the right passphrase until a lock.
BOOST_AUTO_TEST_CASE(a_mixing_unlock_with_another_key_gives_way_to_the_right_passphrase)
{
    enum Mode { LOCKED, MIXING_ONLY, FULL };
    const SecureString passphrase{PASSPHRASE};
    const SecureString other{"another passphrase"};
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "mixing-key-test", CreateDummyWalletDatabase());
    WITH_LOCK(wallet.cs_wallet, wallet.SetupLegacyScriptPubKeyMan());
    // blank: no key is made, and no chain
    wallet.SetWalletFlag(WALLET_FLAG_BLANK_WALLET);
    BOOST_REQUIRE(wallet.EncryptWallet(passphrase));
    BOOST_REQUIRE(wallet.Lock());
    const auto mode = [&] { return wallet.IsLocked(/*fForMixing=*/true) ? LOCKED : wallet.IsLocked() ? MIXING_ONLY : FULL; };
    // a record, tried first, that the other passphrase decrypts to another key of the right size
    CMasterKey record;
    record.vchSalt.assign(WALLET_CRYPTO_SALT_SIZE, 0x11);
    CCrypter crypter;
    BOOST_REQUIRE(crypter.SetKeyFromPassphrase(other, record.vchSalt, record.nDeriveIterations, record.nDerivationMethod));
    BOOST_REQUIRE(crypter.Encrypt(CKeyingMaterial(WALLET_CRYPTO_KEY_SIZE, 0x5a), record.vchCryptedKey));
    WITH_LOCK(wallet.cs_wallet, wallet.mapMasterKeys[0] = record);
    BOOST_REQUIRE(wallet.Unlock(other, /*fForMixingOnly=*/true));
    BOOST_REQUIRE_EQUAL(mode(), MIXING_ONLY);
    BOOST_CHECK_MESSAGE(wallet.Unlock(passphrase), "the right passphrase does not replace another key unlocked for mixing only");
    BOOST_CHECK_EQUAL(mode(), FULL);
    // fully unlocked, the wallet keeps its own key
    for (const bool for_mixing_only : {true, false}) {
        BOOST_CHECK(!wallet.Unlock(other, for_mixing_only));
        BOOST_CHECK_EQUAL(mode(), FULL);
    }
    BOOST_REQUIRE(wallet.Lock());
    BOOST_CHECK(wallet.Unlock(passphrase));
}

// A master key record whose ciphertext is not the length of an encrypted master key (the key and one block of padding)
// is passed over, not decrypted. Decrypting takes secure memory of the record's length, and for a damaged record over
// secure memory's largest allocation (256 KiB) it throws: a wrong passphrase, which tries every record, got an
// exception in place of a refusal. A fully unlocked wallet tries the records too, now that it checks the passphrase.
BOOST_AUTO_TEST_CASE(a_master_key_record_of_another_length_is_passed_over)
{
    enum Mode { LOCKED, MIXING_ONLY, FULL };
    enum Result { REFUSED, ACCEPTED, THREW };
    const SecureString passphrase{PASSPHRASE};
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "master-key-record-length-test", CreateDummyWalletDatabase());
    WITH_LOCK(wallet.cs_wallet, wallet.SetupLegacyScriptPubKeyMan());
    BOOST_REQUIRE(wallet.EncryptWallet(passphrase));
    BOOST_REQUIRE(wallet.Lock());
    const auto mode = [&] { return wallet.IsLocked(/*fForMixing=*/true) ? LOCKED : wallet.IsLocked() ? MIXING_ONLY : FULL; };
    {
        // a damaged record, tried after the wallet's own: its salt and its rounds, and a ciphertext over 256 KiB
        LOCK(wallet.cs_wallet);
        BOOST_REQUIRE_EQUAL(wallet.mapMasterKeys.size(), 1U);
        CMasterKey damaged{wallet.mapMasterKeys.begin()->second};
        damaged.vchCryptedKey.assign(256 * 1024 + 16, 0x5a);
        wallet.mapMasterKeys[wallet.mapMasterKeys.begin()->first + 1] = damaged;
    }
    const auto unlock = [&](const SecureString& with, bool for_mixing_only) {
        try {
            return wallet.Unlock(with, for_mixing_only) ? ACCEPTED : REFUSED;
        } catch (const std::exception&) {
            return THREW;
        }
    };
    for (const Mode start : {LOCKED, MIXING_ONLY, FULL}) {
        BOOST_REQUIRE(wallet.Lock());
        if (start != LOCKED) BOOST_REQUIRE(wallet.Unlock(passphrase, /*fForMixingOnly=*/start == MIXING_ONLY));
        BOOST_REQUIRE_EQUAL(mode(), start);
        for (const bool for_mixing_only : {false, true}) {
            const Result result{unlock(SecureString{"not the passphrase"}, for_mixing_only)};
            BOOST_CHECK_MESSAGE(result == REFUSED,
                                "a wrong passphrase gives " << result << " (0: refused, 1: accepted, 2: an exception): mode " << start
                                                            << " for mixing only " << for_mixing_only);
            BOOST_CHECK_EQUAL(mode(), start);
        }
        BOOST_CHECK(unlock(passphrase, /*for_mixing_only=*/false) == ACCEPTED);
        BOOST_CHECK_EQUAL(mode(), FULL);
    }
}

// Not fully unlocked, an HD wallet signs no message and no payload with its HD key, and throws nothing. Such a key is
// derived when it is read, from a chain only the master key decrypts: a full lock after the caller's check of the mode,
// before the signature, made SignMessage throw, which the GUI did not catch.
BOOST_AUTO_TEST_CASE(a_wallet_not_fully_unlocked_signs_with_no_hd_key_and_throws_nothing)
{
    gArgs.ForceSetArg("-keypool", "2");
    const SecureString passphrase{PASSPHRASE};
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "hd-signing-test", CreateDummyWalletDatabase());
    WITH_LOCK(wallet.cs_wallet, wallet.SetupLegacyScriptPubKeyMan());
    BOOST_REQUIRE(wallet.EncryptWallet(passphrase));
    BOOST_REQUIRE(wallet.Unlock(passphrase));
    bilingual_str error;
    BOOST_REQUIRE(wallet.UpgradeToHD("", "", passphrase, error));
    BOOST_REQUIRE(wallet.IsHDEnabled());
    LegacyScriptPubKeyMan* const spk_man{wallet.GetLegacyScriptPubKeyMan()};
    BOOST_REQUIRE(spk_man);
    CPubKey pubkey;
    {
        LOCK2(wallet.cs_wallet, spk_man->cs_KeyStore);
        WalletBatch batch(wallet.GetDatabase());
        pubkey = spk_man->GenerateNewKey(batch, /*nAccountIndex=*/0, /*fInternal=*/false);
    }
    const PKHash address{pubkey};
    CHDChain chain;
    BOOST_REQUIRE(spk_man->HaveHDKey(ToKeyID(address), chain));
    // A spend of a coin paid to that key, as a PSBT that carries the coin.
    CMutableTransaction funding;
    funding.vin.emplace_back(COutPoint(uint256::ONE, 0));
    funding.vout.emplace_back(COIN, GetScriptForDestination(address));
    const CTransactionRef funding_tx{MakeTransactionRef(funding)};
    CMutableTransaction spend;
    spend.vin.emplace_back(COutPoint(funding_tx->GetHash(), 0));
    spend.vout.emplace_back(COIN / 2, GetScriptForDestination(address));
    PartiallySignedTransaction spend_psbt(spend);
    spend_psbt.inputs[0].non_witness_utxo = funding_tx;
    const auto fill_and_sign = [&] {
        PartiallySignedTransaction psbt{spend_psbt};
        bool complete{false};
        size_t n_signed{99};
        TransactionError result{TransactionError::MISSING_INPUTS};
        BOOST_CHECK_NO_THROW(result = wallet.FillPSBT(psbt, complete, SIGHASH_ALL, /*sign=*/true, /*bip32derivs=*/false, &n_signed));
        BOOST_CHECK(result == TransactionError::OK);
        // None counts as signed unless the input was (r2/R8): the multisig window would report a signature not made.
        // Signed() reads a partial signature too, which complete does not (r3/R17).
        BOOST_CHECK_EQUAL(n_signed > 0, Signed(psbt));
        BOOST_CHECK_EQUAL(complete, Signed(psbt));
        return Signed(psbt);
    };
    // Asked not to sign, the wallet still says it could: the estimate is the base's.
    const auto could_sign = [&] {
        PartiallySignedTransaction psbt{spend_psbt};
        bool complete{false};
        size_t n_could_sign{0};
        BOOST_CHECK(wallet.FillPSBT(psbt, complete, SIGHASH_ALL, /*sign=*/false, /*bip32derivs=*/false, &n_could_sign) == TransactionError::OK);
        BOOST_CHECK(!complete);
        return n_could_sign > 0;
    };

    for (const bool mixing : {false, true}) {
        BOOST_TEST_CONTEXT((mixing ? "locked back to mixing and staking" : "locked"))
        {
            BOOST_REQUIRE(wallet.Lock());
            BOOST_REQUIRE(wallet.Unlock(passphrase));
            BOOST_REQUIRE(wallet.Lock(/*fAllowMixing=*/mixing));
            std::string message_signature;
            SigningResult result{SigningResult::OK};
            BOOST_CHECK_NO_THROW(result = wallet.SignMessage("message", address, message_signature));
            BOOST_CHECK(result == SigningResult::PRIVATE_KEY_NOT_AVAILABLE);
            BOOST_CHECK(message_signature.empty());
            std::vector<unsigned char> payload_signature;
            bool payload_signed{true};
            BOOST_CHECK_NO_THROW(payload_signed = wallet.SignSpecialTxPayload(uint256::ONE, ToKeyID(address), payload_signature));
            BOOST_CHECK(!payload_signed);
            BOOST_CHECK(payload_signature.empty());
            BOOST_CHECK(!fill_and_sign()); // filled in, unsigned
            BOOST_CHECK(could_sign());
        }
    }
    BOOST_REQUIRE(wallet.Lock());
    BOOST_REQUIRE(wallet.Unlock(passphrase));
    std::string message_signature;
    BOOST_CHECK(wallet.SignMessage("message", address, message_signature) == SigningResult::OK);
    BOOST_CHECK(!message_signature.empty());
    std::vector<unsigned char> payload_signature;
    BOOST_CHECK(wallet.SignSpecialTxPayload(uint256::ONE, ToKeyID(address), payload_signature));
    BOOST_CHECK(fill_and_sign()); // fully unlocked: signed, so the checks above can tell
}

// The time walletpassphrase gives ends when the GUI locks the wallet: the timer does nothing once the time has been taken
// away, and an unlock for staking after that stays. Going back from a full unlock to mixing and staking only, at the end
// of one action in the GUI, leaves the time as it is.
BOOST_AUTO_TEST_CASE(a_lock_in_the_gui_ends_the_unlock_time)
{
    const EncryptedWalletWithCoin setup = MakeEncryptedWalletWithCoin(m_node, "pos-unlock-time-test");
    CWallet& wallet = *setup.wallet;
    const std::unique_ptr<interfaces::Wallet> iwallet = interfaces::MakeWallet(setup.wallet);
    const auto relock_time = [&] { return WITH_LOCK(wallet.cs_wallet, return wallet.nRelockTime); };
    const int64_t until{GetTime() + 60};
    BOOST_REQUIRE(wallet.Unlock(PASSPHRASE));
    WITH_LOCK(wallet.cs_wallet, wallet.nRelockTime = until);

    BOOST_CHECK(iwallet->lock(/*fAllowMixing=*/true));
    BOOST_CHECK(wallet.IsLocked() && !wallet.IsLocked(/*fForMixing=*/true));
    BOOST_CHECK_EQUAL(relock_time(), until);

    BOOST_CHECK(iwallet->lock(/*fAllowMixing=*/false));
    BOOST_CHECK(wallet.IsLocked(/*fForMixing=*/true));
    BOOST_CHECK_EQUAL(relock_time(), 0);
}

// The signing guard reads the mode under the wallet lock, which unlocking takes too. The wallet is
// locked when the call starts and is unlocked for mixing only while the call waits for that lock:
// the call signs nothing.
BOOST_AUTO_TEST_CASE(fillpsbt_reads_the_mode_under_the_wallet_lock)
{
    const EncryptedWalletWithCoin setup = MakeEncryptedWalletWithCoin(m_node, "pos-fillpsbt-race-test");
    CWallet& wallet = *setup.wallet;

    ChangeWhileHeld change(wallet, [&] { return wallet.Unlock(PASSPHRASE, /*fForMixingOnly=*/true); });
    auto call = std::async(std::launch::async, [&] {
        PartiallySignedTransaction psbt{setup.psbt};
        bool complete{true};
        const TransactionError err = wallet.FillPSBT(psbt, complete, SIGHASH_ALL, /*sign=*/true, /*bip32derivs=*/false);
        return err == TransactionError::OK && !complete && !Signed(psbt);
    });
    BOOST_REQUIRE(change.Go());
    BOOST_CHECK(call.get());
    BOOST_CHECK(wallet.IsLocked());
    BOOST_CHECK(!wallet.IsLocked(/*fForMixing=*/true));
}

// The strict lock check reads the mode and the key together, under the wallet lock. The wallet is
// fully unlocked when the check starts, and is locked and unlocked for mixing only while the check
// waits for that lock: it reports the wallet locked. Read apart, it saw the old mode and the new key,
// and called a wallet unlocked for mixing only fully unlocked.
BOOST_AUTO_TEST_CASE(strict_lock_check_reads_mode_and_key_together)
{
    const EncryptedWalletWithCoin setup = MakeEncryptedWalletWithCoin(m_node, "pos-strict-check-race-test");
    CWallet& wallet = *setup.wallet;
    BOOST_REQUIRE(wallet.Unlock(PASSPHRASE));
    BOOST_REQUIRE(!wallet.IsLocked());

    ChangeWhileHeld change(wallet, [&] { return wallet.Lock() && wallet.Unlock(PASSPHRASE, /*fForMixingOnly=*/true); });
    auto check = std::async(std::launch::async, [&] { return wallet.IsLocked(); });
    BOOST_REQUIRE(change.Go());
    BOOST_CHECK(check.get());
    BOOST_CHECK(!wallet.IsLocked(/*fForMixing=*/true));
}

// A strict lock check reads the mode and the key together, under the wallet lock, and the private
// export it guards runs under the same lock. The wallet is fully unlocked when listdescriptors
// starts, and is locked and unlocked for mixing only while the call waits for that lock: the call
// refuses. Read apart, the check saw the old mode and the new key, and the keys went out.
BOOST_AUTO_TEST_CASE(private_descriptor_export_reads_the_mode_under_the_wallet_lock)
{
    const EncryptedWalletWithCoin setup = MakeEncryptedWalletWithCoin(m_node, "pos-listdescriptors-race-test");
    CWallet& wallet = *setup.wallet;
    BOOST_REQUIRE(wallet.Unlock(PASSPHRASE));
    AddWallet(setup.wallet);

    JSONRPCRequest request;
    request.context = CoreContext{m_node};
    request.URI = "/wallet/" + wallet.GetName();
    request.params.setArray();
    request.params.push_back(true);

    {
        ChangeWhileHeld change(wallet, [&] { return wallet.Lock() && wallet.Unlock(PASSPHRASE, /*fForMixingOnly=*/true); });
        auto call = std::async(std::launch::async, [&]() -> std::string {
            try {
                ::listdescriptors().HandleRequest(request);
                return "exported";
            } catch (const UniValue& error) {
                return find_value(error, "message").get_str();
            }
        });
        BOOST_REQUIRE(change.Go());
        BOOST_CHECK_EQUAL(call.get(), "Error: Please enter the wallet passphrase with walletpassphrase first.");
    }
    BOOST_CHECK(wallet.IsLocked());
    BOOST_CHECK(!wallet.IsLocked(/*fForMixing=*/true));
    RemoveWallet(setup.wallet, std::nullopt);
}

// The coinstake descriptors are collected under the wallet lock the locked check reads under. The
// wallet is unlocked for mixing only when the call starts and is fully locked while the call waits
// for that lock: the call refuses and registers nothing, rather than reporting success with no
// descriptor registered.
BOOST_AUTO_TEST_CASE(coinstake_descriptors_read_the_lock_under_the_wallet_lock)
{
    const EncryptedWalletWithCoin setup = MakeEncryptedWalletWithCoin(m_node, "pos-descriptor-race-test");
    CWallet& wallet = *setup.wallet;
    BOOST_REQUIRE(wallet.Unlock(PASSPHRASE, /*fForMixingOnly=*/true));
    const size_t managers{WITH_LOCK(wallet.cs_wallet, return wallet.GetAllScriptPubKeyMans().size())};

    ChangeWhileHeld change(wallet, [&] { return wallet.Lock(); });
    auto call = std::async(std::launch::async, [&] { return EnsureCoinstakeDescriptors(wallet); });
    BOOST_REQUIRE(change.Go());
    BOOST_CHECK(!call.get());
    BOOST_CHECK_EQUAL(WITH_LOCK(wallet.cs_wallet, return wallet.GetAllScriptPubKeyMans().size()), managers);
}

// How many wallets are switched on and how many of them stake: whichever they are. The list is not waited for.
BOOST_AUTO_TEST_CASE(staking_wallet_counts)
{
    std::vector<std::shared_ptr<CWallet>> wallets;
    for (const char* name : {"pos-count-a", "pos-count-b"}) {
        wallets.push_back(std::make_shared<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), name, CreateDummyWalletDatabase()));
        AddWallet(wallets.back());
    }
    struct Cleanup {
        std::vector<std::shared_ptr<CWallet>>& wallets;
        ~Cleanup()
        {
            for (auto& wallet : wallets) RemoveWallet(wallet, std::nullopt);
            MultiwalletInitialize();
        }
    } cleanup{wallets};
    MultiwalletInitialize();
    const auto check = [](int switched_on, int staking) {
        const std::optional<StakingWalletCounts> counts{TryCountStakingWallets()};
        return counts && counts->switched_on == switched_on && counts->staking == staking;
    };
    BOOST_CHECK(check(0, 0));
    for (const auto& wallet : wallets) BOOST_REQUIRE(SetWalletStaking(wallet->GetName(), true));
    BOOST_CHECK(check(2, 0));

    for (size_t staking{0}; staking < wallets.size(); ++staking) {
        CWallet& one{*wallets[staking]};
        CWallet& other{*wallets[1 - staking]};
        for (const int reason : {NOT_STAKING, NOT_STAKING_LOCKED, NOT_STAKING_BALANCE, NOT_STAKING_DEPTH}) {
            other.m_is_staking = reason;
            one.m_is_staking = IS_STAKING;
            BOOST_CHECK(check(2, 1));
            one.m_is_staking = reason;
            BOOST_CHECK(check(2, 0));
        }
        one.m_is_staking = IS_STAKING;
        BOOST_REQUIRE(!SetWalletStaking(one.GetName(), false));
        const bool switched_off_does_not_count{check(1, 0)};
        BOOST_CHECK(switched_off_does_not_count);
        BOOST_REQUIRE(SetWalletStaking(one.GetName(), true));
        BOOST_CHECK(check(2, 1));
        one.m_is_staking = NOT_STAKING;
    }

    // While another thread has the list, there is no answer, at once
    std::promise<void> locked, release;
    auto holder = std::async(std::launch::async, [&] {
        LOCK(stakable_mutex);
        locked.set_value();
        release.get_future().wait_for(std::chrono::seconds{20});
    });
    locked.get_future().wait();
    const auto begun{std::chrono::steady_clock::now()};
    const bool no_answer{!TryCountStakingWallets()};
    const bool did_not_wait{no_answer && std::chrono::steady_clock::now() - begun < std::chrono::seconds{10}};
    release.set_value();
    holder.wait();
    BOOST_CHECK(did_not_wait);
    BOOST_CHECK(check(2, 0));
}

BOOST_AUTO_TEST_SUITE_END()
