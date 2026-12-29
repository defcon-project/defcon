// Copyright (c) 2014-2024 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/data/bip39_vectors.json.h>

#include <wallet/bip39.h>
#include <wallet/bip39_english.h>
#include <wallet/hdchain.h>
#include <base58.h>
#include <chainparams.h>
#include <key.h>
#include <key_io.h>
#include <test/util/setup_common.h>
#include <util/strencodings.h>
#include <util/system.h>

#include <boost/test/unit_test.hpp>

#include <stdexcept>
#include <string>

#include <univalue.h>

// In script_tests.cpp
extern UniValue read_json(const std::string& jsondata);

BOOST_FIXTURE_TEST_SUITE(bip39_tests, BasicTestingSetup)

// https://github.com/trezor/python-mnemonic/blob/b502451a33a440783926e04428115e0bed87d01f/vectors.json
BOOST_AUTO_TEST_CASE(bip39_vectors)
{
    UniValue tests = read_json(std::string(json_tests::bip39_vectors, json_tests::bip39_vectors + sizeof(json_tests::bip39_vectors)));

    for (unsigned int i = 0; i < tests.size(); i++) {
        // printf("%d\n", i);
        UniValue test = tests[i];
        std::string strTest = test.write();
        if (test.size() < 4) // Allow for extra stuff (useful for comments)
        {
            BOOST_ERROR("Bad test: " << strTest);
            continue;
        }

        std::vector<uint8_t> vData = ParseHex(test[0].get_str());
        SecureVector data(vData.begin(), vData.end());

        SecureString m = CMnemonic::FromData(data, data.size());
        std::string strMnemonic = test[1].get_str();
        SecureString mnemonic(strMnemonic.begin(), strMnemonic.end());

        // printf("%s\n%s\n", m.c_str(), mnemonic.c_str());
        BOOST_CHECK(m == mnemonic);
        BOOST_CHECK(CMnemonic::Check(mnemonic));

        SecureVector seed;
        SecureString passphrase("TREZOR");
        CMnemonic::ToSeed(mnemonic, passphrase, seed);
        // printf("seed: %s\n", HexStr(seed).c_str());
        BOOST_CHECK(HexStr(seed) == test[2].get_str());

        CExtKey key;
        CExtPubKey pubkey;

        key.SetSeed(MakeByteSpan(seed));
        pubkey = key.Neuter();

        // The vectors give the key in BIP32's own encoding (version 0488ade4, "xprv"); this chain's extended
        // keys carry its own version bytes, so the vector's key data is compared under them.
        std::vector<unsigned char> vector_key;
        BOOST_REQUIRE(DecodeBase58Check(test[3].get_str(), vector_key, 4 + BIP32_EXTKEY_SIZE));
        BOOST_REQUIRE_EQUAL(vector_key.size(), 4U + BIP32_EXTKEY_SIZE);
        BOOST_CHECK_EQUAL(HexStr(Span{vector_key}.first(4)), "0488ade4");
        std::vector<unsigned char> expected{Params().Base58Prefix(CChainParams::EXT_SECRET_KEY)};
        expected.insert(expected.end(), vector_key.begin() + 4, vector_key.end());
        BOOST_CHECK_EQUAL(EncodeExtKey(key), EncodeBase58Check(expected));
    }
}

// Every checksum bit counts: before, the mask took one to three of them, so a mnemonic with a wrong checksum could pass.
BOOST_AUTO_TEST_CASE(bip39_checksum_validation)
{
    for (const int entropy_bytes : {16, 20, 24, 28, 32}) {
        const SecureVector entropy(entropy_bytes, 0);
        const SecureString mnemonic = CMnemonic::FromData(entropy, entropy_bytes);
        BOOST_CHECK(CMnemonic::Check(mnemonic));

        const size_t last_word_pos = mnemonic.rfind(' ') + 1;
        uint32_t last_word_index{0};
        while (mnemonic.substr(last_word_pos) != wordlist[last_word_index]) {
            ++last_word_index;
        }

        const int checksum_bits = entropy_bytes / 4;
        for (int bit = 0; bit < checksum_bits; ++bit) {
            const SecureString bad_checksum = mnemonic.substr(0, last_word_pos) + wordlist[last_word_index ^ (1 << bit)];
            BOOST_CHECK_MESSAGE(!CMnemonic::Check(bad_checksum), bad_checksum);
        }
    }
}

// A mnemonic that only the old mask lets pass is refused, with a word about the option that recovers a wallet made from it. The option takes no others: each of the old mask's bits still counts.
BOOST_AUTO_TEST_CASE(bip39_deprecated_checksum)
{
    const std::string eleven{"abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon "};
    const SecureString right{(eleven + "about").c_str()}, old_only{(eleven + "able").c_str()}, wrong{(eleven + "abandon").c_str()}; // checksums 3 (0011), 2 and 0
    BOOST_CHECK(CMnemonic::Check(right) && CMnemonic::Check(right, /*deprecated_checksum=*/true));
    BOOST_CHECK(!CMnemonic::Check(old_only) && CMnemonic::Check(old_only, /*deprecated_checksum=*/true));
    BOOST_CHECK(!CMnemonic::Check(wrong) && !CMnemonic::Check(wrong, /*deprecated_checksum=*/true));
    for (const int entropy_bytes : {16, 20, 24, 28, 32}) {
        const SecureString mnemonic{CMnemonic::FromData(SecureVector(entropy_bytes, 0), entropy_bytes)};
        const size_t last_word_pos{mnemonic.rfind(' ') + 1};
        uint32_t last_word_index{0};
        while (mnemonic.substr(last_word_pos) != wordlist[last_word_index]) ++last_word_index;
        const uint32_t checksum_bits(entropy_bytes / 4), old_mask{2 ^ checksum_bits}; // "2 to the power of" was meant
        for (uint32_t change{1}; change < 1U << checksum_bits; ++change) {
            const SecureString changed{mnemonic.substr(0, last_word_pos) + wordlist[last_word_index ^ change]};
            BOOST_REQUIRE(!CMnemonic::Check(changed));
            BOOST_REQUIRE_EQUAL(CMnemonic::Check(changed, /*deprecated_checksum=*/true), (change & old_mask) == 0);
        }
    }

    const auto set = [](const SecureString& mnemonic) {
        CHDChain chain;
        return chain.SetMnemonic(mnemonic, SecureString{}, /*fUpdateID=*/true);
    };
    const auto error = [](const SecureString& mnemonic) { return CHDChain::NewMnemonicError(mnemonic, 0).value_or("none"); };
    BOOST_CHECK_EQUAL(error(right), "none");
    BOOST_CHECK_EQUAL(error(wrong), "Invalid mnemonic");
    BOOST_CHECK(error(old_only).find("Use -allow-deprecated-mnemonic-checksums only to recover an existing wallet") != std::string::npos);
    BOOST_CHECK_THROW(set(old_only), std::runtime_error);
    gArgs.ForceSetArg("-allow-deprecated-mnemonic-checksums", "1");
    BOOST_CHECK_EQUAL(error(old_only), "none");
    BOOST_CHECK(set(old_only));
    BOOST_CHECK_EQUAL(error(wrong), "Invalid mnemonic");
    BOOST_CHECK_THROW(set(wrong), std::runtime_error);
    gArgs.ForceRemoveArg("allow-deprecated-mnemonic-checksums");
    BOOST_CHECK(error(old_only) != "none");
}

// A new chain takes no mnemonic passphrase that seed derivation cuts: ToSeed reads at most 256 bytes of "mnemonic"
// and the passphrase, so a passphrase of 249 to 256 bytes gave the seed of its first 248 bytes. Recovering a wallet
// made so takes -allow-deprecated-long-mnemonics, which allows up to 256 bytes.
BOOST_AUTO_TEST_CASE(bip39_passphrase_length)
{
    const SecureString mnemonic{CMnemonic::FromData(SecureVector(16, 0), 16)};
    SecureVector seed_248, seed_256;
    CMnemonic::ToSeed(mnemonic, SecureString(248, 'a'), seed_248);
    CMnemonic::ToSeed(mnemonic, SecureString(256, 'a'), seed_256);
    BOOST_CHECK(seed_248 == seed_256);

    const auto set = [&](size_t bytes) {
        CHDChain chain;
        return chain.SetMnemonic(mnemonic, SecureString(bytes, 'a'), /*fUpdateID=*/true);
    };
    BOOST_CHECK(!CHDChain::MnemonicPassphraseLengthError(CMnemonic::MAX_PASSPHRASE_BYTES));
    BOOST_CHECK(set(CMnemonic::MAX_PASSPHRASE_BYTES));
    for (const size_t bytes : {CMnemonic::MAX_PASSPHRASE_BYTES + 1, CMnemonic::MAX_DEPRECATED_PASSPHRASE_BYTES}) {
        BOOST_CHECK_MESSAGE(CHDChain::MnemonicPassphraseLengthError(bytes), bytes);
        BOOST_CHECK_EXCEPTION(set(bytes), std::runtime_error, HasReason("must be at most 248 bytes"));
    }
    gArgs.ForceSetArg("-allow-deprecated-long-mnemonics", "1");
    BOOST_CHECK(set(CMnemonic::MAX_DEPRECATED_PASSPHRASE_BYTES));
    BOOST_CHECK_EXCEPTION(set(CMnemonic::MAX_DEPRECATED_PASSPHRASE_BYTES + 1), std::runtime_error, HasReason("must be at most 256 bytes"));
    gArgs.ForceRemoveArg("allow-deprecated-long-mnemonics");
    BOOST_CHECK(CHDChain::MnemonicPassphraseLengthError(CMnemonic::MAX_PASSPHRASE_BYTES + 1));
}

// The error for an invalid mnemonic does not show the words: before, it carried them into the log and to the caller.
BOOST_AUTO_TEST_CASE(bip39_invalid_mnemonic_error_without_the_words)
{
    std::string words{"abandon"};
    for (int i = 1; i < 12; ++i) words += " abandon";
    BOOST_REQUIRE(!CMnemonic::Check(SecureString{words.c_str()}));
    CHDChain chain;
    BOOST_CHECK_EXCEPTION(chain.SetMnemonic(SecureString{words.c_str()}, SecureString{}, /*fUpdateID=*/true), std::runtime_error,
                          [](const std::runtime_error& e) { return std::string{e.what()} == "SetMnemonic: invalid mnemonic"; });
}

BOOST_AUTO_TEST_SUITE_END()
