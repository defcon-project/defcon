// Copyright (c) 2018-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <boost/test/unit_test.hpp>

#include <clientversion.h>
#include <fs.h>
#include <interfaces/wallet.h>
#include <logging.h>
#include <streams.h>
#include <test/util/logging.h>
#include <test/util/setup_common.h>
#include <threadsafety.h>
#include <tinyformat.h>
#include <univalue.h>
#include <util/system.h>
#include <util/translation.h>
#include <wallet/bdb.h>
#include <wallet/db.h>
#include <wallet/wallet.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifndef WIN32
#include <unistd.h>
#endif

/* defined in logging.cpp */
namespace BCLog {
    std::string LogEscapeMessage(const std::string& str);
}

namespace {
using Records = std::vector<std::pair<std::string, std::string>>;
using Renames = std::vector<std::pair<std::string, std::string>>;
using Lines = std::vector<std::string>;

//! Lines as the log writes them: it escapes control characters (a tab, say), which the path of the test's folder may
//! have, and leaves the line ends.
Lines Logged(Lines lines)
{
    for (std::string& line : lines) line = BCLog::LogEscapeMessage(line);
    return lines;
}

std::string Bytes(const CDataStream& stream) { return std::string{reinterpret_cast<const char*>(stream.data()), stream.size()}; }

template <typename V>
std::string Stored(const V& value)
{
    CDataStream stream(SER_DISK, CLIENT_VERSION);
    stream << value;
    return Bytes(stream);
}

//! The name that a rewrite whose number is n gives its copy.
std::string CopyName(uint32_t n) { return strprintf("%08x.rew", n); }

//! Whether a name is one that a rewrite gives a copy: eight lowercase hexadecimal digits and ".rew", 12 bytes.
bool IsCopyName(const std::string& name)
{
    if (name.size() != 12 || name.compare(8, 4, ".rew") != 0) return false;
    return std::all_of(name.begin(), name.begin() + 8, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

//! The bytes of a file.
std::string FileBytes(const fs::path& path)
{
    std::ifstream file{path, std::ios::binary};
    BOOST_REQUIRE_MESSAGE(file.good(), fs::PathToString(path));
    return std::string{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

//! A database file that another program made, in a folder of its own: one database in it, under the name given, with
//! the records given. Its log sequence numbers are reset, as those of a file that can be copied elsewhere, and it has a
//! file id of its own.
fs::path MakeForeignFile(const fs::path& dir, const std::string& database_name, Records records)
{
    {
        std::shared_ptr<BerkeleyEnvironment> env{GetBerkeleyEnv(dir)};
        bilingual_str error;
        BOOST_REQUIRE(env->Open(error));
        Db db(env->dbenv.get(), 0);
        BOOST_REQUIRE_EQUAL(db.open(nullptr, "foreign.dat", database_name.c_str(), DB_BTREE, DB_CREATE, 0), 0);
        for (auto& [key, value] : records) {
            Dbt dat_key(key.data(), key.size());
            Dbt dat_value(value.data(), value.size());
            BOOST_REQUIRE_EQUAL(db.put(nullptr, &dat_key, &dat_value, 0), 0);
        }
        BOOST_REQUIRE_EQUAL(db.close(0), 0);
        env->CheckpointLSN("foreign.dat");
    }
    return dir / "foreign.dat";
}

//! The lines that rewrites log about their steps while it lives, after the log's prefix, with their line end: not
//! those of a rewrite's start and of its end.
class RewriteLog
{
public:
    RewriteLog() : m_callback{LogInstance().PushBackCallback([this](const std::string& line) { Add(line); })} {}
    ~RewriteLog() { LogInstance().DeleteCallback(m_callback); }
    RewriteLog(const RewriteLog&) = delete;
    RewriteLog& operator=(const RewriteLog&) = delete;

    Lines Steps() const
    {
        StdLockGuard lock(m_mutex);
        return m_steps;
    }

private:
    void Add(const std::string& line)
    {
        static const std::string MARKER{"BerkeleyBatch::Rewrite: "};
        const size_t at{line.find(MARKER)};
        if (at == std::string::npos) return;
        const std::string step{line.substr(at + MARKER.size())};
        if (step.rfind("Rewriting ", 0) == 0 || step.rfind("Failed to rewrite database file ", 0) == 0) return;
        StdLockGuard lock(m_mutex);
        m_steps.push_back(step);
    }

    // Not a Mutex: a lock that logs its contention would log again from within the log.
    mutable StdMutex m_mutex;
    Lines m_steps GUARDED_BY(m_mutex);
    std::list<std::function<void(const std::string&)>>::iterator m_callback;
};

//! The full path of a name in a folder, as a rewrite gives it to the log (Logged() makes it what the log writes).
std::string PathIn(const fs::path& dir, const std::string& name) { return fs::PathToString(dir / fs::PathFromString(name)); }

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
    KEY_TWICE,        //!< the copy is given the third record's key a second time (DB_KEYEXIST)
    PUT_LATE,         //!< the third record cannot be written into the copy: one of Berkeley DB's own codes, which are negative
    OPEN,             //!< the copy does not open, and no file is made
    OPEN_LATE,        //!< the copy's file is made, then opening it gives one of Berkeley DB's own codes, which are negative
    COPY_TAKEN,       //!< another program makes a database file under the copy's name after it was found free
    CLOSE_ORIGINAL,   //!< the original's handle cannot be closed once the records are copied
    CLOSE,            //!< the copy cannot be saved
    NO_ORIGINAL,      //!< the original does not open again: its file is no database file any more
    REMOVE_ORIGINAL,  //!< the original cannot be removed once the copy is saved
    ORIGINAL_GONE,    //!< the original is gone when it is to be removed, as when another process took it away
    MOVE_COPY,        //!< the copy cannot be renamed once the original is removed
};

//! How a FileDatabase draws the number of its copy's name.
enum class Nonce {
    SEQUENCE, //!< 1, 2, 3 ... over the database's life
    ONE,      //!< always 1
    REAL,     //!< at random, as outside the tests
};

//! A database file whose Rewrite meets one fault.
class FileDatabase : public BerkeleyDatabase
{
public:
    using BerkeleyDatabase::BerkeleyDatabase;
    Fault fault{Fault::NONE};
    Nonce nonce{Nonce::SEQUENCE};
    //! How many numbers were drawn
    int draws{0};
    //! The renames that Rewrite tried, from and to.
    std::vector<std::pair<std::string, std::string>> renames;
    //! COPY_TAKEN: the database file that another program makes under the copy's name
    fs::path another_file;
    //! The code of the last opening of a copy
    int open_code{0};

protected:
    fs::path PathOf(const std::string& name) const { return env->Directory() / fs::PathFromString(name); }

    uint32_t RewriteNonce() override
    {
        ++draws;
        if (nonce == Nonce::REAL) return BerkeleyDatabase::RewriteNonce();
        return nonce == Nonce::ONE ? 1 : static_cast<uint32_t>(draws);
    }
    std::unique_ptr<BerkeleyBatch> MakeRewriteSource() override
    {
        m_puts = 0;
        // The original's handle is closed when the rewrite opens it again.
        if (fault == Fault::NO_ORIGINAL) std::ofstream{PathOf(strFile), std::ios::binary | std::ios::trunc} << std::string(4096, 'x');
        if (fault == Fault::CURSOR) return std::make_unique<NoCursorBatch>(*this, /*fReadOnly=*/true, /*fFlushOnCloseIn=*/true, /*add_version=*/false);
        if (fault == Fault::READ) return std::make_unique<ThirdReadBatch>(*this);
        return BerkeleyDatabase::MakeRewriteSource();
    }
    int PutRecord(Db& copy, Dbt& key, Dbt& value) override
    {
        const bool third{++m_puts == 3};
        if (third && fault == Fault::PUT_LATE) return DB_LOCK_DEADLOCK;
        if (third && fault == Fault::KEY_TWICE) {
            if (const int ret{BerkeleyDatabase::PutRecord(copy, key, value)}; ret != 0) return ret;
        }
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
        if (fault == Fault::COPY_TAKEN) fs::copy_file(another_file, PathOf(filename), fs::copy_options::none);
        open_code = BerkeleyDatabase::OpenRewriteCopy(copy, filename);
        return fault == Fault::OPEN_LATE ? DB_LOCK_NOTGRANTED : open_code;
    }
    int CloseRewriteCopy(Db& copy) override
    {
        const int ret{BerkeleyDatabase::CloseRewriteCopy(copy)};
        return fault == Fault::CLOSE ? EIO : ret;
    }
    int RenameFile(const std::string& from, const std::string& to) override
    {
        renames.emplace_back(from, to);
        if (fault == Fault::MOVE_COPY && to == strFile) return EACCES;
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
//! a version record. With checkpoint, its close checkpoints the environment, as the batch of the reading before this
//! change did: an environment opened on the folder later does not redo the test's earlier rewrites from the log.
std::vector<std::pair<std::string, std::string>> RecordsOf(BerkeleyDatabase& database, bool checkpoint = true)
{
    std::vector<std::pair<std::string, std::string>> records;
    auto batch{std::make_unique<BerkeleyBatch>(database, /*fReadOnly=*/!checkpoint, /*fFlushOnCloseIn=*/checkpoint, /*add_version=*/false)};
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

//! The records of a named database in a database file of a folder, read with a handle of its own.
Records RecordsOfDatabaseIn(const fs::path& dir, const std::string& file, const std::string& database_name)
{
    std::shared_ptr<BerkeleyEnvironment> env{GetBerkeleyEnv(dir)};
    bilingual_str error;
    BOOST_REQUIRE(env->Open(error));
    Records records;
    Db db(env->dbenv.get(), 0);
    BOOST_REQUIRE_EQUAL(db.open(nullptr, file.c_str(), database_name.c_str(), DB_BTREE, DB_RDONLY, 0), 0);
    Dbc* cursor{nullptr};
    BOOST_REQUIRE_EQUAL(db.cursor(nullptr, &cursor, 0), 0);
    int ret;
    while (true) {
        Dbt key, value;
        key.set_flags(DB_DBT_MALLOC);
        value.set_flags(DB_DBT_MALLOC);
        if ((ret = cursor->get(&key, &value, DB_NEXT)) != 0) break;
        records.emplace_back(std::string{static_cast<const char*>(key.get_data()), key.get_size()},
                             std::string{static_cast<const char*>(value.get_data()), value.get_size()});
        free(key.get_data());
        free(value.get_data());
    }
    BOOST_CHECK_EQUAL(ret, DB_NOTFOUND);
    BOOST_REQUIRE_EQUAL(cursor->close(), 0);
    BOOST_REQUIRE_EQUAL(db.close(0), 0);
    return records;
}

//! nWalletBackups for the time it lives.
class KeepBackups
{
public:
    explicit KeepBackups(int backups) { nWalletBackups = backups; }
    ~KeepBackups() { nWalletBackups = m_before; }

private:
    const int m_before{nWalletBackups};
};

//! -walletbackupsdir forced to a folder for the time it lives, and given back after: one given on the test's command
//! line could name a folder with real backups, which the cleanup would remove.
class ForcedBackupsDir
{
public:
    explicit ForcedBackupsDir(const fs::path& dir)
    {
        gArgs.LockSettings([&](util::Settings& settings) {
            if (const auto it{settings.forced_settings.find("walletbackupsdir")}; it != settings.forced_settings.end()) m_before = it->second;
        });
        gArgs.ForceSetArg("-walletbackupsdir", fs::PathToString(dir));
    }
    ~ForcedBackupsDir()
    {
        gArgs.LockSettings([&](util::Settings& settings) {
            if (m_before) {
                settings.forced_settings["walletbackupsdir"] = *m_before;
            } else {
                settings.forced_settings.erase("walletbackupsdir");
            }
        });
    }
    ForcedBackupsDir(const ForcedBackupsDir&) = delete;
    ForcedBackupsDir& operator=(const ForcedBackupsDir&) = delete;

private:
    std::optional<util::SettingsValue> m_before;
};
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

    // With a cursor that opens the same file is rewritten. The two rewrites above left their empty copies under the
    // names of numbers 1 and 2, which are not free, so this one takes number 3.
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        BOOST_CHECK(database.Rewrite());
        BOOST_CHECK(database.renames == (Renames{{CopyName(3), FILE_NAME}}));
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written));
}

// A step of Rewrite that fails: the rewrite fails, the log names the step, and the original keeps its name and every
// record. A copy that the rewrite made stays under its name, which the next rewrite does not take again: it takes the
// next number, and the copy that was left keeps its bytes. Before the change the next rewrite opened that copy and kept
// the records that it had (DB_KEYEXIST). A removal of the original that fails is followed by the rename, as before the
// change, which Berkeley DB does not do over the original (EEXIST).
BOOST_AUTO_TEST_CASE(a_rewrite_that_fails_leaves_the_file_alone)
{
    const std::vector<std::pair<Fault, std::string>> faults{
        {Fault::READ, "read"}, {Fault::KEY_TWICE, "twice"}, {Fault::PUT_LATE, "putlate"}, {Fault::OPEN, "open"},
        {Fault::OPEN_LATE, "openlate"}, {Fault::CLOSE_ORIGINAL, "closeoriginal"}, {Fault::CLOSE, "close"},
        {Fault::REMOVE_ORIGINAL, "removeoriginal"}};
    for (const auto& [fault, name] : faults) {
        BOOST_TEST_CONTEXT(name)
        {
            const fs::path dir = gArgs.GetDataDirNet() / fs::PathFromString(name);
            const std::string original{PathIn(dir, FILE_NAME)};
            const std::string copy{PathIn(dir, CopyName(1))};
            const std::string copied{strprintf("Copied %s into %s\n", original, copy)};
            Lines steps;
            switch (fault) {
            case Fault::READ:
            case Fault::KEY_TWICE:
            case Fault::PUT_LATE:
                steps = {strprintf("Can't copy database file %s into %s\n", original, copy)};
                break;
            case Fault::OPEN:
                steps = {strprintf("Can't create database file %s (error %d)\n", copy, EACCES)};
                break;
            case Fault::OPEN_LATE:
                steps = {strprintf("Can't create database file %s (error %d)\n", copy, DB_LOCK_NOTGRANTED)};
                break;
            case Fault::CLOSE_ORIGINAL:
                steps = {copied, strprintf("Can't close %s (error %d)\n", original, EIO)};
                break;
            case Fault::CLOSE:
                steps = {copied, strprintf("Can't save database file %s (error %d)\n", copy, EIO)};
                break;
            case Fault::REMOVE_ORIGINAL:
                steps = {copied, strprintf("Can't remove %s (error %d)\n", original, EACCES), strprintf("Can't rename %s to %s (error %d)\n", copy, original, EEXIST)};
                break;
            default:
                BOOST_FAIL("no fault of this test");
            }
            std::vector<std::pair<std::string, std::string>> written;
            std::string left;
            {
                FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
                WriteFourRecords(database);
                written = RecordsOf(database);
                BOOST_REQUIRE_EQUAL(written.size(), 4U);
                std::set<std::string> names{NamesIn(dir)};
                // the copy, unless its file is not made
                if (fault != Fault::OPEN) names.insert(CopyName(1));

                database.fault = fault;
                const RewriteLog log;
                BOOST_CHECK(!database.Rewrite());
                BOOST_CHECK(log.Steps() == Logged(steps));
                BOOST_CHECK(NamesIn(dir) == names);
                BOOST_CHECK(RecordsOf(database) == written);
                const Renames renames{{CopyName(1), FILE_NAME}};
                BOOST_CHECK(database.renames == (fault == Fault::REMOVE_ORIGINAL ? renames : Renames{}));
                if (fault != Fault::OPEN) left = FileBytes(dir / fs::PathFromString(CopyName(1)));
            }
            BOOST_CHECK(RecordsOfFileIn(dir) == written);
            {
                FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
                BOOST_CHECK(database.Rewrite());
                const uint32_t next{fault == Fault::OPEN ? 1U : 2U};
                BOOST_CHECK(database.renames == (Renames{{CopyName(next), FILE_NAME}}));
            }
            BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written));
            if (fault != Fault::OPEN) BOOST_CHECK(FileBytes(dir / fs::PathFromString(CopyName(1))) == left);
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
        ASSERT_DEBUG_LOG(BCLog::LogEscapeMessage(strprintf("Can't rename %s to %s (error %d)\n", PathIn(dir, CopyName(1)),
                                                           PathIn(dir, FILE_NAME), EACCES)));
        database.fault = Fault::MOVE_COPY;
        BOOST_CHECK(!database.Rewrite());
        BOOST_CHECK(!fs::exists(dir / FILE_NAME));
    }
    BOOST_CHECK(RecordsOfFileIn(dir, CopyName(1)) == Rewritten(written));
}

// Files under the names of a rewrite's numbers: a database file of another program that holds only a database other
// than "main", an earlier copy with a "main" that has one of the wallet's keys, and an empty file. A rewrite does not
// take their names, writes nothing into them and removes none: it takes the first number whose name is free. Before
// the change a file under the copy's name was opened, and the records were written into it.
BOOST_AUTO_TEST_CASE(a_rewrite_leaves_files_under_its_names_alone)
{
    const fs::path base = gArgs.GetDataDirNet();
    const Records earlier{{Stored(std::string{"gone"}), Stored(std::string{"a record that the wallet no longer has"})},
                          {Stored(std::string{"kept"}), Stored(std::string{"an earlier value"})}};
    const Records other{{Stored(std::string{"another"}), Stored(std::string{"program's record"})}};
    const fs::path other_only{MakeForeignFile(base / "otheronly", "other", other)};
    const fs::path earlier_main{MakeForeignFile(base / "earliermain", "main", earlier)};
    const fs::path dir = base / "taken";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        written = RecordsOf(database);
        fs::copy_file(other_only, dir / fs::PathFromString(CopyName(1)), fs::copy_options::none);
        fs::copy_file(earlier_main, dir / fs::PathFromString(CopyName(2)), fs::copy_options::none);
        std::ofstream{dir / fs::PathFromString(CopyName(3))};
        const std::set<std::string> names{NamesIn(dir)};
        BOOST_CHECK(database.Rewrite());
        BOOST_CHECK(database.renames == (Renames{{CopyName(4), FILE_NAME}}));
        BOOST_CHECK(NamesIn(dir) == names);
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    BOOST_CHECK(FileBytes(dir / fs::PathFromString(CopyName(1))) == FileBytes(other_only));
    BOOST_CHECK(RecordsOfDatabaseIn(dir, CopyName(1), "other") == other);
    BOOST_CHECK(FileBytes(dir / fs::PathFromString(CopyName(2))) == FileBytes(earlier_main));
    BOOST_CHECK(FileBytes(dir / fs::PathFromString(CopyName(3))).empty());
    BOOST_CHECK(RecordsOfFileIn(dir, CopyName(2)) == earlier);
    BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written));
}

// Another program makes a database file with a "main" under the copy's name after the rewrite found it free: the copy
// is not opened (EEXIST), nothing is written into that file, and the rewrite fails. Were it opened, the three records
// before the version, the one key that file has, would get into it. The next rewrite takes the next number.
BOOST_AUTO_TEST_CASE(a_rewrite_opens_no_database_under_its_name)
{
    const fs::path base = gArgs.GetDataDirNet();
    const fs::path another{MakeForeignFile(base / "another", "main", {{Stored(std::string{"foreign"}), Stored(std::string{"another program's record"})},
                                                                      {Stored(std::string{"version"}), Stored(1)}})};
    const std::string another_bytes{FileBytes(another)};
    const fs::path dir = base / "takenlater";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        written = RecordsOf(database);
        database.another_file = another;
        database.fault = Fault::COPY_TAKEN;
        const RewriteLog log;
        BOOST_CHECK(!database.Rewrite());
        BOOST_CHECK_EQUAL(database.open_code, EEXIST);
        BOOST_CHECK(log.Steps() == Logged({strprintf("Can't create database file %s (error %d)\n", PathIn(dir, CopyName(1)), EEXIST)}));
        BOOST_CHECK(FileBytes(dir / fs::PathFromString(CopyName(1))) == another_bytes);
        BOOST_CHECK(RecordsOf(database) == written);
    }
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        BOOST_CHECK(database.Rewrite());
        BOOST_CHECK(database.renames == (Renames{{CopyName(2), FILE_NAME}}));
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    BOOST_CHECK(FileBytes(dir / fs::PathFromString(CopyName(1))) == another_bytes);
}

// A name that another database of the environment has is not free, also when no file has it: a file made under it
// would be that database's. Nor is a name that a file system may take for the same file: one that differs in case
// only, one with a NUL byte after it, where Berkeley DB ends the name, one with a dot or a stream after it, which Win32
// takes for the file itself, and one with a character in it that HFS+ leaves out when it compares names (U+200C). The
// rewrite takes the next number.
BOOST_AUTO_TEST_CASE(a_rewrite_takes_no_name_of_another_database)
{
    const std::vector<std::pair<std::string, std::string>> others{
        {CopyName(1), "othername"}, {"00000001.REW", "othercase"}, {CopyName(1) + std::string(1, '\0'), "othernul"},
        {CopyName(1) + ".", "otherdot"}, {CopyName(1) + ":stream", "otherstream"},
        {"00000001.r\xE2\x80\x8C" "ew", "otherignored"}};
    for (const auto& [other_name, folder] : others) {
        BOOST_TEST_CONTEXT(folder)
        {
            const fs::path dir = gArgs.GetDataDirNet() / fs::PathFromString(folder);
            FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
            WriteFourRecords(database);
            const std::vector<std::pair<std::string, std::string>> written{RecordsOf(database)};
            const BerkeleyDatabase other(GetBerkeleyEnv(dir), other_name);
            BOOST_CHECK(database.Rewrite());
            BOOST_CHECK(database.renames == (Renames{{CopyName(2), FILE_NAME}}));
            BOOST_CHECK(!fs::exists(dir / fs::PathFromString(CopyName(1))));
            BOOST_CHECK(RecordsOf(database) == Rewritten(written));
        }
    }
}

// No number has a free name: the rewrite draws eight, then fails, and the file keeps its records. The original is
// opened before the names are drawn, as it was before the change. When it does not open (its file is no database file
// any more), the rewrite stops with the error of its batch, before any name is drawn, the database stays counted as in
// use, and its log is kept when it is closed, as the wallet tool closes it. Were it opened after the names, it would
// not be opened at all, and the log would be removed.
BOOST_AUTO_TEST_CASE(a_rewrite_without_a_free_name_opens_the_original_first)
{
    for (const bool opens : {true, false}) {
        const fs::path dir = gArgs.GetDataDirNet() / (opens ? "nonames" : "nonamesnofile");
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        const std::vector<std::pair<std::string, std::string>> written{RecordsOf(database)};
        std::ofstream{dir / fs::PathFromString(CopyName(1))};
        database.nonce = Nonce::ONE;
        if (opens) {
            const std::set<std::string> names{NamesIn(dir)};
            const RewriteLog log;
            BOOST_CHECK(!database.Rewrite());
            BOOST_CHECK(log.Steps() == Logged({strprintf("No free name for the rewrite of %s\n", PathIn(dir, FILE_NAME))}));
            BOOST_CHECK_EQUAL(database.draws, 8);
            BOOST_CHECK(NamesIn(dir) == names);
            BOOST_CHECK(RecordsOf(database) == written);
            continue;
        }
        database.fault = Fault::NO_ORIGINAL;
        BOOST_CHECK_THROW(database.Rewrite(), std::runtime_error);
        BOOST_CHECK_EQUAL(database.draws, 0);
        database.Close();
        BOOST_CHECK_MESSAGE(fs::exists(dir / "database") && !fs::is_empty(dir / "database"), "the log of the environment is kept");
    }
}

// The new file has the records of the old one and nothing else of it: no bytes of the records that were erased before, as the plaintext keys
// are by an encryption. Berkeley DB clears only the header of a new page and writes all of it. Before the change the copy's pages had what
// was in their memory: pages of the original that the cache of 1 MiB had dropped, here from a file of more than 2 MiB, or, with a small
// file, memory that the process had used and freed.
BOOST_AUTO_TEST_CASE(a_rewritten_file_has_no_bytes_of_erased_records)
{
    const std::string erased(400, 'E');
    for (const int count : {6000, 60}) {
        BOOST_TEST_CONTEXT(count << " erased records")
        {
            const fs::path dir = gArgs.GetDataDirNet() / strprintf("erased%d", count);
            FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
            {
                const std::unique_ptr<DatabaseBatch> batch{database.MakeBatch()};
                BOOST_REQUIRE(batch->TxnBegin());
                for (int i{0}; i < count; ++i) BOOST_REQUIRE(batch->Write(std::make_pair(std::string{"erased"}, i), erased));
                BOOST_REQUIRE(batch->TxnCommit());
                BOOST_REQUIRE(batch->TxnBegin());
                for (int i{0}; i < count; ++i) {
                    BOOST_REQUIRE(batch->Erase(std::make_pair(std::string{"erased"}, i)));
                    BOOST_REQUIRE(batch->Write(std::make_pair(std::string{"kept"}, i), std::string(400, 'k')));
                }
                BOOST_REQUIRE(batch->TxnCommit());
            }
            const std::vector<std::pair<std::string, std::string>> written{RecordsOf(database)};
            BOOST_REQUIRE_EQUAL(written.size(), size_t(count) + 1); // and the version
            { // memory of the size of a page that is freed with the bytes in it
                std::vector<std::string> freed(2000);
                for (size_t i{0}; i < freed.size(); ++i) freed[i].assign(4096 + 8 * (i % 64), 'E');
            }
            BOOST_REQUIRE(database.Rewrite());
            BOOST_CHECK(RecordsOf(database) == Rewritten(written));
            database.Close();
            BOOST_CHECK_EQUAL(FileBytes(dir / FILE_NAME).find(erased.substr(0, 32)), std::string::npos);
        }
    }
}

// (a) An empty file under the copy's name, as the recovery of an environment left one after an unclean stop: the
// rewrite takes the next number and leaves that file. (b) The order of the round that stopped before the change: a
// rewrite, a reading that does not checkpoint, the environment opened again, which recovers from its log, and a second
// rewrite, which is done.
BOOST_AUTO_TEST_CASE(a_rewrite_after_an_unclean_stop_takes_a_new_name)
{
    {
        const fs::path dir = gArgs.GetDataDirNet() / "emptyname";
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        const std::vector<std::pair<std::string, std::string>> written{RecordsOf(database)};
        std::ofstream{dir / fs::PathFromString(CopyName(1))};
        BOOST_CHECK(database.Rewrite());
        BOOST_CHECK(database.renames == (Renames{{CopyName(2), FILE_NAME}}));
        BOOST_CHECK(fs::exists(dir / fs::PathFromString(CopyName(1))) && fs::file_size(dir / fs::PathFromString(CopyName(1))) == 0);
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    const fs::path dir = gArgs.GetDataDirNet() / "unclean";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        written = RecordsOf(database);
        BOOST_REQUIRE(database.Rewrite());
        BOOST_CHECK(RecordsOf(database, /*checkpoint=*/false) == Rewritten(written));
    }
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        BOOST_CHECK(database.Rewrite());
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    BOOST_CHECK(RecordsOfFileIn(dir) == Rewritten(written));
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

// A database that has to exist is not made when its file is not there as the lock that a rewrite holds is taken: a
// rewrite removes the file before the copy takes its name, and a load that waited for it would make the file anew, as
// a new wallet. The wallet's folder is gone, or it is there without its data file.
BOOST_AUTO_TEST_CASE(a_database_that_has_to_exist_is_not_made)
{
    const fs::path dir = gArgs.GetDataDirNet() / "missing";
    fs::create_directories(dir / "folder");
    for (const std::string& name : {std::string{"gone.dat"}, std::string{"folder"}}) {
        BOOST_TEST_CONTEXT(name)
        {
            DatabaseOptions options;
            options.require_existing = true;
            DatabaseStatus status{DatabaseStatus::SUCCESS};
            bilingual_str error;
            const fs::path path{dir / fs::PathFromString(name)};
            BOOST_CHECK(!MakeBerkeleyDatabase(path, options, status, error));
            BOOST_CHECK(status == DatabaseStatus::FAILED_NOT_FOUND);
            // The message names the data file that was looked for: a wallet's folder can be there without it.
            BOOST_CHECK_EQUAL(error.original, strprintf("Failed to load database path '%s'. Data file '%s' does not exist.",
                                                        fs::PathToString(path), fs::PathToString(path / "wallet.dat")));
        }
    }
    BOOST_CHECK(NamesIn(dir) == std::set<std::string>{"folder"});
    BOOST_CHECK(NamesIn(dir / "folder").empty());
}

// The automatic backups that are kept: only files under the names that backups are given count, whatever their age.
// Here the backups folder holds files named after the wallet with other endings: the name that a rewrite gave its copy
// before the change, newer than the new backup, and another. Then a wallet whose name is a number, as the name of a
// rewrite's copy is, beside such a copy. Before the change every file named after the wallet with an ending counted:
// they took the place of backups, the backups were removed, and so could they be.
BOOST_AUTO_TEST_CASE(the_files_of_a_rewrite_are_not_backups)
{
    const fs::path backups = gArgs.GetDataDirNet() / "ownbackups";
    const ForcedBackupsDir forced{backups};
    BOOST_REQUIRE(gArgs.GetBackupsDirPath() == backups);
    fs::create_directories(backups);
    const auto now{fs::file_time_type::clock::now()};
    const auto make = [&](const std::string& name, std::chrono::hours age) {
        {
            std::ofstream file{backups / fs::PathFromString(name)};
            file << name;
        }
        fs::last_write_time(backups / fs::PathFromString(name), now + age);
    };
    {
        const KeepBackups keep{2};
        // The wallet without a name is wallet.dat: its backups are wallet.dat.<the time>.
        make("wallet.dat.2001-01-01-00-00", std::chrono::hours{-4});
        make("wallet.dat.2001-01-01-01-00", std::chrono::hours{-3});
        make("wallet.dat.old", std::chrono::hours{-2});
        make("wallet.dat.rewrite", std::chrono::hours{1});
        auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(gArgs.GetDataDirNet() / "backedup"), FILE_NAME)};
        WriteFourRecords(*database);
        CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, "", std::move(database));
        bilingual_str error;
        std::vector<bilingual_str> warnings;
        BOOST_CHECK(wallet.AutoBackupWallet("", error, warnings));
        // The new backup and the newer of the two before it are kept, and the other files stay.
        const std::set<std::string> names{NamesIn(backups)};
        BOOST_CHECK_EQUAL(names.size(), 4U);
        BOOST_CHECK_EQUAL(names.count("wallet.dat.2001-01-01-00-00"), 0U);
        BOOST_CHECK_EQUAL(names.count("wallet.dat.2001-01-01-01-00"), 1U);
        BOOST_CHECK_EQUAL(names.count("wallet.dat.old"), 1U);
        BOOST_CHECK_EQUAL(names.count("wallet.dat.rewrite"), 1U);
    }
    {
        const KeepBackups keep{1};
        make(CopyName(1), std::chrono::hours{-1});
        const std::string wallet_name{CopyName(1).substr(0, 8)};
        auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(gArgs.GetDataDirNet() / "numbered"), FILE_NAME)};
        WriteFourRecords(*database);
        CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, wallet_name, std::move(database));
        bilingual_str error;
        std::vector<bilingual_str> warnings;
        BOOST_CHECK(wallet.AutoBackupWallet("", error, warnings));
        // The new backup is kept, and the copy stays.
        size_t kept{0};
        for (const std::string& name : NamesIn(backups)) kept += name.rfind(wallet_name + ".", 0) == 0;
        BOOST_CHECK_EQUAL(kept, 2U);
        BOOST_CHECK(fs::exists(backups / fs::PathFromString(CopyName(1))));
    }
}

// The window's backup says that it failed whatever is wrong with the path. One that cannot even be looked at, as its name is too long, used to leave an
// exception to the window, which ended the program; on Windows, so could a path with letters outside of ASCII. A name with such letters is no error.
BOOST_AUTO_TEST_CASE(the_backup_of_the_window_fails_without_an_exception)
{
    const fs::path dir = gArgs.GetDataDirNet() / "window_backup";
    auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(dir / "wallets" / "one"), FILE_NAME)};
    WriteFourRecords(*database);
    const auto wallet{std::make_shared<CWallet>(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, "one", std::move(database))};
    const auto window{interfaces::MakeWallet(wallet)};
    const fs::path accented{dir / "copies" / fs::PathFromString("t\xc3\xa1rca.dat")}; // UTF-8
    fs::create_directories(dir / "copies");
    BOOST_CHECK(window->backupWallet(fs::PathToString(accented)));
    BOOST_CHECK(fs::exists(accented)); // the name itself can come back in another form of Unicode on macOS
    BOOST_CHECK(!window->backupWallet(fs::PathToString(dir / "missing" / "copy.dat")));
    BOOST_CHECK(!window->backupWallet(fs::PathToString(dir / "copies" / fs::PathFromString(std::string(300, 'a')))));
    BOOST_CHECK_EQUAL(NamesIn(dir / "copies").size(), 1U);
}

// A wallet in a folder of the wallets directory has its backups in the folder of that name among the backups, if there is one. Without it they go to the
// backups folder, under a name that no other wallet's backup has. Before, no copy could be made then, and that turned the backups of every wallet off.
BOOST_AUTO_TEST_CASE(a_wallet_in_a_folder_is_backed_up_too)
{
    for (const bool loading : {false, true}) {
        BOOST_TEST_CONTEXT((loading ? "before it is loaded" : "while it is open"))
        {
            const fs::path dir = gArgs.GetDataDirNet() / (loading ? "folder_loading" : "folder_open");
            const fs::path backups{dir / "backups"}, folder{backups / "masternodes"}, wallet_dir{dir / "wallets" / "masternodes" / "one"};
            const ForcedBackupsDir forced{backups};
            const KeepBackups keep{1};
            auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(wallet_dir), FILE_NAME)};
            WriteFourRecords(*database);
            CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, "masternodes/one", std::move(database));
            const auto back_up = [&] {
                bilingual_str error;
                std::vector<bilingual_str> warnings;
                bool made{false};
                const bool done{wallet.AutoBackupWallet(loading ? wallet_dir / FILE_NAME : fs::path{}, error, warnings, &made)};
                BOOST_CHECK(done && made && error.empty() && warnings.empty());
                BOOST_CHECK_EQUAL(nWalletBackups, 1);
            };
            // Its older backups and another wallet's stay
            fs::create_directories(backups);
            const std::set<std::string> others{"masternodes%2Fone.2001-01-01-00-00.dat", "masternodes%2Fone.2001-01-01-01-00.dat", "one.2001-01-01-00-00"};
            for (const std::string& name : others) std::ofstream{backups / fs::PathFromString(name)} << name;
            back_up();
            std::set<std::string> names{NamesIn(backups)};
            for (const std::string& name : others) BOOST_CHECK_EQUAL(names.erase(name), 1U);
            BOOST_CHECK_EQUAL(names.size(), 1U);
            for (const std::string& name : names) BOOST_CHECK(name.rfind("masternodes%2Fone.2", 0) == 0 && name.size() == std::string{"masternodes%2Fone.2001-01-01-00-00-00.dat"}.size());

            fs::create_directories(folder);
            back_up();
            BOOST_CHECK_EQUAL(NamesIn(folder).size(), 1U);
            for (const std::string& name : NamesIn(folder)) BOOST_CHECK(name.rfind("one.2", 0) == 0);
        }
    }
}

// Names of wallets that lead elsewhere or look alike: each wallet's backup is a file of its own in the backups folder, and nothing is made anywhere else. A
// backup that is left for later, as the database is in use, is no failed one.
BOOST_AUTO_TEST_CASE(backups_of_wallets_in_folders_do_not_meet)
{
    const fs::path dir = gArgs.GetDataDirNet() / "folder_names";
    const fs::path backups{dir / "backups"};
    const ForcedBackupsDir forced{backups};
    const KeepBackups keep{2};
    fs::create_directories(backups);
    size_t files{0};
    for (const std::string name : {"a/b_c", "a_b/c", "a/b/c", "a%2Fb/c", "../out/one", "one/", "one.2001-01-01-00-00/two"}) {
        BOOST_TEST_CONTEXT(name)
        {
            auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(dir / "wallets" / fs::PathFromString(strprintf("%d", files))), FILE_NAME)};
            WriteFourRecords(*database);
            CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, name, std::move(database));
            auto batch{wallet.GetDatabase().MakeBatch()};
            for (const bool in_use : {true, false}) {
                if (!in_use) batch.reset();
                bilingual_str error;
                std::vector<bilingual_str> warnings;
                bool made{in_use}, busy{!in_use};
                BOOST_CHECK_EQUAL(wallet.AutoBackupWallet("", error, warnings, &made, &busy), !in_use);
                BOOST_CHECK_EQUAL(made, !in_use);
                BOOST_CHECK_EQUAL(busy, in_use);
                BOOST_CHECK(warnings.empty());
                BOOST_CHECK_EQUAL(nWalletBackups, 2);
                BOOST_CHECK_EQUAL(NamesIn(backups).size(), in_use ? files : files + 1);
            }
            ++files;
        }
    }
    BOOST_CHECK((NamesIn(dir) == std::set<std::string>{"backups", "wallets"}));
    for (const auto& entry : fs::directory_iterator(backups)) BOOST_CHECK(fs::is_regular_file(entry.path()));
}

// The backup of a wallet in a folder overwrites nothing: a file, a link that leads nowhere, or the folder of another wallet, that has its very name stays as
// it is, and the copy gets a number. So does every other one of the same second. Only where all names are taken it fails, as it did.
// One whose name would get too long is no failed one, either, as long as the database is in use: it is left for later.
BOOST_AUTO_TEST_CASE(the_backup_of_a_wallet_in_a_folder_overwrites_nothing)
{
    const fs::path dir = gArgs.GetDataDirNet() / "folder_place";
    const fs::path backups{dir / "backups"}, place{backups / "a%2Fone.2026-01-01-00-00-00.dat"}, nowhere{dir / "nowhere"};
    const ForcedBackupsDir forced{backups};
    SetMockTime(1767225600); // 2026-01-01 00:00:00
    const auto wallet_of = [&](const std::string& name, const std::string& wallet_dir) {
        auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(dir / "wallets" / fs::PathFromString(wallet_dir)), FILE_NAME)};
        WriteFourRecords(*database);
        return std::make_unique<CWallet>(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, name, std::move(database));
    };
    bilingual_str error;
    std::vector<bilingual_str> warnings;
    std::vector<std::string> cases{"nothing", "file", "folder"};
#ifndef WIN32
    cases.push_back("link");
#endif
    for (const bool loading : {false, true}) {
        for (const std::string& there : cases) {
            BOOST_TEST_CONTEXT(there << (loading ? " before it is loaded" : " while it is open"))
            {
                const KeepBackups keep{2};
                fs::remove_all(backups);
                fs::create_directories(backups);
                const fs::path data{there == "folder" ? fs::path{place / fs::PathFromString(FILE_NAME)} : place};
                if (there == "folder") fs::create_directories(place);
                if (there == "link") fs::create_symlink(nowhere, place);
                if (there == "file" || there == "folder") std::ofstream{data} << "another";
                const std::string wallet_dir{there + (loading ? "_loading" : "_open")};
                const auto wallet{wallet_of("a/one", wallet_dir)};
                const fs::path wallet_path{loading ? fs::path{dir / "wallets" / fs::PathFromString(wallet_dir) / FILE_NAME} : fs::path{}};
                const auto numbered = [&](int n) -> fs::path { return backups / fs::PathFromString(strprintf("a%%2Fone.2026-01-01-00-00-00-%d.dat", n)); };
                size_t copies{0};
                for (int n{there == "nothing" ? 1 : 2}; n < 10; ++n) {
                    BOOST_CHECK(wallet->AutoBackupWallet(wallet_path, error, warnings));
                    BOOST_CHECK_EQUAL(nWalletBackups, 2);
                    const fs::path copy{n == 1 ? place : numbered(n)};
                    BOOST_CHECK(fs::is_regular_file(copy) && FileBytes(copy).size() > 4096);
                    BOOST_CHECK_EQUAL(NamesIn(backups).size(), ++copies + (there == "nothing" ? 0 : 1));
                }
                BOOST_CHECK(warnings.empty());
                std::ofstream{numbered(9)} << "taken";
                BOOST_CHECK(!wallet->AutoBackupWallet(wallet_path, error, warnings));
                BOOST_CHECK_EQUAL(nWalletBackups, -1);
                BOOST_CHECK_EQUAL(warnings.size(), 1U);
                warnings.clear();
                BOOST_CHECK_EQUAL(FileBytes(numbered(9)), "taken");
                if (there == "file" || there == "folder") BOOST_CHECK_EQUAL(FileBytes(data), "another");
                BOOST_CHECK(!fs::exists(nowhere));
                BOOST_CHECK_EQUAL(NamesIn(backups).size(), 9U);
            }
        }
    }
#ifndef WIN32
    const KeepBackups keep{2};
    const auto wallet{wallet_of("a/" + std::string(230, 'b'), "long")};
    const auto batch{wallet->GetDatabase().MakeBatch()};
    warnings.clear();
    bool made{true}, busy{false};
    BOOST_CHECK(!wallet->AutoBackupWallet("", error, warnings, &made, &busy, /*early=*/true));
    BOOST_CHECK(!made && busy && warnings.empty());
    BOOST_CHECK_EQUAL(nWalletBackups, 2);
#endif
    SetMockTime(0);
}

// The second place is for wallets in a folder of the wallets directory only: one that was loaded by its full path has its backups beside it or none.
BOOST_AUTO_TEST_CASE(a_wallet_loaded_by_its_full_path_has_no_other_place)
{
    const fs::path dir = gArgs.GetDataDirNet() / "folder_full_path";
    const fs::path backups{dir / "backups"}, away{dir / "away"};
    const ForcedBackupsDir forced{backups};
    auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(dir / "wallets" / "one"), FILE_NAME)};
    WriteFourRecords(*database);
    CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, fs::PathToString(away / "one"), std::move(database));
    for (const bool there : {false, true}) {
        BOOST_TEST_CONTEXT((there ? "with its folder" : "without its folder"))
        {
            const KeepBackups keep{2};
            if (there) fs::create_directories(away);
            bilingual_str error;
            std::vector<bilingual_str> warnings;
            BOOST_CHECK_EQUAL(wallet.AutoBackupWallet("", error, warnings), there);
            BOOST_CHECK_EQUAL(nWalletBackups, there ? 2 : -1);
            BOOST_CHECK_EQUAL(NamesIn(backups).size(), 0U);
            if (there) BOOST_CHECK_EQUAL(NamesIn(away).size(), 1U);
        }
    }
}

// Somebody begins to use the database after the first copy has failed: the backup is left for later, as if it had been in use from the start.
BOOST_AUTO_TEST_CASE(a_backup_in_a_folder_waits_for_a_database_in_use)
{
    struct BusyAfterTheFirstCopy : public BerkeleyDatabase {
        using BerkeleyDatabase::BerkeleyDatabase;
        mutable int m_copies{0};
        std::optional<bool> TryBackup(const std::string& dest) const override
        {
            const auto copied{BerkeleyDatabase::TryBackup(dest)};
            if (++m_copies == 1) const_cast<BusyAfterTheFirstCopy*>(this)->AddRef();
            return copied;
        }
    };
    const fs::path dir = gArgs.GetDataDirNet() / "folder_busy";
    const fs::path backups{dir / "backups"};
    const ForcedBackupsDir forced{backups};
    const KeepBackups keep{2};
    auto database{std::make_unique<BusyAfterTheFirstCopy>(GetBerkeleyEnv(dir / "wallets" / "one"), FILE_NAME)};
    WriteFourRecords(*database);
    CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, "masternodes/one", std::move(database));
    for (const bool later : {false, true}) {
        if (later) wallet.GetDatabase().RemoveRef();
        bilingual_str error;
        std::vector<bilingual_str> warnings;
        bool made{!later}, busy{later};
        BOOST_CHECK_EQUAL(wallet.AutoBackupWallet("", error, warnings, &made, &busy), later);
        BOOST_CHECK(made == later && busy == !later && warnings.empty());
        BOOST_CHECK_EQUAL(nWalletBackups, 2);
        BOOST_CHECK_EQUAL(NamesIn(backups).size(), later ? 1U : 0U);
    }
}

// The new backup is never the one that is removed, also when the clock was set back and an older one has a later time. One with the seconds in its
// name is counted as the others are.
BOOST_AUTO_TEST_CASE(the_new_backup_is_kept_after_the_clock_was_set_back)
{
    const fs::path dir = gArgs.GetDataDirNet() / "set_back";
    const ForcedBackupsDir forced{dir / "backups"};
    const KeepBackups keep{1};
    fs::create_directories(dir / "backups");
    const std::string older{"wallet.dat.2001-01-01-00-00"};
    std::ofstream{dir / "backups" / fs::PathFromString(older)} << older;
    fs::last_write_time(dir / "backups" / fs::PathFromString(older), fs::file_time_type::clock::now() + std::chrono::hours{1});
    const std::string with_seconds{"wallet.dat.2001-01-01-00-00-30"}, another{"wallet.dat.2001-01-01-00-00-3"};
    for (const std::string& name : {with_seconds, another}) {
        std::ofstream{dir / "backups" / fs::PathFromString(name)} << name;
        fs::last_write_time(dir / "backups" / fs::PathFromString(name), fs::file_time_type::clock::now() - std::chrono::hours{1});
    }
    auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(dir), FILE_NAME)};
    WriteFourRecords(*database);
    CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, "", std::move(database));
    bilingual_str error;
    std::vector<bilingual_str> warnings;
    BOOST_CHECK(wallet.AutoBackupWallet("", error, warnings));
    const std::set<std::string> names{NamesIn(dir / "backups")};
    BOOST_CHECK_EQUAL(names.size(), 3U);
    BOOST_CHECK(names.count(older) == 1 && names.count(another) == 1 && names.count(with_seconds) == 0);
}

// Another wallet's backup that fails, or that is made while that wallet is locked, sets nWalletBackups to -1 or -2, on
// another thread. When that happens between a backup and its clean-up, the clean-up still keeps the number of backups
// it started with. Before the change it removed them all, the new one too.
BOOST_AUTO_TEST_CASE(a_backup_keeps_its_count_when_backups_are_turned_off_meanwhile)
{
    for (const int turned_off : {-1, -2}) {
        BOOST_TEST_CONTEXT(turned_off)
        {
            const fs::path dir = gArgs.GetDataDirNet() / fs::PathFromString(strprintf("meanwhile%d", -turned_off));
            const ForcedBackupsDir forced{dir / "backups"};
            const KeepBackups keep{2};
            fs::create_directories(dir / "backups");
            const auto now{fs::file_time_type::clock::now()};
            for (const auto& [name, age] : {std::pair{"wallet.dat.2001-01-01-00-00", 4}, std::pair{"wallet.dat.2001-01-01-01-00", 3}}) {
                std::ofstream{dir / "backups" / name} << name;
                fs::last_write_time(dir / "backups" / name, now - std::chrono::hours{age});
            }
            auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(dir), FILE_NAME)};
            WriteFourRecords(*database);
            CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, "", std::move(database));
            // This line is logged after the copy and before the clean-up.
            const auto callback{LogInstance().PushBackCallback([turned_off](const std::string& line) {
                if (line.find("nKeysLeftSinceAutoBackup: ") != std::string::npos) nWalletBackups = turned_off;
            })};
            bilingual_str error;
            std::vector<bilingual_str> warnings;
            const bool done{wallet.AutoBackupWallet("", error, warnings)};
            LogInstance().DeleteCallback(callback);
            BOOST_CHECK(done);
            BOOST_CHECK(nWalletBackups == turned_off);
            const std::set<std::string> names{NamesIn(dir / "backups")};
            BOOST_CHECK_EQUAL(names.size(), 2U);
            BOOST_CHECK_EQUAL(names.count("wallet.dat.2001-01-01-00-00"), 0U);
            BOOST_CHECK_EQUAL(names.count("wallet.dat.2001-01-01-01-00"), 1U);
        }
    }
}

// A caller that holds a lock which the user of the database may wait for tries the copy: it is not made while the database is in
// use, and nothing waits. An automatic backup is not a failed one then, and backups stay on.
BOOST_AUTO_TEST_CASE(a_backup_is_not_made_while_the_database_is_in_use)
{
    const fs::path dir = gArgs.GetDataDirNet() / "in_use";
    const ForcedBackupsDir forced{dir / "backups"};
    const KeepBackups keep{2};
    fs::create_directories(dir / "backups");
    auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(dir), FILE_NAME)};
    WriteFourRecords(*database);
    CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, "", std::move(database));
    const std::string copy{fs::PathToString(dir / "copy")};
    auto batch{wallet.GetDatabase().MakeBatch()};
    for (const bool in_use : {true, false}) {
        if (!in_use) batch.reset();
        const auto copied{wallet.GetDatabase().TryBackup(copy)};
        BOOST_CHECK_EQUAL(copied.has_value(), !in_use);
        BOOST_CHECK(copied.value_or(true));
        BOOST_CHECK_EQUAL(fs::exists(dir / "copy"), !in_use);

        bilingual_str error;
        std::vector<bilingual_str> warnings;
        bool made{in_use}, busy{false};
        BOOST_CHECK_EQUAL(wallet.AutoBackupWallet("", error, warnings, &made, &busy), !in_use);
        BOOST_CHECK_EQUAL(made, !in_use);
        BOOST_CHECK_EQUAL(busy, in_use);
        BOOST_CHECK(error.empty() && warnings.empty());
        BOOST_CHECK(nWalletBackups == 2);
        BOOST_CHECK_EQUAL(NamesIn(dir / "backups").size(), in_use ? 0U : 1U);
    }
}

#ifndef WIN32
// What the file system throws during a backup is a warning, and the wallet is still loaded or created: here for a
// backups folder that cannot be made, and for a backup whose name is too long. It turns backups off, and with them
// mixing, as a copy that fails does. Before the change the exception left AutoBackupWallet, and the wallet was not
// loaded.
BOOST_AUTO_TEST_CASE(a_backup_that_cannot_be_made_is_a_warning)
{
    const fs::path dir = gArgs.GetDataDirNet() / "cannot";
    fs::create_directories(dir);
    std::ofstream{dir / "file"} << "not a folder";
    int folder{0};
    for (const auto& [name, backups] : {std::pair{std::string{"w"}, dir / "file" / "backups"}, std::pair{std::string(245, 'w'), dir / "backups"}}) {
        for (const bool loading : {false, true}) {
            BOOST_TEST_CONTEXT(strprintf("%s, a name of %d, %s", fs::PathToString(backups), name.size(), loading ? "loading" : "open"))
            {
                const ForcedBackupsDir forced{backups};
                const KeepBackups keep{2};
                const fs::path wallet_dir{dir / fs::PathFromString(strprintf("%d", folder++))};
                auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(wallet_dir), FILE_NAME)};
                WriteFourRecords(*database);
                database->Flush();
                BOOST_REQUIRE(IsBDBFile(wallet_dir / FILE_NAME));
                CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, name, std::move(database));
                bilingual_str error;
                std::vector<bilingual_str> warnings;
                BOOST_CHECK(!wallet.AutoBackupWallet(loading ? wallet_dir / FILE_NAME : fs::path{}, error, warnings));
                BOOST_CHECK(error.empty());
                BOOST_REQUIRE_EQUAL(warnings.size(), 1U);
                BOOST_CHECK_EQUAL(warnings[0].original.rfind("Failed to create backup, error: ", 0), 0U);
                BOOST_CHECK(nWalletBackups == -1);
            }
        }
    }
}

// A clean-up that cannot read the backups folder, here for a link in it that leads to itself, is a warning: the backup
// is made, no other is removed, and backups stay on. Before the change the exception left AutoBackupWallet.
BOOST_AUTO_TEST_CASE(a_clean_up_that_cannot_read_the_folder_removes_nothing)
{
    const fs::path dir = gArgs.GetDataDirNet() / "unread";
    const fs::path backups{dir / "backups"};
    const ForcedBackupsDir forced{backups};
    const KeepBackups keep{1};
    fs::create_directories(backups);
    std::ofstream{backups / "wallet.dat.2001-01-01-00-00"} << "older";
    fs::create_symlink("loop", backups / "loop");
    auto database{std::make_unique<BerkeleyDatabase>(GetBerkeleyEnv(dir), FILE_NAME)};
    WriteFourRecords(*database);
    CWallet wallet(/*chain=*/nullptr, /*coinjoin_loader=*/nullptr, "", std::move(database));
    bilingual_str error;
    std::vector<bilingual_str> warnings;
    BOOST_CHECK(!wallet.AutoBackupWallet("", error, warnings));
    BOOST_CHECK(error.empty());
    BOOST_REQUIRE_EQUAL(warnings.size(), 1U);
    BOOST_CHECK_EQUAL(warnings[0].original.rfind("Failed to delete backup, error: ", 0), 0U);
    BOOST_CHECK(nWalletBackups == 1);
    // The link, the older backup and the new one.
    BOOST_CHECK_EQUAL(NamesIn(backups).size(), 3U);
}
#endif // !WIN32

// An environment whose DB_CONFIG sets a data directory, where Berkeley DB keeps the database file. The rewrite's names
// would be looked at in the environment's folder only, so it stops before it draws a name or makes a file, and the
// file keeps its records.
BOOST_AUTO_TEST_CASE(an_environment_with_data_directories_is_not_rewritten)
{
    const fs::path dir = gArgs.GetDataDirNet() / "datadirs";
    fs::create_directories(dir / "data");
    std::ofstream{dir / "DB_CONFIG"} << "set_data_dir data\n";
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
        WriteFourRecords(database);
        written = RecordsOf(database);
        BOOST_REQUIRE(fs::exists(dir / "data" / FILE_NAME));
        const std::set<std::string> names{NamesIn(dir)};
        const std::set<std::string> data_names{NamesIn(dir / "data")};
        const RewriteLog log;
        BOOST_CHECK(!database.Rewrite());
        BOOST_CHECK(log.Steps() == Logged({strprintf("%s in the environment %s is not rewritten: the environment sets data directories\n", FILE_NAME, fs::PathToString(dir))}));
        BOOST_CHECK_EQUAL(database.draws, 0);
        BOOST_CHECK(NamesIn(dir) == names);
        BOOST_CHECK(NamesIn(dir / "data") == data_names);
        BOOST_CHECK(RecordsOf(database) == written);
    }
}

// The names of a rewrite come from a number drawn at random, eight lowercase hexadecimal digits: two rewrites that
// fail leave their copies under two such names, and a third one is done.
BOOST_AUTO_TEST_CASE(the_names_of_a_rewrite_are_not_fixed)
{
    const fs::path dir = gArgs.GetDataDirNet() / "random";
    FileDatabase database(GetBerkeleyEnv(dir), FILE_NAME);
    WriteFourRecords(database);
    const std::vector<std::pair<std::string, std::string>> written{RecordsOf(database)};
    const std::set<std::string> before{NamesIn(dir)};
    database.nonce = Nonce::REAL;
    database.fault = Fault::KEY_TWICE;
    BOOST_CHECK(!database.Rewrite());
    BOOST_CHECK(!database.Rewrite());
    std::vector<std::string> left;
    for (const std::string& name : NamesIn(dir)) {
        if (before.count(name) == 0) left.push_back(name);
    }
    BOOST_CHECK_EQUAL(left.size(), 2U);
    for (const std::string& name : left) BOOST_CHECK_MESSAGE(IsCopyName(name), name);
    database.fault = Fault::NONE;
    BOOST_CHECK(database.Rewrite());
    BOOST_CHECK(RecordsOf(database) == Rewritten(written));
}

// A legacy wallet file with a long name is rewritten: the copy's name does not grow with it. A name made from the
// file's name and the number, as <file>.rewrite-<number> (17 bytes longer than the file's), would be longer than the
// system takes, and every rewrite of that file would fail; the name before the change, <file>.rewrite, was 8 bytes
// longer, and would still fit on POSIX. There the name has 15 bytes fewer than the folder's file system leaves for it,
// by its longest name and its longest path (240 where it takes names of 255 bytes). On Windows, where a path without
// long path support has at most 259 characters (MAX_PATH), counted in UTF-16 code units as Win32 counts them, the name
// takes what the folder leaves, less four; there the name before the change would not fit either. A folder that leaves
// room for a name of fewer than 64 (bytes on POSIX, UTF-16 code units on Windows) skips the case.
BOOST_AUTO_TEST_CASE(a_rewrite_of_a_long_named_file_succeeds)
{
    const fs::path dir = gArgs.GetDataDirNet() / "longname";
    // room is the longest name the folder takes; the file's name is shorter than that by `shorter`.
#ifdef WIN32
    // The native form is UTF-16: its size is the folder's length as Win32 counts it.
    const long folder{static_cast<long>(dir.native().size()) + 1};
    const long room{259 - folder};
    const long shorter{4};
#else
    // The folder's file system says how long a name and a path it takes (the path with the NUL at its end); one that
    // sets no limit is taken to take 255 and 4096 bytes.
    fs::create_directories(dir);
    const std::string folder{fs::PathToString(dir)};
    const auto limit = [&](const int which, const long none) {
        errno = 0;
        const long value{pathconf(folder.c_str(), which)};
        BOOST_REQUIRE_MESSAGE(value > 0 || errno == 0, "pathconf: " << errno);
        return value > 0 ? value : none;
    };
    const long room{std::min(limit(_PC_NAME_MAX, 255), limit(_PC_PATH_MAX, 4096) - static_cast<long>(folder.size()) - 2)};
    const long shorter{15};
#endif
    if (room < 64) {
        BOOST_TEST_MESSAGE("the folder leaves room for a name of " << room << " only: the case is skipped");
        return;
    }
    const std::string name{std::string(room - shorter - 4, 'w') + ".dat"};
    std::vector<std::pair<std::string, std::string>> written;
    {
        FileDatabase database(GetBerkeleyEnv(dir), name);
        WriteFourRecords(database);
        written = RecordsOf(database);
        const std::set<std::string> names{NamesIn(dir)};
        BOOST_CHECK(database.Rewrite());
        BOOST_CHECK(NamesIn(dir) == names);
        BOOST_CHECK(RecordsOf(database) == Rewritten(written));
    }
    BOOST_CHECK(RecordsOfFileIn(dir, name) == Rewritten(written));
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
