// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <compat/compat.h>
#include <fs.h>
#include <random.h>
#include <wallet/bdb.h>
#include <wallet/db.h>

#include <util/strencodings.h>
#include <util/translation.h>

#include <stdint.h>

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <system_error>

#include <sys/stat.h>

// Windows may not define S_IRUSR or S_IWUSR. We define both
// here, with the same values as glibc (see stat.h).
#ifdef WIN32
#ifndef S_IRUSR
#define S_IRUSR             0400
#define S_IWUSR             0200
#endif
#endif

namespace {

//! Make sure database has a unique fileid within the environment. If it
//! doesn't, throw an error. BDB caches do not work properly when more than one
//! open database has the same fileid (values written to one database may show
//! up in reads to other databases).
//!
//! BerkeleyDB generates unique fileids by default
//! (https://docs.oracle.com/cd/E17275_01/html/programmer_reference/program_copy.html),
//! so bitcoin should never create different databases with the same fileid, but
//! this error can be triggered if users manually copy database files.
void CheckUniqueFileid(const BerkeleyEnvironment& env, const std::string& filename, Db& db, WalletDatabaseFileId& fileid)
{
    if (env.IsMock()) return;

    int ret = db.get_mpf()->get_fileid(fileid.value);
    if (ret != 0) {
        throw std::runtime_error(strprintf("BerkeleyDatabase: Can't open database %s (get_fileid failed with %d)", filename, ret));
    }

    for (const auto& item : env.m_fileids) {
        if (fileid == item.second && &fileid != &item.second) {
            throw std::runtime_error(strprintf("BerkeleyDatabase: Can't open database %s (duplicates fileid %s from %s)", filename,
            HexStr(item.second.value), item.first));
        }
    }
}

RecursiveMutex cs_db;
std::map<std::string, std::weak_ptr<BerkeleyEnvironment>> g_dbenvs GUARDED_BY(cs_db); //!< Map from directory name to db environment.
} // namespace

bool WalletDatabaseFileId::operator==(const WalletDatabaseFileId& rhs) const
{
    return memcmp(value, &rhs.value, sizeof(value)) == 0;
}

/**
 * @param[in] env_directory Path to environment directory
 * @return A shared pointer to the BerkeleyEnvironment object for the wallet directory, never empty because ~BerkeleyEnvironment
 * erases the weak pointer from the g_dbenvs map.
 * @post A new BerkeleyEnvironment weak pointer is inserted into g_dbenvs if the directory path key was not already in the map.
 */
std::shared_ptr<BerkeleyEnvironment> GetBerkeleyEnv(const fs::path& env_directory)
{
    LOCK(cs_db);
    auto inserted = g_dbenvs.emplace(fs::PathToString(env_directory), std::weak_ptr<BerkeleyEnvironment>());
    if (inserted.second) {
        auto env = std::make_shared<BerkeleyEnvironment>(env_directory);
        inserted.first->second = env;
        return env;
    }
    return inserted.first->second.lock();
}

//
// BerkeleyBatch
//

void BerkeleyEnvironment::Close()
{
    if (!fDbEnvInit)
        return;

    fDbEnvInit = false;

    for (auto& db : m_databases) {
        BerkeleyDatabase& database = db.second.get();
        assert(database.m_refcount <= 0);
        if (database.m_db) {
            database.m_db->close(0);
            database.m_db.reset();
        }
    }

    FILE* error_file = nullptr;
    dbenv->get_errfile(&error_file);

    int ret = dbenv->close(0);
    if (ret != 0)
        LogPrintf("BerkeleyEnvironment::Close: Error %d closing database environment: %s\n", ret, DbEnv::strerror(ret));
    if (!fMockDb)
        DbEnv((uint32_t)0).remove(strPath.c_str(), 0);

    if (error_file) fclose(error_file);

    UnlockDirectory(fs::PathFromString(strPath), ".walletlock");
}

//! Berkeley DB clears only the header of a new page and writes the whole page to the file, so what was in that memory before would stay in
//! the page's free space: a plaintext key of a page that an earlier environment had, for one. It gets cleared memory only.
static void* ClearedMalloc(size_t size) { return std::calloc(1, size); }

void BerkeleyEnvironment::Reset()
{
    [[maybe_unused]] static const int allocator{db_env_set_func_malloc(ClearedMalloc)};
    dbenv.reset(new DbEnv(DB_CXX_NO_EXCEPTIONS));
    fDbEnvInit = false;
    fMockDb = false;
}

BerkeleyEnvironment::BerkeleyEnvironment(const fs::path& dir_path) : strPath(fs::PathToString(dir_path))
{
    Reset();
}

BerkeleyEnvironment::~BerkeleyEnvironment()
{
    LOCK(cs_db);
    g_dbenvs.erase(strPath);
    Close();
}

bool BerkeleyEnvironment::Open(bilingual_str& err)
{
    if (fDbEnvInit) {
        return true;
    }

    fs::path pathIn = fs::PathFromString(strPath);
    TryCreateDirectories(pathIn);
    if (!LockDirectory(pathIn, ".walletlock")) {
        LogPrintf("Cannot obtain a lock on wallet directory %s. Another instance of %s may be using it.\n", strPath, PACKAGE_NAME);
        err = strprintf(_("Error initializing wallet database environment %s!"), fs::quoted(fs::PathToString(Directory())));
        return false;
    }

    fs::path pathLogDir = pathIn / "database";
    TryCreateDirectories(pathLogDir);
    fs::path pathErrorFile = pathIn / "db.log";
    LogPrintf("BerkeleyEnvironment::Open: LogDir=%s ErrorFile=%s\n", fs::PathToString(pathLogDir), fs::PathToString(pathErrorFile));

    unsigned int nEnvFlags = 0;
    if (gArgs.GetBoolArg("-privdb", DEFAULT_WALLET_PRIVDB))
        nEnvFlags |= DB_PRIVATE;

    dbenv->set_lg_dir(fs::PathToString(pathLogDir).c_str());
    dbenv->set_cachesize(0, 0x100000, 1); // 1 MiB should be enough for just the wallet
    dbenv->set_lg_bsize(0x10000);
    dbenv->set_lg_max(1048576);
    dbenv->set_lk_max_locks(40000);
    dbenv->set_lk_max_objects(40000);
    dbenv->set_errfile(fsbridge::fopen(pathErrorFile, "a")); /// debug
    dbenv->set_flags(DB_AUTO_COMMIT, 1);
    dbenv->set_flags(DB_TXN_WRITE_NOSYNC, 1);
    dbenv->log_set_config(DB_LOG_AUTO_REMOVE, 1);
    int ret = dbenv->open(strPath.c_str(),
                         DB_CREATE |
                             DB_INIT_LOCK |
                             DB_INIT_LOG |
                             DB_INIT_MPOOL |
                             DB_INIT_TXN |
                             DB_THREAD |
                             DB_RECOVER |
                             nEnvFlags,
                         S_IRUSR | S_IWUSR);
    if (ret != 0) {
        LogPrintf("BerkeleyEnvironment::Open: Error %d opening database environment: %s\n", ret, DbEnv::strerror(ret));
        int ret2 = dbenv->close(0);
        if (ret2 != 0) {
            LogPrintf("BerkeleyEnvironment::Open: Error %d closing failed database environment: %s\n", ret2, DbEnv::strerror(ret2));
        }
        Reset();
        err = strprintf(_("Error initializing wallet database environment %s!"), fs::quoted(fs::PathToString(Directory())));
        if (ret == DB_RUNRECOVERY) {
            err += Untranslated(" ") + _("This error could occur if this wallet was not shutdown cleanly and was last loaded using a build with a newer version of Berkeley DB. If so, please use the software that last loaded this wallet");
        }
        return false;
    }

    fDbEnvInit = true;
    fMockDb = false;
    return true;
}

//! Construct an in-memory mock Berkeley environment for testing
BerkeleyEnvironment::BerkeleyEnvironment()
{
    Reset();

    LogPrint(BCLog::WALLETDB, "BerkeleyEnvironment::MakeMock\n");

    dbenv->set_cachesize(1, 0, 1);
    dbenv->set_lg_bsize(10485760 * 4);
    dbenv->set_lg_max(10485760);
    dbenv->set_lk_max_locks(10000);
    dbenv->set_lk_max_objects(10000);
    dbenv->set_flags(DB_AUTO_COMMIT, 1);
    dbenv->log_set_config(DB_LOG_IN_MEMORY, 1);
    int ret = dbenv->open(nullptr,
                         DB_CREATE |
                             DB_INIT_LOCK |
                             DB_INIT_LOG |
                             DB_INIT_MPOOL |
                             DB_INIT_TXN |
                             DB_THREAD |
                             DB_PRIVATE,
                         S_IRUSR | S_IWUSR);
    if (ret > 0) {
        throw std::runtime_error(strprintf("BerkeleyEnvironment::MakeMock: Error %d opening database environment.", ret));
    }

    fDbEnvInit = true;
    fMockDb = true;
}

BerkeleyBatch::SafeDbt::SafeDbt()
{
    m_dbt.set_flags(DB_DBT_MALLOC);
}

BerkeleyBatch::SafeDbt::SafeDbt(void* data, size_t size)
    : m_dbt(data, size)
{
}

BerkeleyBatch::SafeDbt::~SafeDbt()
{
    if (m_dbt.get_data() != nullptr) {
        // Clear memory, e.g. in case it was a private key
        memory_cleanse(m_dbt.get_data(), m_dbt.get_size());
        // under DB_DBT_MALLOC, data is malloced by the Dbt, but must be
        // freed by the caller.
        // https://docs.oracle.com/cd/E17275_01/html/api_reference/C/dbt.html
        if (m_dbt.get_flags() & DB_DBT_MALLOC) {
            free(m_dbt.get_data());
        }
    }
}

const void* BerkeleyBatch::SafeDbt::get_data() const
{
    return m_dbt.get_data();
}

uint32_t BerkeleyBatch::SafeDbt::get_size() const
{
    return m_dbt.get_size();
}

BerkeleyBatch::SafeDbt::operator Dbt*()
{
    return &m_dbt;
}

bool BerkeleyDatabase::Verify(bilingual_str& errorStr)
{
    fs::path walletDir = env->Directory();
    fs::path file_path = walletDir / strFile;

    LogPrintf("Using BerkeleyDB version %s\n", BerkeleyDatabaseVersion());
    LogPrintf("Using wallet %s\n", fs::PathToString(file_path));

    if (!env->Open(errorStr)) {
        return false;
    }

    if (fs::exists(file_path))
    {
        assert(m_refcount == 0);

        Db db(env->dbenv.get(), 0);
        int result = db.verify(strFile.c_str(), nullptr, nullptr, 0);
        if (result != 0) {
            errorStr = strprintf(_("%s corrupt. Try using the wallet tool defcon-wallet to salvage or restoring a backup."), fs::quoted(fs::PathToString(file_path)));
            return false;
        }
    }
    // also return true if files does not exists
    return true;
}

void BerkeleyEnvironment::CheckpointLSN(const std::string& strFile)
{
    dbenv->txn_checkpoint(0, 0, 0);
    if (fMockDb)
        return;
    dbenv->lsn_reset(strFile.c_str(), 0);
}

BerkeleyDatabase::~BerkeleyDatabase()
{
    if (env) {
        LOCK(cs_db);
        env->CloseDb(strFile);
        assert(!m_db);
        size_t erased = env->m_databases.erase(strFile);
        assert(erased == 1);
        env->m_fileids.erase(strFile);
    }
}

BerkeleyBatch::BerkeleyBatch(BerkeleyDatabase& database, const bool read_only, bool fFlushOnCloseIn, bool add_version) : pdb(nullptr), activeTxn(nullptr), m_cursor(nullptr), m_database(database)
{
    database.AddRef();
    database.Open();
    fReadOnly = read_only;
    fFlushOnClose = fFlushOnCloseIn;
    env = database.env.get();
    pdb = database.m_db.get();
    strFile = database.strFile;
    if (add_version && !Exists(std::string("version"))) {
        bool fTmp = fReadOnly;
        fReadOnly = false;
        Write(std::string("version"), CLIENT_VERSION);
        fReadOnly = fTmp;
    }
}

void BerkeleyDatabase::Open()
{
    unsigned int nFlags = DB_THREAD | DB_CREATE;

    {
        LOCK(cs_db);
        bilingual_str open_err;
        if (!env->Open(open_err))
            throw std::runtime_error("BerkeleyDatabase: Failed to open database environment.");

        if (m_db == nullptr) {
            int ret;
            std::unique_ptr<Db> pdb_temp = std::make_unique<Db>(env->dbenv.get(), 0);

            bool fMockDb = env->IsMock();
            if (fMockDb) {
                DbMpoolFile* mpf = pdb_temp->get_mpf();
                ret = mpf->set_flags(DB_MPOOL_NOFILE, 1);
                if (ret != 0) {
                    throw std::runtime_error(strprintf("BerkeleyDatabase: Failed to configure for no temp file backing for database %s", strFile));
                }
            }

            ret = pdb_temp->open(nullptr,                             // Txn pointer
                            fMockDb ? nullptr : strFile.c_str(),      // Filename
                            fMockDb ? strFile.c_str() : "main",       // Logical db name
                            DB_BTREE,                                 // Database type
                            nFlags,                                   // Flags
                            0);

            if (ret != 0) {
                throw std::runtime_error(strprintf("BerkeleyDatabase: Error %d, can't open database %s", ret, strFile));
            }

            // Call CheckUniqueFileid on the containing BDB environment to
            // avoid BDB data consistency bugs that happen when different data
            // files in the same environment have the same fileid.
            CheckUniqueFileid(*env, strFile, *pdb_temp, this->env->m_fileids[strFile]);

            m_db.reset(pdb_temp.release());

        }
    }
}

void BerkeleyBatch::Flush()
{
    if (activeTxn)
        return;

    // Flush database activity from memory pool to disk log
    unsigned int nMinutes = 0;
    if (fReadOnly)
        nMinutes = 1;

    if (env) { // env is nullptr for dummy databases (i.e. in tests). Don't actually flush if env is nullptr so we don't segfault
        env->dbenv->txn_checkpoint(nMinutes ? gArgs.GetArg("-dblogsize", DEFAULT_WALLET_DBLOGSIZE) * 1024 : 0, nMinutes, 0);
    }
}

void BerkeleyDatabase::IncrementUpdateCounter()
{
    ++nUpdateCounter;
}

BerkeleyBatch::~BerkeleyBatch()
{
    Close();
    m_database.RemoveRef();
}

void BerkeleyBatch::Close()
{
    if (!pdb)
        return;
    if (activeTxn)
        activeTxn->abort();
    activeTxn = nullptr;
    pdb = nullptr;
    CloseCursor();

    if (fFlushOnClose)
        Flush();
}

void BerkeleyEnvironment::CloseDb(const std::string& strFile)
{
    {
        LOCK(cs_db);
        auto it = m_databases.find(strFile);
        assert(it != m_databases.end());
        BerkeleyDatabase& database = it->second.get();
        if (database.m_db) {
            // Close the database handle
            database.m_db->close(0);
            database.m_db.reset();
        }
    }
}

void BerkeleyEnvironment::ReloadDbEnv()
{
    // Make sure that no Db's are in use
    AssertLockNotHeld(cs_db);
    std::unique_lock<RecursiveMutex> lock(cs_db);
    m_db_in_use.wait(lock, [this](){
        for (auto& db : m_databases) {
            if (db.second.get().m_refcount > 0) return false;
        }
        return true;
    });

    std::vector<std::string> filenames;
    for (auto it : m_databases) {
        filenames.push_back(it.first);
    }
    // Close the individual Db's
    for (const std::string& filename : filenames) {
        CloseDb(filename);
    }
    // Reset the environment
    Flush(true); // This will flush and close the environment
    Reset();
    bilingual_str open_err;
    Open(open_err);
}

std::unique_ptr<BerkeleyBatch> BerkeleyDatabase::MakeRewriteSource()
{
    // It writes nothing into the file, also not a version record that the file does not have.
    return std::make_unique<BerkeleyBatch>(*this, /*fReadOnly=*/true, /*fFlushOnCloseIn=*/true, /*add_version=*/false);
}

int BerkeleyDatabase::CloseFile(Db& original)
{
    return original.close(0);
}

int BerkeleyDatabase::CloseHandle()
{
    if (!m_db) return 0;
    // The handle cannot be used again after a close, also after one that fails.
    const int ret{CloseFile(*m_db)};
    m_db.reset();
    return ret;
}

int BerkeleyDatabase::OpenRewriteCopy(Db& copy, const std::string& filename)
{
    // The copy's environment has no folder, so the file is given with its path.
    const std::string path{fs::PathToString(env->Directory() / fs::PathFromString(filename))};
    return copy.open(nullptr,          // Txn pointer
                     path.c_str(),     // Filename
                     "main",           // Logical db name
                     DB_BTREE,         // Database type
                     DB_CREATE | DB_EXCL, // Flags
                     0);
}

int BerkeleyDatabase::CloseRewriteCopy(Db& copy)
{
    return copy.close(0);
}

int BerkeleyDatabase::RenameFile(const std::string& from, const std::string& to)
{
    return Db(env->dbenv.get(), 0).rename(from.c_str(), nullptr, to.c_str(), 0);
}

int BerkeleyDatabase::RemoveFile(const std::string& filename)
{
    return Db(env->dbenv.get(), 0).remove(filename.c_str(), nullptr, 0);
}

int BerkeleyDatabase::PutRecord(Db& copy, Dbt& key, Dbt& value)
{
    return copy.put(nullptr, &key, &value, DB_NOOVERWRITE);
}

bool BerkeleyDatabase::CopyRecords(BerkeleyBatch& source, Db& copy, const std::string_view skip)
{
    // A cursor that does not open has copied nothing. That is not an empty database: the empty copy must not take the
    // original's place.
    if (!source.StartCursor()) return false;
    bool complete{false};
    while (true) {
        CDataStream key(SER_DISK, CLIENT_VERSION);
        CDataStream value(SER_DISK, CLIENT_VERSION);
        if (!source.ReadAtCursor(key, value, complete)) break;
        const std::string_view name{reinterpret_cast<const char*>(key.data()), key.size()};
        if (!skip.empty() && name.substr(0, skip.size()) == skip) continue;
        if (name == "\x07version") {
            // Update version:
            value.clear();
            value << CLIENT_VERSION;
        }
        Dbt dat_key(key.data(), key.size());
        Dbt dat_value(value.data(), value.size());
        // The copy's database "main" is new (DB_EXCL): a key that it has already (DB_KEYEXIST) is an error, as is any
        // other code, also one of Berkeley DB's own, which are negative. The copy stops: it can then not be told to hold
        // the original's records.
        if (const int ret{PutRecord(copy, dat_key, dat_value)}; ret != 0) break;
    }
    source.CloseCursor();
    return complete;
}

uint32_t BerkeleyDatabase::RewriteNonce()
{
    return static_cast<uint32_t>(GetRand(uint64_t{1} << 32));
}

bool BerkeleyDatabase::RewriteFile(const std::string_view skip)
{
    const auto full_path = [&](const std::string& filename) { return fs::PathToString(env->Directory() / fs::PathFromString(filename)); };
    // A name is free when nothing is there, not even a link, and no database of the environment has a name that starts
    // with it once the name keeps only its ASCII letters, digits and dots, in lowercase: a file system can take two
    // names that differ in case only for one, HFS+ leaves some characters out when it compares names, Berkeley DB takes
    // a name up to a NUL byte, and Win32 drops dots and spaces at the end of a name and takes what follows a colon for a
    // stream of the file. A name taken that need not be costs a draw. A name that a file system folds into more letters
    // than it has, or a link under a database's name that points at the name, is not looked at: it would have to name
    // the draw before it is made. Any other type or error, ENAMETOOLONG among them, takes the name. (libstdc++ reports a
    // missing file with ENOENT in ec; the name is in lowercase.)
    const auto letters_of = [](const std::string& name) {
        std::string letters;
        for (const char c : name) {
            const char lower{ToLower(c)};
            if (IsDigit(lower) || (lower >= 'a' && lower <= 'z') || lower == '.') letters += lower;
        }
        return letters;
    };
    const auto is_free = [&](const std::string& name) {
        std::error_code ec;
        const fs::file_status status{fs::symlink_status(env->Directory() / fs::PathFromString(name), ec)};
        const bool no_file{status.type() == fs::file_type::not_found && (!ec || ec == std::errc::no_such_file_or_directory)};
        const bool no_database{std::none_of(env->m_databases.begin(), env->m_databases.end(),
                                            [&](const auto& database) { return letters_of(database.first).rfind(name, 0) == 0; })};
        return no_file && no_database;
    };
    // The copy's name, from a random number and not from the file's name: no path that writes without cs_db can know
    // it before, it takes no name that a file or database has, and its 12 bytes are fewer than Berkeley DB's own
    // temporary names take.
    std::string copy_file;
    const auto draw_name = [&] {
        for (int draw = 0; draw < 8; ++draw) {
            copy_file = strprintf("%08x", RewriteNonce()) + ".rew";
            if (is_free(copy_file)) return true;
        }
        return false;
    };

    // The original is opened first, as it was before the change. One that does not open stops the rewrite with the
    // error of its batch.
    std::unique_ptr<BerkeleyBatch> source{MakeRewriteSource()};
    // Berkeley DB looks a name up in the data directories that a DB_CONFIG file of the environment sets, and the name
    // is looked at in the environment's own folder only: such an environment is not rewritten.
    const char** dirs{nullptr};
    if (const int ret{env->dbenv->get_data_dirs(&dirs)}; ret != 0) {
        LogPrintf("BerkeleyBatch::Rewrite: %s in the environment %s is not rewritten: its data directories can't be read (error %d)\n", strFile, fs::PathToString(env->Directory()), ret);
        return false;
    }
    if (dirs && *dirs) {
        LogPrintf("BerkeleyBatch::Rewrite: %s in the environment %s is not rewritten: the environment sets data directories\n", strFile, fs::PathToString(env->Directory()));
        return false;
    }
    if (!draw_name()) {
        LogPrintf("BerkeleyBatch::Rewrite: No free name for the rewrite of %s\n", full_path(strFile));
        return false;
    }

    // The copy has an environment of its own, in memory and without a log. In that of the wallet its new pages would take the memory of pages
    // that the cache drops, those of the original among them, with the bytes of its erased records: after an encryption, of the plaintext
    // keys. Each rewrite of a file larger than the cache of 1 MiB had some of them.
    DbEnv copy_env(DB_CXX_NO_EXCEPTIONS);
    if (const int ret{copy_env.open(nullptr, DB_CREATE | DB_INIT_MPOOL | DB_PRIVATE, 0)}; ret != 0) {
        LogPrintf("BerkeleyBatch::Rewrite: Can't open an environment for the copy of %s (error %d)\n", full_path(strFile), ret);
        copy_env.close(0);
        return false;
    }

    bool copied{false};
    { // surround usage of db with extra {}
        Db copy(&copy_env, 0);
        if (const int ret{OpenRewriteCopy(copy, copy_file)}; ret != 0) {
            LogPrintf("BerkeleyBatch::Rewrite: Can't create database file %s (error %d)\n", full_path(copy_file), ret);
        } else if (!CopyRecords(*source, copy, skip)) {
            LogPrintf("BerkeleyBatch::Rewrite: Can't copy database file %s into %s\n", full_path(strFile), full_path(copy_file));
        } else {
            // The copy's name is drawn, so the log names it once the records are in it: the copy can be found when the
            // original is not closed, or when the rewrite stops between the removal and the rename.
            LogPrintf("BerkeleyBatch::Rewrite: Copied %s into %s\n", full_path(strFile), full_path(copy_file));
            source->Close();
            // The original is removed below, so its handle is closed now. One whose close fails is left in its place.
            if (const int closed{CloseHandle()}; closed != 0) {
                LogPrintf("BerkeleyBatch::Rewrite: Can't close %s (error %d)\n", full_path(strFile), closed);
            } else {
                copied = true;
            }
        }
        // A handle is closed once, also when it did not open or its close fails.
        if (const int ret{CloseRewriteCopy(copy)}; ret != 0 && copied) {
            LogPrintf("BerkeleyBatch::Rewrite: Can't save database file %s (error %d)\n", full_path(copy_file), ret);
            copied = false;
        }
    }
    copy_env.close(0); // the copy is closed, and on the disk
    // The original's batch is let go before its file is removed.
    source.reset();
    // A copy that is not complete is left under its name, which no later rewrite takes again, and nothing is removed.
    if (!copied) return false;

    // As before the change, the original is removed and the copy takes its name, and a step that fails fails the
    // rewrite. The rename is tried also when the removal fails: an original that is gone leaves its name to the copy,
    // and Berkeley DB does not rename a file over one that is there (EEXIST).
    bool swapped{true};
    if (const int ret{RemoveFile(strFile)}; ret != 0) {
        LogPrintf("BerkeleyBatch::Rewrite: Can't remove %s (error %d)\n", full_path(strFile), ret);
        swapped = false;
    }
    if (const int ret{RenameFile(copy_file, strFile)}; ret != 0) {
        LogPrintf("BerkeleyBatch::Rewrite: Can't rename %s to %s (error %d)\n", full_path(copy_file), full_path(strFile), ret);
        swapped = false;
    }
    return swapped;
}

bool BerkeleyDatabase::Rewrite(const char* pszSkip)
{
    while (true) {
        {
            LOCK(cs_db);
            if (m_refcount <= 0) {
                // A database in memory has no file to rewrite.
                if (env->IsMock()) return false;

                // Flush log data to the dat file
                env->CloseDb(strFile);
                env->CheckpointLSN(strFile);
                m_refcount = -1;

                LogPrintf("BerkeleyBatch::Rewrite: Rewriting %s...\n", strFile);
                const bool fSuccess = RewriteFile(pszSkip ? pszSkip : "");
                if (!fSuccess)
                    LogPrintf("BerkeleyBatch::Rewrite: Failed to rewrite database file %s\n", strFile);
                return fSuccess;
            }
        }
        UninterruptibleSleep(std::chrono::milliseconds{100});
    }
}


void BerkeleyEnvironment::Flush(bool fShutdown)
{
    const auto start{SteadyClock::now()};
    // Flush log data to the actual data file on all files that are not in use
    LogPrint(BCLog::WALLETDB, "BerkeleyEnvironment::Flush: [%s] Flush(%s)%s\n", strPath, fShutdown ? "true" : "false", fDbEnvInit ? "" : " database not started");
    if (!fDbEnvInit)
        return;
    {
        LOCK(cs_db);
        bool no_dbs_accessed = true;
        for (auto& db_it : m_databases) {
            std::string strFile = db_it.first;
            int nRefCount = db_it.second.get().m_refcount;
            if (nRefCount < 0) continue;
            LogPrint(BCLog::WALLETDB, "BerkeleyEnvironment::Flush: Flushing %s (refcount = %d)...\n", strFile, nRefCount);
            if (nRefCount == 0) {
                // Move log data to the dat file
                CloseDb(strFile);
                LogPrint(BCLog::WALLETDB, "BerkeleyEnvironment::Flush: %s checkpoint\n", strFile);
                dbenv->txn_checkpoint(0, 0, 0);
                LogPrint(BCLog::WALLETDB, "BerkeleyEnvironment::Flush: %s detach\n", strFile);
                if (!fMockDb)
                    dbenv->lsn_reset(strFile.c_str(), 0);
                LogPrint(BCLog::WALLETDB, "BerkeleyEnvironment::Flush: %s closed\n", strFile);
                nRefCount = -1;
            } else {
                no_dbs_accessed = false;
            }
        }
        LogPrint(BCLog::WALLETDB, "BerkeleyEnvironment::Flush: Flush(%s)%s took %15dms\n", fShutdown ? "true" : "false", fDbEnvInit ? "" : " database not started", Ticks<std::chrono::milliseconds>(SteadyClock::now() - start));
        if (fShutdown) {
            char** listp;
            if (no_dbs_accessed) {
                dbenv->log_archive(&listp, DB_ARCH_REMOVE);
                Close();
                if (!fMockDb) {
                    fs::remove_all(fs::PathFromString(strPath) / "database");
                }
            }
        }
    }
}

bool BerkeleyDatabase::PeriodicFlush()
{
    // Don't flush if we can't acquire the lock.
    TRY_LOCK(cs_db, lockDb);
    if (!lockDb) return false;

    // Don't flush if any databases are in use
    for (auto& it : env->m_databases) {
        if (it.second.get().m_refcount > 0) return false;
    }

    // Don't flush if there haven't been any batch writes for this database.
    if (m_refcount < 0) return false;

    LogPrint(BCLog::WALLETDB, "Flushing %s\n", strFile);
    const auto start{SteadyClock::now()};

    // Flush wallet file so it's self contained
    env->CloseDb(strFile);
    env->CheckpointLSN(strFile);
    m_refcount = -1;

    LogPrint(BCLog::WALLETDB, "Flushed %s %dms\n", strFile, Ticks<std::chrono::milliseconds>(SteadyClock::now() - start));

    return true;
}

bool BerkeleyDatabase::Backup(const std::string& strDest) const
{
    while (true) {
        if (const auto copied{TryBackup(strDest)}) return *copied;
        UninterruptibleSleep(std::chrono::milliseconds{100});
    }
}

std::optional<bool> BerkeleyDatabase::TryBackup(const std::string& strDest) const
{
    LOCK(cs_db);
    if (m_refcount > 0) return std::nullopt;

    // Flush log data to the dat file
    env->CloseDb(strFile);
    env->CheckpointLSN(strFile);

    // Copy wallet file
    fs::path pathSrc = env->Directory() / strFile;
    fs::path pathDest(fs::PathFromString(strDest));
    if (fs::is_directory(pathDest))
        pathDest /= fs::PathFromString(strFile);

    try {
        if (fs::exists(pathDest) && fs::equivalent(pathSrc, pathDest)) {
            LogPrintf("cannot backup to wallet source file %s\n", fs::PathToString(pathDest));
            return false;
        }

        fs::copy_file(pathSrc, pathDest, fs::copy_options::overwrite_existing);
        LogPrintf("copied %s to %s\n", strFile, fs::PathToString(pathDest));
        return true;
    } catch (const fs::filesystem_error& e) {
        LogPrintf("error copying %s to %s - %s\n", strFile, fs::PathToString(pathDest), fsbridge::get_filesystem_error_message(e));
        return false;
    }
}

std::optional<bool> BerkeleyDatabase::TryBackupToNewFile(const std::string& strDest) const
{
    LOCK(cs_db);
    if (m_refcount > 0) return std::nullopt;

    // Flush log data to the dat file
    env->CloseDb(strFile);
    env->CheckpointLSN(strFile);

    try {
        fs::copy_file(env->Directory() / strFile, fs::PathFromString(strDest), fs::copy_options::none);
        LogPrintf("copied %s to %s\n", strFile, strDest);
        return true;
    } catch (const fs::filesystem_error& e) {
        LogPrintf("error copying %s to %s - %s\n", strFile, strDest, fsbridge::get_filesystem_error_message(e));
        return false;
    }
}

void BerkeleyDatabase::Flush()
{
    env->Flush(false);
}

void BerkeleyDatabase::Close()
{
    env->Flush(true);
}

void BerkeleyDatabase::ReloadDbEnv()
{
    env->ReloadDbEnv();
}

bool BerkeleyBatch::StartCursor()
{
    assert(!m_cursor);
    if (!pdb)
        return false;
    int ret = pdb->cursor(nullptr, &m_cursor, 0);
    return ret == 0;
}

bool BerkeleyBatch::ReadAtCursor(CDataStream& ssKey, CDataStream& ssValue, bool& complete)
{
    complete = false;
    if (m_cursor == nullptr) return false;
    // Read at cursor
    SafeDbt datKey;
    SafeDbt datValue;
    int ret = m_cursor->get(datKey, datValue, DB_NEXT);
    if (ret == DB_NOTFOUND) {
        complete = true;
    }
    if (ret != 0)
        return false;
    else if (datKey.get_data() == nullptr || datValue.get_data() == nullptr)
        return false;

    // Convert to streams
    ssKey.SetType(SER_DISK);
    ssKey.clear();
    ssKey.write({BytePtr(datKey.get_data()), datKey.get_size()});
    ssValue.SetType(SER_DISK);
    ssValue.clear();
    ssValue.write({BytePtr(datValue.get_data()), datValue.get_size()});
    return true;
}

void BerkeleyBatch::CloseCursor()
{
    if (!m_cursor) return;
    m_cursor->close();
    m_cursor = nullptr;
}

bool BerkeleyBatch::TxnBegin()
{
    if (!pdb || activeTxn)
        return false;
    DbTxn* ptxn = env->TxnBegin();
    if (!ptxn)
        return false;
    activeTxn = ptxn;
    return true;
}

bool BerkeleyBatch::TxnCommit()
{
    if (!pdb || !activeTxn)
        return false;
    int ret = activeTxn->commit(0);
    activeTxn = nullptr;
    return (ret == 0);
}

bool BerkeleyBatch::TxnAbort()
{
    if (!pdb || !activeTxn)
        return false;
    int ret = activeTxn->abort();
    activeTxn = nullptr;
    return (ret == 0);
}

bool BerkeleyDatabaseSanityCheck()
{
    int major, minor;
    DbEnv::version(&major, &minor, nullptr);

    /* If the major version differs, or the minor version of library is *older*
     * than the header that was compiled against, flag an error.
     */
    if (major != DB_VERSION_MAJOR || minor < DB_VERSION_MINOR) {
        LogPrintf("BerkeleyDB database version conflict: header version is %d.%d, library version is %d.%d\n",
            DB_VERSION_MAJOR, DB_VERSION_MINOR, major, minor);
        return false;
    }

    return true;
}

std::string BerkeleyDatabaseVersion()
{
    return DbEnv::version(nullptr, nullptr, nullptr);
}

bool BerkeleyBatch::ReadKey(CDataStream&& key, CDataStream& value)
{
    if (!pdb)
        return false;

    SafeDbt datKey(key.data(), key.size());

    SafeDbt datValue;
    int ret = pdb->get(activeTxn, datKey, datValue, 0);
    if (ret == 0 && datValue.get_data() != nullptr) {
        value.write({BytePtr(datValue.get_data()), datValue.get_size()});
        return true;
    }
    return false;
}

bool BerkeleyBatch::WriteKey(CDataStream&& key, CDataStream&& value, bool overwrite)
{
    if (!pdb)
        return false;
    if (fReadOnly)
        assert(!"Write called on database in read-only mode");

    SafeDbt datKey(key.data(), key.size());

    SafeDbt datValue(value.data(), value.size());

    int ret = pdb->put(activeTxn, datKey, datValue, (overwrite ? 0 : DB_NOOVERWRITE));
    return (ret == 0);
}

bool BerkeleyBatch::EraseKey(CDataStream&& key)
{
    if (!pdb)
        return false;
    if (fReadOnly)
        assert(!"Erase called on database in read-only mode");

    SafeDbt datKey(key.data(), key.size());

    int ret = pdb->del(activeTxn, datKey, 0);
    return (ret == 0 || ret == DB_NOTFOUND);
}

bool BerkeleyBatch::HasKey(CDataStream&& key)
{
    if (!pdb)
        return false;

    SafeDbt datKey(key.data(), key.size());

    int ret = pdb->exists(activeTxn, datKey, 0);
    return ret == 0;
}

void BerkeleyDatabase::AddRef()
{
    LOCK(cs_db);
    if (m_refcount < 0) {
        m_refcount = 1;
    } else {
        m_refcount++;
    }
}

void BerkeleyDatabase::RemoveRef()
{
    LOCK(cs_db);
    m_refcount--;
    if (env) env->m_db_in_use.notify_all();
}

std::unique_ptr<DatabaseBatch> BerkeleyDatabase::MakeBatch(bool flush_on_close)
{
    return std::make_unique<BerkeleyBatch>(*this, false, flush_on_close);
}

std::unique_ptr<BerkeleyDatabase> MakeBerkeleyDatabase(const fs::path& path, const DatabaseOptions& options, DatabaseStatus& status, bilingual_str& error)
{
    fs::path data_file = BDBDataFile(path);
    std::unique_ptr<BerkeleyDatabase> db;
    {
        LOCK(cs_db); // Lock env.m_databases until insert in BerkeleyDatabase constructor
        // Looked at again under cs_db: the file that MakeDatabase found may be gone since (a rewrite, which holds cs_db,
        // removes the file before the copy takes its name, and can stop in between), and a database that has to exist
        // is not made when it is found missing. An error of the look lets the load go on, as before.
        std::error_code ec;
        if (options.require_existing && !std::filesystem::exists(data_file, ec) && !ec) {
            error = Untranslated(strprintf("Failed to load database path '%s'. Data file '%s' does not exist.", fs::PathToString(path), fs::PathToString(data_file)));
            status = DatabaseStatus::FAILED_NOT_FOUND;
            return nullptr;
        }
        std::string data_filename = fs::PathToString(data_file.filename());
        std::shared_ptr<BerkeleyEnvironment> env = GetBerkeleyEnv(data_file.parent_path());
        if (env->m_databases.count(data_filename)) {
            error = Untranslated(strprintf("Refusing to load database. Data file '%s' is already loaded.", fs::PathToString(env->Directory() / data_filename)));
            status = DatabaseStatus::FAILED_ALREADY_LOADED;
            return nullptr;
        }
        db = std::make_unique<BerkeleyDatabase>(std::move(env), std::move(data_filename));
    }

    if (options.verify && !db->Verify(error)) {
        status = DatabaseStatus::FAILED_VERIFY;
        return nullptr;
    }

    status = DatabaseStatus::SUCCESS;
    return db;
}
