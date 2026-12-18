// Copyright (c) 2014-2024 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_MASTERNODE_NODE_H
#define BITCOIN_MASTERNODE_NODE_H

#include <bls/bls.h>
#include <netaddress.h>
#include <primitives/transaction.h>
#include <threadsafety.h>
#include <uint256.h>
#include <validationinterface.h>

#include <functional>
#include <string>

class CDeterministicMNList;
class CDeterministicMNManager;

struct CActiveMasternodeInfo {
    // Keys for the active Masternode
    const CBLSSecretKey blsKeyOperator;
    const CBLSPublicKey blsPubKeyOperator;

    // Initialized while registering Masternode
    uint256 proTxHash;
    COutPoint outpoint;
    CService service;

    CActiveMasternodeInfo(const CBLSSecretKey& blsKeyOperator, const CBLSPublicKey& blsPubKeyOperator) :
        blsKeyOperator(blsKeyOperator), blsPubKeyOperator(blsPubKeyOperator) {};
};

class CActiveMasternodeManager final : public CValidationInterface
{
public:
    enum class MasternodeState {
        WAITING_FOR_PROTX,
        POSE_BANNED,
        REMOVED,
        OPERATOR_KEY_CHANGED,
        PROTX_IP_CHANGED,
        READY,
        SOME_ERROR,
    };

    //! The state, its error text and the operator key, copied under one lock.
    struct StatusSnapshot {
        MasternodeState state;
        std::string error;
        CBLSPublicKey pubkey;
    };

private:
    mutable SharedMutex cs;
    MasternodeState m_state GUARDED_BY(cs){MasternodeState::WAITING_FOR_PROTX};
    CActiveMasternodeInfo m_info GUARDED_BY(cs);
    std::string m_error GUARDED_BY(cs);

    CConnman& m_connman;
    const std::unique_ptr<CDeterministicMNManager>& m_dmnman;

public:
    explicit CActiveMasternodeManager(const CBLSSecretKey& sk, CConnman& connman, const std::unique_ptr<CDeterministicMNManager>& dmnman);

    void UpdatedBlockTip(const CBlockIndex* pindexNew, const CBlockIndex* pindexFork, bool fInitialDownload) override
        EXCLUSIVE_LOCKS_REQUIRED(!cs);

    void Init(const CBlockIndex* pindex) EXCLUSIVE_LOCKS_REQUIRED(!cs) { LOCK(cs); InitInternal(pindex); };

    std::string GetStateString() const;
    std::string GetStatus() const;
    [[nodiscard]] StatusSnapshot GetStatusSnapshot() const EXCLUSIVE_LOCKS_REQUIRED(!cs);

    //! The texts of a state, as GetStateString and GetStatus give them.
    static std::string StateString(MasternodeState state);
    static std::string StatusString(MasternodeState state, const std::string& error);

    static bool IsValidNetAddr(const CService& addrIn);

    template <template <typename> class EncryptedObj, typename Obj>
    [[nodiscard]] bool Decrypt(const EncryptedObj<Obj>& obj, size_t idx, Obj& ret_obj, int version) const
        EXCLUSIVE_LOCKS_REQUIRED(!cs);
    [[nodiscard]] CBLSSignature Sign(const uint256& hash, const bool is_legacy) const EXCLUSIVE_LOCKS_REQUIRED(!cs);

    /* TODO: Reconsider external locking */
    [[nodiscard]] COutPoint GetOutPoint() const { READ_LOCK(cs); return m_info.outpoint; }
    [[nodiscard]] uint256 GetProTxHash() const { READ_LOCK(cs); return m_info.proTxHash; }
    [[nodiscard]] CService GetService() const { READ_LOCK(cs); return m_info.service; }
    [[nodiscard]] CBLSPublicKey GetPubKey() const;

private:
    void InitInternal(const CBlockIndex* pindex) EXCLUSIVE_LOCKS_REQUIRED(cs);
    bool GetLocalAddress(CService& addrRet) EXCLUSIVE_LOCKS_REQUIRED(cs);
};

//! The state and status that `masternode status` shows.
struct MasternodeStatusText {
    std::string state;
    std::string status;
};

/**
 * The state and status that `masternode status` shows for a snapshot of the daemon's state. The daemon of a PoSe-banned
 * masternode keeps POSE_BANNED when no masternode has its operator key any more, as long as its start at each block gets
 * as far as the search for the key (one that stops before, as when the local address is not found, writes an error):
 * it does not record which masternode it was.
 * When tip_list is the list of the active chain's tip (its block hash is tip_hash, the hash of that tip read after the
 * snapshot; null if there is none) and no masternode on it has the operator key under either BLS scheme, a banned
 * daemon is shown as REMOVED, with a status that names the three ways in which that happens. Otherwise the state's own
 * texts. Nothing is written: the daemon's state is as it was.
 */
[[nodiscard]] MasternodeStatusText DeriveMasternodeStatus(const CActiveMasternodeManager::StatusSnapshot& snapshot,
                                                         const CDeterministicMNList& tip_list, const uint256& tip_hash);

//! Reads the snapshot, then the hash of the active chain's tip, in that order, and derives the status from them.
[[nodiscard]] MasternodeStatusText MasternodeStatusAtTip(
    const CDeterministicMNList& tip_list, const std::function<CActiveMasternodeManager::StatusSnapshot()>& read_snapshot,
    const std::function<uint256()>& read_tip_hash);

#endif // BITCOIN_MASTERNODE_NODE_H
