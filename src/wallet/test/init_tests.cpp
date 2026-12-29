// Copyright (c) 2018-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <boost/test/unit_test.hpp>

#include <noui.h>
#include <test/util/logging.h>
#include <univalue.h>
#include <util/system.h>
#include <wallet/test/init_test_fixture.h>
#include <walletinitinterface.h>

BOOST_FIXTURE_TEST_SUITE(init_tests, InitWalletDirTestingSetup)

// A -walletbackupsdir that is not there and a -rescan mode that does not exist are not used, as the warnings say, also if they were given on the command line. The right ones are.
BOOST_AUTO_TEST_CASE(walletinit_wrong_options_give_way_to_the_default)
{
    const fs::path backups{gArgs.GetDataDirNet() / "backups"};
    const std::string missing{"-walletbackupsdir=" + fs::PathToString(m_walletdir_path_cases["nonexistent"])};
    const std::string there{"-walletbackupsdir=" + fs::PathToString(fs::canonical(m_walletdir_path_cases["custom"]))};
    const auto given = [](const std::string& dir, const char* rescan) {
        const char* const argv[] = {"ignored", dir.c_str(), rescan};
        std::string error;
        BOOST_REQUIRE_MESSAGE(gArgs.ParseParameters(3, argv, error), error);
        BOOST_REQUIRE(g_wallet_init_interface.ParameterInteraction());
    };
    const auto forget = [] {
        gArgs.LockSettings([](util::Settings& settings) {
            settings.command_line_options.clear();
            settings.forced_settings.erase("walletbackupsdir");
            settings.forced_settings.erase("rescan");
        });
    };
    {
        ASSERT_DEBUG_LOG("path must exist! Using default path.");
        given(missing, "-rescan=3");
    }
    BOOST_CHECK_EQUAL(gArgs.GetBackupsDirPath(), backups);
    BOOST_CHECK(!gArgs.GetBoolArg("-rescan", false));
    BOOST_CHECK_EQUAL(gArgs.GetArg("-rescan", 0), 0);
    BOOST_CHECK(!gArgs.IsArgSet("-rescan") && !gArgs.IsArgSet("-walletbackupsdir"));
    BOOST_CHECK(!fs::exists(m_walletdir_path_cases["nonexistent"]));
    // A wallet with a broken record asks for a rescan while it is loaded
    BOOST_CHECK(gArgs.SoftSetBoolArg("-rescan", true) && gArgs.GetBoolArg("-rescan", false));
    forget();
    given(there, "-rescan=2");
    BOOST_CHECK_EQUAL(gArgs.GetBackupsDirPath(), fs::canonical(m_walletdir_path_cases["custom"]));
    BOOST_CHECK_EQUAL(gArgs.GetArg("-rescan", 0), 2);
    forget();
}

BOOST_AUTO_TEST_CASE(walletinit_verify_walletdir_default)
{
    SetWalletDir(m_walletdir_path_cases["default"]);
    {
        ASSERT_DEBUG_LOG("");
        bool result = m_wallet_loader->verify();
        BOOST_CHECK(result == true);
    }
    fs::path walletdir = gArgs.GetPathArg("-walletdir");
    fs::path expected_path = fs::canonical(m_walletdir_path_cases["default"]);
    BOOST_CHECK_EQUAL(walletdir, expected_path);
}

BOOST_AUTO_TEST_CASE(walletinit_verify_walletdir_custom)
{
    SetWalletDir(m_walletdir_path_cases["custom"]);
    {
        ASSERT_DEBUG_LOG("");
        bool result = m_wallet_loader->verify();
        BOOST_CHECK(result == true);
    }
    fs::path walletdir = gArgs.GetPathArg("-walletdir");
    fs::path expected_path = fs::canonical(m_walletdir_path_cases["custom"]);
    BOOST_CHECK_EQUAL(walletdir, expected_path);
}

BOOST_AUTO_TEST_CASE(walletinit_verify_walletdir_does_not_exist)
{
    SetWalletDir(m_walletdir_path_cases["nonexistent"]);
    {
        ASSERT_DEBUG_LOG("does not exist");
        bool result = m_wallet_loader->verify();
        BOOST_CHECK(result == false);
    }
}

BOOST_AUTO_TEST_CASE(walletinit_verify_walletdir_is_not_directory)
{
    SetWalletDir(m_walletdir_path_cases["file"]);
    {
        ASSERT_DEBUG_LOG("is not a directory");
        bool result = m_wallet_loader->verify();
        BOOST_CHECK(result == false);
    }
}

BOOST_AUTO_TEST_CASE(walletinit_verify_walletdir_is_not_relative)
{
    SetWalletDir(m_walletdir_path_cases["relative"]);
    {
        ASSERT_DEBUG_LOG("is a relative path");
        bool result = m_wallet_loader->verify();
        BOOST_CHECK(result == false);
    }
}

BOOST_AUTO_TEST_CASE(walletinit_verify_walletdir_no_trailing)
{
    SetWalletDir(m_walletdir_path_cases["trailing"]);
    {
        ASSERT_DEBUG_LOG("");
        bool result = m_wallet_loader->verify();
        BOOST_CHECK(result == true);
    }
    fs::path walletdir = gArgs.GetPathArg("-walletdir");
    fs::path expected_path = fs::canonical(m_walletdir_path_cases["default"]);
    BOOST_CHECK_EQUAL(walletdir, expected_path);
}

BOOST_AUTO_TEST_CASE(walletinit_verify_walletdir_no_trailing2)
{
    SetWalletDir(m_walletdir_path_cases["trailing2"]);
    {
        ASSERT_DEBUG_LOG("");
        bool result = m_wallet_loader->verify();
        BOOST_CHECK(result == true);
    }
    fs::path walletdir = gArgs.GetPathArg("-walletdir");
    fs::path expected_path = fs::canonical(m_walletdir_path_cases["default"]);
    BOOST_CHECK_EQUAL(walletdir, expected_path);
}

BOOST_AUTO_TEST_SUITE_END()
