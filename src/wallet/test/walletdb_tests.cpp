// Copyright (c) 2012-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/util/setup_common.h>
#include <clientversion.h>
#include <primitives/transaction.h>
#include <script/script.h>
#include <streams.h>
#include <uint256.h>
#include <util/system.h>
#include <wallet/hdchain.h>
#include <wallet/test/wallet_test_fixture.h>
#include <wallet/wallet.h>
#include <wallet/walletdb.h>

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(walletdb_tests, WalletTestingSetup)

// A transaction record the tests below write into a wallet's database before it loads.
struct TxRecord {
    uint256 hash;
    CDataStream value;
    //! a second record of the hash: its key is one byte longer, and the loader reads the same hash from it
    bool second;
};

// The first record of a transaction that fails to load after its transaction was read (it is cut short later, or its
// transaction is not the one its hash names) is a noncritical error, and the loader asks for a rescan with a soft-set
// argument. Corruption (a record whose transaction cannot be read, a second record of a transaction) asks for none.
// The argument is unset before the load, is compared with what the test expects of it, and is removed again, so no
// later test sees it.
static DBErrors LoadWithRecords(CWallet& wallet, const std::vector<TxRecord>& records, bool rescan_asked)
{
    {
        auto batch{wallet.GetDatabase().MakeBatch()};
        for (const auto& [hash, value, second] : records) {
            if (second) {
                BOOST_REQUIRE(batch->Write(std::make_pair(std::make_pair(DBKeys::TX, hash), uint8_t{0}), Span{value.data(), value.size()}));
            } else {
                BOOST_REQUIRE(batch->Write(std::make_pair(DBKeys::TX, hash), Span{value.data(), value.size()}));
            }
        }
    }
    BOOST_REQUIRE(!gArgs.IsArgSet("-rescan"));
    const DBErrors result{wallet.LoadWallet()};
    BOOST_CHECK_EQUAL(gArgs.GetBoolArg("-rescan", false), rescan_asked);
    gArgs.ForceRemoveArg("rescan");
    return result;
}

static CTransactionRef SomeTransaction(uint8_t tag)
{
    CMutableTransaction mtx;
    mtx.vin.emplace_back(COutPoint(uint256::ONE, tag));
    mtx.vout.emplace_back(1, CScript() << OP_TRUE);
    return MakeTransactionRef(std::move(mtx));
}

// A record cut short before its transaction leaves nothing in mapWallet, and is corruption. It used to be a noncritical
// error that left an entry with no transaction, which loading then read through.
BOOST_AUTO_TEST_CASE(walletdb_unreadable_tx_record)
{
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    // a record cut short after its first byte, beside one that reads
    CDataStream truncated(SER_DISK, CLIENT_VERSION);
    truncated << uint8_t{0x05};
    const CTransactionRef good{SomeTransaction(1)};
    CDataStream readable(SER_DISK, CLIENT_VERSION);
    readable << CWalletTx(&wallet, good);
    const std::vector<TxRecord> records{{uint256::ONE, truncated, false}, {good->GetHash(), readable, false}};
    const DBErrors unreadable{LoadWithRecords(wallet, records, /*rescan_asked=*/false)};
    BOOST_CHECK(unreadable == DBErrors::CORRUPT);
    LOCK(wallet.cs_wallet);
    BOOST_CHECK_EQUAL(wallet.mapWallet.size(), 1U);
    BOOST_CHECK(wallet.mapWallet.count(good->GetHash()));
    BOOST_CHECK(!wallet.mapWallet.count(uint256::ONE));
}

// A record under another hash than its transaction's keeps its entry, as it always did: it has a transaction.
BOOST_AUTO_TEST_CASE(walletdb_tx_record_under_another_hash)
{
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    // a transaction that reads, filed under a hash that is not its own
    const CTransactionRef tx{SomeTransaction(2)};
    CDataStream value(SER_DISK, CLIENT_VERSION);
    value << CWalletTx(&wallet, tx);
    BOOST_CHECK(LoadWithRecords(wallet, {{uint256::ONE, value, false}}, /*rescan_asked=*/true) == DBErrors::NONCRITICAL_ERROR);
    LOCK(wallet.cs_wallet);
    BOOST_REQUIRE_EQUAL(wallet.mapWallet.count(uint256::ONE), 1U);
    BOOST_CHECK(wallet.mapWallet.at(uint256::ONE).GetHash() == tx->GetHash());
}

// A record cut short after its transaction keeps its entry, as it always did: what was read of it stays in the wallet,
// and the rescan the loader asks for updates that entry and writes the record again, whole.
BOOST_AUTO_TEST_CASE(walletdb_tx_record_cut_short_after_its_transaction)
{
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    const CTransactionRef tx{SomeTransaction(3)};
    CWalletTx commented(&wallet, tx);
    commented.mapValue["comment"] = "kept";
    CDataStream cut(SER_DISK, CLIENT_VERSION);
    cut << commented;
    // without its last byte
    cut.resize(cut.size() - 1);
    BOOST_CHECK(LoadWithRecords(wallet, {{tx->GetHash(), cut, false}}, /*rescan_asked=*/true) == DBErrors::NONCRITICAL_ERROR);
    LOCK(wallet.cs_wallet);
    BOOST_REQUIRE_EQUAL(wallet.mapWallet.count(tx->GetHash()), 1U);
    BOOST_CHECK_EQUAL(wallet.mapWallet.at(tx->GetHash()).mapValue["comment"], "kept");
    // what a rescan does when it finds the transaction in a block
    const CWalletTx::Confirmation confirmed(CWalletTx::Status::CONFIRMED, 1, uint256S("b10c"), 0);
    BOOST_REQUIRE(wallet.AddToWallet(tx, confirmed) != nullptr);
    CWalletTx written(&wallet, nullptr);
    BOOST_REQUIRE(wallet.GetDatabase().MakeBatch()->Read(std::make_pair(DBKeys::TX, tx->GetHash()), written));
    BOOST_CHECK_EQUAL(written.mapValue["comment"], "kept");
    BOOST_CHECK(written.isConfirmed());
}

// A second record of a transaction is corruption, as it always was, and the first one's entry stays. The first record,
// cut short right after its transaction, asked for a rescan before the second one came.
BOOST_AUTO_TEST_CASE(walletdb_second_record_of_a_kept_tx_is_corruption)
{
    CWallet wallet(m_node.chain.get(), m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    // the bare transaction: a record cut short right after it
    const CTransactionRef tx{SomeTransaction(4)};
    CDataStream bare(SER_DISK, CLIENT_VERSION);
    bare << tx;
    const std::vector<TxRecord> records{{tx->GetHash(), bare, false}, {tx->GetHash(), bare, true}};
    const DBErrors after_kept{LoadWithRecords(wallet, records, /*rescan_asked=*/true)};
    BOOST_CHECK(after_kept == DBErrors::CORRUPT);
    LOCK(wallet.cs_wallet);
    BOOST_CHECK_EQUAL(wallet.mapWallet.size(), 1U);
}

BOOST_AUTO_TEST_CASE(walletdb_readkeyvalue)
{
    /**
     * When ReadKeyValue() reads from either a "key" or "wkey" it first reads the CDataStream steam into a
     * CPrivKey or CWalletKey respectively and then reads a hash of the pubkey and privkey into a uint256.
     * Wallets from 0.8 or before do not store the pubkey/privkey hash, trying to read the hash from old
     * wallets throws an exception, for backwards compatibility this read is wrapped in a try block to
     * silently fail. The test here makes sure the type of exception thrown from CDataStream::read()
     * matches the type we expect, otherwise we need to update the "key"/"wkey" exception type caught.
     */
    CDataStream ssValue(SER_DISK, CLIENT_VERSION);
    uint256 dummy;
    BOOST_CHECK_THROW(ssValue >> dummy, std::ios_base::failure);
}

// Helper: build a key/value stream pair for an HD chain DB record and run ReadKeyValue.
static bool TryReadHDChainRecord(CWallet& wallet, const std::string& dbKey, bool fCrypted, std::string& strErrOut)
{
    CHDChain chain;
    chain.SetCrypted(fCrypted);

    CDataStream ssKey(SER_DISK, CLIENT_VERSION);
    CDataStream ssValue(SER_DISK, CLIENT_VERSION);
    ssKey << dbKey;
    ssValue << chain;

    std::string strType;
    LOCK(wallet.cs_wallet);
    return ReadKeyValue(&wallet, ssKey, ssValue, strType, strErrOut);
}

BOOST_AUTO_TEST_CASE(walletdb_hdchain_type_mismatch)
{
    // Regression: a wallet record claiming HDCHAIN but carrying a crypted CHDChain
    // (or vice versa) used to trigger an assert and abort the process. It must now
    // surface as a graceful load error.
    std::string strErr;

    BOOST_CHECK(!TryReadHDChainRecord(m_wallet, DBKeys::HDCHAIN, /*fCrypted=*/true, strErr));
    BOOST_CHECK_EQUAL(strErr, "Error reading wallet database: HD chain type mismatch");

    strErr.clear();
    BOOST_CHECK(!TryReadHDChainRecord(m_wallet, DBKeys::CRYPTED_HDCHAIN, /*fCrypted=*/false, strErr));
    BOOST_CHECK_EQUAL(strErr, "Error reading wallet database: HD chain type mismatch");
}

BOOST_AUTO_TEST_SUITE_END()
