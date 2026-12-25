// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <wallet/sqlite.h>

#include <test/util/setup_common.h>

#include <boost/test/unit_test.hpp>

#include <memory>
#include <string>

// The batches of an SQLite wallet share one connection, and so its transaction. The records stand for those of
// CWallet::EncryptWallet: the master key is written first, then each key encrypted, and its unencrypted record is erased.
namespace {
const std::string MASTER_KEY{"master key"};
const std::string PLAIN{"unencrypted key"};
const std::string CRYPTED{"encrypted key"};
const std::string OTHER{"best block"};

struct Database : public BasicTestingSetup {
    SQLiteDatabase db{"", "", /*mock=*/true};
    std::unique_ptr<DatabaseBatch> batch{db.MakeBatch()};

    void Exec(const std::string& sql) { BOOST_REQUIRE_EQUAL(sqlite3_exec(db.m_db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK); }

    //! As after the first record of an encryption
    void Begin()
    {
        if (!batch->Exists(PLAIN)) BOOST_REQUIRE(batch->Write(PLAIN, 1));
        BOOST_REQUIRE(batch->TxnBegin());
        BOOST_REQUIRE(batch->Write(MASTER_KEY, 2));
    }

    //! The rest of it is refused, and the key is there as it was
    void CheckLost(DatabaseBatch& lost)
    {
        BOOST_CHECK(!lost.Write(CRYPTED, 3));
        BOOST_CHECK(!lost.Erase(PLAIN));
        BOOST_CHECK(lost.Exists(PLAIN));
        BOOST_CHECK(!lost.Exists(CRYPTED));
        BOOST_CHECK(!lost.Exists(MASTER_KEY));
        BOOST_CHECK(!lost.TxnBegin());
    }
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(sqlite_tests, Database)

// A batch that was closed, as that of CWallet::chainStateFlushed, rolled back the transaction of another one, which went on
// without the master key.
BOOST_AUTO_TEST_CASE(another_batch_leaves_the_transaction_alone)
{
    Begin();
    {
        auto other = db.MakeBatch();
        BOOST_CHECK(other->Write(OTHER, 4));
    }
    BOOST_CHECK(batch->Write(CRYPTED, 3));
    BOOST_CHECK(batch->Erase(PLAIN));
    {
        auto other = db.MakeBatch();
        BOOST_CHECK(!other->TxnBegin());
        BOOST_CHECK(!other->TxnCommit());
        BOOST_CHECK(!other->TxnAbort());
    }
    BOOST_CHECK(batch->TxnCommit());
    BOOST_CHECK(batch->Exists(MASTER_KEY));
    BOOST_CHECK(batch->Exists(CRYPTED));
    BOOST_CHECK(batch->Exists(OTHER));
    BOOST_CHECK(!batch->Exists(PLAIN));
}

BOOST_AUTO_TEST_CASE(a_batch_that_is_closed_aborts_its_own_transaction)
{
    Begin();
    BOOST_CHECK(batch->Erase(PLAIN));
    batch = db.MakeBatch();
    BOOST_CHECK(batch->Exists(PLAIN));
    BOOST_CHECK(!batch->Exists(MASTER_KEY));
    // and the next one can begin
    Begin();
    BOOST_CHECK(batch->TxnAbort());
    BOOST_CHECK(!batch->TxnAbort());
    BOOST_CHECK(!batch->Exists(MASTER_KEY));
}

// What the batch wrote then was committed at once, each record alone.
BOOST_AUTO_TEST_CASE(a_batch_does_not_write_without_its_transaction)
{
    for (const bool commit : {true, false}) {
        Begin();
        Exec("ROLLBACK TRANSACTION"); // as SQLite does it itself
        CheckLost(*batch);
        BOOST_CHECK(!(commit ? batch->TxnCommit() : batch->TxnAbort()));
        // Now it is over for the batch as well
        BOOST_CHECK(batch->Write(OTHER, 4));
    }
}

// Also if another batch has begun one since: that is not taken for the lost one, and does not end with this batch.
BOOST_AUTO_TEST_CASE(the_next_transaction_is_not_the_lost_one)
{
    Begin();
    Exec("ROLLBACK TRANSACTION");
    auto other = db.MakeBatch();
    BOOST_REQUIRE(other->TxnBegin());
    BOOST_CHECK(other->Write(OTHER, 4));
    CheckLost(*batch);
    BOOST_CHECK(!batch->TxnCommit());
    batch.reset();
    BOOST_CHECK(other->TxnCommit());
    BOOST_CHECK(other->Exists(OTHER));
}

// The disk gets full while another batch writes: SQLite rolls the transaction back, whoever has begun it.
BOOST_AUTO_TEST_CASE(a_full_disk)
{
    Begin();
    Exec("PRAGMA max_page_count = 1"); // it is set to the pages that there are
    BOOST_CHECK(!db.MakeBatch()->Write(OTHER, std::string(1 << 20, 'x')));
    BOOST_CHECK(sqlite3_get_autocommit(db.m_db) != 0);
    CheckLost(*batch);
    BOOST_CHECK(!batch->TxnCommit());
}

BOOST_AUTO_TEST_SUITE_END()
