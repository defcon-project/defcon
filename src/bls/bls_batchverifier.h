// Copyright (c) 2018-2023 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef DASH_CRYPTO_BLS_BATCHVERIFIER_H
#define DASH_CRYPTO_BLS_BATCHVERIFIER_H

#include <bls/bls.h>
#include <logging.h>
#include <random.h>

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <vector>

//! A secret, random, nonzero 128-bit scalar, well below the group order. Weighting a signature and its public key by
//! one leaves the errors of several signatures a chance of at most about 2^-128 to cancel out in a sum.
inline CBLSSecretKey MakeBatchVerificationWeight(FastRandomContext& rng)
{
    std::array<uint8_t, BLS_CURVE_SECKEY_SIZE> bytes{};
    do {
        const uint256 rand{rng.rand256()};
        std::copy(rand.begin(), rand.begin() + 16, bytes.end() - 16);
    } while (std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b == 0; }));
    return CBLSSecretKey{bytes};
}

/**
 * Verifies BLS signatures in batches. A message (signature, public key, hash) passes when it would pass verified alone,
 * and otherwise only by a chance of at most about 2^-128; the batch only makes that cheaper:
 *  - a message whose signature and public key are both in the prime-order subgroup goes into a sum in which every
 *    message has its own secret weight, so the errors of several messages cancel out only by that chance;
 *  - any other message is verified alone: the legacy encoding lets elements outside the subgroup and off the curve
 *    through, and the weights say nothing about those.
 * If the batch fails, each source is verified on its own; one that fails is a bad source and, with perMessageFallback,
 * its messages are verified one by one.
 *
 * A node without the weights accepts a batch whose errors cancel out, and relays its messages. Nobody is to be punished
 * for what such a node accepts: the bad sources that the unweighted sum of the same batch lets through are named in
 * excusedSources as well. Their messages are dropped like those of any bad source; the caller punishes only the bad
 * sources that are not excused. A source the caller marked itself (MarkBadSource) is never excused.
 */
template<typename SourceId, typename MessageId>
class CBLSBatchVerifier
{
private:
    struct Message {
        MessageId msgId;
        uint256 msgHash;
        CBLSSignature sig;
        CBLSPublicKey pubKey;
        //! Whether sig and pubKey are both in the prime-order subgroup: only then are the two below set
        bool weighted{false};
        //! sig and pubKey multiplied by the message's own MakeBatchVerificationWeight()
        CBLSSignature weightedSig;
        CBLSPublicKey weightedPubKey;
    };

    using MessageMap = std::map<MessageId, Message>;
    using MessageMapIterator = typename MessageMap::iterator;
    using MessagesBySourceMap = std::map<SourceId, std::vector<MessageMapIterator>>;

    const bool secureVerification;
    const bool perMessageFallback;
    const size_t subBatchSize;
    //! The scheme the signatures are verified with; the caller names it
    const bool legacyScheme;

    MessageMap messages;
    MessagesBySourceMap messagesBySource;

    FastRandomContext rng;

    //! The sources that are not to be excused: marked by the caller, or bad by the unweighted sum of a batch too
    std::set<SourceId> convictedSources;

public:
    std::set<SourceId> badSources;
    //! Those of badSources that only this verifier's judgement makes bad: not to be punished (see above)
    std::set<SourceId> excusedSources;
    std::set<MessageId> badMessages;

public:
    CBLSBatchVerifier(bool _secureVerification, bool _perMessageFallback, size_t _subBatchSize, bool _legacyScheme) :
            secureVerification(_secureVerification),
            perMessageFallback(_perMessageFallback),
            subBatchSize(_subBatchSize),
            legacyScheme(_legacyScheme)
    {
    }

    void PushMessage(const SourceId& sourceId, const MessageId& msgId, const uint256& msgHash, const CBLSSignature& sig, const CBLSPublicKey& pubKey)
    {
        assert(sig.IsValid() && pubKey.IsValid());

        auto [it, inserted] = messages.emplace(msgId, Message{msgId, msgHash, sig, pubKey, false, CBLSSignature{}, CBLSPublicKey{}});
        if (inserted && sig.IsInSubgroup() && pubKey.IsInSubgroup()) {
            Message& msg = it->second;
            const CBLSSecretKey weight{MakeBatchVerificationWeight(rng)};
            msg.weightedSig = sig;
            msg.weightedSig.MulInsecure(weight);
            msg.weightedPubKey = pubKey;
            msg.weightedPubKey.MulInsecure(weight);
            msg.weighted = true;
        }
        messagesBySource[sourceId].emplace_back(it);

        if (subBatchSize != 0 && messages.size() >= subBatchSize) {
            Verify();
            ClearMessages();
        }
    }

    //! A source the caller found bad by itself (a signature that cannot be read, a share that fails alone): it is bad
    //! and stays to be punished, whatever the batches say of its other messages.
    void MarkBadSource(const SourceId& sourceId)
    {
        badSources.emplace(sourceId);
        convictedSources.emplace(sourceId);
        excusedSources.erase(sourceId);
    }

    void ClearMessages()
    {
        messages.clear();
        messagesBySource.clear();
    }

    size_t GetUniqueSourceCount() const
    {
        return messagesBySource.size();
    }

    void Verify()
    {
        if (VerifyBatch(AllMessages(), /*weighted=*/true)) {
            // full batch is valid
            return;
        }

        // revert to per-source verification
        std::vector<SourceId> found;
        for (const auto& p : messagesBySource) {
            bool batchValid = false;

            // no need to verify it again if there was just one source
            if (messagesBySource.size() != 1) {
                batchValid = VerifyBatch(p.second, /*weighted=*/true);
            }
            if (!batchValid) {
                badSources.emplace(p.first);
                found.emplace_back(p.first);

                if (perMessageFallback) {
                    // revert to per-message verification
                    if (p.second.size() == 1) {
                        // no need to re-verify a single message: alone, a batch is the message verified alone
                        badMessages.emplace(p.second[0]->second.msgId);
                    } else {
                        for (const auto& msgIt : p.second) {
                            if (badMessages.count(msgIt->first)) {
                                // same message might be invalid from different source, so no need to re-verify it
                                continue;
                            }

                            const auto& msg = msgIt->second;
                            if (!msg.sig.VerifyInsecure(msg.pubKey, msg.msgHash, legacyScheme)) {
                                badMessages.emplace(msg.msgId);
                            }
                        }
                    }
                }
            }
        }

        Excuse(found);
    }

    //! Of the given sources, those that a node without the weights names bad on the messages at hand: it verifies the
    //! sum of the whole batch and, if that fails, the sum of each source's messages (a lone source is bad at once).
    std::set<SourceId> UnweightedBadSources(const std::vector<SourceId>& sources)
    {
        std::set<SourceId> bad;
        if (VerifyBatch(AllMessages(), /*weighted=*/false)) {
            return bad;
        }
        for (const SourceId& sourceId : sources) {
            const auto it = messagesBySource.find(sourceId);
            if (it == messagesBySource.end()) continue;
            if (messagesBySource.size() == 1 || !VerifyBatch(it->second, /*weighted=*/false)) {
                bad.emplace(sourceId);
            }
        }
        return bad;
    }

private:
    std::vector<MessageMapIterator> AllMessages()
    {
        std::vector<MessageMapIterator> all;
        all.reserve(messages.size());
        for (auto it = messages.begin(); it != messages.end(); ++it) {
            all.emplace_back(it);
        }
        return all;
    }

    //! The unweighted judgement of the same batch, for the sources just found bad. A source that passes it is excused,
    //! unless it was convicted (by the caller, or by an earlier batch); one that fails it is convicted.
    void Excuse(const std::vector<SourceId>& found)
    {
        if (found.empty()) return;

        const std::set<SourceId> unweightedBad{UnweightedBadSources(found)};
        size_t excused{0};
        for (const SourceId& sourceId : found) {
            if (unweightedBad.count(sourceId) != 0) {
                convictedSources.emplace(sourceId);
                excusedSources.erase(sourceId);
            } else if (convictedSources.count(sourceId) == 0) {
                excusedSources.emplace(sourceId);
                ++excused;
            }
        }
        if (excused != 0) {
            // Not seen among honest nodes: somebody built signatures whose errors cancel out
            LogPrint(BCLog::LLMQ, "CBLSBatchVerifier::%s -- %d of %d bad sources pass the unweighted sum of the batch (%d messages): dropped, not punished\n",
                     __func__, excused, found.size(), messages.size());
        }
    }

    //! Whether the messages pass as one batch. With `weighted`, this verifier's judgement: a message outside the
    //! subgroup is verified alone, the others in the weighted sum. Without, the sum of the signatures and keys as they
    //! came, which is what a node without the weights computes (UnweightedBadSources).
    bool VerifyBatch(const std::vector<MessageMapIterator>& batch, bool weighted) const
    {
        std::map<uint256, std::vector<MessageMapIterator>> byMessageHash;
        std::set<MessageId> alone;

        for (const auto& it : batch) {
            const auto& msg = it->second;
            if (weighted && !msg.weighted) {
                if (alone.emplace(msg.msgId).second && !msg.sig.VerifyInsecure(msg.pubKey, msg.msgHash, legacyScheme)) {
                    return false;
                }
                continue;
            }
            byMessageHash[msg.msgHash].emplace_back(it);
        }

        if (byMessageHash.empty()) {
            return true;
        }
        return secureVerification ? VerifyBatchSecure(byMessageHash, weighted) : VerifyBatchInsecure(byMessageHash, weighted);
    }

    bool VerifyBatchInsecure(const std::map<uint256, std::vector<MessageMapIterator>>& byMessageHash, bool weighted) const
    {
        CBLSSignature aggSig;
        std::vector<uint256> msgHashes;
        std::vector<CBLSPublicKey> pubKeys;
        std::set<MessageId> dups;

        msgHashes.reserve(byMessageHash.size());
        pubKeys.reserve(byMessageHash.size());

        for (const auto& p : byMessageHash) {
            const auto& msgHash = p.first;

            CBLSPublicKey aggPubKey;

            for (const auto& msgIt : p.second) {
                const auto& msg = msgIt->second;

                if (!dups.emplace(msg.msgId).second) {
                    continue;
                }

                const CBLSSignature& sig = weighted ? msg.weightedSig : msg.sig;
                const CBLSPublicKey& pubKey = weighted ? msg.weightedPubKey : msg.pubKey;

                if (!aggSig.IsValid()) {
                    aggSig = sig;
                } else {
                    aggSig.AggregateInsecure(sig);
                }

                if (!aggPubKey.IsValid()) {
                    aggPubKey = pubKey;
                } else {
                    aggPubKey.AggregateInsecure(pubKey);
                }
            }

            if (!aggPubKey.IsValid()) {
                // only duplicates for this msgHash
                continue;
            }

            msgHashes.emplace_back(msgHash);
            pubKeys.emplace_back(aggPubKey);
        }

        if (msgHashes.empty()) {
            return true;
        }

        return aggSig.VerifyInsecureAggregated(pubKeys, msgHashes, legacyScheme);
    }

    bool VerifyBatchSecure(std::map<uint256, std::vector<MessageMapIterator>>& byMessageHash, bool weighted) const
    {
        // Loop until the byMessageHash map is empty, which means that all messages were verified
        // The secure form of verification will only aggregate one message for the same message hash, even if multiple
        // exist (signed with different keys). This avoids the rogue public key attack.
        // This is slower than the insecure form as it requires more pairings
        while (!byMessageHash.empty()) {
            if (!VerifyBatchSecureStep(byMessageHash, weighted)) {
                return false;
            }
        }
        return true;
    }

    bool VerifyBatchSecureStep(std::map<uint256, std::vector<MessageMapIterator>>& byMessageHash, bool weighted) const
    {
        CBLSSignature aggSig;
        std::vector<uint256> msgHashes;
        std::vector<CBLSPublicKey> pubKeys;
        std::set<MessageId> dups;

        msgHashes.reserve(byMessageHash.size());
        pubKeys.reserve(byMessageHash.size());

        for (auto it = byMessageHash.begin(); it != byMessageHash.end(); ) {
            const auto& msgHash = it->first;
            auto& messageIts = it->second;
            const auto& msg = messageIts.back()->second;

            if (dups.emplace(msg.msgId).second) {
                const CBLSSignature& sig = weighted ? msg.weightedSig : msg.sig;

                msgHashes.emplace_back(msgHash);
                pubKeys.emplace_back(weighted ? msg.weightedPubKey : msg.pubKey);

                if (!aggSig.IsValid()) {
                    aggSig = sig;
                } else {
                    aggSig.AggregateInsecure(sig);
                }
            }

            messageIts.pop_back();
            if (messageIts.empty()) {
                it = byMessageHash.erase(it);
            } else {
                ++it;
            }
        }

        assert(!msgHashes.empty());

        return aggSig.VerifyInsecureAggregated(pubKeys, msgHashes, legacyScheme);
    }
};

#endif //DASH_CRYPTO_BLS_BATCHVERIFIER_H
