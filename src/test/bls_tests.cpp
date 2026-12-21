// Copyright (c) 2019-2024 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <bls/bls.h>
#include <bls/bls_batchverifier.h>
#include <bls/bls_worker.h>
#include <crypto/common.h>
#include <uint256.h>
#include <clientversion.h>
#include <llmq/dkgsessionhandler.h>
#include <random.h>
#include <span.h>
#include <streams.h>
#include <util/irange.h>
#include <util/strencodings.h>
#include <util/string.h>
#include <version.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <chrono>
#include <future>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

BOOST_AUTO_TEST_SUITE(bls_tests)

void FuncSign(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSSecretKey sk1, sk2;
    sk1.MakeNewKey();
    sk2.MakeNewKey();

    uint256 msgHash1 = uint256::ONE;
    uint256 msgHash2 = uint256::TWO;

    auto sig1 = sk1.Sign(msgHash1, legacy_scheme);
    auto sig2 = sk2.Sign(msgHash1, legacy_scheme);
    BOOST_CHECK(sig1.VerifyInsecure(sk1.GetPublicKey(), msgHash1));
    BOOST_CHECK(!sig1.VerifyInsecure(sk1.GetPublicKey(), msgHash2));
    BOOST_CHECK(!sig2.VerifyInsecure(sk1.GetPublicKey(), msgHash1));
    BOOST_CHECK(!sig2.VerifyInsecure(sk2.GetPublicKey(), msgHash2));
    BOOST_CHECK(sig2.VerifyInsecure(sk2.GetPublicKey(), msgHash1));

    return;
}

void FuncSerialize(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSSecretKey sk;
    CDataStream ds2(SER_DISK, CLIENT_VERSION), ds3(SER_DISK, CLIENT_VERSION);
    uint256 msgHash = uint256::ONE;

    sk.MakeNewKey();
    CBLSSignature sig1 = sk.Sign(msgHash, legacy_scheme);
    ds2 << sig1;
    ds3 << CBLSSignatureVersionWrapper(const_cast<CBLSSignature&>(sig1), !legacy_scheme);

    CBLSSignature sig2;
    ds2 >> sig2;
    BOOST_CHECK(sig1 == sig2);

    CBLSSignature sig3;
    ds3 >> CBLSSignatureVersionWrapper(const_cast<CBLSSignature&>(sig3), !legacy_scheme);
    BOOST_CHECK(sig1 == sig3);

    return;
}

void FuncSetHexStr(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    // Note: 2nd bool argument for SetHexStr for bls::PrivateKey has a meaning modOrder, not is-legacy
    CBLSSecretKey sk;
    std::string strValidSecret = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
    // Note: invalid string passed to SetHexStr() should cause it to fail and reset key internal data
    BOOST_CHECK(sk.SetHexStr(strValidSecret, false));
    BOOST_CHECK(!sk.SetHexStr("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1g", false)); // non-hex
    BOOST_CHECK(!sk.IsValid());
    BOOST_CHECK(sk == CBLSSecretKey());
    // Try few more invalid strings
    BOOST_CHECK(sk.SetHexStr(strValidSecret, false));
    BOOST_CHECK(!sk.SetHexStr("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e", false)); // hex but too short
    BOOST_CHECK(!sk.IsValid());
    BOOST_CHECK(sk.SetHexStr(strValidSecret, false));
    BOOST_CHECK(
        !sk.SetHexStr("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20", false)); // hex but too long
    BOOST_CHECK(!sk.IsValid());

    return;
}

void FuncKeyAgg(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSSecretKey sk1, sk2;
    sk1.MakeNewKey();
    sk2.MakeNewKey();

    CBLSPublicKey ag_pk = sk1.GetPublicKey();
    ag_pk.AggregateInsecure(sk2.GetPublicKey());

    CBLSSecretKey ag_sk = sk1;
    ag_sk.AggregateInsecure(sk2);

    BOOST_CHECK(ag_pk == ag_sk.GetPublicKey());

    uint256 msgHash1 = uint256::ONE;
    uint256 msgHash2 = uint256::TWO;

    auto sig = ag_sk.Sign(msgHash1, legacy_scheme);
    BOOST_CHECK(sig.VerifyInsecure(ag_pk, msgHash1));
    BOOST_CHECK(!sig.VerifyInsecure(ag_pk, msgHash2));
}

void FuncKeyAggVec(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    std::vector<CBLSSecretKey> vec_sk;
    std::vector<CBLSPublicKey> vec_pk;

    {
        auto ret = CBLSSecretKey::AggregateInsecure(vec_sk);
        BOOST_CHECK(ret == CBLSSecretKey());
    }
    {
        auto ret = CBLSPublicKey::AggregateInsecure(vec_pk);
        BOOST_CHECK(ret == CBLSPublicKey());
    }

    // In practice, we only aggregate 400 key shares at any given time, something substantially larger than that should
    // be good. Plus this is very very fast, so who cares!
    int key_count = 10000;
    vec_sk.reserve(key_count);
    vec_pk.reserve(key_count);
    CBLSSecretKey sk;
    for (int i = 0; i < key_count; i++) {
        sk.MakeNewKey();
        vec_sk.push_back(sk);
        vec_pk.push_back(sk.GetPublicKey());
    }

    CBLSSecretKey ag_sk = CBLSSecretKey::AggregateInsecure(vec_sk);
    CBLSPublicKey ag_pk = CBLSPublicKey::AggregateInsecure(vec_pk);

    BOOST_CHECK(ag_sk.IsValid());
    BOOST_CHECK(ag_pk.IsValid());

    uint256 msgHash1 = uint256::ONE;
    uint256 msgHash2 = uint256::TWO;

    auto sig = ag_sk.Sign(msgHash1, legacy_scheme);
    BOOST_CHECK(sig.VerifyInsecure(ag_pk, msgHash1));
    BOOST_CHECK(!sig.VerifyInsecure(ag_pk, msgHash2));
}


void FuncSigAggSub(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    int count = 20;
    std::vector<CBLSPublicKey> vec_pks;
    std::vector<uint256> vec_hashes;
    std::vector<CBLSSignature> vec_sigs;
    vec_pks.reserve(count);
    vec_hashes.reserve(count);
    vec_sigs.reserve(count);

    CBLSSignature sig;
    auto sk = CBLSSecretKey();
    uint256 hash;
    for (int i = 0; i < count; i++) {
        sk.MakeNewKey();
        vec_pks.push_back(sk.GetPublicKey());
        hash = GetRandHash();
        vec_hashes.push_back(hash);
        CBLSSignature sig_i = sk.Sign(hash, legacy_scheme);
        vec_sigs.push_back(sig_i);
        if (i == 0) {
            // first sig is assigned directly
            sig = sig_i;
        } else {
            // all other sigs are aggregated into the previously computed/stored sig
            sig.AggregateInsecure(sig_i);
        }
        BOOST_CHECK(sig.VerifyInsecureAggregated(vec_pks, vec_hashes));
    }
    // Create an aggregated signature from the vector of individual signatures
    auto vecSig = CBLSSignature::AggregateInsecure(vec_sigs);
    BOOST_CHECK(vecSig.VerifyInsecureAggregated(vec_pks, vec_hashes));
    // Check that these two signatures are equal
    BOOST_CHECK(sig == vecSig);

    // Test that the sig continues to be valid when subtracting sigs via `SubInsecure`

    for (int i = 0; i < count - 1; i++) {
        auto top_sig = vec_sigs.back();
        vec_pks.pop_back();
        vec_hashes.pop_back();
        BOOST_CHECK(!sig.VerifyInsecureAggregated(vec_pks, vec_hashes));
        sig.SubInsecure(top_sig);
        BOOST_CHECK(sig.VerifyInsecureAggregated(vec_pks, vec_hashes));
        vec_sigs.pop_back();
    }
    // Check that the final left-over sig validates
    BOOST_CHECK_EQUAL(vec_sigs.size(), 1);
    BOOST_CHECK_EQUAL(vec_pks.size(), 1);
    BOOST_CHECK_EQUAL(vec_hashes.size(), 1);
    BOOST_CHECK(vec_sigs[0].VerifyInsecure(vec_pks[0], vec_hashes[0]));
}


void FuncSigAggSecure(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    int count = 10;

    uint256 hash = GetRandHash();

    std::vector<CBLSSignature> vec_sigs;
    std::vector<CBLSPublicKey> vec_pks;

    CBLSSecretKey sk;
    for (int i = 0; i < count; i++) {
        sk.MakeNewKey();
        vec_pks.push_back(sk.GetPublicKey());
        vec_sigs.push_back(sk.Sign(hash, legacy_scheme));
    }

    auto sec_agg_sig = CBLSSignature::AggregateSecure(vec_sigs, vec_pks, hash);
    BOOST_CHECK(sec_agg_sig.IsValid());
    BOOST_CHECK(sec_agg_sig.VerifySecureAggregated(vec_pks, hash));
}

void FuncDHExchange(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSSecretKey sk1, sk2;
    sk1.MakeNewKey();
    sk2.MakeNewKey();

    CBLSPublicKey pk1, pk2;
    pk1 = sk1.GetPublicKey();
    pk2 = sk2.GetPublicKey();

    // Perform diffie-helman exchange
    CBLSPublicKey pke1, pke2;
    pke1.DHKeyExchange(sk1, pk2);
    pke2.DHKeyExchange(sk2, pk1);

    BOOST_CHECK(pke1.IsValid());
    BOOST_CHECK(pke2.IsValid());
    BOOST_CHECK(pke1 == pke2);
}

struct Message
{
    uint32_t sourceId;
    uint32_t msgId;
    uint256 msgHash;
    CBLSSecretKey sk;
    CBLSPublicKey pk;
    CBLSSignature sig;
    bool valid;
};

static void AddMessage(std::vector<Message>& vec, uint32_t sourceId, uint32_t msgId, uint8_t msgHash, bool valid)
{
    bool legacy_scheme = bls::bls_legacy_scheme.load();
    Message m;
    m.sourceId = sourceId;
    m.msgId = msgId;
    m.msgHash = uint256(msgHash);
    m.sk.MakeNewKey();
    m.pk = m.sk.GetPublicKey();
    m.sig = m.sk.Sign(m.msgHash, legacy_scheme);
    m.valid = valid;

    if (!valid) {
        CBLSSecretKey tmp;
        tmp.MakeNewKey();
        m.sig = tmp.Sign(m.msgHash, legacy_scheme);
    }

    vec.emplace_back(m);
}

static void Verify(std::vector<Message>& vec, bool secureVerification, bool perMessageFallback)
{
    CBLSBatchVerifier<uint32_t, uint32_t> batchVerifier(secureVerification, perMessageFallback, 0, bls::bls_legacy_scheme.load());

    std::set<uint32_t> expectedBadMessages;
    std::set<uint32_t> expectedBadSources;
    for (auto& m : vec) {
        if (!m.valid) {
            expectedBadMessages.emplace(m.msgId);
            expectedBadSources.emplace(m.sourceId);
        }

        batchVerifier.PushMessage(m.sourceId, m.msgId, m.msgHash, m.sig, m.pk);
    }

    batchVerifier.Verify();

    BOOST_CHECK(batchVerifier.badSources == expectedBadSources);

    if (perMessageFallback) {
        BOOST_CHECK(batchVerifier.badMessages == expectedBadMessages);
    } else {
        BOOST_CHECK(batchVerifier.badMessages.empty());
    }
}

static void Verify(std::vector<Message>& vec)
{
    Verify(vec, false, false);
    Verify(vec, true, false);
    Verify(vec, false, true);
    Verify(vec, true, true);
}

void FuncBatchVerifier(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    std::vector<Message> msgs;

    // distinct messages from distinct sources
    AddMessage(msgs, 1, 1, 1, true);
    AddMessage(msgs, 2, 2, 2, true);
    AddMessage(msgs, 3, 3, 3, true);
    Verify(msgs);

    // distinct messages from same source
    AddMessage(msgs, 4, 4, 4, true);
    AddMessage(msgs, 4, 5, 5, true);
    AddMessage(msgs, 4, 6, 6, true);
    Verify(msgs);

    // invalid sig
    AddMessage(msgs, 7, 7, 7, false);
    Verify(msgs);

    // same message as before, but from another source and with valid sig
    AddMessage(msgs, 8, 8, 7, true);
    Verify(msgs);

    // same message as before, but from another source and signed with another key
    AddMessage(msgs, 9, 9, 7, true);
    Verify(msgs);

    msgs.clear();
    // same message, signed by multiple keys
    AddMessage(msgs, 1, 1, 1, true);
    AddMessage(msgs, 1, 2, 1, true);
    AddMessage(msgs, 1, 3, 1, true);
    AddMessage(msgs, 2, 4, 1, true);
    AddMessage(msgs, 2, 5, 1, true);
    AddMessage(msgs, 2, 6, 1, true);
    Verify(msgs);

    // last message invalid from one source
    AddMessage(msgs, 1, 7, 1, false);
    Verify(msgs);
}

// The weighted batch. An item is a message as a caller pushes it. A batch is checked against each item verified alone,
// which is the judgement the verifier has to reach, and against a verifier that sums without weights, which is what a
// node without them does.
namespace weighted_batch {

struct Item {
    uint32_t source;
    uint32_t id;
    uint256 hash;
    CBLSSignature sig;
    CBLSPublicKey key;
};

//! Sets the global scheme switch, and puts it back
struct SchemeGuard {
    const bool before{bls::bls_legacy_scheme.load()};
    explicit SchemeGuard(const bool legacy) { bls::bls_legacy_scheme.store(legacy); }
    ~SchemeGuard() { bls::bls_legacy_scheme.store(before); }
};

uint256 HashOf(const uint32_t n)
{
    uint256 hash;
    WriteLE32(hash.begin(), n);
    return hash;
}

// one, two and minus one among the secret keys (minus one is the order of the group, less one). A new key each call:
// a key kept to the end of the process would free its memory after the BLS allocator has gone, and this suite has
// no fixture, so its first key may come before BLSInit gives the library that allocator.
CBLSSecretKey SecretOne()
{
    return CBLSSecretKey{ParseHex("0000000000000000000000000000000000000000000000000000000000000001")};
}
CBLSSecretKey SecretTwo()
{
    return CBLSSecretKey{ParseHex("0000000000000000000000000000000000000000000000000000000000000002")};
}
CBLSSecretKey SecretMinusOne()
{
    return CBLSSecretKey{ParseHex("73eda753299d7d483339d80809a1d80553bda402fffe5bfeffffffff00000000")};
}

//! A message with the right signature of a new key
Item Right(const uint32_t source, const uint32_t id, const uint256& hash, const bool legacy)
{
    CBLSSecretKey sk;
    sk.MakeNewKey();
    return Item{source, id, hash, sk.Sign(hash, legacy), sk.GetPublicKey()};
}

//! A message with the signature of another key: wrong by itself
Item Wrong(const uint32_t source, const uint32_t id, const uint256& hash, const bool legacy)
{
    Item item{Right(source, id, hash, legacy)};
    CBLSSecretKey other;
    other.MakeNewKey();
    item.sig = other.Sign(hash, legacy);
    return item;
}

//! The item with another signature added to its own
Item Moved(Item item, const CBLSSignature& by)
{
    item.sig.AggregateInsecure(by);
    return item;
}

//! What a verifier that sums without weights makes of the items (not in the secure mode): the sources it names bad. It
//! checks the sum of all signatures against the sums of the keys, one for each hash; if that fails, the same for each
//! source's items, and a lone source is bad at once.
std::set<uint32_t> SumWithoutWeights(const std::vector<Item>& items, const bool legacy)
{
    const auto passes{[&](const std::vector<const Item*>& some) {
        CBLSSignature sum;
        std::map<uint256, CBLSPublicKey> keys;
        for (const Item* item : some) {
            if (sum.IsValid()) {
                sum.AggregateInsecure(item->sig);
            } else {
                sum = item->sig;
            }
            const auto [it, inserted] = keys.emplace(item->hash, item->key);
            if (!inserted) it->second.AggregateInsecure(item->key);
        }
        std::vector<uint256> hashes;
        std::vector<CBLSPublicKey> pubkeys;
        for (const auto& [hash, key] : keys) {
            hashes.push_back(hash);
            pubkeys.push_back(key);
        }
        return sum.VerifyInsecureAggregated(pubkeys, hashes, legacy);
    }};

    std::vector<const Item*> all;
    std::map<uint32_t, std::vector<const Item*>> by_source;
    for (const Item& item : items) {
        all.push_back(&item);
        by_source[item.source].push_back(&item);
    }
    std::set<uint32_t> bad;
    if (all.empty() || passes(all)) return bad;
    for (const auto& [source, some] : by_source) {
        if (by_source.size() == 1 || !passes(some)) bad.insert(source);
    }
    return bad;
}

//! Verifies the items with the batch verifier, in every mode, and checks what it names:
//!  - `bad` are the messages that fail verified alone (checked here), and their sources are the bad sources, with the
//!    sources the caller marks before or after the verification;
//!  - `excused` are the excused sources, `excused_secure` those in the secure mode;
//!  - next to SumWithoutWeights(): a bad source is punished (bad, not excused) exactly when that names it bad too.
void CheckBatch(const std::string& what, const std::vector<Item>& items, const std::set<uint32_t>& bad,
                const std::set<uint32_t>& excused, const std::set<uint32_t>& excused_secure, const bool legacy,
                const size_t sub_batch = 0, const std::set<uint32_t>& marked_before = {},
                const std::set<uint32_t>& marked_after = {})
{
    std::set<uint32_t> bad_alone, bad_sources, sources;
    for (const Item& item : items) {
        sources.insert(item.source);
        if (!item.sig.VerifyInsecure(item.key, item.hash, legacy)) {
            bad_alone.insert(item.id);
            bad_sources.insert(item.source);
        }
    }
    BOOST_REQUIRE_MESSAGE(bad_alone == bad, what << ": the messages that fail alone are not the ones named");
    std::set<uint32_t> marked{marked_before};
    marked.insert(marked_after.begin(), marked_after.end());
    bad_sources.insert(marked.begin(), marked.end());
    const std::vector<uint32_t> source_list(sources.begin(), sources.end());
    const std::set<uint32_t> old_bad{SumWithoutWeights(items, legacy)};

    for (const bool secure : {false, true}) {
        for (const bool fallback : {false, true}) {
            const std::string label{what + (legacy ? " (legacy" : " (basic") + (secure ? ", secure" : "") +
                                    (fallback ? ", per-message fallback)" : ")")};
            CBLSBatchVerifier<uint32_t, uint32_t> verifier(secure, fallback, sub_batch, legacy);
            for (const uint32_t source : marked_before) verifier.MarkBadSource(source);
            for (const Item& item : items) verifier.PushMessage(item.source, item.id, item.hash, item.sig, item.key);
            std::set<uint32_t> own_unweighted;
            if (sub_batch == 0) own_unweighted = verifier.UnweightedBadSources(source_list);
            verifier.Verify();
            for (const uint32_t source : marked_after) verifier.MarkBadSource(source);

            BOOST_CHECK_MESSAGE(verifier.badSources == bad_sources, label << ": bad sources");
            BOOST_CHECK_MESSAGE(verifier.badMessages == (fallback ? bad : std::set<uint32_t>{}), label << ": bad messages");
            BOOST_CHECK_MESSAGE(verifier.excusedSources == (secure ? excused_secure : excused), label << ": excused sources");
            for (const uint32_t source : verifier.excusedSources) {
                BOOST_CHECK_MESSAGE(verifier.badSources.count(source) == 1, label << ": an excused source is not a bad source");
            }

            // Next to a node that sums without the weights. Not in the secure mode, which no caller uses, nor in
            // sub-batches, which the sum above does not follow.
            if (secure || sub_batch != 0) continue;
            BOOST_CHECK_MESSAGE(own_unweighted == old_bad, label << ": the verifier's own sum without weights");
            for (const uint32_t source : old_bad) {
                BOOST_CHECK_MESSAGE(verifier.badSources.count(source) == 1, label << ": bad without weights, not bad with them");
            }
            for (const uint32_t source : verifier.badSources) {
                if (marked.count(source) != 0) continue;
                const bool punished{verifier.excusedSources.count(source) == 0};
                BOOST_CHECK_MESSAGE(punished == (old_bad.count(source) == 1),
                                    label << ": a source is punished exactly when the sum without weights names it bad too");
            }
        }
    }
}

//! [scalar]p (the scalar big-endian) by doubling and adding with the group's own addition, which is exact for every
//! point of the curve; the library's multiplication is not, outside the prime-order subgroup
template <typename E>
E Times(const E& p, const std::vector<uint8_t>& scalar)
{
    E sum;
    bool any{false};
    for (const uint8_t byte : scalar) {
        for (int bit = 7; bit >= 0; --bit) {
            if (any) sum = sum + sum;
            if ((byte >> bit) & 1) {
                sum = any ? sum + p : p;
                any = true;
            }
        }
    }
    return sum;
}

//! [r]p, r the order of the prime-order subgroup: what is left of p has no part in that subgroup
template <typename E>
E TimesOrder(const E& p)
{
    return Times(p, ParseHex("73eda753299d7d483339d80809a1d80553bda402fffe5bfeffffffff00000001"));
}

bool OnCurve(const bls::G1Element& element)
{
    g1_t p;
    g1_null(p);
    g1_new(p);
    element.ToNative(p);
    const bool ret{g1_on_curve(p) == 1};
    g1_free(p);
    return ret;
}

bool OnCurve(const bls::G2Element& element)
{
    g2_t q;
    g2_null(q);
    g2_new(q);
    element.ToNative(q);
    const bool ret{g2_on_curve(q) == 1};
    g2_free(q);
    return ret;
}

//! The legacy encoding of the small x = k, the sign bit clear
template <typename E>
std::vector<uint8_t> SmallX(const int k)
{
    std::vector<uint8_t> bytes(E::SIZE, 0);
    bytes[E::SIZE - 1] = static_cast<uint8_t>(k);
    return bytes;
}

//! The bytes as a node reads them from the wire; nothing if the node does not take them
template <typename W>
std::optional<W> FromWire(const std::vector<uint8_t>& bytes, const bool legacy)
{
    CDataStream stream(SER_NETWORK, PROTOCOL_VERSION);
    stream.write(MakeByteSpan(bytes));
    W ret;
    try {
        ret.Unserialize(stream, legacy);
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (!ret.IsValid()) return std::nullopt;
    return ret;
}

//! The element as a node reads it from the wire; nothing if the node does not take it
template <typename W, typename E>
std::optional<W> Decoded(const E& element, const bool legacy)
{
    return FromWire<W>(element.Serialize(legacy), legacy);
}

bls::G2Element Point(const CBLSSignature& sig, const bool legacy)
{
    return bls::G2Element::FromBytes(bls::Bytes(sig.ToByteVector(legacy)), legacy);
}
bls::G1Element Point(const CBLSPublicKey& key, const bool legacy)
{
    return bls::G1Element::FromBytes(bls::Bytes(key.ToByteVector(legacy)), legacy);
}

//! A point of the curve that is not in the prime-order subgroup, from the legacy encoding of a small x; with skip, the
//! one after that many such points
template <typename E>
std::optional<E> OutsidePoint(int skip = 0)
{
    for (int k = 1; k < 200; ++k) {
        const std::vector<uint8_t> bytes{SmallX<E>(k)};
        try {
            const E point{E::FromBytesUnchecked(bls::Bytes(bytes), /*fLegacy=*/true)};
            if (!OnCurve(point)) continue;                 // no point of the curve has this x
            if (point.Serialize(/*fLegacy=*/true) != bytes) continue; // not the bytes of this point
            if (point.IsValid()) continue;                 // in the subgroup
            if (skip-- > 0) continue;
            return point;
        } catch (const std::exception&) {
        }
    }
    return std::nullopt;
}

//! An element that is not a point of the curve, and that a node takes from the wire under the legacy scheme all the
//! same: the legacy encoding of a small x that no point of the curve has
template <typename W, typename E>
std::optional<W> OffCurve()
{
    for (int k = 1; k < 200; ++k) {
        const std::vector<uint8_t> bytes{SmallX<E>(k)};
        try {
            if (OnCurve(E::FromBytesUnchecked(bls::Bytes(bytes), /*fLegacy=*/true))) continue;
        } catch (const std::exception&) {
            continue;
        }
        if (const auto wire{FromWire<W>(bytes, /*legacy=*/true)}) return wire;
    }
    return std::nullopt;
}

// Right messages pass, in a batch of one, of eight and of thirty-two, over as many hashes and from three sources, and
// with one hash under several keys.
void RightMessages(const bool legacy)
{
    const SchemeGuard guard{legacy};
    for (const uint32_t count : {1U, 8U, 32U}) {
        std::vector<Item> items;
        for (uint32_t i = 1; i <= count; ++i) items.push_back(Right(i % 3, i, HashOf(100 + i), legacy));
        CheckBatch(ToString(count) + " right messages over as many hashes", items, {}, {}, {}, legacy);
    }
    std::vector<Item> items;
    for (uint32_t i = 1; i <= 8; ++i) items.push_back(Right(i % 3, i, HashOf(1), legacy));
    items.push_back(Right(0, 9, HashOf(2), legacy));
    items.push_back(Right(1, 10, HashOf(3), legacy));
    CheckBatch("right messages, one hash under eight keys", items, {}, {}, {}, legacy);
}

// Errors that make up for each other in a sum, all in the prime-order subgroup.
void ErrorsThatCancelOut(const bool legacy)
{
    const SchemeGuard guard{legacy};
    // X and -X: the signatures of one and of minus one over some hash
    const CBLSSignature x{SecretOne().Sign(HashOf(900), legacy)}, minus_x{SecretMinusOne().Sign(HashOf(900), legacy)};
    {
        const Item right{Right(1, 1, HashOf(10), legacy)};
        BOOST_REQUIRE(Moved(Moved(right, x), minus_x).sig == right.sig);
        BOOST_REQUIRE(Moved(right, x).sig != right.sig);
    }
    const auto pair{[&](const uint32_t source_a, const uint32_t source_b) {
        return std::vector<Item>{Moved(Right(source_a, 1, HashOf(10), legacy), x),
                                 Moved(Right(source_b, 2, HashOf(11), legacy), minus_x)};
    }};

    // The pair: both messages are bad, and the sum without weights takes them, so their source is excused
    CheckBatch("a pair from one source", pair(1, 1), {1, 2}, {1}, {1}, legacy);
    CheckBatch("a pair from two sources", pair(1, 2), {1, 2}, {1, 2}, {1, 2}, legacy);
    {
        std::vector<Item> items{pair(1, 1)};
        items.push_back(Right(1, 3, HashOf(12), legacy));
        items.push_back(Right(2, 4, HashOf(13), legacy));
        items.push_back(Right(2, 5, HashOf(10), legacy));
        CheckBatch("a pair from one source among right messages", items, {1, 2}, {1}, {1}, legacy);
    }

    // A signature that is wrong by itself: its source is not excused
    CheckBatch("a wrong signature from the only source", {Wrong(1, 1, HashOf(10), legacy)}, {1}, {}, {}, legacy);
    CheckBatch("a wrong signature and a right one from two sources",
               {Wrong(1, 1, HashOf(10), legacy), Right(2, 2, HashOf(11), legacy)}, {1}, {}, {}, legacy);
    {
        std::vector<Item> items{pair(1, 1)};
        items.push_back(Wrong(1, 3, HashOf(12), legacy));
        CheckBatch("a pair and a wrong signature from one source", items, {1, 2, 3}, {}, {}, legacy);
    }
    {
        // the sum of the whole batch fails here, and each source has its own: the pair's passes, the other's fails
        std::vector<Item> items{pair(1, 1)};
        items.push_back(Wrong(2, 3, HashOf(12), legacy));
        items.push_back(Right(3, 4, HashOf(13), legacy));
        CheckBatch("a pair from one source, a wrong signature from another", items, {1, 2, 3}, {1}, {1}, legacy);
    }

    // One hash under the keys P and -P, with X and -X as the signatures: neither is P's signature, nor -P's, and both
    // the signatures and the keys add up to nothing, which the sum without weights takes. The secure mode sums one
    // message for a hash at a time, so there the two are verified alone, and their source is not excused.
    {
        const Item right{Right(1, 1, HashOf(20), legacy)};
        const auto minus_key{Decoded<CBLSPublicKey>(Point(right.key, legacy).Negate(), legacy)};
        BOOST_REQUIRE(minus_key.has_value());
        BOOST_REQUIRE(minus_key->IsInSubgroup() && x.IsInSubgroup() && minus_x.IsInSubgroup());
        std::vector<Item> items{Item{1, 1, HashOf(20), x, right.key}, Item{1, 2, HashOf(20), minus_x, *minus_key}};
        CheckBatch("the keys P and -P over one hash with X and -X", items, {1, 2}, {1}, {}, legacy);
        items.push_back(Right(2, 3, HashOf(21), legacy));
        CheckBatch("the keys P and -P over one hash with X and -X, and a right message", items, {1, 2}, {1}, {}, legacy);
    }
}

//! A point of order 13 on the curve of the signatures. The order of that curve is r h, with 13 twice in the cofactor h
//! (13^2 23^2 2713 11953 262069 and a prime): [r h / 13^2] of a point outside the subgroup has an order that divides
//! 13^2, and [13] of it, if that is not nothing, has the order 13.
std::optional<bls::G2Element> PointOfOrder13()
{
    const bls::G2Element none;
    const std::vector<uint8_t> thirteen{13};
    // h / 13^2 (the factor r is TimesOrder's), big-endian, in whole bytes
    const std::vector<uint8_t> rest{ParseHex("08d5fc7522f6c4d5a3c5663541d68b60a5f9bdc250555d81be2a9b0c6483045a5b213dcb710"
                                             "85945e0aef29c5e8629edf4046db800a8373336b3150941cfdd")};
    for (int skip = 0; skip < 20; ++skip) {
        const auto outside{OutsidePoint<bls::G2Element>(skip)};
        if (!outside.has_value()) break;
        bls::G2Element point{Times(TimesOrder(*outside), rest)};
        if (point == none) continue;
        if (!(Times(point, thirteen) == none)) point = Times(point, thirteen);
        if (Times(point, thirteen) == none) return point;
    }
    return std::nullopt;
}

// Elements of the curve outside the prime-order subgroup, which only the legacy scheme reads. The weights say nothing
// about them, so their messages are verified alone.
void OutsideTheSubgroup()
{
    const bool legacy{true};
    const SchemeGuard guard{legacy};

    // T: a point with no part in the subgroup, among the signatures
    const auto outside_sig{OutsidePoint<bls::G2Element>()};
    BOOST_REQUIRE(outside_sig.has_value());
    const bls::G2Element t_sig{TimesOrder(*outside_sig)};
    BOOST_REQUIRE(!(t_sig == bls::G2Element()));
    {
        // two signatures moved by T and by -T: each fails alone, and their sum is that of the right ones
        Item a{Right(1, 1, HashOf(30), legacy)}, b{Right(1, 2, HashOf(31), legacy)};
        const auto plus{Decoded<CBLSSignature>(Point(a.sig, legacy) + t_sig, legacy)};
        const auto minus{Decoded<CBLSSignature>(Point(b.sig, legacy) + t_sig.Negate(), legacy)};
        BOOST_REQUIRE(plus.has_value() && minus.has_value());
        BOOST_REQUIRE(!plus->IsInSubgroup() && !minus->IsInSubgroup());
        CBLSSignature right_sum{a.sig}, moved_sum{*plus};
        right_sum.AggregateInsecure(b.sig);
        moved_sum.AggregateInsecure(*minus);
        BOOST_REQUIRE(moved_sum == right_sum);
        a.sig = *plus;
        b.sig = *minus;
        CheckBatch("signatures moved by T and -T", {a, b}, {1, 2}, {1}, {1}, legacy);
        CheckBatch("signatures moved by T and -T, and a right message", {a, b, Right(2, 3, HashOf(32), legacy)}, {1, 2},
                   {1}, {1}, legacy);
        CheckBatch("a signature moved by T", {a, Right(2, 3, HashOf(32), legacy)}, {1}, {}, {}, legacy);
    }

    // T among the keys: the signature of P is right under the key P+T too, so the message passes, as it does alone
    const auto outside_key{OutsidePoint<bls::G1Element>()};
    BOOST_REQUIRE(outside_key.has_value());
    const bls::G1Element t_key{TimesOrder(*outside_key)};
    BOOST_REQUIRE(!(t_key == bls::G1Element()));
    {
        Item c{Right(1, 1, HashOf(40), legacy)};
        const auto moved_key{Decoded<CBLSPublicKey>(Point(c.key, legacy) + t_key, legacy)};
        BOOST_REQUIRE(moved_key.has_value());
        BOOST_REQUIRE(!moved_key->IsInSubgroup());
        BOOST_REQUIRE(*moved_key != c.key);
        c.key = *moved_key;
        BOOST_REQUIRE(c.sig.VerifyInsecure(c.key, c.hash, legacy));
        CheckBatch("a key moved by T", {c}, {}, {}, {}, legacy);
        CheckBatch("a key moved by T among right messages",
                   {c, Right(1, 2, HashOf(41), legacy), Right(2, 3, HashOf(42), legacy), Right(2, 4, HashOf(40), legacy)}, {},
                   {}, {}, legacy);
    }
}

// A signature moved by a point of order 13: wrong alone. In a weighted sum that part goes whenever the weight takes it
// to nothing, about one weight in 13 (fewer if the library's multiplication, not exact outside the subgroup, moves it
// elsewhere), and the sum would take the wrong signature. Verified alone, as the verifier does with every element
// outside the subgroup, it fails each time: here with new weights, two thousand times.
void SmallOrder()
{
    const bool legacy{true};
    const SchemeGuard guard{legacy};
    const auto t{PointOfOrder13()};
    BOOST_REQUIRE(t.has_value());
    Item a{Right(1, 1, HashOf(60), legacy)};
    const auto moved{Decoded<CBLSSignature>(Point(a.sig, legacy) + *t, legacy)};
    BOOST_REQUIRE(moved.has_value());
    BOOST_REQUIRE(!moved->IsInSubgroup());
    BOOST_REQUIRE(!moved->VerifyInsecure(a.key, a.hash, legacy));
    a.sig = *moved;
    for (int i = 0; i < 2000; ++i) {
        CBLSBatchVerifier<uint32_t, uint32_t> verifier(/*_secureVerification=*/false, /*_perMessageFallback=*/true,
                                                       /*_subBatchSize=*/0, legacy);
        verifier.PushMessage(a.source, a.id, a.hash, a.sig, a.key);
        verifier.Verify();
        BOOST_REQUIRE_MESSAGE(verifier.badMessages.count(a.id) == 1 && verifier.badSources.count(a.source) == 1,
                              "with the weights of round " << i << " the wrong signature passed");
    }
}

// Elements that are not points of the curve, which the legacy scheme reads all the same. Twice the same one adds up to
// nothing, with which the sum without weights takes messages of which none is right alone.
void OffTheCurve()
{
    const bool legacy{true};
    const SchemeGuard guard{legacy};
    const auto off_sig{OffCurve<CBLSSignature, bls::G2Element>()};
    const auto off_key{OffCurve<CBLSPublicKey, bls::G1Element>()};
    BOOST_REQUIRE(off_sig.has_value() && off_key.has_value());
    BOOST_REQUIRE(!off_sig->IsInSubgroup() && !off_key->IsInSubgroup());
    const CBLSSignature x{SecretOne().Sign(HashOf(900), legacy)}, minus_x{SecretMinusOne().Sign(HashOf(900), legacy)};
    const Item right{Right(1, 1, HashOf(50), legacy)};

    // one such element: the message is bad, and its source is not excused
    CheckBatch("a signature off the curve", {Item{1, 1, HashOf(50), *off_sig, right.key}, Right(2, 2, HashOf(51), legacy)},
               {1}, {}, {}, legacy);
    CheckBatch("a key off the curve", {Item{1, 1, HashOf(50), right.sig, *off_key}, Right(2, 2, HashOf(51), legacy)}, {1},
               {}, {}, legacy);

    // the key twice over one hash, with X and -X: the keys add up to nothing, and so do the signatures
    {
        std::vector<Item> items{Item{1, 1, HashOf(50), x, *off_key}, Item{1, 2, HashOf(50), minus_x, *off_key}};
        CheckBatch("a key off the curve twice over one hash, with X and -X", items, {1, 2}, {1}, {}, legacy);
        items.push_back(Right(2, 3, HashOf(51), legacy));
        CheckBatch("a key off the curve twice over one hash, with X and -X, and a right message", items, {1, 2}, {1},
                   {}, legacy);
    }
    // the signature and the key twice, over two hashes: the two signatures add up to nothing
    CheckBatch("a signature and a key off the curve twice, over two hashes",
               {Item{1, 1, HashOf(50), *off_sig, *off_key}, Item{1, 2, HashOf(51), *off_sig, *off_key}}, {1, 2}, {1}, {1},
               legacy);

    // The signature with the key, alone: bad every time. Each run draws its weights anew, and none is to reach these
    // elements: a number times such an element is not what the weights are for.
    for (int i = 0; i < 16; ++i) {
        CheckBatch("a signature and a key off the curve, run " + ToString(i),
                   {Item{1, 1, HashOf(50), *off_sig, *off_key}}, {1}, {}, {}, legacy);
    }
}

// The weights, and the multiplication that puts them on a signature and on its key.
void Weights(const bool legacy)
{
    const SchemeGuard guard{legacy};
    FastRandomContext rng;
    CBLSSecretKey sk;
    sk.MakeNewKey();
    const CBLSPublicKey key{sk.GetPublicKey()};
    const uint256 hash{HashOf(60)};
    const CBLSSignature sig{sk.Sign(hash, legacy)};
    BOOST_REQUIRE(sig.IsInSubgroup() && key.IsInSubgroup());

    std::set<std::vector<uint8_t>> seen;
    bool top_byte_used{false};
    for (int i = 0; i < 64; ++i) {
        const CBLSSecretKey weight{MakeBatchVerificationWeight(rng)};
        BOOST_REQUIRE(weight.IsValid());
        const std::vector<uint8_t> bytes{weight.ToByteVector(false)};
        BOOST_REQUIRE_EQUAL(bytes.size(), 32U);
        // 128 bits, not zero, and not the same twice
        BOOST_CHECK(std::all_of(bytes.begin(), bytes.begin() + 16, [](uint8_t b) { return b == 0; }));
        BOOST_CHECK(std::any_of(bytes.begin() + 16, bytes.end(), [](uint8_t b) { return b != 0; }));
        BOOST_CHECK(seen.insert(bytes).second);
        top_byte_used |= bytes[16] != 0;

        // the weight on both the signature and the key: right together, and neither with the other as it came
        CBLSSignature weighted_sig{sig};
        weighted_sig.MulInsecure(weight);
        CBLSPublicKey weighted_key{key};
        weighted_key.MulInsecure(weight);
        BOOST_CHECK(weighted_sig.IsInSubgroup() && weighted_key.IsInSubgroup());
        BOOST_CHECK(weighted_sig.VerifyInsecure(weighted_key, hash, legacy));
        BOOST_CHECK(!weighted_sig.VerifyInsecure(key, hash, legacy));
        BOOST_CHECK(!sig.VerifyInsecure(weighted_key, hash, legacy));
    }
    BOOST_CHECK(top_byte_used);

    // multiplying is adding up: by one, the element; by two, the element and itself
    CBLSSignature sig_once{sig}, sig_twice{sig}, sig_sum{sig};
    sig_once.MulInsecure(SecretOne());
    sig_twice.MulInsecure(SecretTwo());
    sig_sum.AggregateInsecure(sig);
    BOOST_CHECK(sig_once == sig);
    BOOST_CHECK(sig_twice == sig_sum);
    BOOST_CHECK(sig_twice != sig);
    CBLSPublicKey key_once{key}, key_twice{key}, key_sum{key};
    key_once.MulInsecure(SecretOne());
    const uint256 hash_before{key_twice.GetHash()};
    key_twice.MulInsecure(SecretTwo());
    key_sum.AggregateInsecure(key);
    BOOST_CHECK(key_once == key);
    BOOST_CHECK(key_twice == key_sum);
    BOOST_CHECK(key_twice != key);
    // the hash kept with the element follows it
    BOOST_CHECK(key_twice.GetHash() != hash_before);
    BOOST_CHECK(key_twice.GetHash() == key_sum.GetHash());
}

// A source the caller marked bad is not excused, whatever the batch says of its messages.
void MarkedSources(const bool legacy)
{
    const SchemeGuard guard{legacy};
    const CBLSSignature x{SecretOne().Sign(HashOf(900), legacy)}, minus_x{SecretMinusOne().Sign(HashOf(900), legacy)};
    const std::vector<Item> pair{Moved(Right(1, 1, HashOf(70), legacy), x), Moved(Right(1, 2, HashOf(71), legacy), minus_x)};

    CheckBatch("a pair, its source not marked", pair, {1, 2}, {1}, {1}, legacy);
    CheckBatch("a pair, its source marked before", pair, {1, 2}, {}, {}, legacy, 0, {1}, {});
    CheckBatch("a pair, its source marked after", pair, {1, 2}, {}, {}, legacy, 0, {}, {1});
    CheckBatch("a pair, another source marked", pair, {1, 2}, {1}, {1}, legacy, 0, {2}, {});
    CheckBatch("right messages, their source marked", {Right(1, 1, HashOf(70), legacy), Right(1, 2, HashOf(71), legacy)},
               {}, {}, {}, legacy, 0, {1}, {});
}

// Sub-batches of eight, as the InstantSend locks go: each is judged on its own, by the sum without weights too.
void SubBatches(const bool legacy)
{
    const SchemeGuard guard{legacy};
    const CBLSSignature x{SecretOne().Sign(HashOf(900), legacy)}, minus_x{SecretMinusOne().Sign(HashOf(900), legacy)};
    // `count` messages of one source in the order of their numbers, right but for the pair in the two places named
    // (none in place zero) and a signature wrong by itself in the place `wrong`
    const auto batch{[&](const uint32_t count, const uint32_t plus, const uint32_t minus, const uint32_t wrong) {
        std::vector<Item> items;
        for (uint32_t i = 1; i <= count; ++i) {
            Item item{i == wrong ? Wrong(1, i, HashOf(200 + i), legacy) : Right(1, i, HashOf(200 + i), legacy)};
            if (i == plus) item = Moved(item, x);
            if (i == minus) item = Moved(item, minus_x);
            items.push_back(item);
        }
        return items;
    }};

    // both of the pair in the first eight: the sum of that sub-batch takes them
    CheckBatch("the pair in one sub-batch", batch(9, 7, 8, 0), {7, 8}, {1}, {1}, legacy, 8);
    // the eighth and the ninth message: each sub-batch has one of them, wrong by itself there
    CheckBatch("the pair across two sub-batches", batch(9, 8, 9, 0), {8, 9}, {}, {}, legacy, 8);
    // excused by the first sub-batch, bad by the sum of the second
    CheckBatch("the pair in one sub-batch, a wrong signature in the next", batch(9, 7, 8, 9), {7, 8, 9}, {}, {}, legacy, 8);
    // bad by the sum of the first sub-batch: the pair in the second does not excuse the source
    CheckBatch("a wrong signature in one sub-batch, the pair in the next", batch(10, 9, 10, 3), {3, 9, 10}, {}, {}, legacy, 8);
    {
        // another source's wrong signature in the second sub-batch does not touch the first one's judgement
        std::vector<Item> items{batch(8, 7, 8, 0)};
        items.push_back(Wrong(2, 9, HashOf(209), legacy));
        CheckBatch("the pair in one sub-batch, another source's wrong signature in the next", items, {7, 8, 9}, {1}, {1},
                   legacy, 8);
    }
}

// The verifier verifies with the scheme its caller names, whatever the global switch says by then.
void SchemeGiven(const bool legacy)
{
    const SchemeGuard guard{legacy};
    const CBLSSignature x{SecretOne().Sign(HashOf(900), legacy)}, minus_x{SecretMinusOne().Sign(HashOf(900), legacy)};
    const std::vector<Item> items{Right(1, 1, HashOf(80), legacy), Right(2, 2, HashOf(81), legacy),
                                  Right(2, 3, HashOf(80), legacy), Moved(Right(3, 4, HashOf(82), legacy), x),
                                  Moved(Right(3, 5, HashOf(83), legacy), minus_x), Wrong(4, 6, HashOf(84), legacy)};
    bls::bls_legacy_scheme.store(!legacy);
    CheckBatch("the global switch set to the other scheme", items, {4, 5, 6}, {3}, {3}, legacy);
}

// The batch of DKG messages (llmq/dkgsessionhandler.cpp): an item's source is its sender, and its key the operator key
// of the member that signed it. A batch is checked against each message verified alone, and against the judgement of
// the batch before the weights, which is what a node without them makes.

//! The senders that the batch of DKG messages punished before the weights: it summed the signatures and keys as they
//! came; if that failed, the only sender, or else the senders of the messages that fail alone; with a hash twice, the
//! senders of the messages that fail alone
std::set<uint32_t> DKGBeforeTheWeights(const std::vector<Item>& items, const bool legacy)
{
    std::set<uint32_t> bad;
    if (items.empty()) return bad;
    std::set<uint256> hashes;
    bool alone{false};
    for (const Item& item : items) alone |= !hashes.insert(item.hash).second;
    if (!alone) {
        CBLSSignature sum{items.front().sig};
        std::vector<CBLSPublicKey> keys;
        std::vector<uint256> sum_hashes;
        for (size_t i = 0; i < items.size(); ++i) {
            if (i != 0) sum.AggregateInsecure(items[i].sig);
            keys.push_back(items[i].key);
            sum_hashes.push_back(items[i].hash);
        }
        if (sum.VerifyInsecureAggregated(keys, sum_hashes, legacy)) return bad;
        if (std::all_of(items.begin(), items.end(), [&](const Item& item) { return item.source == items.front().source; })) {
            return {items.front().source};
        }
    }
    for (const Item& item : items) {
        if (!item.sig.VerifyInsecure(item.key, item.hash, legacy)) bad.insert(item.source);
    }
    return bad;
}

//! Judges the items as a batch of DKG messages, twice (each time with new weights), and checks the senders it names
//! bad, whose messages are dropped, and those of them it punishes. The sender of a message that fails alone is to be
//! named bad (checked here), and a sender is punished exactly when it is bad and the batch before the weights punished
//! it too.
void CheckDKG(const std::string& what, const std::vector<Item>& items, const std::set<uint32_t>& bad,
              const std::set<uint32_t>& punished, const bool legacy)
{
    std::vector<llmq::DKGMessageSig> sigs;
    for (const Item& item : items) {
        sigs.push_back(llmq::DKGMessageSig{NodeId{item.source}, item.hash, item.sig, item.key});
        if (!item.sig.VerifyInsecure(item.key, item.hash, legacy)) {
            BOOST_REQUIRE_MESSAGE(bad.count(item.source) == 1, what << ": a message fails alone, and its sender is not named");
        }
    }
    const std::set<uint32_t> before{DKGBeforeTheWeights(items, legacy)};
    const std::string label{what + (legacy ? " (legacy)" : " (basic)")};
    for (int run = 0; run < 2; ++run) {
        const llmq::DKGMessageSigVerdict verdict{llmq::VerifyDKGMessageSigs(sigs, legacy)};
        const std::set<uint32_t> got_bad(verdict.bad.begin(), verdict.bad.end());
        const std::set<uint32_t> got_punished(verdict.punished.begin(), verdict.punished.end());
        BOOST_CHECK_MESSAGE(got_bad == bad, label << ": bad senders");
        BOOST_CHECK_MESSAGE(got_punished == punished, label << ": punished senders");
        std::set<uint32_t> bad_and_before;
        std::set_intersection(got_bad.begin(), got_bad.end(), before.begin(), before.end(),
                              std::inserter(bad_and_before, bad_and_before.end()));
        BOOST_CHECK_MESSAGE(got_punished == bad_and_before,
                            label << ": a sender is punished exactly when it is bad and was punished before the weights");
    }
}

// Right messages pass. Errors that cancel out in a sum, all in the prime-order subgroup, are dropped, and their senders
// punished only where the batch before the weights punished them. With a hash twice, each message alone.
void DKGMessages(const bool legacy)
{
    const SchemeGuard guard{legacy};
    const CBLSSignature x{SecretOne().Sign(HashOf(900), legacy)}, minus_x{SecretMinusOne().Sign(HashOf(900), legacy)};
    const auto pair{[&](const uint32_t sender_a, const uint32_t sender_b) {
        return std::vector<Item>{Moved(Right(sender_a, 1, HashOf(10), legacy), x),
                                 Moved(Right(sender_b, 2, HashOf(11), legacy), minus_x)};
    }};

    CheckDKG("no message", {}, {}, {}, legacy);
    for (const uint32_t count : {1U, 8U}) {
        std::vector<Item> items;
        for (uint32_t i = 1; i <= count; ++i) items.push_back(Right(i % 3, i, HashOf(100 + i), legacy));
        CheckDKG(ToString(count) + " right messages", items, {}, {}, legacy);
    }

    // The pair: both messages are dropped, and the sum before the weights takes them, so nobody is punished
    CheckDKG("a pair from two senders", pair(1, 2), {1, 2}, {}, legacy);
    CheckDKG("a pair from one sender", pair(1, 1), {1}, {}, legacy);
    {
        std::vector<Item> items{pair(1, 2)};
        items.push_back(Right(3, 3, HashOf(12), legacy));
        items.push_back(Right(3, 4, HashOf(13), legacy));
        CheckDKG("a pair from two senders among right messages", items, {1, 2}, {}, legacy);
    }

    // A signature wrong by itself: its sender is punished
    CheckDKG("a wrong signature from the only sender", {Wrong(1, 1, HashOf(10), legacy)}, {1}, {1}, legacy);
    CheckDKG("a wrong signature and a right one from two senders",
             {Wrong(1, 1, HashOf(10), legacy), Right(2, 2, HashOf(11), legacy)}, {1}, {1}, legacy);
    {
        // the sum fails, and the batch before the weights then verified each message alone: the pair's too
        std::vector<Item> items{pair(1, 1)};
        items.push_back(Wrong(2, 3, HashOf(12), legacy));
        items.push_back(Right(3, 4, HashOf(13), legacy));
        CheckDKG("a pair from one sender, a wrong signature from another", items, {1, 2}, {1, 2}, legacy);
    }

    // A hash twice: each message alone, as before the weights
    const Item right{Right(1, 1, HashOf(20), legacy)};
    CheckDKG("two right messages over one hash", {right, Right(2, 2, HashOf(20), legacy)}, {}, {}, legacy);
    CheckDKG("two right messages over one hash from one sender", {right, Right(1, 2, HashOf(20), legacy)}, {}, {}, legacy);
    CheckDKG("a right and a wrong message over one hash", {right, Wrong(2, 2, HashOf(20), legacy)}, {2}, {2}, legacy);
    // the keys P and -P with X and -X: the keys add up to nothing, and so do the signatures
    const auto minus_key{Decoded<CBLSPublicKey>(Point(right.key, legacy).Negate(), legacy)};
    BOOST_REQUIRE(minus_key.has_value());
    CheckDKG("the keys P and -P over one hash with X and -X",
             {Item{1, 1, HashOf(20), x, right.key}, Item{1, 2, HashOf(20), minus_x, *minus_key}}, {1}, {1}, legacy);
}

// Elements outside the prime-order subgroup and off the curve, which only the legacy scheme reads. The operator key is
// the one its owner registered, so it can be any of them; the weights say nothing about such elements, so their
// messages are verified alone.
void DKGOutsideTheSubgroup()
{
    const bool legacy{true};
    const SchemeGuard guard{legacy};

    // T among the keys: the signature of P is right under the key P+T too, so the message passes, as it does alone
    const auto outside_key{OutsidePoint<bls::G1Element>()};
    BOOST_REQUIRE(outside_key.has_value());
    const bls::G1Element t_key{TimesOrder(*outside_key)};
    BOOST_REQUIRE(!(t_key == bls::G1Element()));
    Item moved{Right(1, 1, HashOf(40), legacy)};
    const auto moved_key{Decoded<CBLSPublicKey>(Point(moved.key, legacy) + t_key, legacy)};
    BOOST_REQUIRE(moved_key.has_value());
    BOOST_REQUIRE(!moved_key->IsInSubgroup());
    moved.key = *moved_key;
    BOOST_REQUIRE(moved.sig.VerifyInsecure(moved.key, moved.hash, legacy));
    CheckDKG("a key moved by T", {moved}, {}, {}, legacy);
    CheckDKG("a key moved by T among right messages",
             {moved, Right(1, 2, HashOf(41), legacy), Right(2, 3, HashOf(42), legacy)}, {}, {}, legacy);

    // T among the signatures: two signatures moved by T and by -T fail alone, and add up to the sum of the right ones
    const auto outside_sig{OutsidePoint<bls::G2Element>()};
    BOOST_REQUIRE(outside_sig.has_value());
    const bls::G2Element t_sig{TimesOrder(*outside_sig)};
    BOOST_REQUIRE(!(t_sig == bls::G2Element()));
    {
        Item a{Right(1, 1, HashOf(30), legacy)}, b{Right(2, 2, HashOf(31), legacy)};
        const auto plus{Decoded<CBLSSignature>(Point(a.sig, legacy) + t_sig, legacy)};
        const auto minus{Decoded<CBLSSignature>(Point(b.sig, legacy) + t_sig.Negate(), legacy)};
        BOOST_REQUIRE(plus.has_value() && minus.has_value());
        BOOST_REQUIRE(!plus->IsInSubgroup() && !minus->IsInSubgroup());
        a.sig = *plus;
        b.sig = *minus;
        CheckDKG("signatures moved by T and -T from two senders, and a right message",
                 {a, b, Right(3, 3, HashOf(32), legacy)}, {1, 2}, {}, legacy);
    }

    // A signature moved by a point of order 13: a weight takes that part to nothing about one time in 13. Verified
    // alone, the message fails each time: here with new weights, two hundred times.
    const auto t13{PointOfOrder13()};
    BOOST_REQUIRE(t13.has_value());
    Item order13{Right(1, 1, HashOf(60), legacy)};
    const auto moved13{Decoded<CBLSSignature>(Point(order13.sig, legacy) + *t13, legacy)};
    BOOST_REQUIRE(moved13.has_value());
    BOOST_REQUIRE(!moved13->IsInSubgroup());
    BOOST_REQUIRE(!moved13->VerifyInsecure(order13.key, order13.hash, legacy));
    order13.sig = *moved13;
    const std::vector<llmq::DKGMessageSig> lone{llmq::DKGMessageSig{NodeId{1}, order13.hash, order13.sig, order13.key}};
    for (int i = 0; i < 200; ++i) {
        BOOST_REQUIRE_MESSAGE(llmq::VerifyDKGMessageSigs(lone, legacy).bad.count(1) == 1,
                              "DKG batch: with the weights of round " << i << " the wrong signature passed");
    }

    // Off the curve: the signature and the key twice, over two hashes, add up to nothing in the sum before the weights
    const auto off_sig{OffCurve<CBLSSignature, bls::G2Element>()};
    const auto off_key{OffCurve<CBLSPublicKey, bls::G1Element>()};
    BOOST_REQUIRE(off_sig.has_value() && off_key.has_value());
    BOOST_REQUIRE(!off_sig->IsInSubgroup() && !off_key->IsInSubgroup());
    CheckDKG("a signature and a key off the curve twice, over two hashes",
             {Item{1, 1, HashOf(50), *off_sig, *off_key}, Item{1, 2, HashOf(51), *off_sig, *off_key}}, {1}, {}, legacy);
    CheckDKG("a signature and a key off the curve from two senders, over two hashes",
             {Item{1, 1, HashOf(50), *off_sig, *off_key}, Item{2, 2, HashOf(51), *off_sig, *off_key}}, {1, 2}, {}, legacy);
    CheckDKG("a signature off the curve, and a right message",
             {Item{1, 1, HashOf(50), *off_sig, Right(1, 1, HashOf(50), legacy).key}, Right(2, 2, HashOf(51), legacy)}, {1},
             {1}, legacy);
}

// The worker's signature queue verifies each signature alone: a pair whose errors cancel out in a sum fails, in a
// batch of eight with right signatures. The first signature holds the worker until the eight are queued, so that
// they go as one batch.
void SignatureQueue(const bool legacy)
{
    const SchemeGuard guard{legacy};
    const CBLSSignature x{SecretOne().Sign(HashOf(900), legacy)}, minus_x{SecretMinusOne().Sign(HashOf(900), legacy)};
    std::vector<Item> items{Moved(Right(1, 1, HashOf(10), legacy), x), Moved(Right(1, 2, HashOf(11), legacy), minus_x)};
    for (uint32_t i = 3; i <= 8; ++i) items.push_back(Right(1, i, HashOf(10 + i), legacy));

    CBLSWorker worker;
    worker.Start();
    std::promise<void> release;
    const std::shared_future<void> released{release.get_future()};
    const Item first{Right(1, 0, HashOf(9), legacy)};
    auto first_result{worker.AsyncVerifySig(first.sig, first.key, first.hash, [released] {
        released.wait_for(std::chrono::seconds{60});
        return false;
    })};
    std::vector<std::future<bool>> results;
    for (const Item& item : items) results.push_back(worker.AsyncVerifySig(item.sig, item.key, item.hash));
    release.set_value();

    BOOST_CHECK(first_result.get());
    for (size_t i = 0; i < items.size(); ++i) {
        const bool expected{items[i].id > 2};
        BOOST_CHECK_MESSAGE(results[i].get() == expected, "signature queue: message " << items[i].id << " expected "
                                                                                     << expected << (legacy ? " (legacy)" : " (basic)"));
    }
    worker.Stop();
}

} // namespace weighted_batch

void FuncThresholdSignature(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    [[maybe_unused]] const uint256 hash = GetRandHash();

    constexpr size_t m_size = 20;
    constexpr size_t m_threshold = 15;

    std::vector<CBLSSecretKey> v_threshold_sks;
    std::vector<CBLSPublicKey> v_threshold_pks;
    for ([[maybe_unused]] const auto i : irange::range(m_threshold)) {
        CBLSSecretKey sk;
        sk.MakeNewKey();
        v_threshold_sks.push_back(sk);
        v_threshold_pks.emplace_back(sk.GetPublicKey());
    }

    CBLSSecretKey thr_sk = v_threshold_sks[0];
    CBLSPublicKey thr_pk = v_threshold_pks[0];
    CBLSSignature thr_sig = thr_sk.Sign(hash, legacy_scheme);

    std::vector<CBLSId> v_size_ids;
    std::vector<CBLSSecretKey> v_size_sk_shares;
    std::vector<CBLSPublicKey> v_size_pk_shares;
    for ([[maybe_unused]] const auto m_shares : irange::range(m_size)) {
        v_size_ids.emplace_back(GetRandHash());
        CBLSSecretKey sk;
        BOOST_CHECK(sk.SecretKeyShare(v_threshold_sks, v_size_ids[m_shares]));
        v_size_sk_shares.push_back(sk);
        CBLSPublicKey pk;
        BOOST_CHECK(pk.PublicKeyShare(v_threshold_pks, v_size_ids[m_shares]));
        v_size_pk_shares.push_back(pk);

        std::vector<CBLSSignature> v_share_sigs;
        std::vector<CBLSId> v_share_ids;
        for ([[maybe_unused]] const auto j : irange::range(m_shares)) {
            v_share_sigs.emplace_back(v_size_sk_shares[j].Sign(hash, legacy_scheme));
            BOOST_CHECK(v_share_sigs.back().VerifyInsecure(v_size_pk_shares[j], hash));
            v_share_ids.push_back(v_size_ids[j]);
        }

        CBLSSignature rec_share_sig;
        BOOST_CHECK_EQUAL(rec_share_sig.Recover(v_share_sigs, v_share_ids), m_shares >= 2);
        BOOST_CHECK_EQUAL(rec_share_sig.IsValid(), m_shares >= 2);
        BOOST_CHECK_EQUAL(rec_share_sig == thr_sig, m_shares >= m_threshold);
        BOOST_CHECK_EQUAL(rec_share_sig.VerifyInsecure(thr_pk, hash), m_shares >= m_threshold);
    }
}

BOOST_AUTO_TEST_CASE(bls_sethexstr_tests)
{
    FuncSetHexStr(true);
    FuncSetHexStr(false);
}

BOOST_AUTO_TEST_CASE(bls_serialize_tests)
{
    FuncSerialize(true);
    FuncSerialize(false);
}

BOOST_AUTO_TEST_CASE(bls_sig_tests)
{
    FuncSign(true);
    FuncSign(false);
}

BOOST_AUTO_TEST_CASE(bls_key_agg_tests)
{
    FuncKeyAgg(true);
    FuncKeyAgg(false);
}

BOOST_AUTO_TEST_CASE(bls_key_agg_vec_tests)
{
    FuncKeyAggVec(true);
    FuncKeyAggVec(false);
}

BOOST_AUTO_TEST_CASE(bls_sig_agg_sub_tests)
{
    FuncSigAggSub(true);
    FuncSigAggSub(false);
}

BOOST_AUTO_TEST_CASE(bls_sig_agg_secure_tests)
{
    FuncSigAggSecure(true);
    FuncSigAggSecure(false);
}

BOOST_AUTO_TEST_CASE(bls_dh_exchange_tests)
{
    FuncDHExchange(true);
    FuncDHExchange(false);
}

BOOST_AUTO_TEST_CASE(batch_verifier_tests)
{
    FuncBatchVerifier(true);
    FuncBatchVerifier(false);
}

BOOST_AUTO_TEST_CASE(weighted_batch_takes_right_messages)
{
    weighted_batch::RightMessages(true);
    weighted_batch::RightMessages(false);
}

BOOST_AUTO_TEST_CASE(weighted_batch_finds_errors_that_cancel_out)
{
    weighted_batch::ErrorsThatCancelOut(true);
    weighted_batch::ErrorsThatCancelOut(false);
}

BOOST_AUTO_TEST_CASE(weighted_batch_verifies_elements_outside_the_subgroup_alone)
{
    weighted_batch::OutsideTheSubgroup();
}

BOOST_AUTO_TEST_CASE(weighted_batch_never_takes_a_signature_moved_by_a_point_of_small_order)
{
    weighted_batch::SmallOrder();
}

BOOST_AUTO_TEST_CASE(weighted_batch_verifies_elements_off_the_curve_alone)
{
    weighted_batch::OffTheCurve();
}

BOOST_AUTO_TEST_CASE(batch_verification_weights)
{
    weighted_batch::Weights(true);
    weighted_batch::Weights(false);
}

BOOST_AUTO_TEST_CASE(weighted_batch_does_not_excuse_a_marked_source)
{
    weighted_batch::MarkedSources(true);
    weighted_batch::MarkedSources(false);
}

BOOST_AUTO_TEST_CASE(weighted_batch_excuses_within_a_sub_batch)
{
    weighted_batch::SubBatches(true);
    weighted_batch::SubBatches(false);
}

BOOST_AUTO_TEST_CASE(weighted_batch_verifies_with_the_scheme_given)
{
    weighted_batch::SchemeGiven(true);
    weighted_batch::SchemeGiven(false);
}

BOOST_AUTO_TEST_CASE(dkg_message_batch_drops_and_punishes)
{
    weighted_batch::DKGMessages(true);
    weighted_batch::DKGMessages(false);
}

BOOST_AUTO_TEST_CASE(dkg_message_batch_verifies_elements_outside_the_subgroup_alone)
{
    weighted_batch::DKGOutsideTheSubgroup();
}

BOOST_AUTO_TEST_CASE(bls_worker_verifies_queued_signatures_alone)
{
    weighted_batch::SignatureQueue(true);
    weighted_batch::SignatureQueue(false);
}

BOOST_AUTO_TEST_CASE(bls_threshold_signature_tests)
{
    FuncThresholdSignature(true);
    FuncThresholdSignature(false);
}

// Regression for the guard our #67 brought in (dash#7486): an empty
// verification-vector set schedules no work at all, so before the guard nothing
// ever invoked doneCallback and .get() threw std::future_error(broken_promise).
// In production that throw escapes VerifyPendingContributions on the DKG
// phase-handler thread, which only catches AbortPhaseException, and
// std::terminate aborts defcond.
// Contract: return an empty result vector, in parallel and not.
void FuncVerifyContributionSharesEmptyVvecs(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSWorker worker;
    worker.Start();

    const CBLSId id{uint256::ONE};
    BOOST_REQUIRE(id.IsValid());

    std::vector<BLSVerificationVectorPtr> vvecs; // empty
    std::vector<CBLSSecretKey> skShares;         // empty

    // Must return gracefully (empty result) instead of destroying the promise.
    const auto result = worker.VerifyContributionShares(id, vvecs, skShares);
    BOOST_CHECK(result.empty());

    const auto result_serial = worker.VerifyContributionShares(id, vvecs, skShares,
                                                               /*parallel=*/false);
    BOOST_CHECK(result_serial.empty());

    worker.Stop();
}

BOOST_AUTO_TEST_CASE(bls_verify_contribution_shares_empty_vvecs_tests)
{
    FuncVerifyContributionSharesEmptyVvecs(true);
    FuncVerifyContributionSharesEmptyVvecs(false);
}

// Positive control for the empty-input guard: it must not change which
// contributions are accepted. Accepting an invalid share would corrupt the
// recovered quorum key; rejecting an honest one would stall DKG. This property
// was previously only covered by src/bench/bls_dkg.cpp, which does not run under
// `make check`.
//
// Corrupting a share must blame exactly the corrupted index - an invalid share
// must never be masked by the valid shares verified with it. Two dealers' shares
// swapped must both be blamed, though the two still add up to the sum of the
// right ones: each contribution is verified on its own.
void FuncVerifyContributionSharesHonest(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    constexpr size_t QUORUM_SIZE{10};
    constexpr int THRESHOLD{6};

    CBLSWorker worker;
    worker.Start();

    std::vector<CBLSId> ids;
    ids.reserve(QUORUM_SIZE);
    for (const size_t i : irange::range(QUORUM_SIZE)) {
        uint256 id;
        WriteLE64(id.begin(), i + 1);
        ids.emplace_back(id);
    }

    // Every member runs GenerateContributions and broadcasts its vvec; member i's
    // share for us (member 0) is skShares[i][0].
    std::vector<BLSVerificationVectorPtr> vvecs;
    std::vector<CBLSSecretKey> skContributions;
    vvecs.reserve(QUORUM_SIZE);
    skContributions.reserve(QUORUM_SIZE);
    for ([[maybe_unused]] const size_t i : irange::range(QUORUM_SIZE)) {
        BLSVerificationVectorPtr vvec;
        std::vector<CBLSSecretKey> skShares;
        BOOST_REQUIRE(worker.GenerateContributions(THRESHOLD, ids, vvec, skShares));
        BOOST_REQUIRE(vvec != nullptr);
        BOOST_REQUIRE_EQUAL(vvec->size(), size_t(THRESHOLD));
        BOOST_REQUIRE_EQUAL(skShares.size(), QUORUM_SIZE);
        vvecs.emplace_back(std::move(vvec));
        skContributions.emplace_back(skShares[0]); // the share addressed to ids[0]
    }

    const CBLSId& myId = ids[0];

    // 1. All-honest input must be accepted in full, in parallel and not.
    for (const bool parallel : {true, false}) {
        const auto result = worker.VerifyContributionShares(myId, vvecs, skContributions, parallel);
        BOOST_REQUIRE_EQUAL(result.size(), QUORUM_SIZE);
        for (const size_t i : irange::range(QUORUM_SIZE)) {
            BOOST_CHECK_MESSAGE(result[i], "honest contribution " << i << " rejected (parallel="
                                                                  << parallel << ")");
        }
    }

    // 2. Corrupt one share and expect exactly that index to be blamed, nobody else.
    constexpr size_t BAD_IDX{3};
    auto corrupted = skContributions;
    corrupted[BAD_IDX].MakeNewKey(); // valid key, wrong value -> pk mismatch

    for (const bool parallel : {true, false}) {
        const auto result = worker.VerifyContributionShares(myId, vvecs, corrupted, parallel);
        BOOST_REQUIRE_EQUAL(result.size(), QUORUM_SIZE);
        for (const size_t i : irange::range(QUORUM_SIZE)) {
            const bool expected{i != BAD_IDX};
            BOOST_CHECK_MESSAGE(result[i] == expected,
                                "index " << i << " expected " << expected << " got " << result[i]
                                         << " (parallel=" << parallel << ")");
        }
    }

    // 3. Swap the shares of two dealers: both are blamed, nobody else. Their sum
    //    is the sum of the right ones, and so is that of the two verification
    //    vectors: a sum of the contributions would take them.
    auto swapped = skContributions;
    std::swap(swapped[1], swapped[2]);
    BOOST_REQUIRE(swapped[1] != skContributions[1] && swapped[2] != skContributions[2]);

    for (const bool parallel : {true, false}) {
        const auto result = worker.VerifyContributionShares(myId, vvecs, swapped, parallel);
        BOOST_REQUIRE_EQUAL(result.size(), QUORUM_SIZE);
        for (const size_t i : irange::range(QUORUM_SIZE)) {
            const bool expected{i != 1 && i != 2};
            BOOST_CHECK_MESSAGE(result[i] == expected,
                                "swapped shares: index " << i << " expected " << expected << " got " << result[i]
                                                         << " (parallel=" << parallel << ")");
        }
    }

    worker.Stop();
}

BOOST_AUTO_TEST_CASE(bls_verify_contribution_shares_honest_tests)
{
    FuncVerifyContributionSharesHonest(true);
    FuncVerifyContributionSharesHonest(false);
}

// An invalid operand (such as a DKG contribution share that decrypts to all zero
// bytes) must make the worker's aggregate invalid instead of reaching the
// validity assert of AggregateInsecure(), in one batch and across several, and a
// contribution share that is not a valid key must be blamed alone.
void FuncAggregateInvalidOperand(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSWorker worker;
    worker.Start();

    const uint256 hash = GetRandHash();
    for (const size_t count : {size_t{2}, size_t{40}}) { // one batch of 16, and three
        for (const size_t bad : {size_t{0}, count - 1}) {
            std::vector<CBLSSecretKey> sks(count);
            std::vector<CBLSPublicKey> pks(count);
            std::vector<CBLSSignature> sigs(count);
            for (const size_t i : irange::range(count)) {
                sks[i].MakeNewKey();
                pks[i] = sks[i].GetPublicKey();
                sigs[i] = sks[i].Sign(hash, legacy_scheme);
            }
            for (const bool parallel : {false, true}) {
                BOOST_CHECK(worker.AggregateSecretKeys(sks, parallel).IsValid());
            }
            sks[bad] = CBLSSecretKey{};
            pks[bad] = CBLSPublicKey{};
            sigs[bad] = CBLSSignature{};
            for (const bool parallel : {false, true}) {
                BOOST_CHECK_MESSAGE(!worker.AggregateSecretKeys(sks, parallel).IsValid(),
                                    "secret keys, count " << count << " bad " << bad << " parallel " << parallel);
                BOOST_CHECK_MESSAGE(!worker.AsyncAggregatePublicKeys(pks, parallel).get().IsValid(),
                                    "public keys, count " << count << " bad " << bad << " parallel " << parallel);
                BOOST_CHECK_MESSAGE(!worker.AsyncAggregateSigs(sigs, parallel).get().IsValid(),
                                    "signatures, count " << count << " bad " << bad << " parallel " << parallel);
            }
        }
    }

    constexpr size_t QUORUM_SIZE{10};
    constexpr int THRESHOLD{6};
    std::vector<CBLSId> ids;
    ids.reserve(QUORUM_SIZE);
    for (const size_t i : irange::range(QUORUM_SIZE)) {
        uint256 id;
        WriteLE64(id.begin(), i + 1);
        ids.emplace_back(id);
    }
    std::vector<BLSVerificationVectorPtr> vvecs;
    std::vector<CBLSSecretKey> skContributions;
    for ([[maybe_unused]] const size_t i : irange::range(QUORUM_SIZE)) {
        BLSVerificationVectorPtr vvec;
        std::vector<CBLSSecretKey> skShares;
        BOOST_REQUIRE(worker.GenerateContributions(THRESHOLD, ids, vvec, skShares));
        vvecs.emplace_back(std::move(vvec));
        skContributions.emplace_back(skShares[0]);
    }
    // the invalid share first and further on
    for (const size_t bad_idx : {size_t{0}, size_t{3}}) {
        std::vector<CBLSSecretKey> shares{skContributions};
        shares[bad_idx] = CBLSSecretKey{};
        for (const bool parallel : {true, false}) {
            const auto result = worker.VerifyContributionShares(ids[0], vvecs, shares, parallel);
            BOOST_REQUIRE_EQUAL(result.size(), QUORUM_SIZE);
            for (const size_t i : irange::range(QUORUM_SIZE)) {
                BOOST_CHECK_MESSAGE(result[i] == (i != bad_idx), "index " << i << " got " << (result[i] ? "true" : "false")
                                                                           << " (bad " << bad_idx
                                                                           << (parallel ? ", parallel)" : ", not parallel)"));
            }
        }
    }

    worker.Stop();
}

BOOST_AUTO_TEST_CASE(bls_aggregate_invalid_operand_tests)
{
    FuncAggregateInvalidOperand(true);
    FuncAggregateInvalidOperand(false);
}

// Ten dealers' contributions to one receiver (ids[0]): their vvecs and the shares they deal it.
struct DealtContributions {
    static constexpr size_t QUORUM_SIZE{10};
    static constexpr int THRESHOLD{6};
    std::vector<CBLSId> ids;
    std::vector<BLSVerificationVectorPtr> vvecs;
    std::vector<CBLSSecretKey> shares;

    explicit DealtContributions(CBLSWorker& worker)
    {
        for (const size_t i : irange::range(QUORUM_SIZE)) {
            uint256 id;
            WriteLE64(id.begin(), i + 1);
            ids.emplace_back(id);
        }
        for ([[maybe_unused]] const size_t i : irange::range(QUORUM_SIZE)) {
            BLSVerificationVectorPtr vvec;
            std::vector<CBLSSecretKey> skShares;
            BOOST_REQUIRE(worker.GenerateContributions(THRESHOLD, ids, vvec, skShares));
            vvecs.emplace_back(std::move(vvec));
            shares.emplace_back(skShares[0]);
        }
    }
};

// Checks that exactly the contributions in `bad` fail, in parallel and not
static void CheckContributionVerdicts(CBLSWorker& worker, const CBLSId& id, const std::vector<BLSVerificationVectorPtr>& vvecs,
                                      const std::vector<CBLSSecretKey>& shares, const std::set<size_t>& bad, const std::string& what)
{
    std::vector<BLSVerificationVectorPtr> v{vvecs};
    std::vector<CBLSSecretKey> s{shares};
    for (const bool parallel : {true, false}) {
        const auto result = worker.VerifyContributionShares(id, v, s, parallel);
        BOOST_REQUIRE_EQUAL(result.size(), vvecs.size());
        for (const size_t i : irange::range(vvecs.size())) {
            const bool expected{bad.count(i) == 0};
            BOOST_CHECK_MESSAGE(result[i] == expected, what << ": index " << i << " expected " << (expected ? "true" : "false")
                                                            << " got " << (result[i] ? "true" : "false")
                                                            << " (parallel=" << parallel << ")");
        }
    }
}

// A contribution is judged by its own verification vector. A coefficient point that one
// dealer copies from another dealer's vvec failed the receiver's whole batch before, so
// the receiver complained about every dealer; it must fail only the dealer that copied it
// (whose share no longer fits its own vvec). A whole contribution copied from another
// dealer verifies on both; the quorum vvec cannot be built from both, which fails that
// DKG without any complaint.
void FuncVerifyContributionSharesCopiedCoefficient(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSWorker worker;
    worker.Start();
    const DealtContributions dealt{worker};
    const CBLSId& myId = dealt.ids[0];

    CheckContributionVerdicts(worker, myId, dealt.vvecs, dealt.shares, {}, "honest");

    // the leading coefficient into the first vvec, and a middle one into a later vvec
    for (const auto& [to, from, coefficient] : std::vector<std::tuple<size_t, size_t, size_t>>{{0, 1, 0}, {7, 2, 3}}) {
        std::vector<BLSVerificationVectorPtr> vvecs{dealt.vvecs};
        vvecs[to] = std::make_shared<std::vector<CBLSPublicKey>>(*dealt.vvecs[to]);
        (*vvecs[to])[coefficient] = (*dealt.vvecs[from])[coefficient];
        CheckContributionVerdicts(worker, myId, vvecs, dealt.shares, {to}, "copied coefficient");
    }

    std::vector<BLSVerificationVectorPtr> vvecs{dealt.vvecs};
    std::vector<CBLSSecretKey> shares{dealt.shares};
    vvecs[5] = std::make_shared<std::vector<CBLSPublicKey>>(*dealt.vvecs[4]);
    shares[5] = dealt.shares[4];
    CheckContributionVerdicts(worker, myId, vvecs, shares, {}, "whole copy");
    BOOST_CHECK(worker.BuildQuorumVerificationVector(vvecs) == nullptr);
    std::vector<BLSVerificationVectorPtr> honest{dealt.vvecs};
    BOOST_CHECK(worker.BuildQuorumVerificationVector(honest) != nullptr);

    worker.Stop();
}

BOOST_AUTO_TEST_CASE(bls_verify_contribution_shares_copied_coefficient_tests)
{
    FuncVerifyContributionSharesCopiedCoefficient(true);
    FuncVerifyContributionSharesCopiedCoefficient(false);
}

// Without the check of the vvecs together, each contribution's own vvec is still checked:
// a null vvec, one with an invalid point, and one that repeats a point of its own fail
// that contribution alone. The repeated point comes with a share that fits it, so only
// the vvec check can fail it.
void FuncVerifyContributionSharesOwnVvec(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSWorker worker;
    worker.Start();
    const DealtContributions dealt{worker};
    const CBLSId& myId = dealt.ids[0];
    constexpr size_t BAD_IDX{6};

    std::vector<CBLSSecretKey> poly(DealtContributions::THRESHOLD);
    for (auto& coefficient : poly) {
        coefficient.MakeNewKey();
    }
    poly[2] = poly[1];
    auto repeated = std::make_shared<std::vector<CBLSPublicKey>>();
    for (const auto& coefficient : poly) {
        repeated->emplace_back(coefficient.GetPublicKey());
    }
    CBLSSecretKey repeatedShare;
    BOOST_REQUIRE(repeatedShare.SecretKeyShare(poly, myId));
    BOOST_REQUIRE(repeatedShare.GetPublicKey() == CBLSWorker::BuildPubKeyShare(repeated, myId));

    auto invalidPoint = std::make_shared<std::vector<CBLSPublicKey>>(*dealt.vvecs[BAD_IDX]);
    (*invalidPoint)[2] = CBLSPublicKey{};

    using Case = std::tuple<std::string, BLSVerificationVectorPtr, CBLSSecretKey>;
    for (const auto& [what, vvec, share] : std::vector<Case>{{"null vvec", nullptr, dealt.shares[BAD_IDX]},
                                                             {"invalid point", invalidPoint, dealt.shares[BAD_IDX]},
                                                             {"repeated point", repeated, repeatedShare}}) {
        std::vector<BLSVerificationVectorPtr> vvecs{dealt.vvecs};
        std::vector<CBLSSecretKey> shares{dealt.shares};
        vvecs[BAD_IDX] = vvec;
        shares[BAD_IDX] = share;
        CheckContributionVerdicts(worker, myId, vvecs, shares, {BAD_IDX}, what);
    }

    worker.Stop();
}

BOOST_AUTO_TEST_CASE(bls_verify_contribution_shares_own_vvec_tests)
{
    FuncVerifyContributionSharesOwnVvec(true);
    FuncVerifyContributionSharesOwnVvec(false);
}

// Two colluding dealers can deal a member equal shares while both contributions verify
// and their vvecs share no point. The member must still build its quorum secret key
// share, and it must match the quorum vvec.
void FuncAggregateEqualContributionShares(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSWorker worker;
    worker.Start();

    // The receiver's id is -1 mod the group order, so a degree-1 polynomial b0 + b1 * x takes the value b0 - b1 there
    uint256 recvIdHash;
    const auto minusOne{ParseHex("73eda753299d7d483339d80809a1d80553bda402fffe5bfeffffffff00000000")};
    std::copy(minusOne.begin(), minusOne.end(), recvIdHash.begin());
    const CBLSId recvId{recvIdHash};

    // Dealer 0 is honest. Dealers 1 and 2 collude: their polynomials differ, but agree at the receiver's id
    const auto makeKey = [] { CBLSSecretKey sk; sk.MakeNewKey(); return sk; };
    std::vector<std::vector<CBLSSecretKey>> polys{{makeKey(), makeKey()}, {makeKey(), makeKey()}, {}};
    CBLSSecretKey share1;
    BOOST_REQUIRE(share1.SecretKeyShare(polys[1], recvId));
    const CBLSSecretKey b1{makeKey()};
    CBLSSecretKey b0{share1};
    b0.AggregateInsecure(b1);
    polys[2] = {b0, b1};

    std::vector<BLSVerificationVectorPtr> vvecs;
    std::vector<CBLSSecretKey> recvShares;
    for (auto& poly : polys) {
        auto vvec = std::make_shared<std::vector<CBLSPublicKey>>();
        for (const auto& coefficient : poly) {
            vvec->emplace_back(coefficient.GetPublicKey());
        }
        vvecs.emplace_back(vvec);
        BOOST_REQUIRE(recvShares.emplace_back().SecretKeyShare(poly, recvId));
    }
    BOOST_REQUIRE(recvShares[1] == recvShares[2]);

    // Every contribution verifies and nothing in the vvecs collides
    CheckContributionVerdicts(worker, recvId, vvecs, recvShares, {}, "equal shares");
    const BLSVerificationVectorPtr quorumVvec{worker.BuildQuorumVerificationVector(vvecs)};
    BOOST_REQUIRE(quorumVvec != nullptr);

    // so the receiver must still get the quorum secret key share matching the quorum vvec
    for (const bool parallel : {true, false}) {
        const CBLSSecretKey skShare{worker.AggregateSecretKeys(recvShares, parallel)};
        BOOST_CHECK_MESSAGE(skShare.IsValid(), "equal shares: no key share (parallel=" << parallel << ")");
        BOOST_CHECK(skShare.IsValid() && skShare.GetPublicKey() == CBLSWorker::BuildPubKeyShare(quorumVvec, recvId));
    }
    // the public keys and the signatures stay strict about repeated items
    std::vector<CBLSPublicKey> pks{recvShares[1].GetPublicKey(), recvShares[2].GetPublicKey()};
    BOOST_CHECK(!worker.AsyncAggregatePublicKeys(pks, false).get().IsValid());
    const uint256 hash{GetRandHash()};
    std::vector<CBLSSignature> sigs{recvShares[1].Sign(hash, legacy_scheme), recvShares[2].Sign(hash, legacy_scheme)};
    BOOST_CHECK(!worker.AsyncAggregateSigs(sigs, false).get().IsValid());

    worker.Stop();
}

BOOST_AUTO_TEST_CASE(bls_aggregate_equal_contribution_shares_tests)
{
    FuncAggregateEqualContributionShares(true);
    FuncAggregateEqualContributionShares(false);
}

// dash 1132a25b: a DKG justification path can reach
// CBLSWorker::AsyncVerifyContributionShare() with a null verification vector when
// the corresponding member's contribution was never received (e.g. on a non-member
// observer). The singular overload dereferenced *vvec with no null check and aborted
// the process; it must instead treat a missing vvec as a failed verification, like
// the plural VerifyVerificationVectors() path. A *valid* id is required so the guard
// does not short-circuit before reaching the (previously) unguarded dereference.
void FuncVerifyContributionShareNullVvec(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    CBLSWorker worker;
    worker.Start();

    const CBLSId id{uint256::ONE};
    BOOST_REQUIRE(id.IsValid());

    CBLSSecretKey sk;
    sk.MakeNewKey();

    const BLSVerificationVectorPtr null_vvec; // default-constructed null shared_ptr
    BOOST_REQUIRE(null_vvec == nullptr);

    // Must return false (verification failed) instead of dereferencing the null vvec.
    BOOST_CHECK(worker.AsyncVerifyContributionShare(id, null_vvec, sk).get() == false);

    worker.Stop();
}

BOOST_AUTO_TEST_CASE(bls_verify_contribution_share_null_vvec_tests)
{
    FuncVerifyContributionShareNullVvec(true);
    FuncVerifyContributionShareNullVvec(false);
}

// dash#7193: the identity element deserializes cleanly but is poison -- an
// identity public key or signature passes aggregate verification trivially.
// The compressed infinity encoding (0xc0 then zeros) is the crafted input an
// attacker would send; the all-zero buffer was already treated as null. Under
// the legacy scheme the header bits differ, so there FromBytes itself may
// reject the bytes -- either way the wrapper must come out invalid.
void FuncRejectIdentityElements(const bool legacy_scheme)
{
    bls::bls_legacy_scheme.store(legacy_scheme);

    std::vector<uint8_t> g1_infinity(48, 0);
    g1_infinity[0] = 0xc0;
    CBLSPublicKey pk;
    pk.SetBytes(g1_infinity, legacy_scheme);
    BOOST_CHECK(!pk.IsValid());

    std::vector<uint8_t> g2_infinity(96, 0);
    g2_infinity[0] = 0xc0;
    CBLSSignature sig;
    sig.SetBytes(g2_infinity, legacy_scheme);
    BOOST_CHECK(!sig.IsValid());

    // A freshly generated secret key is never the rejected zero scalar.
    CBLSSecretKey sk;
    sk.MakeNewKey();
    BOOST_CHECK(sk.IsValid());
}

BOOST_AUTO_TEST_CASE(bls_identity_elements_rejected)
{
    FuncRejectIdentityElements(true);
    FuncRejectIdentityElements(false);
}

// A dummy BLS object that satisfies the minimal interface expected by CBLSLazyWrapper.
class DummyBLS
{
public:
    // Define a fixed serialization size (for testing purposes).
    static const size_t SerSize = 4;
    std::array<uint8_t, SerSize> data{};

    DummyBLS() { data.fill(0); }

    // A dummy validity check: valid if any byte is non-zero.
    bool IsValid() const
    {
        return std::any_of(data.begin(), data.end(), [](uint8_t c) { return c != 0; });
    }

    // Convert to bytes; ignore the legacy flag for simplicity.
    std::array<uint8_t, SerSize> ToBytes(bool /*legacy*/) const { return data; }

    // Set from bytes; again, ignore the legacy flag.
    void SetBytes(const std::array<uint8_t, SerSize>& bytes, bool /*legacy*/) { data = bytes; }

    // A dummy malleability check: simply compares the stored data to the given bytes.
    bool CheckMalleable(const std::array<uint8_t, SerSize>& bytes, bool /*legacy*/) const { return data == bytes; }

    // Reset the object to an "empty" state.
    void Reset() { data.fill(0); }

    // Produce a string representation.
    std::string ToString(bool /*legacy*/) const { return HexStr(data); }

    // Equality operator.
    bool operator==(const DummyBLS& other) const { return data == other.data; }
};

// Define a type alias for our lazy wrapper instantiated with DummyBLS.
using LazyDummyBLS = CBLSLazyWrapper<DummyBLS>;

// Test 1: Two default (unset) wrappers should compare equal.
BOOST_AUTO_TEST_CASE(test_default_equality)
{
    LazyDummyBLS lazy1;
    LazyDummyBLS lazy2;
    // Neither instance has been set, so they represent the default/null object.
    BOOST_CHECK(lazy1 == lazy2);
}

// Test 2: A default wrapper and one initialized with a nonzero DummyBLS should compare unequal.
BOOST_AUTO_TEST_CASE(test_non_default_vs_default)
{
    LazyDummyBLS lazy_default;
    LazyDummyBLS lazy_set;
    DummyBLS obj;
    obj.data = {1, 0, 0, 0}; // nonzero data makes the object valid
    lazy_set.Set(obj, false);
    BOOST_CHECK(!(lazy_default == lazy_set));
    BOOST_CHECK(lazy_default != lazy_set);
}

// Test 2: A default wrapper and one initialized with a nonzero DummyBLS should compare unequal.
BOOST_AUTO_TEST_CASE(test_non_default_vs_different)
{
    LazyDummyBLS lazy_a;
    LazyDummyBLS lazy_b;
    DummyBLS obj;
    obj.data = {1, 2, 3, 4}; // nonzero data makes the object valid
    lazy_a.Set(obj, false);
    obj.data = {2, 2, 3, 4}; // nonzero data makes the object valid
    lazy_b.Set(obj, false);
    BOOST_CHECK(lazy_a != lazy_b);
}

// Test 3: Two wrappers set with the same underlying DummyBLS value compare equal.
BOOST_AUTO_TEST_CASE(test_equality_same_value)
{
    LazyDummyBLS lazy1;
    LazyDummyBLS lazy2;
    BOOST_CHECK(lazy1 == lazy2);
    DummyBLS obj;
    obj.data = {5, 6, 7, 8};
    lazy1.Set(obj, false);
    BOOST_CHECK(lazy1 != lazy2);
    lazy2.Set(obj, false);
    BOOST_CHECK(lazy1 == lazy2);
}

// Test 4: Serialization and unserialization preserve the wrapped value.
BOOST_AUTO_TEST_CASE(test_serialization_unserialization)
{
    LazyDummyBLS lazy1;
    DummyBLS obj;
    obj.data = {9, 10, 11, 12};
    // Set with a specific legacy flag (true in this case)
    lazy1.Set(obj, true);

    // Serialize the lazy object into a data stream.
    CDataStream ds(SER_DISK, CLIENT_VERSION);
    lazy1.Serialize(ds, true);

    // Create a new instance and unserialize the data into it.
    LazyDummyBLS lazy2;
    lazy2.Unserialize(ds, true);
    BOOST_CHECK(lazy1 == lazy2);
    BOOST_CHECK(lazy2.Get() == obj);
}

// Test 5: Two wrappers wrapping the same object should have the same hash.
BOOST_AUTO_TEST_CASE(test_get_hash_consistency)
{
    LazyDummyBLS lazy1;
    LazyDummyBLS lazy2;
    DummyBLS obj;
    obj.data = {13, 14, 15, 16};
    lazy1.Set(obj, false);
    lazy2.Set(obj, false);
    uint256 hash1 = lazy1.GetHash();
    uint256 hash2 = lazy2.GetHash();
    BOOST_CHECK(hash1 == hash2);
}

BOOST_AUTO_TEST_SUITE_END()
