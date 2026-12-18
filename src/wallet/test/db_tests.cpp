// Copyright (c) 2018-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <boost/test/unit_test.hpp>

#include <clientversion.h>
#include <fs.h>
#include <streams.h>
#include <test/util/logging.h>
#include <test/util/setup_common.h>
#include <tinyformat.h>
#include <util/system.h>
#include <wallet/bdb.h>
#include <wallet/db.h>

#include <cerrno>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
std::string Bytes(const CDataStream& stream) { return std::string{reinterpret_cast<const char*>(stream.data()), stream.size()}; }

template <typename V>
std::string Stored(const V& value)
{
    CDataStream stream(SER_DISK, CLIENT_VERSION);
    stream << value;
    return Bytes(stream);
}

//! A batch over a database file whose cursor does not open.
class NoCursorBatch : public BerkeleyBatch
{
public:
    using BerkeleyBatch::BerkeleyBatch;
    bool StartCursor() override { return false; }
};

//! A batch over a database file whose third read fails.
class ThirdReadBatch : public BerkeleyBatch
{
public:
    explicit ThirdReadBatch(BerkeleyDatabase& database) : BerkeleyBatch(database, /*fReadOnly=*/true, /*fFlushOnCloseIn=*/true, /*add_version=*/false) {}
    bool ReadAtCursor(CDataStream& key, CDataStream& value, bool& complete) override
    {
        if (++m_reads == 3) {
            complete = false;
            return false;
        }
        return BerkeleyBatch::ReadAtCursor(key, value, complete);
    }

private:
    int m_reads{0};
};

//! What goes wrong in a FileDatabase's Rewrite.
enum class Fault {
    NONE,
    CURSOR,           //!< the cursor over the original does not open
    READ,             //!< the third record cannot be read
    PUT_LATE,         //!< the third record cannot be written into the copy: one of Berkeley DB's own codes, which are negative
    OPEN,             //!< the copy does not open, and no file is made
    OPEN_LATE,        //!< the copy's file is made, then opening it gives one of Berkeley DB's own codes, which are negative
    CLOSE_ORIGINAL,   //!< the original's handle cannot be closed once the records are copied
    CLOSE,            //!< the copy cannot be saved
    REMOVE_ORIGINAL,  //!< the original cannot be removed once the copy is saved
    ORIGINAL_GONE,    //!< the original is gone when it is to be removed, as when another process took it away
    MOVE_COPY,        //!< the copy cannot be renamed once the original is removed
};

//! A database file whose Rewrite meets one fault.
class FileDatabase : public BerkeleyDatabase
{
public:
    using BerkeleyDatabase::BerkeleyDatabase;
    Fault fault{Fault::NONE};
    //! The renames that Rewrite tried, from and to.
    std::vector<std::pair<std::string, std::string>> renames;

protected:
    std::unique_ptr<BerkeleyBatch> MakeRewriteSource() override
    {
        if (fault == Fault::CURSOR) return std::make_unique<NoCursorBatch>(*this, /*fReadOnly=*/true, /*fFlushOnCloseIn=*/true, /*add_version=*/false);
        if (fault == Fault::READ) return std::make_unique<ThirdReadBatch>(*this);
        return BerkeleyDatabase::MakeRewriteSource();
    }
    int PutRecord(Db& copy, Dbt& key, Dbt& value) override
    {
        if (fault == Fault::PUT_LATE && ++m_puts == 3) return DB_LOCK_DEADLOCK;
        return BerkeleyDatabase::PutRecord(copy, key, value);
    }
    int CloseFile(Db& original) override
    {
        // The original's handle is closed through this once the records are copied.
        const int ret{BerkeleyDatabase::CloseFile(original)};
        return fault == Fault::CLOSE_ORIGINAL ? EIO : ret;
    }
    int OpenRewriteCopy(Db& copy, const std::string& filename) override
    {
        if (fault == Fault::OPEN) return EACCES;
        const int ret{BerkeleyDatabase::OpenRewriteCopy(copy, filename)};
        return fault == Fault::OPEN_LATE ? DB_LOCK_NOTGRANTED : ret;
    }
    int CloseRewriteCopy(Db& copy) override
    {
        const int ret{BerkeleyDatabase::CloseRewriteCopy(copy)};
        return fault == Fault::CLOSE ? EIO : ret;
    }
    int RenameFile(const std::string& from, const std::string& to) override
    {
        renames.emplace_back(from, to);
        if (fault == Fault::MOVE_COPY && from == strFile + ".rewrite") return EACCES;
        return BerkeleyDatabase::RenameFile(from, to);
    }
    int RemoveFile(const std::string& filename) override
    {
        if (fault == Fault::REMOVE_ORIGINAL && filename == strFile) return EACCES;
        if (fault == Fault::ORIGINAL_GONE && filename == strFile) {
            BOOST_REQUIRE_EQUAL(BerkeleyDatabase::RemoveFile(filename), 0);
            return ENOENT;
        }
        return BerkeleyDatabase::RemoveFile(filename);
    }

private:
    int m_puts{0};
};

const std::string FILE_NAME{"wallet.dat"};
const auto POOL_KEY{std::make_pair(std::string{"pool"}, int64_t{7})};

//! Four records written to a database file: the version (not this client's, so that a file rewritten after all
//! shows it), one of the type a rewrite can be told to skip, and two others.
void WriteFourRecords(WalletDatabase& database)
{
    std::unique_ptr<DatabaseBatch> batch = database.MakeBatch();
    BOOST_REQUIRE(batch->Write(std::string{"version"}, 1));
    BOOST_REQUIRE(batch->Write(POOL_KEY, std::string{"left out"}));
    BOOST_REQUIRE(batch->Write(std::string{"kept"}, std::string{"one"}));
    BOOST_REQUIRE(batch->Write(std::string{"poolish"}, std::string{"another type, kept"}));
}

//! Every record of a database, key and value, as its cursor gives them. Read with a batch that writes nothing, not even
//! a version record, and whose close checkpoints the environment, as the batch of the reading before this change did:
//! an environment opened on the folder later does not redo the test's earlier rewrites from the log.
std::vector<std::pair<std::string, std::string>> RecordsOf(BerkeleyDatabase& database)
{
    std::vector<std::pair<std::string, std::string>> records;
    auto batch{std::make_unique<BerkeleyBatch>(database, /*fReadOnly=*/false, /*fFlushOnCloseIn=*/true, /*add_version=*/false)};
    BOOST_REQUIRE(batch->StartCursor());
    while (true) {
        CDataStream key(SER_DISK, CLIENT_VERSION);
        CDataStream value(SER_DISK, CLIENT_VERSION);
        bool complete;
        if (!batch->ReadAtCursor(key, value, complete)) {
            BOOST_REQUIRE(complete);
            break;
        }
        records.emplace_back(Bytes(key), Bytes(value));
    }
    batch->CloseCursor();
    return records;
}

//! The same records as a rewrite leaves them: the version record carries this client's version, and the records
//! whose key starts with `skip` are left out.
std::vector<std::pair<std::string, std::string>> Rewritten(std::vector<std::pair<std::string, std::string>> records, const std::string& skip = "")
{
    std::vector<std::pair<std::string, std::string>> rewritten;
    for (auto& [key, value] : records) {
        if (!skip.empty() && key.compare(0, skip.size(), skip) == 0) continue;
        if (key == Stored(std::string{"version"})) value = Stored(CLIENT_VERSION);
        rewritten.emplace_back(key, value);
    }
    return rewritten;
}

//! The records of a database file in a folder, opened anew, in an environment of its own.
std::vector<std::pair<std::string, std::string>> RecordsOfFileIn(const fs::path& dir, const std::string& name = FILE_NAME)
{
    BerkeleyDatabase database(GetBerkeleyEnv(dir), name);
    return RecordsOf(database);
}

//! The names of the files and folders in a folder.
std::set<std::string> NamesIn(const fs::path& dir)
{
    std::set<std::string> names;
    for (const auto& entry : fs::directory_iterator(dir)) names.insert(fs::PathToString(entry.path().filename()));
    return names;
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(db_tests, BasicTestingSetup)

static std::shared_ptr<BerkeleyEnvironment> GetWalletEnv(const fs::path& path, std::string& database_filename)
{
    fs::path data_file = BDBDataFile(path);
    database_filename = fs::PathToString(data_file.filename());
    return GetBerkeleyEnv(data_file.parent_path());
}

BOOST_AUTO_TEST_CASE(getwalletenv_file)
{
    std::string test_name = "test_name.dat";
    const fs::path datadir = gArgs.GetDataDirNet();
    fs::path file_path = datadir / test_name;
    std::ofstream f{file_path};
    f.close();

    std::string filename;
    std::shared_ptr<BerkeleyEnvironment> env = GetWalletEnv(file_path, filename);
    BOOST_CHECK_EQUAL(filename, test_name);
    BOOST_CHECK_EQUAL(env->Directory(), datadir);
}

BOOST_AUTO_TEST_CASE(getwalletenv_directory)
{
    std::string expected_name = "wallet.dat";
    const fs::path datadir = gArgs.GetDataDirNet();

    std::string filename;
    std::shared_ptr<BerkeleyEnvironment> env = GetWalletEnv(datadir, filename);
    BOOST_CHECK_EQUAL(filename, expected_name);
    BOOST_CHECK_EQUAL(env->Directory(), datadir);
}

BOOST_AUTO_TEST_CASE(getwalletenv_g_dbenvs_multiple)
{
    fs::path datadir = gArgs.GetDataDirNet() / "1";
    fs::path datadir_2 = gArgs.GetDataDirNet() / "2";
    std::string filename;

    std::shared_ptr<BerkeleyEnvironment> env_1 = GetWalletEnv(datadir, filename);
    std::shared_ptr<BerkeleyEnvironment> env_2 = GetWalletEnv(datadir, filename);
    std::shared_ptr<BerkeleyEnvironment> env_3 = GetWalletEnv(datadir_2, filename);

    BOOST_CHECK(env_1 == env_2);
    BOOST_CHECK(env_2 != env_3);
}

BOOST_AUTO_TEST_CASE(getwalletenv_g_dbenvs_free_instance)
{
    fs::path datadir = gArgs.GetDataDirNet() / "1";
    fs::path datadir_2 = gArgs.GetDataDirNet() / "2";
    std::string filename;

    std::shared_ptr <BerkeleyEnvironment> env_1_a = GetWalletEnv(datadir, filename);
    std::shared_ptr <BerkeleyEnvironment> env_2_a = GetWalletEnv(datadir_2, filename);
    env_1_a.reset();

    std::shared_ptr<BerkeleyEnvironment> env_1_b = GetWalletEnv(datadir, filename);
    std::shared_ptr<BerkeleyEnvironment> env_2_b = GetWalletEnv(datadir_2, filename);

    BOOST_CHECK(env_1_a != env_1_b);
    BOOST_CHECK(env_2_a == env_2_b);
}

// Rewrite on a database file: every record, key and value, the version this client's; told to skip a type, without
// its records. Opened anew, the file under its name holds the same.
BOOST_AUTO_TEST_CASE(a_rewritten_database_file_holds_its_records)
{
    const fs::path dir = gArgs.GetDataDirNet() / "rewritten";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        written = RecordsOf(database);
        BOOST_REQUIRE_EQUAL(written.size(), 4U);
        BOOST_REQUIRE(database.Rewrite());
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written));
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        BOOST_REQUIRE(database.Rewrite("\x04pool"));
        BOOST_CHECK(RecordsOf(database) == Rewritten(written, Stored(std::string{"pool"})));
    }
    BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written, Stored(std::string{"pool"})));
}

// Rewrite on a database file when the cursor over the original does not open: it fails, and the file under the
// original's name still holds every record, key and value, also when it is opened anew. Before the change the copy
// loop was left out, the rewrite counted as a success, and the empty copy took the original's place.
BOOST_AUTO_TEST_CASE(a_rewrite_whose_cursor_does_not_open_leaves_the_file)
{
    const fs::path dir = gArgs.GetDataDirNet() / "nocursor";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        written = RecordsOf(database);
        BOOST_REQUIRE_EQUAL(written.size(), 4U);

        database.fault = Fault::CURSOR;
        BOOST_CHECK(!database.Rewrite());
        BOOST_CHECK(RecordsOf(database) == written);
        BOOST_CHECK(!database.Rewrite("\x04pool"));
        BOOST_CHECK(RecordsOf(database) == written);
    }
    BOOST_CHECK(RecordsOfFileIn(dir) == written);

    // With a cursor that opens the same file is rewritten. The copy that the rewrites above left under its name holds
    // no record, so none of its records is in the way.
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        BOOST_CHECK(database.Rewrite());
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written));
}

// A step of Rewrite that fails: the rewrite fails, and the original keeps its name and every record. A copy that the
// rewrite made stays under its name, as it did before the change, and the next rewrite succeeds with it there: the
// records that it has are the original's, and the copy keeps them (DB_KEYEXIST). A removal of the original that fails
// is followed by the rename, as before the change, which Berkeley DB does not do over the original.
BOOST_AUTO_TEST_CASE(a_rewrite_that_fails_leaves_the_file_alone)
{
    const std::vector<std::pair<Fault, std::string>> faults{
        {Fault::READ, "read"}, {Fault::PUT_LATE, "putlate"}, {Fault::OPEN, "open"}, {Fault::OPEN_LATE, "openlate"},
        {Fault::CLOSE_ORIGINAL, "closeoriginal"}, {Fault::CLOSE, "close"}, {Fault::REMOVE_ORIGINAL, "removeoriginal"}};
    for (const auto& [fault, name] : faults) {
        BOOST_TEST_CONTEXT(name)
        {
            const fs::path dir = gArgs.GetDataDirNet() / fs::PathFromString(name);
            std::vector<std::pair<std::string, std::string>> written;
            {
                FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
                WriteFourRecords(database);
                written = RecordsOf(database);
                BOOST_REQUIRE_EQUAL(written.size(), 4U);
                std::set<std::string> names{NamesIn(dir)};
                // the copy, unless its file is not made
                if (fault != Fault::OPEN) names.insert(FILE_NAME + ".rewrite");

                database.fault = fault;
                BOOST_CHECK(!database.Rewrite());
                BOOST_CHECK(NamesIn(dir) == names);
                BOOST_CHECK(RecordsOf(database) == written);
                const std::vector<std::pair<std::string, std::string>> renames{{FILE_NAME + ".rewrite", FILE_NAME}};
                BOOST_CHECK(database.renames == (fault == Fault::REMOVE_ORIGINAL ? renames : decltype(renames){}));
            }
            BOOST_CHECK(RecordsOfFileIn(dir) == written);
            {
                FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
                BOOST_CHECK(database.Rewrite());
                // Checked here: an environment opened anew can make an empty copy again from its log, as before.
                BOOST_CHECK(!fs::exists(dir / "wallet.dat.rewrite"));
            }
            BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written));
        }
    }
}

// The original is gone when the rewrite is to remove it, as when another process took it away: the rewrite fails, and
// the rename is tried all the same, as before the change, so the copy, which holds every record as a rewrite leaves
// them, takes the original's name.
BOOST_AUTO_TEST_CASE(a_rewrite_whose_original_is_gone_puts_the_copy_in_its_place)
{
    const fs::path dir = gArgs.GetDataDirNet() / "gone";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        written = RecordsOf(database);
        BOOST_REQUIRE_EQUAL(written.size(), 4U);
        const std::set<std::string> names{NamesIn(dir)};
        database.fault = Fault::ORIGINAL_GONE;
        BOOST_CHECK(!database.Rewrite());
        BOOST_CHECK_MESSAGE(NamesIn(dir) == names, "the copy did not take the name of the original that was gone");
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written));
}

// The copy cannot take the database's name once the original is removed: the rewrite fails, as it did before the
// change, and the log names the rename's two paths. Here the copy holds every record as a rewrite leaves them, and no
// file has the database's name.
BOOST_AUTO_TEST_CASE(a_rewrite_whose_copy_cannot_take_the_name_fails)
{
    const fs::path dir = gArgs.GetDataDirNet() / "movecopy";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        written = RecordsOf(database);
        BOOST_REQUIRE_EQUAL(written.size(), 4U);
        ASSERT_DEBUG_LOG(strprintf("Can't rename %s to %s (error %d)\n", fs::PathToString(dir / "wallet.dat.rewrite"),
                                   fs::PathToString(dir / FILE_NAME), EACCES));
        database.fault = Fault::MOVE_COPY;
        BOOST_CHECK(!database.Rewrite());
        BOOST_CHECK(!fs::exists(dir / FILE_NAME));
    }
    BOOST_CHECK(RecordsOfFileIn(dir, FILE_NAME + ".rewrite") == Rewritten(written));
}

// The environment is not closed after a rewrite: opened again from its files as they are at that point, it recovers to
// the rewritten records.
BOOST_AUTO_TEST_CASE(a_rewrite_outlasts_an_unclean_stop)
{
    const fs::path dir = gArgs.GetDataDirNet() / "running";
    const fs::path stopped = gArgs.GetDataDirNet() / "stopped";
    FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
    WriteFourRecords(database);
    const std::vector<std::pair<std::string, std::string>> written{RecordsOf(database)};
    BOOST_REQUIRE(database.Rewrite("\x04pool"));
    fs::copy(dir, stopped, fs::copy_options::recursive);
    BOOST_CHECK(RecordsOfFileIn(stopped) == Rewritten(written, Stored(std::string{"pool"})));
}

// A key that is shorter than the one to leave out, or than the version's, is neither; nor is a longer key that starts
// as the version's does, whose value was replaced by the version before the change.
BOOST_AUTO_TEST_CASE(a_rewrite_keeps_short_keys)
{
    const fs::path dir = gArgs.GetDataDirNet() / "short";
    FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
    WriteFourRecords(database);
    {
        std::unique_ptr<DatabaseBatch> batch = database.MakeBatch();
        BOOST_REQUIRE(batch->Write(uint8_t{4}, std::string{"starts as pool does"}));
        BOOST_REQUIRE(batch->Write(uint8_t{7}, std::string{"starts as version does"}));
        BOOST_REQUIRE(batch->Write(std::make_pair(std::string{"version"}, uint8_t{1}), std::string{"longer than the version's key"}));
    }
    const std::vector<std::pair<std::string, std::string>> written{RecordsOf(database)};
    BOOST_REQUIRE_EQUAL(written.size(), 7U);
    BOOST_CHECK(database.Rewrite("\x04pool"));
    BOOST_CHECK(RecordsOf(database) == Rewritten(written, Stored(std::string{"pool"})));
}

// The batch that a rewrite copies from writes nothing into the file: a file without a version record has none after
// a rewrite that failed either. Before the change that batch added one.
BOOST_AUTO_TEST_CASE(a_rewrite_that_fails_writes_nothing_into_the_file)
{
    const fs::path dir = gArgs.GetDataDirNet() / "noversion";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        BOOST_REQUIRE(database.MakeBatch()->Erase(std::string{"version"}));
        written = RecordsOf(database);
        BOOST_REQUIRE_EQUAL(written.size(), 3U);
        database.fault = Fault::OPEN;
        BOOST_CHECK(!database.Rewrite());
        BOOST_CHECK(RecordsOf(database) == written);
    }
    BOOST_CHECK(RecordsOfFileIn(dir) == written);
}

// A database in memory has no file to rewrite, and no file is made for it in the working directory.
BOOST_AUTO_TEST_CASE(a_database_in_memory_is_not_rewritten)
{
    const std::set<std::string> names{NamesIn(fs::current_path())};
    BerkeleyDatabase database(std::make_shared<BerkeleyEnvironment>(), "");
    WriteFourRecords(database);
    const std::vector<std::pair<std::string, std::string>> written{RecordsOf(database)};
    BOOST_CHECK(!database.Rewrite());
    BOOST_CHECK(RecordsOf(database) == written);
    BOOST_CHECK(NamesIn(fs::current_path()) == names);
}

BOOST_AUTO_TEST_SUITE_END()
