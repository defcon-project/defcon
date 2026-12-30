// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <bls/bls.h>
#include <chain.h>
#include <chainparams.h>
#include <coinjoin/common.h>
#include <coinjoin/options.h>
#include <consensus/amount.h>
#include <core_io.h>
#include <dbwrapper.h>
#include <evo/deterministicmns.h>
#include <evo/evodb.h>
#include <interfaces/chain.h>
#include <key.h>
#include <key_io.h>
#include <merkleblock.h>
#include <node/blockstorage.h>
#include <node/context.h>
#include <pos/stake.h>
#include <primitives/block.h>
#include <primitives/transaction.h>
#include <rpc/request.h>
#include <rpc/util.h>
#include <script/descriptor.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/standard.h>
#include <span.h>
#include <streams.h>
#include <support/allocators/secure.h>
#include <support/lockedpool.h>
#include <sync.h>
#include <test/util/setup_common.h>
#include <uint256.h>
#include <univalue.h>
#include <util/strencodings.h>
#include <util/translation.h>
#include <validation.h>
#include <validationinterface.h>
#include <version.h>
#include <wallet/coincontrol.h>
#include <wallet/crypter.h>
#include <wallet/db.h>
#include <wallet/hdchain.h>
#include <wallet/scriptpubkeyman.h>
#include <wallet/wallet.h>
#include <wallet/walletdb.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
// The transactions whose record the wallet database refuses to write, as a full or failing disk refuses a write.
class TxWriteFault
{
    Mutex m_mutex;
    std::set<uint256> m_refused GUARDED_BY(m_mutex);
    std::optional<std::string> m_refused_type GUARDED_BY(m_mutex); //!< and every record of this type
    bool m_takes_refused GUARDED_BY(m_mutex){false};               //!< whether it writes them all the same, and only says that it has not
    bool m_unreadable GUARDED_BY(m_mutex){false};                  //!< whether it does not read them either
    std::optional<std::string> m_unerasable GUARDED_BY(m_mutex);   //!< the type of the records that it does not erase
    int m_refusals GUARDED_BY(m_mutex){0};

    static bool OfType(const CDataStream& key, const std::optional<std::string>& wanted)
    {
        if (!wanted) return false;
        std::string type;
        CDataStream{key} >> type; // every key begins with it
        return type == *wanted;
    }
    bool OfRefusedType(const CDataStream& key) const EXCLUSIVE_LOCKS_REQUIRED(m_mutex) { return OfType(key, m_refused_type); }

public:
    void Refuse(const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex)
    {
        LOCK(m_mutex);
        m_refused.insert(hash);
    }
    void Accept(const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex)
    {
        LOCK(m_mutex);
        m_refused.erase(hash);
    }
    void RefuseType(const std::optional<std::string>& type, bool take = false, bool unreadable = false) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex)
    {
        LOCK(m_mutex);
        m_refused_type = type;
        m_takes_refused = take;
        m_unreadable = unreadable;
    }
    bool Unreadable(const CDataStream& key) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex) { return WITH_LOCK(m_mutex, return m_unreadable && OfRefusedType(key)); }
    bool TakesRefused() EXCLUSIVE_LOCKS_REQUIRED(!m_mutex) { return WITH_LOCK(m_mutex, return m_takes_refused); }
    int Refusals() EXCLUSIVE_LOCKS_REQUIRED(!m_mutex) { return WITH_LOCK(m_mutex, return m_refusals); }
    void RefuseErase(const std::optional<std::string>& type) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex) { WITH_LOCK(m_mutex, m_unerasable = type); }
    bool RefusesErase(const CDataStream& key) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex)
    {
        LOCK(m_mutex);
        if (!OfType(key, m_unerasable)) return false;
        ++m_refusals;
        return true;
    }
    //! Whether `key` is the record of a refused transaction, as WalletBatch::WriteTx names it, or of the refused type;
    //! counts the refusal.
    bool Refuses(const CDataStream& key) EXCLUSIVE_LOCKS_REQUIRED(!m_mutex)
    {
        LOCK(m_mutex);
        if (OfRefusedType(key)) {
            ++m_refusals;
            return true;
        }
        for (const uint256& hash : m_refused) {
            CDataStream record(SER_DISK, CLIENT_VERSION);
            record << std::make_pair(DBKeys::TX, hash);
            if (record.size() == key.size() && std::equal(record.begin(), record.end(), key.begin())) {
                ++m_refusals;
                return true;
            }
        }
        return false;
    }
};

// A key or a value that is serialized already: written and read as it is.
struct RawRecord {
    std::vector<std::byte> bytes;

    RawRecord() = default;
    explicit RawRecord(const CDataStream& stream) : bytes(stream.begin(), stream.end()) {}
    template <typename Stream> void Serialize(Stream& s) const { s.write(Span<const std::byte>{bytes.data(), bytes.size()}); }
    template <typename Stream> void Unserialize(Stream& s)
    {
        bytes.resize(s.size());
        s.read(Span<std::byte>{bytes.data(), bytes.size()});
    }
};

// The real database's batch, except that it refuses to write or to erase the records TxWriteFault names.
class FaultyBatch : public DatabaseBatch
{
    const std::unique_ptr<DatabaseBatch> m_real;
    const std::shared_ptr<TxWriteFault> m_fault;

    bool ReadKey(CDataStream&& key, CDataStream& value) override
    {
        if (m_fault->Unreadable(key)) return false;
        RawRecord found;
        if (!m_real->Read(RawRecord{key}, found)) return false;
        value.clear();
        value.write(Span<const std::byte>{found.bytes.data(), found.bytes.size()});
        return true;
    }
    bool WriteKey(CDataStream&& key, CDataStream&& value, bool overwrite = true) override
    {
        const bool refused{m_fault->Refuses(key)};
        if (refused && !m_fault->TakesRefused()) return false;
        return m_real->Write(RawRecord{key}, RawRecord{value}, overwrite) && !refused;
    }
    bool EraseKey(CDataStream&& key) override { return !m_fault->RefusesErase(key) && m_real->Erase(RawRecord{key}); }
    bool HasKey(CDataStream&& key) override { return m_real->Exists(RawRecord{key}); }

public:
    FaultyBatch(std::unique_ptr<DatabaseBatch> real, std::shared_ptr<TxWriteFault> fault) : m_real{std::move(real)}, m_fault{std::move(fault)} {}

    void Flush() override { m_real->Flush(); }
    void Close() override { m_real->Close(); }
    bool StartCursor() override { return m_real->StartCursor(); }
    bool ReadAtCursor(CDataStream& key, CDataStream& value, bool& complete) override { return m_real->ReadAtCursor(key, value, complete); }
    void CloseCursor() override { m_real->CloseCursor(); }
    bool TxnBegin() override { return m_real->TxnBegin(); }
    bool TxnCommit() override { return m_real->TxnCommit(); }
    bool TxnAbort() override { return m_real->TxnAbort(); }
};

// The real wallet database behind batches that can refuse a write.
class FaultyDatabase : public WalletDatabase
{
    const std::unique_ptr<WalletDatabase> m_real;
    const std::shared_ptr<TxWriteFault> m_fault;

public:
    FaultyDatabase(std::unique_ptr<WalletDatabase> real, std::shared_ptr<TxWriteFault> fault) : m_real{std::move(real)}, m_fault{std::move(fault)} {}

    void Open() override { m_real->Open(); }
    void AddRef() override { m_real->AddRef(); }
    void RemoveRef() override { m_real->RemoveRef(); }
    bool Rewrite(const char* skip = nullptr) override { return m_real->Rewrite(skip); }
    bool Backup(const std::string& dest) const override { return m_real->Backup(dest); }
    void Flush() override { m_real->Flush(); }
    void Close() override { m_real->Close(); }
    bool PeriodicFlush() override { return m_real->PeriodicFlush(); }
    void IncrementUpdateCounter() override
    {
        ++nUpdateCounter;
        m_real->IncrementUpdateCounter();
    }
    void ReloadDbEnv() override { m_real->ReloadDbEnv(); }
    std::string Filename() override { return m_real->Filename(); }
    std::string Format() override { return m_real->Format(); }
    std::unique_ptr<DatabaseBatch> MakeBatch(bool flush_on_close = true) override
    {
        return std::make_unique<FaultyBatch>(m_real->MakeBatch(flush_on_close), m_fault);
    }
    bool SupportsAutoBackup() override { return m_real->SupportsAutoBackup(); }
};

// DIP0003 active from the next block on (regtest activates it at 432): every block connected from here on stores a
// masternode list diff, which the wallet's own block processing reads (AddToWallet -> LockProTxCoins ->
// listMNCollaterials -> GetListForBlock(tip)). As the EvoDB tests' TestChainDIP3Setup: the fixture checks its
// chain against a regtest checkpoint, which exists for 430 blocks, so the 431st is mined here.
struct WalletDIP3ChainSetup : public TestChainSetup {
    WalletDIP3ChainSetup() : TestChainSetup(430) { CreateAndProcessBlock({}, coinbaseKey); }
};

// As wallet_tests.cpp loads and unloads a wallet on the test data directory: the wallet file persists between the
// two, so a second load reads what the first recorded, as a restart does. With `fault`, the wallet's database
// refuses the writes that it names.
std::shared_ptr<CWallet> LoadTestWallet(NodeContext& node, std::shared_ptr<TxWriteFault> fault = nullptr)
{
    DatabaseOptions options;
    DatabaseStatus status;
    bilingual_str error;
    std::vector<bilingual_str> warnings;
    auto database = MakeWalletDatabase("", options, status, error);
    BOOST_REQUIRE_MESSAGE(database, error.original);
    if (fault) database = std::make_unique<FaultyDatabase>(std::move(database), std::move(fault));
    auto wallet = CWallet::Create(node.chain.get(), node.coinjoin_loader.get(), "", std::move(database), options.create_flags, error, warnings);
    BOOST_REQUIRE_MESSAGE(wallet, error.original);
    AddWallet(wallet);
    return wallet;
}

void UnloadTestWallet(std::shared_ptr<CWallet>&& wallet)
{
    std::vector<bilingual_str> warnings;
    SyncWithValidationInterfaceQueue();
    wallet->m_chain_notifications_handler.reset();
    RemoveWallet(wallet, std::nullopt, warnings);
    UnloadWallet(std::move(wallet));
}

void AddKey(CWallet& wallet, const CKey& key)
{
    auto spk_man = wallet.GetOrCreateLegacyScriptPubKeyMan();
    LOCK2(wallet.cs_wallet, spk_man->cs_KeyStore);
    BOOST_REQUIRE(spk_man->AddKeyPubKey(key, key.GetPubKey()));
}

// The best block the wallet has recorded on disk: where its next start rescans from.
uint256 RecordedBestBlock(CWallet& wallet)
{
    CBlockLocator locator;
    BOOST_REQUIRE(WalletBatch(wallet.GetDatabase()).ReadBestBlock(locator));
    BOOST_REQUIRE(!locator.vHave.empty());
    return locator.vHave.front();
}

// Whether the wallet's database holds a record of the transaction, and whether that record says "conflicted": what
// a start would load, whatever the wallet holds in memory.
bool Stored(CWallet& wallet, const uint256& hash)
{
    return wallet.GetDatabase().MakeBatch()->Exists(std::make_pair(DBKeys::TX, hash));
}

bool StoredAsConflicted(CWallet& wallet, const uint256& hash)
{
    CWalletTx stored(nullptr /* wallet */, nullptr /* tx */);
    BOOST_REQUIRE(wallet.GetDatabase().MakeBatch()->Read(std::make_pair(DBKeys::TX, hash), stored));
    return stored.isConflicted();
}

const CBlockIndex* Tip(ChainstateManager& chainman) { return WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()); }
CBlockLocator Locator(ChainstateManager& chainman) { return WITH_LOCK(::cs_main, return chainman.ActiveChain().GetLocator()); }

// A signed transaction that spends the first output of `from` (paid to `key`) to `pay_to`.
CMutableTransaction SpendFirstOutput(const CTransactionRef& from, const CKey& key, const CScript& pay_to)
{
    CMutableTransaction spend;
    spend.vin.emplace_back(COutPoint(from->GetHash(), 0));
    spend.vout.emplace_back(from->vout[0].nValue, pay_to);
    FillableSigningProvider keystore;
    BOOST_REQUIRE(keystore.AddKey(key));
    BOOST_REQUIRE(SignSignature(keystore, *from, spend, 0, SIGHASH_ALL));
    return spend;
}

// A wallet with a faulty database that holds an unconfirmed parent and its child, and a block that confirms another
// spend of the parent's input: both become conflicted, and the database refuses the new record of one of them.
struct RefusedConflict {
    std::shared_ptr<TxWriteFault> fault{std::make_shared<TxWriteFault>()};
    std::shared_ptr<CWallet> wallet;
    uint256 parent;
    uint256 child;
    uint256 refused;
    CBlock block_a; //!< the last block before the conflict: the best block the wallet has recorded
    CBlock block_b; //!< the block with the conflicting spend
    int height_a{0};

    RefusedConflict(WalletDIP3ChainSetup& setup, bool refuse_child)
    {
        auto& chainman = *Assert(setup.m_node.chainman);
        wallet = LoadTestWallet(setup.m_node, fault);
        // The notifications are delivered by hand, one block at a time.
        SyncWithValidationInterfaceQueue();
        wallet->m_chain_notifications_handler.reset();
        AddKey(*wallet, setup.coinbaseKey);

        block_a = setup.CreateAndProcessBlock({}, setup.coinbaseKey);
        SyncWithValidationInterfaceQueue();
        height_a = Tip(chainman)->nHeight;
        wallet->blockConnected(block_a, height_a);
        wallet->chainStateFlushed(Locator(chainman));
        BOOST_REQUIRE_EQUAL(RecordedBestBlock(*wallet), block_a.GetHash());

        // The wallet's spend of a mature coinbase and a spend of that, both unconfirmed, and the spend of the same
        // coinbase that a block confirms.
        CKey other;
        other.MakeNewKey(true);
        const CScript to_other{GetScriptForDestination(PKHash(other.GetPubKey()))};
        const CTransactionRef parent_tx = MakeTransactionRef(SpendFirstOutput(setup.m_coinbase_txns[0], setup.coinbaseKey, to_other));
        const CTransactionRef child_tx = MakeTransactionRef(SpendFirstOutput(parent_tx, other, to_other));
        const CMutableTransaction confirmed = SpendFirstOutput(setup.m_coinbase_txns[0], setup.coinbaseKey, GetScriptForRawPubKey(setup.coinbaseKey.GetPubKey()));
        parent = parent_tx->GetHash();
        child = child_tx->GetHash();
        refused = refuse_child ? child : parent;
        BOOST_REQUIRE(parent != confirmed.GetHash());
        BOOST_REQUIRE(wallet->AddToWallet(parent_tx, {}) != nullptr);
        BOOST_REQUIRE(wallet->AddToWallet(child_tx, {}) != nullptr);

        block_b = setup.CreateAndProcessBlock({confirmed}, setup.coinbaseKey);
        SyncWithValidationInterfaceQueue();
        BOOST_REQUIRE_EQUAL(Tip(chainman)->GetBlockHash(), block_b.GetHash());
        fault->Refuse(refused);
        wallet->blockConnected(block_b, Tip(chainman)->nHeight);
        BOOST_CHECK_EQUAL(fault->Refusals(), 1);
        // In memory both are conflicted; in the database only the one whose record was written.
        BOOST_CHECK(Conflicted(parent));
        BOOST_CHECK(Conflicted(child));
        BOOST_CHECK_EQUAL(StoredAsConflicted(*wallet, parent), refused != parent);
        BOOST_CHECK_EQUAL(StoredAsConflicted(*wallet, child), refused != child);
        // The flush that follows must not record the block.
        wallet->chainStateFlushed(Locator(chainman));
        BOOST_CHECK_EQUAL(RecordedBestBlock(*wallet), block_a.GetHash());
    }

    bool Conflicted(const uint256& hash)
    {
        LOCK(wallet->cs_wallet);
        const CWalletTx* wtx = wallet->GetWalletTx(hash);
        BOOST_REQUIRE(wtx != nullptr);
        return wtx->isConflicted();
    }

    // The wallet loaded again as a start loads it, on a database that writes.
    void Reload(NodeContext& node)
    {
        UnloadTestWallet(std::move(wallet));
        wallet = LoadTestWallet(node);
    }
};

// The wallet's transaction S, confirmed by a block that is delivered to the wallet by hand: it spends a mature coinbase
// into X (output 0, a quarter of it) and Y (output 1, the rest), both outputs of the wallet.
CTransactionRef ConfirmTwoOutputs(WalletDIP3ChainSetup& setup, CWallet& wallet)
{
    auto& chainman = *Assert(setup.m_node.chainman);
    const CTransactionRef& coinbase{setup.m_coinbase_txns[0]};
    const CAmount value{coinbase->vout[0].nValue};
    const CScript mine{GetScriptForDestination(PKHash(setup.coinbaseKey.GetPubKey()))};
    CMutableTransaction s;
    s.vin.emplace_back(COutPoint(coinbase->GetHash(), 0));
    s.vout.emplace_back(value / 4, mine);
    s.vout.emplace_back(value - value / 4, mine);
    FillableSigningProvider keystore;
    BOOST_REQUIRE(keystore.AddKey(setup.coinbaseKey));
    BOOST_REQUIRE(SignSignature(keystore, *coinbase, s, 0, SIGHASH_ALL));
    const CBlock block = setup.CreateAndProcessBlock({s}, setup.coinbaseKey);
    SyncWithValidationInterfaceQueue();
    BOOST_REQUIRE_EQUAL(Tip(chainman)->GetBlockHash(), block.GetHash());
    wallet.blockConnected(block, Tip(chainman)->nHeight);
    return MakeTransactionRef(s);
}
} // namespace

RPCHelpMan importprunedfunds();

BOOST_FIXTURE_TEST_SUITE(wallet_storage_error_tests, WalletDIP3ChainSetup)

// A block the wallet could not process to the end must be rescanned by the next start. The wallet's own block
// processing reads the masternode list history (the collateral check in AddToWallet); a storage error there leaves
// blockConnected by exception before the transaction is written, the node stops in order, and the shutdown's forced
// flush still reaches chainStateFlushed. Had that recorded the tip, the next start would have found nothing to
// rescan and the transaction would have stayed lost. The error is planted as the EvoDB tests plant theirs: the
// block's list diff is erased from the database, and a manager with empty caches reads it.
BOOST_AUTO_TEST_CASE(a_block_the_wallet_could_not_process_is_rescanned_on_the_next_start)
{
    auto& chainman = *Assert(m_node.chainman);
    auto& evodb = *Assert(m_node.evodb);
    auto wallet = LoadTestWallet(m_node);
    // The notifications are delivered by hand below, so that the planted error meets the wallet on this thread.
    SyncWithValidationInterfaceQueue();
    wallet->m_chain_notifications_handler.reset();
    AddKey(*wallet, coinbaseKey);

    const auto tip = [&] { return WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()); };
    const auto locator = [&] { return WITH_LOCK(::cs_main, return chainman.ActiveChain().GetLocator()); };

    // A block processed to the end: the flush records it.
    const CBlock block_a = CreateAndProcessBlock({}, coinbaseKey);
    SyncWithValidationInterfaceQueue();
    const int height_a = tip()->nHeight;
    BOOST_REQUIRE_EQUAL(tip()->GetBlockHash(), block_a.GetHash());
    wallet->blockConnected(block_a, height_a);
    wallet->chainStateFlushed(locator());
    BOOST_CHECK_EQUAL(RecordedBestBlock(*wallet), block_a.GetHash());
    {
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(wallet->GetWalletTx(block_a.vtx[0]->GetHash()) != nullptr);
    }

    // The next block's list diff is missing when the wallet reads the history: the processing fails before the
    // coinbase is written, and the flush that follows must not record this block.
    const CBlock block_b = CreateAndProcessBlock({}, coinbaseKey);
    SyncWithValidationInterfaceQueue();
    const int height_b = tip()->nHeight;
    BOOST_REQUIRE_EQUAL(tip()->GetBlockHash(), block_b.GetHash());
    BOOST_REQUIRE(evodb.CommitRootTransaction());
    const auto diff_key = std::make_pair(CDeterministicMNManager::ListDiffDbKey(), block_b.GetHash());
    CDeterministicMNListDiff diff_b;
    BOOST_REQUIRE(evodb.GetRawDB().Read(diff_key, diff_b));
    BOOST_REQUIRE(evodb.GetRawDB().Erase(diff_key));
    auto fresh_dmnman = std::make_unique<CDeterministicMNManager>(chainman.ActiveChainstate(), evodb);
    std::swap(m_node.dmnman, fresh_dmnman); // the node's own manager, with its caches, waits in fresh_dmnman
    BOOST_CHECK_THROW(wallet->blockConnected(block_b, height_b), dbwrapper_error);
    wallet->chainStateFlushed(locator());
    BOOST_CHECK_EQUAL(RecordedBestBlock(*wallet), block_a.GetHash());

    // The history repaired and the node's manager back, the wallet is loaded again as a start loads it: the
    // recorded best block is the earlier one, so the rescan covers the block that failed, and its coinbase is found.
    BOOST_REQUIRE(evodb.GetRawDB().Write(diff_key, diff_b));
    std::swap(m_node.dmnman, fresh_dmnman);
    fresh_dmnman.reset();
    UnloadTestWallet(std::move(wallet));
    wallet = LoadTestWallet(m_node);
    {
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(wallet->GetWalletTx(block_a.vtx[0]->GetHash()) != nullptr);
        BOOST_CHECK(wallet->GetWalletTx(block_b.vtx[0]->GetHash()) != nullptr);
        BOOST_CHECK_EQUAL(wallet->GetLastBlockHash(), block_b.GetHash());
    }
    BOOST_CHECK_EQUAL(RecordedBestBlock(*wallet), block_b.GetHash());
    UnloadTestWallet(std::move(wallet));
}

// A transaction the wallet could not save must be found again by the next start. When the database refuses a
// transaction's record, the block notification still returns in order, with the transaction in memory only. Had a
// later flush recorded the tip, the next start would have had nothing to rescan, and the transaction would have
// been missing from the wallet from then on.
BOOST_AUTO_TEST_CASE(a_transaction_the_wallet_could_not_save_is_rescanned_on_the_next_start)
{
    auto& chainman = *Assert(m_node.chainman);
    const auto fault = std::make_shared<TxWriteFault>();
    auto wallet = LoadTestWallet(m_node, fault);
    // The notifications are delivered by hand below, one block at a time.
    SyncWithValidationInterfaceQueue();
    wallet->m_chain_notifications_handler.reset();
    AddKey(*wallet, coinbaseKey);

    const auto tip = [&] { return WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()); };
    const auto locator = [&] { return WITH_LOCK(::cs_main, return chainman.ActiveChain().GetLocator()); };

    // A block whose coinbase is saved: the flush records it.
    const CBlock block_a = CreateAndProcessBlock({}, coinbaseKey);
    SyncWithValidationInterfaceQueue();
    wallet->blockConnected(block_a, tip()->nHeight);
    wallet->chainStateFlushed(locator());
    BOOST_CHECK_EQUAL(RecordedBestBlock(*wallet), block_a.GetHash());

    // The database refuses the coinbase of the next block. The notification returns, the wallet holds the
    // transaction in memory, and the flush that follows must not record this block.
    const CBlock block_b = CreateAndProcessBlock({}, coinbaseKey);
    SyncWithValidationInterfaceQueue();
    fault->Refuse(block_b.vtx[0]->GetHash());
    wallet->blockConnected(block_b, tip()->nHeight);
    BOOST_CHECK_EQUAL(fault->Refusals(), 1);
    BOOST_CHECK(!Stored(*wallet, block_b.vtx[0]->GetHash()));
    {
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(wallet->GetWalletTx(block_b.vtx[0]->GetHash()) != nullptr);
    }
    wallet->chainStateFlushed(locator());
    BOOST_CHECK_EQUAL(RecordedBestBlock(*wallet), block_a.GetHash());

    // Nor may a later block move the record, although its own coinbase is saved: the record stays before the
    // transaction that is not on disk.
    const CBlock block_c = CreateAndProcessBlock({}, coinbaseKey);
    SyncWithValidationInterfaceQueue();
    wallet->blockConnected(block_c, tip()->nHeight);
    BOOST_CHECK_EQUAL(fault->Refusals(), 1);
    wallet->chainStateFlushed(locator());
    BOOST_CHECK_EQUAL(RecordedBestBlock(*wallet), block_a.GetHash());

    // The wallet is loaded again as a start loads it, on a database that writes: the rescan from the recorded
    // block finds the coinbase that was not saved.
    UnloadTestWallet(std::move(wallet));
    wallet = LoadTestWallet(m_node);
    {
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(wallet->GetWalletTx(block_a.vtx[0]->GetHash()) != nullptr);
        BOOST_CHECK(wallet->GetWalletTx(block_b.vtx[0]->GetHash()) != nullptr);
        BOOST_CHECK(wallet->GetWalletTx(block_c.vtx[0]->GetHash()) != nullptr);
        BOOST_CHECK_EQUAL(wallet->GetLastBlockHash(), block_c.GetHash());
    }
    BOOST_CHECK_EQUAL(RecordedBestBlock(*wallet), block_c.GetHash());
    UnloadTestWallet(std::move(wallet));
}

// The same for a conflict. A block spends a coin that an unconfirmed transaction of the wallet spends too, and the
// database refuses the record of that transaction, now conflicted. Had the flush recorded the block, the next start
// would have loaded the transaction as unconfirmed, with nothing left to tell it that it can never confirm. Before
// that start, a rescan over the block must not report a success the database does not hold: it writes the record
// again, and fails for as long as that write fails.
BOOST_AUTO_TEST_CASE(a_conflict_the_wallet_could_not_save_is_written_by_a_later_rescan)
{
    auto& chainman = *Assert(m_node.chainman);
    RefusedConflict conflict(*this, /* refuse_child= */ false);
    CWallet& wallet = *conflict.wallet;
    {
        WalletRescanReserver reserver(wallet);
        BOOST_REQUIRE(reserver.reserve());
        const auto rescan = [&] {
            return wallet.ScanForWalletTransactions(conflict.block_a.GetHash(), conflict.height_a, {}, reserver, /* fUpdate= */ true);
        };
        // The database still refuses the record.
        CWallet::ScanResult result = rescan();
        BOOST_CHECK_EQUAL(conflict.fault->Refusals(), 2);
        BOOST_CHECK_EQUAL(result.status, CWallet::ScanResult::FAILURE);
        BOOST_CHECK_EQUAL(result.last_failed_block, conflict.block_b.GetHash());
        BOOST_CHECK(!StoredAsConflicted(wallet, conflict.parent));
        // It writes again.
        conflict.fault->Accept(conflict.parent);
        result = rescan();
        BOOST_CHECK_EQUAL(conflict.fault->Refusals(), 2);
        BOOST_CHECK_EQUAL(result.status, CWallet::ScanResult::SUCCESS);
        BOOST_CHECK(result.last_failed_block.IsNull());
        BOOST_CHECK(StoredAsConflicted(wallet, conflict.parent));
        BOOST_CHECK(StoredAsConflicted(wallet, conflict.child));
    }
    // The recorded best block stays where it is until the next start all the same.
    wallet.chainStateFlushed(Locator(chainman));
    BOOST_CHECK_EQUAL(RecordedBestBlock(wallet), conflict.block_a.GetHash());

    conflict.Reload(m_node);
    BOOST_CHECK(conflict.Conflicted(conflict.parent));
    BOOST_CHECK(conflict.Conflicted(conflict.child));
    BOOST_CHECK_EQUAL(RecordedBestBlock(*conflict.wallet), conflict.block_b.GetHash());
    UnloadTestWallet(std::move(conflict.wallet));
}

// A conflict saved for the parent only. The record of the parent is written, that of its child is refused, and the
// node restarts. The start loads a conflicted parent and an unconfirmed child, and its rescan meets the block again:
// the parent has that conflict already, and the conflict must still reach the child behind it.
BOOST_AUTO_TEST_CASE(a_conflict_saved_for_the_parent_only_reaches_the_child_on_the_next_start)
{
    RefusedConflict conflict(*this, /* refuse_child= */ true);

    conflict.Reload(m_node);
    BOOST_CHECK(conflict.Conflicted(conflict.parent));
    BOOST_CHECK(conflict.Conflicted(conflict.child));
    BOOST_CHECK(StoredAsConflicted(*conflict.wallet, conflict.parent));
    BOOST_CHECK(StoredAsConflicted(*conflict.wallet, conflict.child));
    BOOST_CHECK_EQUAL(RecordedBestBlock(*conflict.wallet), conflict.block_b.GetHash());
    UnloadTestWallet(std::move(conflict.wallet));
}

// A rescan that could not save a transaction it found reports the block as failed, as it reports a block it could
// not read: the rescan of the next start does not reach back to an old block, so the caller has to know. And it
// goes on reporting it for as long as the write fails, although the wallet holds the transaction in memory by then.
BOOST_AUTO_TEST_CASE(a_rescan_reports_the_block_until_the_transaction_is_saved)
{
    auto& chainman = *Assert(m_node.chainman);
    const auto fault = std::make_shared<TxWriteFault>();
    auto wallet = LoadTestWallet(m_node, fault);
    SyncWithValidationInterfaceQueue();
    wallet->m_chain_notifications_handler.reset();
    // The key is new to the wallet, so a rescan finds the coinbase of every block it reads. The last blocks of
    // the chain are enough: the scan starts 30 blocks below the tip, and the refused coinbase is 20 below it.
    AddKey(*wallet, coinbaseKey);

    const CBlockIndex* const tip = Tip(chainman);
    const CBlockIndex* const first_block = WITH_LOCK(::cs_main, return chainman.ActiveChain()[tip->nHeight - 30]);
    const CBlockIndex* const refused_block = WITH_LOCK(::cs_main, return chainman.ActiveChain()[tip->nHeight - 20]);
    CBlock block;
    BOOST_REQUIRE(ReadBlockFromDisk(block, refused_block, Params().GetConsensus()));
    const uint256 refused{block.vtx[0]->GetHash()};
    fault->Refuse(refused);
    // The wallet is new: the best block it has recorded is the tip, so its next start rescans nothing.
    BOOST_REQUIRE_EQUAL(RecordedBestBlock(*wallet), tip->GetBlockHash());
    {
        // The reservation refers to the wallet, so it ends before the wallet is unloaded.
        WalletRescanReserver reserver(*wallet);
        BOOST_REQUIRE(reserver.reserve());
        const auto rescan = [&] {
            return wallet->ScanForWalletTransactions(first_block->GetBlockHash(), first_block->nHeight, {}, reserver, /* fUpdate= */ false);
        };
        CWallet::ScanResult result = rescan();
        BOOST_CHECK_EQUAL(fault->Refusals(), 1);
        BOOST_CHECK_EQUAL(result.status, CWallet::ScanResult::FAILURE);
        BOOST_CHECK_EQUAL(result.last_failed_block, refused_block->GetBlockHash());
        // The scan went on to the tip, as it does past a block it cannot read.
        BOOST_CHECK_EQUAL(result.last_scanned_block, tip->GetBlockHash());
        BOOST_CHECK(!Stored(*wallet, refused));

        // The same rescan again, the write still refused: the transaction is in the wallet's memory now, and
        // the block is reported all the same.
        result = rescan();
        BOOST_CHECK_EQUAL(fault->Refusals(), 2);
        BOOST_CHECK_EQUAL(result.status, CWallet::ScanResult::FAILURE);
        BOOST_CHECK_EQUAL(result.last_failed_block, refused_block->GetBlockHash());
        BOOST_CHECK(!Stored(*wallet, refused));

        // Once the database writes, the rescan saves the transaction and succeeds.
        fault->Accept(refused);
        result = rescan();
        BOOST_CHECK_EQUAL(fault->Refusals(), 2);
        BOOST_CHECK_EQUAL(result.status, CWallet::ScanResult::SUCCESS);
        BOOST_CHECK(result.last_failed_block.IsNull());
        BOOST_CHECK(Stored(*wallet, refused));
    }

    // Loaded again, with nothing to rescan: the transaction is there because its record is.
    UnloadTestWallet(std::move(wallet));
    wallet = LoadTestWallet(m_node);
    {
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(wallet->GetWalletTx(refused) != nullptr);
    }
    UnloadTestWallet(std::move(wallet));
}

// importprunedfunds adds one transaction of an old block, which no later start rescans. It fails when the
// transaction could not be saved, and goes on failing when it is called again while the write still fails.
BOOST_AUTO_TEST_CASE(importprunedfunds_fails_until_the_transaction_is_saved)
{
    auto& chainman = *Assert(m_node.chainman);
    const auto fault = std::make_shared<TxWriteFault>();
    auto wallet = LoadTestWallet(m_node, fault);
    SyncWithValidationInterfaceQueue();
    wallet->m_chain_notifications_handler.reset();
    AddKey(*wallet, coinbaseKey);

    // The coinbase of a block 20 below the tip, with the proof that the block holds it.
    const CBlockIndex* const tip = Tip(chainman);
    const CBlockIndex* const old_block = WITH_LOCK(::cs_main, return chainman.ActiveChain()[tip->nHeight - 20]);
    CBlock block;
    BOOST_REQUIRE(ReadBlockFromDisk(block, old_block, Params().GetConsensus()));
    const uint256 imported{block.vtx[0]->GetHash()};
    CDataStream proof(SER_NETWORK, PROTOCOL_VERSION);
    proof << CMerkleBlock(block, std::set<uint256>{imported});
    JSONRPCRequest request;
    request.params.setArray();
    request.params.push_back(EncodeHexTx(*block.vtx[0]));
    request.params.push_back(HexStr(proof));
    BOOST_REQUIRE_EQUAL(RecordedBestBlock(*wallet), tip->GetBlockHash());

    fault->Refuse(imported);
    BOOST_CHECK_THROW(importprunedfunds().HandleRequest(request), UniValue);
    BOOST_CHECK_EQUAL(fault->Refusals(), 1);
    BOOST_CHECK(!Stored(*wallet, imported));
    // Again, the write still refused: the transaction is in the wallet's memory now.
    BOOST_CHECK_THROW(importprunedfunds().HandleRequest(request), UniValue);
    BOOST_CHECK_EQUAL(fault->Refusals(), 2);
    BOOST_CHECK(!Stored(*wallet, imported));
    // Once the database writes, the call saves the transaction and succeeds.
    fault->Accept(imported);
    BOOST_CHECK_NO_THROW(importprunedfunds().HandleRequest(request));
    BOOST_CHECK_EQUAL(fault->Refusals(), 2);
    BOOST_CHECK(Stored(*wallet, imported));

    // Loaded again, with nothing to rescan: the transaction is there because its record is.
    UnloadTestWallet(std::move(wallet));
    wallet = LoadTestWallet(m_node);
    {
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(wallet->GetWalletTx(imported) != nullptr);
    }
    UnloadTestWallet(std::move(wallet));
}

// A transaction taken out of the wallet (ZapSelectTx: removeprunedfunds, wipewallettxes) takes out only its own spends
// of its inputs. Here the wallet's two unconfirmed spends B and C of its output X are conflicted by another spend Q of X
// that a block confirmed, and both are taken out in one call, as wipewallettxes with keep_confirmed takes them out: X
// stays spent by Q, and no spend of B or C is left. Before the change every spend of X went, Q's too, and X counted as
// available.
BOOST_AUTO_TEST_CASE(a_removed_transaction_leaves_the_other_spends_of_its_inputs)
{
    auto& chainman = *Assert(m_node.chainman);
    auto wallet = LoadTestWallet(m_node);
    // The notifications are delivered by hand, one block at a time.
    SyncWithValidationInterfaceQueue();
    wallet->m_chain_notifications_handler.reset();
    AddKey(*wallet, coinbaseKey);
    const CTransactionRef s = ConfirmTwoOutputs(*this, *wallet);
    const CAmount y{s->vout[1].nValue};

    CKey other;
    other.MakeNewKey(true);
    CKey third;
    third.MakeNewKey(true);
    const CTransactionRef b = MakeTransactionRef(SpendFirstOutput(s, coinbaseKey, GetScriptForDestination(PKHash(other.GetPubKey()))));
    const CTransactionRef c = MakeTransactionRef(SpendFirstOutput(s, coinbaseKey, GetScriptForDestination(PKHash(third.GetPubKey()))));
    const CMutableTransaction q = SpendFirstOutput(s, coinbaseKey, GetScriptForRawPubKey(other.GetPubKey()));
    const uint256 q_hash{q.GetHash()};
    const std::set<uint256> removed{b->GetHash(), c->GetHash()};
    BOOST_REQUIRE_EQUAL(removed.size(), 2U);
    BOOST_REQUIRE(!removed.count(q_hash));
    BOOST_REQUIRE(wallet->AddToWallet(b, {}) != nullptr);
    BOOST_REQUIRE(wallet->AddToWallet(c, {}) != nullptr);
    const CBlock block = CreateAndProcessBlock({q}, coinbaseKey);
    SyncWithValidationInterfaceQueue();
    BOOST_REQUIRE_EQUAL(Tip(chainman)->GetBlockHash(), block.GetHash());
    wallet->blockConnected(block, Tip(chainman)->nHeight);
    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->GetWalletTx(q_hash) != nullptr);
        BOOST_REQUIRE(wallet->GetWalletTx(b->GetHash())->isConflicted());
        BOOST_REQUIRE(wallet->GetWalletTx(c->GetHash())->isConflicted());
        // X has three spends: B, C and Q
        BOOST_REQUIRE(wallet->GetConflicts(q_hash) == (std::set<uint256>{b->GetHash(), c->GetHash(), q_hash}));
        BOOST_REQUIRE(wallet->IsSpent(s->GetHash(), 0));
        BOOST_REQUIRE_EQUAL(wallet->GetWalletTx(s->GetHash())->GetAvailableCredit(), y);

        std::vector<uint256> in{b->GetHash(), c->GetHash()};
        std::vector<uint256> out;
        BOOST_CHECK(wallet->ZapSelectTx(in, out) == DBErrors::LOAD_OK);
        BOOST_CHECK(std::set<uint256>(out.begin(), out.end()) == removed);
        BOOST_CHECK_EQUAL(out.size(), 2U);
        BOOST_CHECK(wallet->GetWalletTx(b->GetHash()) == nullptr);
        BOOST_CHECK(wallet->GetWalletTx(c->GetHash()) == nullptr);
        BOOST_CHECK(wallet->GetWalletTx(q_hash) != nullptr);
        BOOST_CHECK_MESSAGE(wallet->IsSpent(s->GetHash(), 0), "X is not spent after B and C were taken out");
        BOOST_CHECK_EQUAL(wallet->GetWalletTx(s->GetHash())->GetAvailableCredit(), y);
        // Q is the only spend of X left
        BOOST_CHECK_MESSAGE(wallet->GetConflicts(q_hash).empty(), "a spend of B or C is left in the index");
        BOOST_CHECK(!Stored(*wallet, b->GetHash()));
        BOOST_CHECK(!Stored(*wallet, c->GetHash()));
        BOOST_CHECK(Stored(*wallet, q_hash));
    }
    // Loaded again, the wallet reads the same from its records.
    UnloadTestWallet(std::move(wallet));
    wallet = LoadTestWallet(m_node);
    {
        LOCK(wallet->cs_wallet);
        BOOST_CHECK(wallet->GetWalletTx(b->GetHash()) == nullptr);
        BOOST_CHECK(wallet->GetWalletTx(c->GetHash()) == nullptr);
        BOOST_CHECK(wallet->IsSpent(s->GetHash(), 0));
        BOOST_CHECK_EQUAL(wallet->GetWalletTx(s->GetHash())->GetAvailableCredit(), y);
    }
    UnloadTestWallet(std::move(wallet));
}

// A record whose transaction is not in the wallet's memory is erased from the database, and no transaction is taken out
// of memory for it; as after any call that succeeds, the cached balances of the wallet's transactions are computed
// again. The wallet's own call leaves such a record when the database refuses to erase one: the transaction goes out of
// memory, its record stays on disk, and a later call that names it, as removeprunedfunds does, selects it again (here
// the test writes one). Before the change such a call read past the end of the wallet's map.
BOOST_AUTO_TEST_CASE(a_record_without_its_transaction_in_memory_is_erased)
{
    auto wallet = LoadTestWallet(m_node);
    SyncWithValidationInterfaceQueue();
    wallet->m_chain_notifications_handler.reset();
    CKey other;
    other.MakeNewKey(true);
    const CTransactionRef t = MakeTransactionRef(SpendFirstOutput(m_coinbase_txns[0], coinbaseKey, GetScriptForDestination(PKHash(other.GetPubKey()))));
    {
        LOCK(wallet->cs_wallet);
        const size_t txs{wallet->mapWallet.size()};
        BOOST_REQUIRE(WalletBatch(wallet->GetDatabase()).WriteTx(CWalletTx(wallet.get(), t)));
        BOOST_REQUIRE(Stored(*wallet, t->GetHash()));
        BOOST_REQUIRE(wallet->GetWalletTx(t->GetHash()) == nullptr);

        std::vector<uint256> in{t->GetHash()};
        std::vector<uint256> out;
        BOOST_CHECK(wallet->ZapSelectTx(in, out) == DBErrors::LOAD_OK);
        BOOST_CHECK(out == std::vector<uint256>{t->GetHash()});
        BOOST_CHECK(!Stored(*wallet, t->GetHash()));
        BOOST_CHECK_EQUAL(wallet->mapWallet.size(), txs);
    }
    UnloadTestWallet(std::move(wallet));
}

// Whether the wallet can give the key, which a locked one cannot.
bool GivesKey(CWallet& wallet, const CKey& key)
{
    CKey found;
    LOCK(wallet.cs_wallet); // before the lock of the keys, as everywhere
    return Assert(wallet.GetLegacyScriptPubKeyMan())->GetKey(key.GetPubKey().GetID(), found) && found == key;
}

// A wallet that is unloaded also when a check ends the test: the fixture could not take one that is left behind.
struct LoadedWallet {
    NodeContext& node;
    std::shared_ptr<TxWriteFault> fault;
    std::shared_ptr<CWallet> wallet{LoadTestWallet(node, fault)};

    ~LoadedWallet()
    {
        if (wallet) UnloadTestWallet(std::move(wallet)); // there is none if Reload() could not load it
    }
    CWallet* operator->() { return wallet.get(); }
    CWallet& operator*() { return *wallet; }
    // As a start of the node
    void Reload()
    {
        UnloadTestWallet(std::move(wallet));
        wallet = LoadTestWallet(node, fault);
    }
};

// A new passphrase that the database refused was reported as changed: it opened the wallet until the next start, and after
// that only the old one did, which the user may have thrown away. A database can also report an error when it has taken the
// record, as one of the sync of an SQLite file. The wallet goes on with the passphrase that opens it after a start as well.
BOOST_AUTO_TEST_CASE(a_passphrase_that_may_not_be_saved_is_reported)
{
    const SecureString old_passphrase{"storage-error-test"};
    const SecureString new_passphrase{"another one"};
    LoadedWallet wallet{m_node, std::make_shared<TxWriteFault>()};
    AddKey(*wallet, coinbaseKey);
    BOOST_REQUIRE(wallet->EncryptWallet(old_passphrase));

    const auto check_opens = [&](const SecureString& right, const SecureString& wrong, const std::string& when) {
        BOOST_CHECK_MESSAGE(!wallet->Unlock(wrong), when << ": the wrong passphrase opens the wallet");
        BOOST_CHECK_MESSAGE(wallet->Unlock(right), when << ": the right passphrase does not open the wallet");
        BOOST_CHECK_MESSAGE(GivesKey(*wallet, coinbaseKey), when << ": the key is not there");
        BOOST_CHECK(wallet->Lock());
    };

    bilingual_str error;
    for (const bool taken : {false, true}) { // the first time the old passphrase stays, the second time the new one is there
        const std::string when{taken ? "taken" : "refused"};
        const SecureString& right{taken ? new_passphrase : old_passphrase};
        const SecureString& wrong{taken ? old_passphrase : new_passphrase};
        wallet.fault->RefuseType(DBKeys::MASTER_KEY, taken);
        const int refusals{wallet.fault->Refusals()};
        BOOST_CHECK(!wallet->ChangeWalletPassphrase(old_passphrase, new_passphrase, &error));
        BOOST_CHECK_EQUAL(wallet.fault->Refusals(), refusals + 1);
        BOOST_CHECK_EQUAL(error.original, "The new passphrase may not have been saved. Do not throw away any passphrase of this wallet: one of them opens it.");
        check_opens(right, wrong, when);

        // A wrong passphrase is no error of the database, also when there was one before
        BOOST_CHECK(!wallet->ChangeWalletPassphrase(wrong, right, &error));
        BOOST_CHECK_EQUAL(wallet.fault->Refusals(), refusals + 1);
        BOOST_CHECK(error.empty());

        wallet.fault->RefuseType(std::nullopt);
        wallet.Reload();
        check_opens(right, wrong, when + ", after a start");
    }

    // The database has taken the record back to the old passphrase, but it can neither say so nor be read. When the next change
    // is refused, it can be read again: what it has is neither the record in memory nor the new one.
    wallet.fault->RefuseType(DBKeys::MASTER_KEY, /*take=*/true, /*unreadable=*/true);
    BOOST_CHECK(!wallet->ChangeWalletPassphrase(new_passphrase, old_passphrase, &error));
    BOOST_CHECK(!error.empty());
    check_opens(new_passphrase, old_passphrase, "not read back");
    wallet.fault->RefuseType(DBKeys::MASTER_KEY);
    BOOST_CHECK(!wallet->ChangeWalletPassphrase(new_passphrase, SecureString{"a third one"}, &error));
    BOOST_CHECK(!error.empty());
    check_opens(old_passphrase, new_passphrase, "read back later");
    wallet.fault->RefuseType(std::nullopt);
    wallet.Reload();
    check_opens(old_passphrase, new_passphrase, "read back later, after a start");

    // With a database that writes
    BOOST_CHECK(wallet->ChangeWalletPassphrase(old_passphrase, new_passphrase, &error));
    BOOST_CHECK(error.empty());
    check_opens(new_passphrase, old_passphrase, "changed");
    wallet.Reload();
    check_opens(new_passphrase, old_passphrase, "changed, after a start");
}

// How many records of each type that holds a key the wallet's database has: what a start would load.
std::map<std::string, int> CountKeyRecords(CWallet& wallet)
{
    const std::set<std::string> types{DBKeys::KEY, DBKeys::HDCHAIN, DBKeys::BLSKEY, DBKeys::WALLETDESCRIPTORKEY, DBKeys::MASTER_KEY, DBKeys::CRYPTED_KEY,
                                      DBKeys::CRYPTED_HDCHAIN, DBKeys::CRYPTED_BLSKEY, DBKeys::WALLETDESCRIPTORCKEY};
    std::map<std::string, int> count;
    const auto batch{wallet.GetDatabase().MakeBatch()};
    BOOST_REQUIRE(batch->StartCursor());
    while (true) {
        CDataStream key(SER_DISK, CLIENT_VERSION), value(SER_DISK, CLIENT_VERSION);
        bool complete{false};
        const bool read{batch->ReadAtCursor(key, value, complete)};
        if (complete) break;
        BOOST_REQUIRE(read);
        std::string type;
        key >> type;
        if (types.count(type)) ++count[type];
    }
    batch->CloseCursor();
    return count;
}

// What EncryptWallet does before it ends the program: the records are not encrypted completely, and the transaction is aborted.
void CheckNotEncrypted(CWallet& wallet, TxWriteFault& fault, const std::string& when)
{
    const int refusals{fault.Refusals()};
    LOCK(wallet.cs_wallet);
    WalletBatch batch(wallet.GetDatabase());
    BOOST_REQUIRE(batch.TxnBegin());
    BOOST_CHECK_MESSAGE(!wallet.EncryptRecords(CKeyingMaterial(WALLET_CRYPTO_KEY_SIZE, 'k'), CMasterKey{}, batch), when << ": taken for encrypted");
    BOOST_CHECK_MESSAGE(fault.Refusals() > refusals, when << ": nothing was refused");
    BOOST_CHECK(batch.TxnAbort());
}

// EncryptWallet did not look at the writes of the master key and of a descriptor's key, nor at what it erased. Without the
// first no passphrase opens the wallet after a start. A plaintext record that stays leaves the key in the file, and a legacy
// wallet with such a key or HD chain does not load any more. When the HD chain was refused, the wallet went on with a master
// key that only its memory had. Whatever key record the database refuses to write or to erase, the wallet is not encrypted, and
// a start finds it as it was.
BOOST_AUTO_TEST_CASE(a_wallet_that_cannot_be_encrypted_completely_is_as_it_was_after_a_start)
{
    LoadedWallet wallet{m_node, std::make_shared<TxWriteFault>()};
    AddKey(*wallet, coinbaseKey);
    CBLSSecretKey bls_key;
    bls_key.MakeNewKey();
    BOOST_REQUIRE(wallet->WriteToBLSWallet(bls_key.ToString()));
    const std::map<unsigned int, std::string> bls_addresses{wallet->GetBLSAddresses()};
    BOOST_REQUIRE_EQUAL(bls_addresses.size(), 1U);
    const std::map<std::string, int> before{CountKeyRecords(*wallet)};
    for (const std::string& plaintext : {DBKeys::KEY, DBKeys::HDCHAIN, DBKeys::BLSKEY}) BOOST_REQUIRE_EQUAL(before.count(plaintext), 1U);

    const std::vector<std::pair<std::string, bool>> faults{ // the type of the record, and whether it is the erase that fails
        {DBKeys::MASTER_KEY, false}, {DBKeys::CRYPTED_KEY, false}, {DBKeys::KEY, true}, {DBKeys::CRYPTED_HDCHAIN, false},
        {DBKeys::HDCHAIN, true}, {DBKeys::CRYPTED_BLSKEY, false}, {DBKeys::BLSKEY, true}};
    for (const auto& [type, erase] : faults) {
        const std::string when{type + (erase ? " not erased" : " not written")};
        if (erase) {
            wallet.fault->RefuseErase(type);
        } else {
            wallet.fault->RefuseType(type);
        }
        CheckNotEncrypted(*wallet, *wallet.fault, when);
        wallet.fault->RefuseErase(std::nullopt);
        wallet.fault->RefuseType(std::nullopt);

        wallet.Reload();
        BOOST_CHECK_MESSAGE(CountKeyRecords(*wallet) == before, when << ": the file has other key records");
        BOOST_CHECK_MESSAGE(!wallet->IsCrypted(), when << ": the wallet takes itself for encrypted");
        BOOST_CHECK_MESSAGE(GivesKey(*wallet, coinbaseKey), when << ": the key is not there");
        BOOST_CHECK_MESSAGE(wallet->GetBLSAddresses() == bls_addresses, when << ": the BLS key is not there");
    }

    // With a database that writes and erases, only encrypted records are left, and the passphrase opens them after a start
    const SecureString passphrase{"storage-error-test"};
    BOOST_REQUIRE(wallet->EncryptWallet(passphrase));
    const std::map<std::string, int> after{CountKeyRecords(*wallet)};
    for (const std::string& plaintext : {DBKeys::KEY, DBKeys::HDCHAIN, DBKeys::BLSKEY}) BOOST_CHECK_MESSAGE(!after.count(plaintext), plaintext << " is left");
    for (const std::string& encrypted : {DBKeys::MASTER_KEY, DBKeys::CRYPTED_KEY, DBKeys::CRYPTED_HDCHAIN, DBKeys::CRYPTED_BLSKEY}) {
        BOOST_CHECK_MESSAGE(after.count(encrypted), encrypted << " is not there");
    }
    wallet.Reload();
    BOOST_CHECK(wallet->IsCrypted());
    BOOST_CHECK(!GivesKey(*wallet, coinbaseKey));
    BOOST_REQUIRE(wallet->Unlock(passphrase));
    BOOST_CHECK(GivesKey(*wallet, coinbaseKey));
    BOOST_CHECK(wallet->GetBLSAddresses() == bls_addresses);
}

// The same for the keys of a descriptor wallet
BOOST_AUTO_TEST_CASE(a_descriptor_key_that_is_not_encrypted_on_disk_is_reported)
{
    struct ForcedKeyPool {
        ForcedKeyPool() { gArgs.ForceSetArg("-keypool", "2"); }
        ~ForcedKeyPool() { gArgs.ForceRemoveArg("keypool"); }
    } forced_key_pool;
    for (const bool erase : {false, true}) {
        const auto fault = std::make_shared<TxWriteFault>();
        CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "", std::make_unique<FaultyDatabase>(CreateMockWalletDatabase(), fault));
        wallet.LoadWallet();
        wallet.SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
        WITH_LOCK(wallet.cs_wallet, wallet.SetupDescriptorScriptPubKeyMans());
        const std::map<std::string, int> before{CountKeyRecords(wallet)};
        BOOST_REQUIRE_EQUAL(before.count(DBKeys::WALLETDESCRIPTORKEY), 1U);

        if (erase) {
            fault->RefuseErase(DBKeys::WALLETDESCRIPTORKEY);
        } else {
            fault->RefuseType(DBKeys::WALLETDESCRIPTORCKEY);
        }
        CheckNotEncrypted(wallet, *fault, erase ? "not erased" : "not written");
        BOOST_CHECK(CountKeyRecords(wallet) == before);
    }

#ifdef USE_SQLITE
    // With a database that writes and erases, in a file of its own: every key is encrypted, and a start opens each with the passphrase
    const SecureString passphrase{"storage-error-test"};
    DatabaseOptions options;
    options.require_format = DatabaseFormat::SQLITE;
    DatabaseStatus status;
    bilingual_str error;
    const auto load = [&] {
        auto database{MakeWalletDatabase("descriptors", options, status, error)};
        BOOST_REQUIRE_MESSAGE(database, error.original);
        auto wallet{std::make_unique<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "descriptors", std::move(database))};
        BOOST_REQUIRE(wallet->LoadWallet() == DBErrors::LOAD_OK);
        return wallet;
    };
    auto wallet{load()};
    wallet->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    WITH_LOCK(wallet->cs_wallet, wallet->SetupDescriptorScriptPubKeyMans());
    std::set<uint256> ids;
    for (const ScriptPubKeyMan* spk_man : wallet->GetAllScriptPubKeyMans()) ids.insert(spk_man->GetID());
    BOOST_REQUIRE(wallet->EncryptWallet(passphrase));
    BOOST_CHECK(!CountKeyRecords(*wallet).count(DBKeys::WALLETDESCRIPTORKEY));
    wallet.reset();
    wallet = load();
    BOOST_CHECK(wallet->IsCrypted());
    BOOST_CHECK(wallet->Unlock(passphrase)); // looks at the keys of each manager
    for (const uint256& id : ids) {
        const ScriptPubKeyMan* spk_man{wallet->GetScriptPubKeyMan(id)};
        BOOST_CHECK(spk_man && spk_man->HavePrivateKeys());
    }
#endif
}

#ifdef USE_SQLITE
// A coin at an address that was given out after staking had been switched on is staked only when what its coinstake pays to is on the disk: then the wallet
// knows it after a start, too. A descriptor that could not be read again from its longer range is left as it is: one whose range does not begin at 0, and one
// whose scripts need a private key.
BOOST_AUTO_TEST_CASE(a_coinstake_script_is_saved_before_it_is_used)
{
    struct ForcedKeyPool {
        ForcedKeyPool() { gArgs.ForceSetArg("-keypool", "1"); }
        ~ForcedKeyPool() { gArgs.ForceRemoveArg("keypool"); }
    } forced_key_pool;
    DatabaseOptions options;
    options.require_format = DatabaseFormat::SQLITE;
    DatabaseStatus status;
    bilingual_str error;
    const auto fault = std::make_shared<TxWriteFault>();
    const auto load = [&] {
        auto database{MakeWalletDatabase("coinstakes", options, status, error)};
        BOOST_REQUIRE_MESSAGE(database, error.original);
        auto wallet{std::make_unique<CWallet>(m_node.chain.get(), m_node.coinjoin_loader.get(), "coinstakes", std::make_unique<FaultyDatabase>(std::move(database), fault))};
        BOOST_REQUIRE(wallet->LoadWallet() == DBErrors::LOAD_OK);
        return wallet;
    };
    using Scripts = std::pair<CScript, CScript>; // of the coin, and of what its coinstake pays to
    const auto knows = [&](CWallet& wallet, const Scripts& scripts) { return WITH_LOCK(wallet.cs_wallet, return KnowsCoinstakeScript(wallet, scripts.first, scripts.second)); };
    const auto is_mine = [&](CWallet& wallet, const Scripts& scripts) { return WITH_LOCK(wallet.cs_wallet, return (wallet.IsMine(scripts.second) & ISMINE_SPENDABLE) != 0); };
    // The descriptor of this text and range, with its keys
    CExtKey master;
    master.SetSeed(MakeByteSpan(uint256S("557")));
    const auto add = [&](CWallet& wallet, const std::string& text, int32_t start, int32_t end) {
        FlatSigningProvider keys;
        std::string parse_error;
        WalletDescriptor descriptor(Parse(text, keys, parse_error, /*require_checksum=*/false), /*creation_time=*/0, start, end, /*next_index=*/start);
        LOCK(wallet.cs_wallet);
        BOOST_REQUIRE(wallet.AddWalletDescriptor(descriptor, keys, /*label=*/"", /*internal=*/false) != nullptr);
        return descriptor;
    };
    const auto scripts_of = [&](const WalletDescriptor& descriptor, int index) {
        FlatSigningProvider keys, found;
        keys.keys.emplace(master.key.GetPubKey().GetID(), master.key);
        std::vector<CScript> scripts;
        BOOST_REQUIRE(descriptor.descriptor->Expand(index, keys, scripts, found) && scripts.size() == 1);
        return Scripts{scripts.front(), GetScriptForRawPubKey(found.pubkeys.begin()->second)};
    };

    auto wallet{load()};
    wallet->SetWalletFlag(WALLET_FLAG_DESCRIPTORS);
    WITH_LOCK(wallet->cs_wallet, wallet->SetupDescriptorScriptPubKeyMans());
    const std::string key{EncodeExtKey(master)};
    const WalletDescriptor hardened{add(*wallet, "pkh(" + key + "/7/*h)", 0, 1)};
    BOOST_REQUIRE(EnsureCoinstakeDescriptors(*wallet));
    // The second half of a pair that is not as long as the first one, and does not begin where it begins
    add(*wallet, "pk(" + key + "/8/*)", 4, 6);
    const WalletDescriptor shifted{add(*wallet, "pkh(" + key + "/8/*)", 0, 7)};
    add(*wallet, "pkh(" + key + "/7/*h)", 0, 5);

    Scripts late;
    for (int i{0}; i < 5; ++i) {
        CTxDestination destination;
        BOOST_REQUIRE(wallet->GetNewDestination("", destination, error));
        CPubKey pubkey;
        late.first = GetScriptForDestination(destination);
        BOOST_REQUIRE(wallet->GetSolvingProvider(late.first)->GetPubKey(ToKeyID(std::get<PKHash>(destination)), pubkey));
        late.second = GetScriptForRawPubKey(pubkey);
    }
    for (const bool restarted : {false, true}) {
        BOOST_TEST_CONTEXT((restarted ? "after a start" : "before"))
        {
            if (restarted) {
                wallet.reset();
                wallet = load();
            }
            BOOST_CHECK(!is_mine(*wallet, late));
            fault->RefuseType(DBKeys::WALLETDESCRIPTOR);
            const int refusals{fault->Refusals()};
            BOOST_CHECK(!knows(*wallet, late));
            BOOST_CHECK(!is_mine(*wallet, late));
            BOOST_CHECK_EQUAL(fault->Refusals(), refusals + 1);
            fault->RefuseType(std::nullopt);
        }
    }
    BOOST_CHECK(!knows(*wallet, scripts_of(shifted, 2)));
    BOOST_CHECK(knows(*wallet, scripts_of(shifted, 5)));
    BOOST_CHECK(knows(*wallet, scripts_of(hardened, 0)));
    BOOST_CHECK(!knows(*wallet, scripts_of(hardened, 3)));
    BOOST_CHECK(knows(*wallet, late));
    wallet.reset();
    wallet = load();
    BOOST_CHECK(is_mine(*wallet, late));
    BOOST_CHECK(!is_mine(*wallet, scripts_of(shifted, 2)));
    BOOST_CHECK(!is_mine(*wallet, scripts_of(hardened, 3)));
}
#endif

// A payment from fully mixed coins can have a fee above the limit of all others. The wallet does not send it before it is saved, as it has no output of the
// wallet's by which that could find it again. One that the node does not accept stays, also after a restart, and one that was not saved is gone.
BOOST_FIXTURE_TEST_CASE(a_mixed_payment_with_a_higher_fee_is_saved_before_it_is_sent, TestChain100Setup)
{
    struct RestoreOptions {
        const bool enabled{CCoinJoinClientOptions::IsEnabled()};
        const int rounds{CCoinJoinClientOptions::GetRounds()};
        ~RestoreOptions()
        {
            CCoinJoinClientOptions::SetEnabled(enabled);
            CCoinJoinClientOptions::SetRounds(rounds);
        }
    } restore_options;
    CCoinJoinClientOptions::SetEnabled(true);
    CCoinJoinClientOptions::SetRounds(1);
    const auto fault{std::make_shared<TxWriteFault>()};
    auto wallet{LoadTestWallet(m_node, fault)};
    wallet->SetBroadcastTransactions(true);
    AddKey(*wallet, coinbaseKey);
    // Two coins of 10.0001 that the node does not know, each after as many mixes as make it a fully mixed one for sure
    const CAmount amount{CoinJoin::DenominationToAmount(1 << 0)};
    const CScript mine{GetScriptForDestination(PKHash(coinbaseKey.GetPubKey()))}, theirs{GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, 1))))};
    const CBlockIndex* block{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain()[m_node.chainman->ActiveChain().Height() - 10])};
    const auto mixed_coin = [&](uint32_t n) {
        COutPoint coin{uint256::ONE, n};
        for (int round{-1}; round < 1 + CCoinJoinClientOptions::GetRandomRounds(); ++round) {
            CMutableTransaction mtx;
            mtx.vin.emplace_back(coin);
            mtx.vout.emplace_back(amount, mine);
            const CTransactionRef tx{MakeTransactionRef(mtx)};
            BOOST_REQUIRE(wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::Status::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)));
            coin = COutPoint{tx->GetHash(), 0};
        }
        BOOST_REQUIRE(wallet->IsFullyMixed(coin));
        return coin;
    };
    const COutPoint first{mixed_coin(0)}, second{mixed_coin(1)};
    const auto spent = [&](const COutPoint& coin) { return WITH_LOCK(wallet->cs_wallet, return wallet->IsSpent(coin.hash, coin.n)); };
    using Result = CWallet::CommitResult;
    const CAmount high_fee{COIN * 15 / 100}; // over the 0.1 of all payments, and within the hundredth more of this one
    const auto pay = [&](const COutPoint& other, Result expected) { // the coin that is not `other` for a payment of that much less, which is not sent; what is said
        WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins(); wallet->LockCoin(other));
        CCoinControl coin_control;
        coin_control.UseCoinJoin(true);
        coin_control.m_feerate = CFeeRate(1000);
        CTransactionRef tx;
        CAmount paid{0};
        int change_pos{-1};
        FeeCalculation fee_calc;
        bilingual_str error, why;
        BOOST_REQUIRE_MESSAGE(wallet->CreateTransaction({{theirs, amount - high_fee, false}}, tx, paid, change_pos, error, coin_control, fee_calc), error.original);
        BOOST_CHECK_EQUAL(paid, high_fee);
        BOOST_CHECK(wallet->CommitTransaction(tx, {{"DS", "1"}}, {}, &why) == expected);
        BOOST_CHECK_EQUAL(WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.at(tx->GetHash()).isAbandoned()), expected == Result::REFUSED);
        return std::make_pair(tx->GetHash(), why.original);
    };
    const auto [rejected, by_the_node]{pay(second, Result::REJECTED)};
    BOOST_CHECK_MESSAGE(by_the_node.find("missingorspent") != std::string::npos, by_the_node);
    BOOST_CHECK(spent(first) && !spent(second));
    fault->RefuseType(DBKeys::TX);
    const auto [unsaved, by_the_disk]{pay(first, Result::REFUSED)};
    BOOST_CHECK(spent(first) && !spent(second));
    BOOST_CHECK_MESSAGE(by_the_disk.find("could not be saved") != std::string::npos, by_the_disk); // so the node was not asked
    BOOST_CHECK(fault->Refusals() > 0);
    fault->RefuseType(std::nullopt);
    UnloadTestWallet(std::move(wallet));
    wallet = LoadTestWallet(m_node);
    {
        LOCK(wallet->cs_wallet);
        BOOST_REQUIRE(wallet->mapWallet.count(rejected) == 1);
        BOOST_CHECK(!wallet->mapWallet.at(rejected).isAbandoned() && wallet->mapWallet.count(unsaved) == 0);
    }
    BOOST_CHECK(spent(first) && !spent(second));
    BOOST_CHECK(wallet->AbandonTransaction(rejected) && !spent(first));
    UnloadTestWallet(std::move(wallet));
}

// A HD seed of 256 KiB fits in the secure memory, but not with the padding of its encryption. The wallet is refused before
// anything is changed: before the change the exception came when its other keys were encrypted in memory. So is a damaged chain.
BOOST_AUTO_TEST_CASE(a_hd_chain_that_cannot_be_encrypted_leaves_the_wallet_as_it_is)
{
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    wallet.LoadWallet();
    wallet.SetupLegacyScriptPubKeyMan();
    AddKey(wallet, coinbaseKey);
    const CKeyingMaterial master_key(WALLET_CRYPTO_KEY_SIZE, 'k');
    for (const size_t size : {LockedPool::ARENA_SIZE - 1, size_t{LockedPool::ARENA_SIZE}}) {
        CHDChain chain;
        BOOST_REQUIRE(chain.SetSeed(SecureVector(size, 0x5a), /*fUpdateID=*/true));
        BOOST_REQUIRE(WITH_LOCK(wallet.cs_wallet, return wallet.GetLegacyScriptPubKeyMan()->AddHDChainSingle(chain)));
        BOOST_CHECK_EQUAL(wallet.GetLegacyScriptPubKeyMan()->CanEncryptHDChain(master_key), size < LockedPool::ARENA_SIZE);
    }
    BOOST_CHECK(!wallet.EncryptWallet("storage-error-test"));
    BOOST_CHECK(!wallet.IsCrypted());
    BOOST_CHECK(GivesKey(wallet, coinbaseKey));

    // Damaged chains: a seed without its id, and a mnemonic's passphrase without the mnemonic. Nothing would encrypt these
    CHDChain no_id, no_mnemonic;
    BOOST_REQUIRE(!no_id.SetSeed(SecureVector(32, 0x5a), /*fUpdateID=*/false) && no_id.IsNull());
    BOOST_REQUIRE(no_mnemonic.SetSeed(SecureVector(32, 0x5a), /*fUpdateID=*/true));
    BOOST_REQUIRE(no_mnemonic.SetMnemonic(SecureVector{}, SecureVector(8, 'p'), /*fUpdateID=*/false) && no_mnemonic.HasPassphraseOnly());
    for (const CHDChain& damaged : {no_id, no_mnemonic}) {
        BOOST_REQUIRE(WalletBatch(wallet.GetDatabase()).WriteHDChain(damaged));
        BOOST_REQUIRE(wallet.GetLegacyScriptPubKeyMan()->LoadHDChain(damaged));
        const std::map<std::string, int> before{CountKeyRecords(wallet)};
        BOOST_CHECK(!wallet.EncryptWallet("storage-error-test"));
        BOOST_CHECK(!wallet.IsCrypted());
        BOOST_CHECK(CountKeyRecords(wallet) == before);
    }
}

BOOST_AUTO_TEST_SUITE_END()
