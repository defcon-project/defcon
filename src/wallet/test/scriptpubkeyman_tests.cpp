// Copyright (c) 2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <key.h>
#include <psbt.h>
#include <script/descriptor.h>
#include <script/standard.h>
#include <test/util/setup_common.h>
#include <util/strencodings.h>
#include <wallet/crypter.h>
#include <wallet/scriptpubkeyman.h>
#include <wallet/wallet.h>
#include <wallet/walletdb.h>

#include <boost/test/unit_test.hpp>

namespace {
// An encrypted wallet unlocked for mixing only. It counts how often its encryption key is used.
class MixingOnlyStorage : public WalletStorage
{
    const std::unique_ptr<WalletDatabase> m_database{CreateDummyWalletDatabase()};
    const CKeyingMaterial m_encryption_key = CKeyingMaterial(WALLET_CRYPTO_KEY_SIZE, 1);

public:
    mutable int m_encryption_key_uses{0};

    const std::string GetDisplayName() const override { return "mixing only"; }
    WalletDatabase& GetDatabase() const override { return *m_database; }
    bool IsWalletFlagSet(uint64_t) const override { return false; }
    void UnsetBlankWalletFlag(WalletBatch&) override {}
    bool CanSupportFeature(enum WalletFeature) const override { return true; }
    void SetMinVersion(enum WalletFeature, WalletBatch*) override {}
    bool WithEncryptionKey(std::function<bool (const CKeyingMaterial&)> cb) const override
    {
        ++m_encryption_key_uses;
        return cb(m_encryption_key);
    }
    bool HasEncryptionKeys() const override { return true; }
    bool IsLocked(bool fForMixing) const override { return !fForMixing; }
    void UpdateProgress(const std::string&, int) override {}
    void NewKeyPoolCallback() override {}
    void KeepDestinationCallback(bool) override {}
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(scriptpubkeyman_tests, BasicTestingSetup)

// Test LegacyScriptPubKeyMan::CanProvide behavior, making sure it returns true
// for recognized scripts even when keys may not be available for signing.
BOOST_AUTO_TEST_CASE(CanProvide)
{
    // Set up wallet and keyman variables.
    NodeContext node;
    std::unique_ptr<interfaces::Chain> chain = interfaces::MakeChain(node);
    CWallet wallet(chain.get(), /*coinjoin_loader=*/ nullptr, "", CreateDummyWalletDatabase());
    LegacyScriptPubKeyMan& keyman = *wallet.GetOrCreateLegacyScriptPubKeyMan();

    // Make a 1 of 2 multisig script
    std::vector<CKey> keys(2);
    std::vector<CPubKey> pubkeys;
    for (CKey& key : keys) {
        key.MakeNewKey(true);
        pubkeys.emplace_back(key.GetPubKey());
    }
    CScript multisig_script = GetScriptForMultisig(1, pubkeys);
    CScript p2sh_script = GetScriptForDestination(ScriptHash(multisig_script));
    SignatureData data;

    // Verify the p2sh(multisig) script is not recognized until the multisig
    // script is added to the keystore to make it solvable
    BOOST_CHECK(!keyman.CanProvide(p2sh_script, data));
    keyman.AddCScript(multisig_script);
    BOOST_CHECK(keyman.CanProvide(p2sh_script, data));
}

// A descriptor wallet asked to fill in a PSBT without signing it decrypts no private key, also where it finds its
// key by the key path of the input and not by the script.
BOOST_AUTO_TEST_CASE(descriptor_fill_psbt_decrypts_only_to_sign)
{
    CKey key, other;
    key.MakeNewKey(true);
    other.MakeNewKey(true);
    const CPubKey pubkey{key.GetPubKey()};

    MixingOnlyStorage storage;
    FlatSigningProvider parsed_keys;
    std::string error;
    std::shared_ptr<Descriptor> descriptor{Parse("pkh(" + HexStr(pubkey) + ")", parsed_keys, error)};
    BOOST_REQUIRE_MESSAGE(descriptor, error);
    WalletDescriptor wallet_descriptor(descriptor, /*creation_time=*/0, /*range_start=*/0, /*range_end=*/0, /*next_index=*/0);
    DescriptorScriptPubKeyMan keyman(storage, wallet_descriptor);
    keyman.AddDescriptorKey(key, pubkey);
    BOOST_REQUIRE(keyman.TopUp());

    // The descriptor does not cover the 2-of-2 that holds the key.
    const CScript multisig{GetScriptForMultisig(2, {pubkey, other.GetPubKey()})};
    const CScript p2sh{GetScriptForDestination(ScriptHash(multisig))};
    BOOST_REQUIRE_EQUAL(keyman.IsMine(p2sh), ISMINE_NO);

    CMutableTransaction funding;
    funding.vout.emplace_back(COIN, p2sh);
    CMutableTransaction spend;
    spend.vin.emplace_back(COutPoint(funding.GetHash(), 0));
    spend.vout.emplace_back(COIN, GetScriptForDestination(PKHash(other.GetPubKey())));
    PartiallySignedTransaction psbt(spend);
    PSBTInput& input{psbt.inputs.at(0)};
    input.non_witness_utxo = MakeTransactionRef(funding);
    input.redeem_script = multisig;
    input.hd_keypaths.emplace(pubkey, KeyOriginInfo());
    const PrecomputedTransactionData txdata{PrecomputePSBTData(psbt)};

    storage.m_encryption_key_uses = 0;
    BOOST_CHECK(keyman.FillPSBT(psbt, txdata, SIGHASH_ALL, /*sign=*/false) == TransactionError::OK);
    BOOST_CHECK_EQUAL(storage.m_encryption_key_uses, 0);
    BOOST_CHECK(input.partial_sigs.empty());

    // Asked to sign, it still finds the key the same way.
    BOOST_CHECK(keyman.FillPSBT(psbt, txdata, SIGHASH_ALL, /*sign=*/true) == TransactionError::OK);
    BOOST_CHECK_EQUAL(storage.m_encryption_key_uses, 1);
    BOOST_CHECK_EQUAL(input.partial_sigs.size(), 1U);
    BOOST_CHECK_EQUAL(input.partial_sigs.count(pubkey.GetID()), 1U);
}

BOOST_AUTO_TEST_SUITE_END()
