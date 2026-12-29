// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2020 The Bitcoin Core developers
// Copyright (c) 2014-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_WALLET_WALLET_H
#define BITCOIN_WALLET_WALLET_H

#include <consensus/amount.h>
#include <fs.h>
#include <governance/common.h>
#include <interfaces/chain.h>
#include <interfaces/coinjoin.h>
#include <interfaces/handler.h>
#include <policy/feerate.h>
#include <psbt.h>
#include <saltedhasher.h>
#include <tinyformat.h>
#include <util/message.h>
#include <util/string.h>
#include <util/system.h>
#include <util/strencodings.h>
#include <util/ui_change_type.h>
#include <validationinterface.h>
#include <wallet/blswallet.h>
#include <wallet/coincontrol.h>
#include <wallet/crypter.h>
#include <wallet/coinselection.h>
#include <wallet/scriptpubkeyman.h>
#include <wallet/walletdb.h>
#include <wallet/walletutil.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <stdint.h>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <boost/signals2/signal.hpp>

struct bilingual_str;

using LoadWalletFn = std::function<void(std::unique_ptr<interfaces::Wallet> wallet)>;

//! Explicitly unload and delete the wallet.
//  Blocks the current thread after signaling the unload intent so that all
//  wallet pointer owners release the wallet.
//  Note that, when blocking is not required, the wallet is implicitly unloaded
//  by the shared pointer deleter.
void UnloadWallet(std::shared_ptr<CWallet>&& wallet);

bool AddWallet(const std::shared_ptr<CWallet>& wallet);
bool RemoveWallet(const std::shared_ptr<CWallet>& wallet, std::optional<bool> load_on_start, std::vector<bilingual_str>& warnings);
bool RemoveWallet(const std::shared_ptr<CWallet>& wallet, std::optional<bool> load_on_start);
std::vector<std::shared_ptr<CWallet>> GetWallets();
std::shared_ptr<CWallet> GetWallet(const std::string& name);
std::shared_ptr<CWallet> LoadWallet(interfaces::Chain& chain, interfaces::CoinJoin::Loader& coinjoin_loader, const std::string& name, std::optional<bool> load_on_start, const DatabaseOptions& options, DatabaseStatus& status, bilingual_str& error, std::vector<bilingual_str>& warnings);
std::shared_ptr<CWallet> CreateWallet(interfaces::Chain& chain, interfaces::CoinJoin::Loader& coinjoin_loader, const std::string& name, std::optional<bool> load_on_start, DatabaseOptions& options, DatabaseStatus& status, bilingual_str& error, std::vector<bilingual_str>& warnings);
std::shared_ptr<CWallet> RestoreWallet(interfaces::Chain& chain, interfaces::CoinJoin::Loader& coinjoin_loader, const fs::path& backup_file, const std::string& wallet_name, std::optional<bool> load_on_start, DatabaseStatus& status, bilingual_str& error, std::vector<bilingual_str>& warnings);
std::unique_ptr<interfaces::Handler> HandleLoadWallet(LoadWalletFn load_wallet);
std::unique_ptr<WalletDatabase> MakeWalletDatabase(const std::string& name, const DatabaseOptions& options, DatabaseStatus& status, bilingual_str& error);

//! -paytxfee default
constexpr CAmount DEFAULT_PAY_TX_FEE = 0;
//! -fallbackfee default
static const CAmount DEFAULT_FALLBACK_FEE = 1000;
//! -discardfee default
static const CAmount DEFAULT_DISCARD_FEE = 10000;
//! -mintxfee default
static const CAmount DEFAULT_TRANSACTION_MINFEE = 1000;
/**
 * maximum fee increase allowed to do partial spend avoidance, even for nodes with this feature disabled by default
 *
 * A value of -1 disables this feature completely.
 * A value of 0 (current default) means to attempt to do partial spend avoidance, and use its results if the fees remain *unchanged*
 * A value > 0 means to do partial spend avoidance if the fee difference against a regular coin selection instance is in the range [0..value].
 */
static const CAmount DEFAULT_MAX_AVOIDPARTIALSPEND_FEE = 0;
//! discourage APS fee higher than this amount
constexpr CAmount HIGH_APS_FEE{COIN / 10000};
//! minimum recommended increment for BIP 125 replacement txs
static const CAmount WALLET_INCREMENTAL_RELAY_FEE = 5000;
//! Default for -spendzeroconfchange
static const bool DEFAULT_SPEND_ZEROCONF_CHANGE = true;
//! Default for -walletrejectlongchains
static const bool DEFAULT_WALLET_REJECT_LONG_CHAINS = false;
//! -txconfirmtarget default
static const unsigned int DEFAULT_TX_CONFIRM_TARGET = 6;
static const bool DEFAULT_WALLETBROADCAST = true;
static const bool DEFAULT_DISABLE_WALLET = false;
//! -stakecombine default: a winning coinstake also spends small outputs of the
//! wallet, the winning key's (any of its keys' with -stakecombinescope=wallet),
//! never a CoinJoin denomination or collateral amount
static const bool DEFAULT_STAKE_COMBINE = true;
//! -stakecombinescope default. wallet, the default up to v23.1.1, also takes the
//! other keys' outputs: it links their addresses on chain, and it can spend a
//! coin kept at its own address to pay a masternode transaction's fee.
static const char* const DEFAULT_STAKE_COMBINE_SCOPE = "key";
//! The destdata key that keeps an address out of staking (setstakingexclusion).
//! Versions without it load the record and ignore it.
static const char* const DESTDATA_STAKING_EXCLUDED = "stakingexcluded";

//! combineoutputs lays a batch out in `pieces` equal outputs with the fee taken
//! out of them, then looks at the result. What it tries next:
enum class CombinePieceStep {
    Done,  //!< every piece can stake, and none lands on a collateral amount
    Fewer, //!< the fee took a piece under the stakeable floor: one piece fewer
    More,  //!< a piece landed on a collateral amount: one piece more
    Fail,  //!< a single piece under the floor: the batch, less its fee, cannot
           //!< make one stakeable output, and is not sent under the floor
};
inline CombinePieceStep NextCombinePieceStep(bool below_floor, bool on_collateral, int64_t pieces)
{
    if (below_floor) return pieces > 1 ? CombinePieceStep::Fewer : CombinePieceStep::Fail;
    if (on_collateral) return CombinePieceStep::More;
    return CombinePieceStep::Done;
}
//! -maxtxfee default
static const CAmount DEFAULT_TRANSACTION_MAXFEE = COIN / 10;
//! How much more than that the fee of a payment from fully mixed coins only can be when it cannot be made otherwise. It has no change, so what the coins
//! hold more is the fee: 0.1 for each coin of 10000.1 in a payment of a round amount. None if -maxtxfee is given, and never more than a hundredth of the
//! payment (GetMaxMixedFee): one coin of 1.00001 could pay 0.01 else, for a fee of 0.99001.
static const CAmount DEFAULT_MAX_MIXED_SURPLUS = COIN;
//! Discourage users to set fees higher than this amount (in satoshis) per kB
static const CAmount HIGH_TX_FEE_PER_KB = COIN / 100;
//! -maxtxfee will warn if called with a higher fee than this amount (in satoshis)
static const CAmount HIGH_MAX_TX_FEE = 100 * HIGH_TX_FEE_PER_KB;

//! if set, all keys will be derived by using BIP39/BIP44
static const bool DEFAULT_USE_HD_WALLET = true;

class CCoinControl;
class CKey;
class COutput;
class CScript;
class CTxDSIn;
class CWalletTx;
struct FeeCalculation;
enum class FeeEstimateMode;
class ReserveDestination;

extern RecursiveMutex cs_main;

enum {
    NOT_STAKING = 0,
    IS_STAKING = 1,
    NOT_STAKING_BALANCE = -1,
    NOT_STAKING_DEPTH = -2,
    NOT_STAKING_LOCKED = -3,
    NOT_STAKING_LIMITED = -4,
    NOT_STAKING_DISABLED = -5,
};

/** (client) version numbers for particular wallet features */
struct CompactTallyItem
{
    CTxDestination txdest;
    CAmount nAmount{0}; // what the group may spend: the sum of vecInputCoins
    /** The total v23.0.0 computes for the group, its DFCN-scale mixing candidates counted (CJ4-B2b), which the old
     *  client orders the groups by; equal to nAmount for a group without one. */
    CAmount nRankAmount{0};
    std::vector<CInputCoin> vecInputCoins;
    /** Whether the address holds an old denomination the group could take, also one past the cut of coins per address. */
    bool fHasDenominated{false};
    CompactTallyItem() = default;
};

static constexpr uint64_t KNOWN_WALLET_FLAGS =
        WALLET_FLAG_AVOID_REUSE
    |   WALLET_FLAG_BLANK_WALLET
    |   WALLET_FLAG_KEY_ORIGIN_METADATA
    |   WALLET_FLAG_LAST_HARDENED_XPUB_CACHED
    |   WALLET_FLAG_DISABLE_PRIVATE_KEYS
    |   WALLET_FLAG_DESCRIPTORS;

static constexpr uint64_t MUTABLE_WALLET_FLAGS =
        WALLET_FLAG_AVOID_REUSE;

static const std::map<std::string,WalletFlags> WALLET_FLAG_MAP{
    {"avoid_reuse", WALLET_FLAG_AVOID_REUSE},
    {"blank", WALLET_FLAG_BLANK_WALLET},
    {"key_origin_metadata", WALLET_FLAG_KEY_ORIGIN_METADATA},
    {"last_hardened_xpub_cached", WALLET_FLAG_LAST_HARDENED_XPUB_CACHED},
    {"disable_private_keys", WALLET_FLAG_DISABLE_PRIVATE_KEYS},
    {"descriptor_wallet", WALLET_FLAG_DESCRIPTORS},
};

extern const std::map<uint64_t,std::string> WALLET_FLAG_CAVEATS;

// Use a macro instead of a function for conditional logging to prevent
// evaluating arguments when logging for the category is not enabled.
#define WalletCJLogPrint(wallet, ...)               \
    do {                                            \
        if (LogAcceptDebug(BCLog::COINJOIN)) {      \
            wallet->WalletLogPrintf(__VA_ARGS__);   \
        }                                           \
    } while (0)

/** A wrapper to reserve an address from a wallet
 *
 * ReserveDestination is used to reserve an address. It is passed around
 * during the CreateTransaction/CommitTransaction procedure.
 *
 * Instantiating a ReserveDestination does not reserve an address. To do so,
 * GetReservedDestination() needs to be called on the object. Once an address has been
 * reserved, call KeepDestination() on the ReserveDestination object to make sure it is not
 * returned. Call ReturnDestination() to return the address so it can be re-used (for
 * example, if the address was used in a new transaction
 * and that transaction was not completed and needed to be aborted).
 *
 * If an address is reserved and KeepDestination() is not called, then the address will be
 * returned when the ReserveDestination goes out of scope.
 */
class ReserveDestination
{
protected:
    //! The wallet to reserve from
    const CWallet* const pwallet;
    //! The ScriptPubKeyMan to reserve from. Based on type when GetReservedDestination is called
    ScriptPubKeyMan* m_spk_man{nullptr};

    //! The index of the address's key in the keypool
    int64_t nIndex{-1};
    //! The destination
    CTxDestination address;
    //! Whether this is from the internal (change output) keypool
    bool fInternal{false};

public:
    //! Construct a ReserveDestination object. This does NOT reserve an address yet
    explicit ReserveDestination(CWallet* pwallet)
      : pwallet(pwallet)
      { }

    ReserveDestination(const ReserveDestination&) = delete;
    ReserveDestination& operator=(const ReserveDestination&) = delete;

    //! Destructor. If a key has been reserved and not KeepKey'ed, it will be returned to the keypool
    ~ReserveDestination()
    {
        ReturnDestination();
    }

    //! Reserve an address
    bool GetReservedDestination(CTxDestination& pubkey, bool internal);
    //! Return reserved address
    void ReturnDestination();
    //! Keep the address. Do not return its key to the keypool when this object goes out of scope. Who keeps many at once flushes only
    //! with the last one that is reserved: each flush waits for the disk, with the key store locked.
    void KeepDestination(bool flush = true);
    //! Whether an address is reserved, neither kept nor returned yet
    bool IsReserved() const { return nIndex != -1; }
};

/** Address book data */
class CAddressBookData
{
private:
    bool m_change{true};
    std::string m_label;
public:
    std::string purpose;

    CAddressBookData() : purpose("unknown") {}

    typedef std::map<std::string, std::string> StringMap;
    StringMap destdata;

    bool IsChange() const { return m_change; }
    const std::string& GetLabel() const { return m_label; }
    void SetLabel(const std::string& label) {
        m_change = false;
        m_label = label;
    }
};

struct CRecipient
{
    CScript scriptPubKey;
    CAmount nAmount;
    bool fSubtractFeeFromAmount;
};

typedef std::map<std::string, std::string> mapValue_t;


static inline void ReadOrderPos(int64_t& nOrderPos, mapValue_t& mapValue)
{
    if (!mapValue.count("n"))
    {
        nOrderPos = -1; // TODO: calculate elsewhere
        return;
    }
    nOrderPos = LocaleIndependentAtoi<int64_t>(mapValue["n"]);
}


static inline void WriteOrderPos(const int64_t& nOrderPos, mapValue_t& mapValue)
{
    if (nOrderPos == -1)
        return;
    mapValue["n"] = ToString(nOrderPos);
}

struct COutputEntry
{
    CTxDestination destination;
    CAmount amount;
    int vout;
};

/** Legacy class used for deserializing vtxPrev for backwards compatibility.
 * vtxPrev was removed in commit 93a18a3650292afbb441a47d1fa1b94aeb0164e3,
 * but old wallet.dat files may still contain vtxPrev vectors of CMerkleTxs.
 * These need to get deserialized for field alignment when deserializing
 * a CWalletTx, but the deserialized values are discarded.**/
class CMerkleTx
{
public:
    template<typename Stream>
    void Unserialize(Stream& s)
    {
        CTransactionRef tx;
        uint256 hashBlock;
        std::vector<uint256> vMerkleBranch;
        int nIndex;

        s >> tx >> hashBlock >> vMerkleBranch >> nIndex;
    }
};

//Get the marginal bytes of spending the specified output
int CalculateMaximumSignedInputSize(const CTxOut& txout, const CWallet* pwallet, bool use_max_sig = false);

/**
 * How many blocks a transaction's generated coins must still wait before they
 * can be spent.
 *
 * Free and pure so the rule itself can be exercised: which kinds of transaction
 * generate coins is the part that was wrong, not the arithmetic. A negative
 * depth means the transaction is not in the chain -- possible for a coinstake,
 * which an orphaned fork leaves behind, and never for a coinbase.
 */
int BlocksToMaturity(bool is_coinbase, bool is_coinstake, int chain_depth);

/** The memo of the DFCN-scale round count (CJ4) for one walk over the wallet's coins: (transaction, budget) ->
 *  min(rounds, budget). It is a local of a caller that holds cs_wallet from its first use to its last, so it never
 *  answers after the wallet changed and the count stays exact; nothing keeps one between two queries. */
using DfcnScaleRoundsMemo = std::map<std::pair<uint256, int>, int>;

/** For tests: how many transactions the DFCN-scale round count has examined in this process, one for each memo entry
 *  it had to compute. A walk that shares a memo examines a transaction once for each budget it reaches it with. */
uint64_t DfcnScaleRoundsExaminedForTest();

/**
 * A transaction with a bunch of additional info that only the owner cares about.
 * It includes any unrecorded transactions needed to link it back to the block chain.
 */
class CWalletTx
{
private:
    const CWallet* const pwallet;

    /** Constant used in hashBlock to indicate tx has been abandoned, only used at
     * serialization/deserialization to avoid ambiguity with conflicted.
     */
    static constexpr const uint256& ABANDON_HASH = uint256::ONE;

    mutable bool fIsChainlocked{false};
    mutable bool fIsInstantSendLocked{false};

public:
    /**
     * Key/value map with information about the transaction.
     *
     * The following keys can be read and written through the map and are
     * serialized in the wallet database:
     *
     *     "comment", "to"   - comment strings provided to sendtoaddress,
     *                         and sendmany wallet RPCs
     *     "replaces_txid"   - txid (as HexStr) of transaction replaced by
     *                         bumpfee on transaction created by bumpfee
     *     "replaced_by_txid" - txid (as HexStr) of transaction created by
     *                         bumpfee on transaction replaced by bumpfee
     *     "from", "message" - obsolete fields that could be set in UI prior to
     *                         2011 (removed in commit 4d9b223)
     *
     * The following keys are serialized in the wallet database, but shouldn't
     * be read or written through the map (they will be temporarily added and
     * removed from the map during serialization):
     *
     *     "fromaccount"     - serialized strFromAccount value
     *     "n"               - serialized nOrderPos value
     *     "timesmart"       - serialized nTimeSmart value
     *     "spent"           - serialized vfSpent value that existed prior to
     *                         2014 (removed in commit 93a18a3)
     */
    mapValue_t mapValue;
    std::vector<std::pair<std::string, std::string> > vOrderForm;
    unsigned int fTimeReceivedIsTxTime;
    unsigned int nTimeReceived; //!< time received by this node
    /**
     * Stable timestamp that never changes, and reflects the order a transaction
     * was added to the wallet. Timestamp is based on the block time for a
     * transaction added as part of a block, or else the time when the
     * transaction was received if it wasn't part of a block, with the timestamp
     * adjusted in both cases so timestamp order matches the order transactions
     * were added to the wallet. More details can be found in
     * CWallet::ComputeTimeSmart().
     */
    unsigned int nTimeSmart;
    /**
     * From me flag is set to 1 for transactions that were created by the wallet
     * on this bitcoin node, and set to 0 for transactions that were created
     * externally and came in through the network or sendrawtransaction RPC.
     */
    bool fFromMe;
    int64_t nOrderPos; //!< position in ordered transaction list
    std::multimap<int64_t, CWalletTx*>::const_iterator m_it_wtxOrdered;

    // memory only
    enum AmountType { DEBIT, CREDIT, IMMATURE_CREDIT, AVAILABLE_CREDIT, ANON_CREDIT, DENOM_UCREDIT, DENOM_CREDIT, AMOUNTTYPE_ENUM_ELEMENTS };
    CAmount GetCachableAmount(AmountType type, const isminefilter& filter, bool recalculate = false) const;
    mutable CachableAmount m_amounts[AMOUNTTYPE_ENUM_ELEMENTS];
    /**
     * This flag is true if all m_amounts caches are empty. This is particularly
     * useful in places where MarkDirty is conditionally called and the
     * condition can be expensive and thus can be skipped if the flag is true.
     * See MarkDestinationsDirty.
     */
    mutable bool m_is_cache_empty{true};
    mutable bool fChangeCached;
    mutable bool fInMempool;
    mutable CAmount nChangeCached;
    //! Whether an output has a DFCN-scale amount (CJ4), read once from the outputs; no round count or credit is kept
    mutable std::optional<bool> m_dfcn_scale_output;

    CWalletTx(const CWallet* wallet, CTransactionRef arg)
        : pwallet(wallet),
          tx(std::move(arg))
    {
        Init();
    }

    void Init()
    {
        mapValue.clear();
        vOrderForm.clear();
        fTimeReceivedIsTxTime = false;
        nTimeReceived = 0;
        nTimeSmart = 0;
        fFromMe = false;
        fChangeCached = false;
        fInMempool = false;
        nChangeCached = 0;
        nOrderPos = -1;
        m_confirm = Confirmation{};
    }

    CTransactionRef tx;

    /** New transactions start as UNCONFIRMED. At BlockConnected,
     * they will transition to CONFIRMED. In case of reorg, at BlockDisconnected,
     * they roll back to UNCONFIRMED. If we detect a conflicting transaction at
     * block connection, we update conflicted tx and its dependencies as CONFLICTED.
     * If tx isn't confirmed and outside of mempool, the user may switch it to ABANDONED
     * by using the abandontransaction call. This last status may be override by a CONFLICTED
     * or CONFIRMED transition.
     */
    enum Status {
        UNCONFIRMED,
        CONFIRMED,
        CONFLICTED,
        ABANDONED
    };

    /** Confirmation includes tx status and a triplet of {block height/block hash/tx index in block}
     * at which tx has been confirmed. All three are set to 0 if tx is unconfirmed or abandoned.
     * Meaning of these fields changes with CONFLICTED state where they instead point to block hash
     * and block height of the deepest conflicting tx.
     */
    struct Confirmation {
        Status status;
        int block_height;
        uint256 hashBlock;
        int nIndex;
        Confirmation(Status s = UNCONFIRMED, int b = 0, uint256 h = uint256(), int i = 0) : status(s), block_height(b), hashBlock(h), nIndex(i) {}
    };

    Confirmation m_confirm;

    template<typename Stream>
    void Serialize(Stream& s) const
    {
        mapValue_t mapValueCopy = mapValue;

        mapValueCopy["fromaccount"] = "";
        WriteOrderPos(nOrderPos, mapValueCopy);
        if (nTimeSmart) {
            mapValueCopy["timesmart"] = strprintf("%u", nTimeSmart);
        }

        std::vector<uint8_t> dummy_vector1; //!< Used to be vMerkleBranch
        std::vector<uint8_t> dummy_vector2; //!< Used to be vtxPrev
        bool dummy_bool = false; //!< Used to be fSpent
        uint256 serializedHash = isAbandoned() ? ABANDON_HASH : m_confirm.hashBlock;
        int serializedIndex = isAbandoned() || isConflicted() ? -1 : m_confirm.nIndex;
        s << tx << serializedHash << dummy_vector1 << serializedIndex << dummy_vector2 << mapValueCopy << vOrderForm << fTimeReceivedIsTxTime << nTimeReceived << fFromMe << dummy_bool;
    }

    template<typename Stream>
    void Unserialize(Stream& s)
    {
        Init();

        std::vector<uint256> dummy_vector1; //!< Used to be vMerkleBranch
        std::vector<CMerkleTx> dummy_vector2; //!< Used to be vtxPrev
        bool dummy_bool; //! Used to be fSpent
        int serializedIndex;
        s >> tx >> m_confirm.hashBlock >> dummy_vector1 >> serializedIndex >> dummy_vector2 >> mapValue >> vOrderForm >> fTimeReceivedIsTxTime >> nTimeReceived >> fFromMe >> dummy_bool;

        /* At serialization/deserialization, an nIndex == -1 means that hashBlock refers to
         * the earliest block in the chain we know this or any in-wallet ancestor conflicts
         * with. If nIndex == -1 and hashBlock is ABANDON_HASH, it means transaction is abandoned.
         * In same context, an nIndex >= 0 refers to a confirmed transaction (if hashBlock set) or
         * unconfirmed one. Older clients interpret nIndex == -1 as unconfirmed for backward
         * compatibility (pre-commit 9ac63d6).
         */
        if (serializedIndex == -1 && m_confirm.hashBlock == ABANDON_HASH) {
            setAbandoned();
        } else if (serializedIndex == -1) {
            setConflicted();
        } else if (!m_confirm.hashBlock.IsNull()) {
            m_confirm.nIndex = serializedIndex;
            setConfirmed();
        }

        ReadOrderPos(nOrderPos, mapValue);
        nTimeSmart = mapValue.count("timesmart") ? (unsigned int)LocaleIndependentAtoi<int64_t>(mapValue["timesmart"]) : 0;

        mapValue.erase("fromaccount");
        mapValue.erase("spent");
        mapValue.erase("n");
        mapValue.erase("timesmart");
    }

    void SetTx(CTransactionRef arg)
    {
        tx = std::move(arg);
        m_dfcn_scale_output.reset();
    }

    //! make sure balances are recalculated
    void MarkDirty()
    {
        m_amounts[DEBIT].Reset();
        m_amounts[CREDIT].Reset();
        m_amounts[ANON_CREDIT].Reset();
        m_amounts[DENOM_CREDIT].Reset();
        m_amounts[DENOM_UCREDIT].Reset();
        m_amounts[IMMATURE_CREDIT].Reset();
        m_amounts[AVAILABLE_CREDIT].Reset();
        fChangeCached = false;
        m_is_cache_empty = true;
    }

    const CWallet* GetWallet() const
    {
        return pwallet;
    }

    //! filter decides which addresses will count towards the debit
    CAmount GetDebit(const isminefilter& filter) const;
    CAmount GetCredit(const isminefilter& filter) const;
    CAmount GetImmatureCredit(bool fUseCache = true) const;
    // TODO: Remove "NO_THREAD_SAFETY_ANALYSIS" and replace it with the correct
    // annotation "EXCLUSIVE_LOCKS_REQUIRED(pwallet->cs_wallet)". The
    // annotation "NO_THREAD_SAFETY_ANALYSIS" was temporarily added to avoid
    // having to resolve the issue of member access into incomplete type CWallet.
    CAmount GetAvailableCredit(bool fUseCache = true, const isminefilter& filter = ISMINE_SPENDABLE) const NO_THREAD_SAFETY_ANALYSIS;
    CAmount GetImmatureWatchOnlyCredit(const bool fUseCache = true) const;
    CAmount GetChange() const;

    // TODO: Remove "NO_THREAD_SAFETY_ANALYSIS" and replace it with the correct
    // annotation "EXCLUSIVE_LOCKS_REQUIRED(pwallet->cs_wallet)". The
    // annotation "NO_THREAD_SAFETY_ANALYSIS" was temporarily added to avoid
    // having to resolve the issue of member access into incomplete type CWallet.
    CAmount GetAnonymizedCredit(const CCoinControl* coinControl = nullptr) const NO_THREAD_SAFETY_ANALYSIS;
    /** Whether an output of this transaction has a DFCN-scale amount (CJ4). */
    bool HasDfcnScaleOutput() const;
    /** The unspent DFCN-scale outputs (CJ4) this wallet can spend, the fully mixed ones only if asked; never cached.
     *  `memo` is the caller's, for the round counts of its one walk over the wallet's coins. */
    CAmount GetDfcnScaleCredit(bool fFullyMixedOnly, const CCoinControl* coinControl = nullptr, DfcnScaleRoundsMemo* memo = nullptr) const NO_THREAD_SAFETY_ANALYSIS;
    CAmount GetDenominatedCredit(bool unconfirmed, bool fUseCache=true) const NO_THREAD_SAFETY_ANALYSIS;

    /** Get the marginal bytes if spending the specified output from this transaction */
    int GetSpendSize(unsigned int out, bool use_max_sig = false) const
    {
        return CalculateMaximumSignedInputSize(tx->vout[out], pwallet, use_max_sig);
    }

    void GetAmounts(std::list<COutputEntry>& listReceived,
                    std::list<COutputEntry>& listSent, CAmount& nFee, const isminefilter& filter) const;

    bool IsFromMe(const isminefilter& filter) const
    {
        return (GetDebit(filter) > 0);
    }

    /** True if only scriptSigs are different */
    bool IsEquivalentTo(const CWalletTx& tx) const;

    bool InMempool() const;
    bool IsTrusted() const;

    int64_t GetTxTime() const;

    bool CanBeResent() const;

    /** Pass this transaction to node for mempool insertion and relay to peers if flag set to true */
    bool SubmitMemoryPoolAndRelay(bilingual_str& err_string, bool relay);

    // TODO: Remove "NO_THREAD_SAFETY_ANALYSIS" and replace it with the correct
    // annotation "EXCLUSIVE_LOCKS_REQUIRED(pwallet->cs_wallet)". The annotation
    // "NO_THREAD_SAFETY_ANALYSIS" was temporarily added to avoid having to
    // resolve the issue of member access into incomplete type CWallet. Note
    // that we still have the runtime check "AssertLockHeld(pwallet->cs_wallet)"
    // in place.
    std::set<uint256> GetConflicts() const NO_THREAD_SAFETY_ANALYSIS;

    /**
     * Return depth of transaction in blockchain:
     * <0  : conflicts with a transaction this deep in the blockchain
     *  0  : in memory pool, waiting to be included in a block
     * >=1 : this many blocks deep in the main chain
     */
    // TODO: Remove "NO_THREAD_SAFETY_ANALYSIS" and replace it with the correct
    // annotation "EXCLUSIVE_LOCKS_REQUIRED(pwallet->cs_wallet)". The annotation
    // "NO_THREAD_SAFETY_ANALYSIS" was temporarily added to avoid having to
    // resolve the issue of member access into incomplete type CWallet. Note
    // that we still have the runtime check "AssertLockHeld(pwallet->cs_wallet)"
    // in place.
    int GetDepthInMainChain() const NO_THREAD_SAFETY_ANALYSIS;
    bool IsInMainChain() const { return GetDepthInMainChain() > 0; }
    bool IsLockedByInstantSend() const;
    bool IsChainLocked() const NO_THREAD_SAFETY_ANALYSIS;

    /**
     * @return number of blocks to maturity for this transaction:
     *  0 : does not generate coins, or generates coins that have matured
     * >0 : generates coins that mature in this many blocks
     *
     * "Generates" covers a coinstake as well as a coinbase, because consensus
     * does: consensus/tx_verify.cpp holds back both under COINBASE_MATURITY.
     * The two must agree. While this asked only about coinbases, a staking
     * wallet counted its own immature coinstake outputs as spendable, coin
     * selection picked one, and the transaction was built, signed and stored
     * before failing at broadcast with bad-txns-premature-spend-of-coinbase --
     * which the sender saw as a completed send.
     */
    int GetBlocksToMaturity() const;
    bool isAbandoned() const { return m_confirm.status == CWalletTx::ABANDONED; }
    void setAbandoned()
    {
        m_confirm.status = CWalletTx::ABANDONED;
        m_confirm.hashBlock = uint256();
        m_confirm.block_height = 0;
        m_confirm.nIndex = 0;
    }
    bool isConflicted() const { return m_confirm.status == CWalletTx::CONFLICTED; }
    void setConflicted() { m_confirm.status = CWalletTx::CONFLICTED; }
    bool isUnconfirmed() const { return m_confirm.status == CWalletTx::UNCONFIRMED; }
    void setUnconfirmed() { m_confirm.status = CWalletTx::UNCONFIRMED; }
    bool isConfirmed() const { return m_confirm.status == CWalletTx::CONFIRMED; }
    void setConfirmed() { m_confirm.status = CWalletTx::CONFIRMED; }
    const uint256& GetHash() const { return tx->GetHash(); }
    bool IsCoinBase() const { return tx->IsCoinBase(); }
    bool IsCoinStake() const { return tx->IsCoinStake(); }
    bool IsMasternodeReward() const { return tx->IsMasternodeReward(); }
    bool IsPlatformTransfer() const { return tx->IsPlatformTransfer(); }
    /**
     * Coins this transaction generated that cannot be spent yet -- a coinbase
     * or a coinstake still inside COINBASE_MATURITY. Named for what it covers:
     * the previous name said CoinBase and was read as meaning only that, which
     * is how coinstakes came to be treated as spendable the moment they landed.
     */
    bool IsImmatureGenerated() const;

    // Disable copying of CWalletTx objects to prevent bugs where instances get
    // copied in and out of the mapWallet map, and fields are updated in the
    // wrong copy.
    CWalletTx(CWalletTx const &) = delete;
    void operator=(CWalletTx const &x) = delete;
};

struct WalletTxHasher
{
    StaticSaltedHasher h;
    size_t operator()(const CWalletTx* a) const
    {
        return h(a->GetHash());
    }
};

struct CompareInputCoinBIP69
{
    inline bool operator()(const CInputCoin& a, const CInputCoin& b) const
    {
        // Note: CInputCoin-s are essentially inputs, their txouts are used for informational purposes only
        // that's why we use CompareInputBIP69 to sort them in a BIP69 compliant way.
        return CompareInputBIP69()(CTxIn(a.outpoint), CTxIn(b.outpoint));
    }
};

class COutput
{
public:
    const CWalletTx *tx;

    /** Index in tx->vout. */
    int i;

    /**
     * Depth in block chain.
     * If > 0: the tx is on chain and has this many confirmations.
     * If = 0: the tx is waiting confirmation.
     * If < 0: a conflicting tx is on chain and has this many confirmations. */
    int nDepth;

    /** Pre-computed estimated size of this output as a fully-signed input in a transaction. Can be -1 if it could not be calculated */
    int nInputBytes;

    /** Whether we have the private keys to spend this output */
    bool fSpendable;

    /** Whether we know how to spend this output, ignoring the lack of keys */
    bool fSolvable;

    /** Whether to use the maximum sized, 72 byte signature when calculating the size of the input spend. This should only be set when watch-only outputs are allowed */
    bool use_max_sig;

    /**
     * Whether this output is considered safe to spend. Unconfirmed transactions
     * from outside keys and unconfirmed replacement transactions are considered
     * unsafe and will not be used to fund new spending transactions.
     */
    bool fSafe;

    COutput(const CWalletTx *txIn, int iIn, int nDepthIn, bool fSpendableIn, bool fSolvableIn, bool fSafeIn, bool use_max_sig_in = false)
    {
        tx = txIn; i = iIn; nDepth = nDepthIn; fSpendable = fSpendableIn; fSolvable = fSolvableIn; fSafe = fSafeIn; nInputBytes = -1; use_max_sig = use_max_sig_in;
        // If known and signable by the given wallet, compute nInputBytes
        // Failure will keep this value -1
        if (fSpendable && tx) {
            nInputBytes = tx->GetSpendSize(i, use_max_sig);
        }
    }

    std::string ToString() const;

    inline CInputCoin GetInputCoin() const
    {
        return CInputCoin(tx->tx, i, nInputBytes);
    }
};

/** Parameters for one iteration of Coin Selection. */
struct CoinSelectionParams
{
    /** Toggles use of Branch and Bound instead of Knapsack solver. */
    bool use_bnb = true;
    /** Size of a change output in bytes, determined by the output type. */
    size_t change_output_size = 0;
    /** Size of the input to spend a change output in virtual bytes. */
    size_t change_spend_size = 0;
    /** The fee to spend these UTXOs at the long term feerate. */
    CFeeRate m_effective_feerate;
    /** The feerate estimate used to estimate an upper bound on what should be sufficient to spend
     * the change output sometime in the future. */
    CFeeRate m_long_term_feerate;
    /** If the cost to spend a change output at the discard feerate exceeds its value, drop it to fees. */
    CFeeRate m_discard_feerate;
    size_t tx_noinputs_size = 0;
    /** Indicate that we are subtracting the fee from outputs */
    bool m_subtract_fee_outputs = false;
    /** When true, always spend all (up to OUTPUT_GROUP_MAX_ENTRIES) or none of the outputs
     * associated with the same address. This helps reduce privacy leaks resulting from address
     * reuse. Dust outputs are not eligible to be added to output groups and thus not considered. */
    bool m_avoid_partial_spends = false;

    CoinSelectionParams(bool use_bnb, size_t change_output_size, size_t change_spend_size, CFeeRate effective_feerate,
                        CFeeRate long_term_feerate, CFeeRate discard_feerate, size_t tx_noinputs_size, bool avoid_partial) :
        use_bnb(use_bnb),
        change_output_size(change_output_size),
        change_spend_size(change_spend_size),
        m_effective_feerate(effective_feerate),
        m_long_term_feerate(long_term_feerate),
        m_discard_feerate(discard_feerate),
        tx_noinputs_size(tx_noinputs_size),
        m_avoid_partial_spends(avoid_partial)
    {}
    CoinSelectionParams() {}
};

class WalletRescanReserver; //forward declarations for ScanForWalletTransactions/RescanFromTime

//! The arguments a new legacy HD chain is made from: -hdseed if it is set, otherwise -mnemonic and
//! -mnemonicpassphrase. Read once, and not between the removals of the clean-up after a chain is made
//! (CWallet::Create), so that what a caller checked is what the chain is made from.
struct NewHDChainArgs {
    std::optional<std::string> hd_seed;
    //! Up to the first NUL, as the chain takes them; beside a seed, not read
    SecureString mnemonic;
    SecureString mnemonic_passphrase;
    //! Their lengths. One longer than any chain takes is not kept in secure memory, whose largest allocation it
    //! could exceed: Error() refuses it.
    size_t mnemonic_bytes{0};
    size_t mnemonic_passphrase_bytes{0};

    static NewHDChainArgs Read(const ArgsManager& args);
    //! Why CWallet::Create would refuse these arguments for a legacy wallet, after the wallet's database is made: a
    //! seed that is not hex, a mnemonic passphrase too long, a mnemonic that is not valid. std::nullopt if it would not.
    std::optional<std::string> Error() const;
};

/**
 * A CWallet maintains a set of transactions and balances, and provides the ability to create new transactions.
 */
class CWallet final : public WalletStorage, public interfaces::Chain::Notifications
{
private:
    CKeyingMaterial vMasterKey GUARDED_BY(cs_wallet);

    //! if fOnlyMixingAllowed is true, only mixing should be allowed in unlocked wallet. It changes
    //! together with vMasterKey, under cs_wallet: a lock and an unlock cannot interleave into a state
    //! neither of them asked for.
    bool fOnlyMixingAllowed GUARDED_BY(cs_wallet);

    bool Unlock(const CKeyingMaterial& vMasterKeyIn, bool fForMixingOnly = false, bool accept_no_keys = false);

    //! AutoBackupWallet without its catch.
    bool TryAutoBackupWallet(const fs::path& wallet_path, bilingual_str& error_string, std::vector<bilingual_str>& warnings, bool& made, bool* in_use, bool early);
    //! A copy and the clean-up after it are one step for the backups of a wallet: a clean-up that comes late would remove a newer copy.
    RecursiveMutex m_auto_backup_mutex;

    //! Puts back, when it goes out of scope, the unlock mode the wallet had when it was made: locked, unlocked for mixing
    //! and staking only, or fully unlocked. For code that locks and unlocks the wallet for its own work, on every way
    //! out, an exception included. cs_wallet is held from its making to its end; the master key itself must not change in
    //! between. If the mode cannot be put back, the wallet ends locked.
    class UnlockModeKeeper
    {
        CWallet& m_wallet;
        const std::string m_work;
        bool m_was_locked;
        bool m_was_mixing_only;
        CKeyingMaterial m_key;

    public:
        UnlockModeKeeper(CWallet& wallet, const std::string& work) EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet);
        ~UnlockModeKeeper();
        UnlockModeKeeper(const UnlockModeKeeper&) = delete;
        UnlockModeKeeper& operator=(const UnlockModeKeeper&) = delete;
    };

    std::atomic<bool> fAbortRescan{false}; // reset by WalletRescanReserver::reserve()
    std::atomic<bool> fScanningWallet{false}; // controlled by WalletRescanReserver
    std::atomic<bool> m_attaching_chain{false};
    //! Set once the database is behind what this wallet has processed: a block notification (blockConnected,
    //! blockDisconnected) left by exception, or a transaction could not be written to the database
    //! (TxWriteFailed). The best block recorded on disk (chainStateFlushed) must not move past that, and the
    //! next start rescans from the recorded one. Never cleared: an exception that leaves a notification ends the
    //! node (a storage error after an orderly shutdown, anything else at the thread boundary), and after a
    //! failed write only that rescan brings the database back in line.
    std::atomic<bool> m_block_processing_failed{false};
    //! How many times a transaction could not be written to the database. A rescan compares it around a block
    //! to tell whether everything it found there was saved (ScanForWalletTransactions).
    uint64_t m_tx_write_failures GUARDED_BY(cs_wallet){0};
    //! The transactions whose current state is in memory only, because their last write failed (TxWriteFailed).
    //! Whatever processes one of them again writes it again, changed or not (AddToWallet, MarkConflicted), so
    //! that a repeated rescan or import does not report a success the database does not hold.
    std::set<uint256> m_unsaved_txs GUARDED_BY(cs_wallet);
    //! The coins of CoinJoin amounts and collaterals that PromiseCoins was told of, and those that a help left for the user (PromiseCoin), with these amounts:
    //! the wallet can lose the transaction that made one. One that is spent stays among them, too: where the transaction that spends it is abandoned, the
    //! payment can still be sent.
    std::map<COutPoint, CAmount> m_promised_coins GUARDED_BY(cs_wallet);
    //! Transient CoinJoin state; stopping from NewKeyPool must not lock the client map.
    std::atomic<bool> m_mixing{false};
    std::atomic<uint64_t> m_mixing_stops{0};
    std::atomic<int64_t> m_scanning_start{0};
    std::atomic<double> m_scanning_progress{0};
    friend class WalletRescanReserver;

    std::vector<BlsWalletEntry> blsKeyRecords GUARDED_BY(cs_wallet);
    std::map<int64_t, std::pair<CPubKey, std::vector<unsigned char>>> cryptedBLSKeyRecords GUARDED_BY(cs_wallet);

    //! the current wallet version: clients below this version are not able to load the wallet
    int nWalletVersion GUARDED_BY(cs_wallet){FEATURE_BASE};

    int64_t nNextResend = 0;
    /** Whether this wallet will submit newly created transactions to the node's mempool and
     * prompt rebroadcasts (see ResendWalletTransactions()). */
    std::atomic<bool> fBroadcastTransactions{false};
    // Local time that the tip block was received. Used to schedule wallet rebroadcasts.
    std::atomic<int64_t> m_best_block_time {0};

    mutable bool fAnonymizableTallyCached = false;
    mutable std::vector<CompactTallyItem> vecAnonymizableTallyCached;
    mutable bool fAnonymizableTallyCachedNonDenom = false;
    mutable std::vector<CompactTallyItem> vecAnonymizableTallyCachedNonDenom;

    /**
     * Used to keep track of spent outpoints, and
     * detect and report conflicts (double-spends or
     * mutated transactions where the mutant gets mined).
     */
    typedef std::multimap<COutPoint, uint256> TxSpends;
    TxSpends mapTxSpends GUARDED_BY(cs_wallet);
    void AddToSpends(const COutPoint& outpoint, const uint256& wtxid, WalletBatch* batch = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    void AddToSpends(const uint256& wtxid, WalletBatch* batch = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    std::set<COutPoint> setWalletUTXO;
    /** Add new UTXOs to the wallet UTXO set
     *
     *  @param[in] tx         Transaction to scan eligible UTXOs from
     *  @param[in] ret_dups   Allow UTXOs already in set to be included in return value
     *  @returns              Set of all new UTXOs (eligible to be) added to set */
    std::set<COutPoint> AddWalletUTXOs(CTransactionRef tx, bool ret_dups) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    mutable std::map<COutPoint, int> mapOutpointRoundsCache GUARDED_BY(cs_wallet);

    /**
     * Add a transaction to the wallet, or update it.  pIndex and posInBlock should
     * be set when the transaction was known to be included in a block.  When
     * pIndex == nullptr, then wallet state is not updated in AddToWallet, but
     * notifications happen and cached balances are marked dirty.
     *
     * If fUpdate is true, existing transactions will be updated.
     * TODO: One exception to this is that the abandoned state is cleared under the
     * assumption that any further notification of a transaction that was considered
     * abandoned is an indication that it is not safe to be considered abandoned.
     * Abandoned state should probably be more carefully tracked via different
     * posInBlock signals or by checking mempool presence when necessary.
     */
    bool AddToWalletIfInvolvingMe(const CTransactionRef& tx, CWalletTx::Confirmation confirm, WalletBatch& batch, bool fUpdate) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /** Mark a transaction (and its in-wallet descendants) as conflicting with a particular block. */
    void MarkConflicted(const uint256& hashBlock, int conflicting_height, const uint256& hashTx);

    /** A transaction's new state could not be written to the database: it is logged and remembered as unsaved
     * (m_unsaved_txs), and the recorded best block stays where it is from here on (m_block_processing_failed),
     * so that the next start rescans it. */
    void TxWriteFailed(const uint256& hash) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /** Mark a transaction's inputs dirty, thus forcing the outputs to be recomputed */
    void MarkInputsDirty(const CTransactionRef& tx) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    void SyncMetaData(std::pair<TxSpends::iterator, TxSpends::iterator>) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /* Used by TransactionAddedToMemorypool/BlockConnected/Disconnected/ScanForWalletTransactions.
     * Should be called with non-zero block_hash and posInBlock if this is for a transaction that is included in a block. */
    void SyncTransaction(const CTransactionRef& tx, CWalletTx::Confirmation confirm, WalletBatch& batch, bool update_tx = true) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /** WalletFlags set on this wallet. */
    std::atomic<uint64_t> m_wallet_flags{0};

    //! See GetDirtyCount().
    std::atomic<uint64_t> m_dirty_count{0};

    bool SetAddressBookWithDB(WalletBatch& batch, const CTxDestination& address, const std::string& strName, const std::string& strPurpose);

    //! Unsets a wallet flag and saves it to disk
    void UnsetWalletFlagWithDB(WalletBatch& batch, uint64_t flag);

    //! Unset the blank wallet flag and saves it to disk
    void UnsetBlankWalletFlag(WalletBatch& batch) override;

    // Reset coinjoin and reset key counter
    void NewKeyPoolCallback() override;

    // Counts a key that left the key pool for good off nKeysLeftSinceAutoBackup, which does not go below 0
    void KeepDestinationCallback(bool erased) override;

    /** Interface for accessing chain state. */
    interfaces::Chain* m_chain;

    /** Interface for accessing CoinJoin state. */
    interfaces::CoinJoin::Loader* m_coinjoin_loader;

    /** Wallet name: relative directory name or "" for default wallet. */
    std::string m_name;

    /** Internal database handle. */
    std::unique_ptr<WalletDatabase> const m_database;

    // A helper function which loops through wallet UTXOs
    std::unordered_set<const CWalletTx*, WalletTxHasher> GetSpendableTXs() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /**
     * The following is used to keep track of how far behind the wallet is
     * from the chain sync, and to allow clients to block on us being caught up.
     *
     * Processed hash is a pointer on node's tip and doesn't imply that the wallet
     * has scanned sequentially all blocks up to this one.
     */
    uint256 m_last_block_processed GUARDED_BY(cs_wallet);

    /** Pulled from wallet DB ("cj_salt") and used when mixing a random number of rounds.
     *  This salt is needed to prevent an attacker from learning how many extra times
     *  the input was mixed based only on information in the blockchain.
     *  Written and read under cs_wallet: `coinjoinsalt` may set a new salt while another thread asks IsFullyMixed.
     */
    uint256 nCoinJoinSalt GUARDED_BY(cs_wallet);

    /**
     * Populates nCoinJoinSalt with value from database (and migrates salt stored with legacy key).
     */
    void InitCJSaltFromDb() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /** Height of last block processed is used by wallet to know depth of transactions
     * without relying on Chain interface beyond asynchronous updates. For safety, we
     * initialize it to -1. Height is a pointer on node's tip and doesn't imply
     * that the wallet has scanned sequentially all blocks up to this one.
     */
    int m_last_block_processed_height GUARDED_BY(cs_wallet) = -1;

    // Unconfirmed coinstakes to check or retry (for example while in the mempool).
    // Confirmed history is not duplicated in this index.
    std::set<uint256> m_coinstakes_to_check GUARDED_BY(cs_wallet);
    bool m_rescan_coinstakes GUARDED_BY(cs_wallet){true};

    ScriptPubKeyMan* m_external_spk_managers{nullptr};
    ScriptPubKeyMan* m_internal_spk_managers{nullptr};

    // Indexed by a unique identifier produced by each ScriptPubKeyMan using
    // ScriptPubKeyMan::GetID. In many cases it will be the hash of an internal structure
    std::map<uint256, std::unique_ptr<ScriptPubKeyMan>> m_spk_managers;

    //! Addresses whose outputs never stake (setstakingexclusion), read from destdata with the wallet.
    std::set<CTxDestination> m_staking_excluded GUARDED_BY(cs_wallet);

    //! `for_its_coins`: whether it failed for the coins that were chosen, so that others can still do. `max_fee`: the most that its fee can be. `coins`:
    //! those to spend, all of them and no others, for a search of its own. They have to be selected in `coin_control`.
    bool CreateTransactionInternal(const std::vector<CRecipient>& vecSend, CTransactionRef& tx, CAmount& nFeeRet, int& nChangePosInOut, bilingual_str& error, const CCoinControl& coin_control, FeeCalculation& fee_calc_out,  bool sign, int nExtraPayloadSize, bool& for_its_coins, CAmount max_fee, const std::vector<COutput>* coins = nullptr);
    /** For a payment with change from fully mixed coins only: selects the fewest that hold `needed`. Which coins of an address go together, and whether one
     *  that is not confirmed is spent, depends on settings for the wallet's own choice. So these are only coins for which that makes no difference: confirmed,
     *  and with no other coin at their address, as a mix makes them. False if there are too few. */
    bool PickMixedCoins(CAmount needed, CCoinControl& coin_control) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** A payment from fully mixed coins only, for which the choice at random found none that do. What they hold more than the amount is the fee, as
     *  there is no change. So this one goes through the sums that they make, from the least up, and takes the first that pays.
     *  `surplus`: how much more than -maxtxfee they can hold, for a second search after one with 0 found none. That is only made where the least sum costs the
     *  least: the sender pays the fee, all fully mixed coins that can be spent are confirmed and of one size, no lesser sum was left out for the size of its
     *  payment, and the fee rate is the same before and after. Where it finds none, `error` names its limit, if it named that of the first search.
     *  `listed`: the coins that the first search found. The second one goes by these, and so asks about the rounds of no other coin. */
    bool CreateMixedTransaction(const std::vector<CRecipient>& vecSend, CTransactionRef& tx, CAmount& nFeeRet, int& nChangePosInOut, bilingual_str& error, CCoinControl coin_control, FeeCalculation& fee_calc_out, bool sign, int nExtraPayloadSize, CAmount surplus, std::vector<COutput>* listed = nullptr);
    /** For a payment that fully mixed coins could not make: amounts that they can, as a sentence, or none. One below, and one above that the next
     *  larger sum of coins pays, each a round one. Each was tried with these coins and this fee rate, by the search that a payment of it ends with. */
    bilingual_str SuggestMixedAmounts(const CRecipient& recipient, const CCoinControl& coin_control, int nExtraPayloadSize);
    /** Round amounts that these P2PKH coins can pay, the nearest to one that they cannot: below, and above, by the next larger sum of them. 0 where there
     *  is none, all within the limit of every payment's fee. `can_be_made` has the last word on each. */
    std::pair<CAmount, CAmount> NearestMixedAmounts(const CRecipient& recipient, const DenominationCount& coins, int input_bytes, const CFeeRate& rate,
                                                    int nExtraPayloadSize, const std::function<bool(CAmount, CAmount)>& can_be_made) const;

    /**
     * Catch wallet up to current chain, scanning new blocks, updating the best
     * block locator and m_last_block_processed, and registering for
     * notifications about new blocks and transactions.
     */
    static bool AttachChain(const std::shared_ptr<CWallet>& wallet, interfaces::Chain& chain, bilingual_str& error, std::vector<bilingual_str>& warnings);

    bool LoadBLSKeyToMemory(const std::string& keydata, int64_t record_id = -1, BlsWalletEntry* loaded_entry = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    //! LoadBLSKeyToMemory for a key read already (its secret, public key and key id).
    bool AddBLSKeyToMemory(BlsWalletEntry& entry, int64_t record_id = -1, BlsWalletEntry* loaded_entry = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool EncryptBLSKeySecret(const CKeyingMaterial& master_key, const std::string& keydata, CPubKey& pubkey, std::vector<unsigned char>& crypted_secret) const;
    bool DecryptBLSKeySecret(const CKeyingMaterial& master_key, const CPubKey& pubkey, const std::vector<unsigned char>& crypted_secret, std::string& keydata) const;
    bool EncryptBLSKeyRecords(const CKeyingMaterial& master_key, WalletBatch& batch) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool MigrateLegacyBLSKeys() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool LoadCryptedBLSKeys() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    void ClearBLSKeyCache() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    //! A BLS key of this wallet by its public key alone, as an encrypted wallet knows it before it is unlocked.
    bool LoadBLSPubKeyToMemory(const CPubKey& pubkey, int64_t record_id) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    //! Forget the BLS secrets and keep the public keys: what locking does.
    void ClearBLSSecrets() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

public:
    /**
     * Main wallet lock.
     * This lock protects all the fields added by CWallet.
     */
    mutable RecursiveMutex cs_wallet;

    WalletDatabase& GetDatabase() const override
    {
        assert(static_cast<bool>(m_database));
        return *m_database;
    }

    /**
     * Select a set of coins such that nValueRet >= nTargetValue and at least
     * all coins from coin_control are selected; never select unconfirmed coins if they are not ours
     * param@[out]  setCoinsRet         Populated with inputs including pre-selected inputs from
     *                                  coin_control and Coin Selection if successful.
     * param@[out]  nValueRet           Total value of selected coins including pre-selected ones
     *                                  from coin_control and Coin Selection if successful.
     */
    bool SelectCoins(const std::vector<COutput>& vAvailableCoins, const CAmount& nTargetValue, std::set<CInputCoin>& setCoinsRet, CAmount& nValueRet,
                    const CCoinControl& coin_control, CoinSelectionParams& coin_selection_params, bool& bnb_used) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /** Get a name for this wallet for logging/debugging purposes.
     */
    const std::string& GetName() const { return m_name; }

    /**
     * Get an existing CoinJoin salt. Will attempt to read database (and migrate legacy salts) if
     * nCoinJoinSalt is empty but will skip database read if nCoinJoinSalt is populated.
     * Returns a copy, taken under cs_wallet.
     **/
    uint256 GetCoinJoinSalt();

    /**
     * Write a new CoinJoin salt. This will directly write the new salt value into the wallet database.
     * Ensuring that undesirable behaviour like overwriting the salt of a wallet that already uses CoinJoin
     * is the responsibility of the caller.
     **/
    bool SetCoinJoinSalt(const uint256& cj_salt);

    //! Return false if already mixing or locked for mixing.
    bool StartMixing();
    void StopMixing()
    {
        m_mixing = false;
        ++m_mixing_stops;
    }
    //! How often it was stopped, by whomever: the client, or the wallet itself for a new key pool
    uint64_t MixingStops() const { return m_mixing_stops; }
    bool IsMixing() const { return m_mixing; }

    //! What mixing does, and since when the wallet has finished no mix: its last one, or the start of mixing. The CoinJoin client
    //! writes them, the activity once a second. They are read without a lock, so that the page never waits for the wallet or the client.
    std::atomic<interfaces::CoinJoin::Activity> m_mixing_activity{interfaces::CoinJoin::Activity::NONE};
    std::atomic<int64_t> m_no_mix_since{0};

    // Map from governance object hash to governance object, they are added by gobject_prepare.
    std::map<uint256, Governance::Object> m_gobjects;

    typedef std::map<unsigned int, CMasterKey> MasterKeyMap;
    MasterKeyMap mapMasterKeys;
    unsigned int nMasterKeyMaxID = 0;

    /** Construct wallet with specified name and database implementation. */
    CWallet(interfaces::Chain* chain, interfaces::CoinJoin::Loader* coinjoin_loader, const std::string& name, std::unique_ptr<WalletDatabase> database)
        : fOnlyMixingAllowed(false),
          m_chain(chain),
          m_coinjoin_loader(coinjoin_loader),
          m_name(name),
          m_database(std::move(database))
    {
    }

    ~CWallet()
    {
        // Should not have slots connected at this point.
        assert(NotifyUnload.empty());
    }

    /** Interface to assert chain access */
    bool HaveChain() const { return m_chain ? true : false; }
    bool IsCrypted() const;
    bool IsLocked(bool fForMixing = false) const override;
    bool Lock(bool fForMixing = false);

    void UpdateProgress(const std::string& title, int nProgress) override;

    /** Map from txid to CWalletTx for all transactions this wallet is
     * interested in, including received and sent transactions. */
    std::map<uint256, CWalletTx> mapWallet GUARDED_BY(cs_wallet);

    typedef std::multimap<int64_t, CWalletTx*> TxItems;
    TxItems wtxOrdered;

    int64_t nOrderPosNext GUARDED_BY(cs_wallet) = 0;
    uint64_t nAccountingEntryNumber = 0;

    std::map<CTxDestination, CAddressBookData> m_address_book GUARDED_BY(cs_wallet);
    const CAddressBookData* FindAddressBookEntry(const CTxDestination&, bool allow_change = false) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /** Set of Coins owned by this wallet that we won't try to spend from. A
     * Coin may be locked if it has already been used to fund a transaction
     * that hasn't confirmed yet. We wouldn't consider the Coin spent already,
     * but also shouldn't try to use it again. */
    std::set<COutPoint> setLockedCoins GUARDED_BY(cs_wallet);

    /** The locks of setLockedCoins that a mixing session took and nobody else asked for since, each with the id of its
     *  taking. A session releases only a lock with the id it got, so a lock of the user or of another session stays. */
    std::map<COutPoint, uint64_t> m_mixing_locks GUARDED_BY(cs_wallet);
    uint64_t m_last_mixing_lock_id GUARDED_BY(cs_wallet){0};

    //! Keys of the key pool that are left of the last automatic backup. Mixing, the GUI and calls read and change it at the same time.
    std::atomic<int64_t> nKeysLeftSinceAutoBackup{0};

    /** Registered interfaces::Chain::Notifications handler. */
    std::unique_ptr<interfaces::Handler> m_chain_notifications_handler;

    /** Interface for accessing chain state. */
    interfaces::Chain& chain() const { assert(m_chain); return *m_chain; }

    /** Interface for accessing CoinJoin state. */
    interfaces::CoinJoin::Loader& coinjoin_loader() { assert(m_coinjoin_loader); return *m_coinjoin_loader; }

    const CWalletTx* GetWalletTx(const uint256& hash) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool IsTrusted(const CWalletTx& wtx, std::set<uint256>& trusted_parents) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    //! check whether we support the named feature
    bool CanSupportFeature(enum WalletFeature wf) const override EXCLUSIVE_LOCKS_REQUIRED(cs_wallet) { AssertLockHeld(cs_wallet); return IsFeatureSupported(nWalletVersion, wf); }

    /**
     * populate vCoins with vector of available COutputs.
     */
    void AvailableCoins(std::vector<COutput>& vCoins, const CCoinControl* coinControl = nullptr, const CAmount& nMinimumAmount = 1, const CAmount& nMaximumAmount = MAX_MONEY, const CAmount& nMinimumSumAmount = MAX_MONEY, const uint64_t nMaximumCount = 0) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /**
     * Return list of available coins and locked coins grouped by non-change output address.
     */
    std::map<CTxDestination, std::vector<COutput>> ListCoins() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /**
     * Find non-change parent output.
     */
    const CTxOut& FindNonChangeParentOutput(const CTransaction& tx, int output) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /**
     * Shuffle and select coins until nTargetValue is reached while avoiding
     * small change; This method is stochastic for some inputs and upon
     * completion the coin set and corresponding actual target value is
     * assembled
     * param@[in]   coins           Set of UTXOs to consider. These will be categorized into
     *                              OutputGroups and filtered using eligibility_filter before
     *                              selecting coins.
     * param@[out]  setCoinsRet     Populated with the coins selected if successful.
     * param@[out]  nValueRet       Used to return the total value of selected coins.
     */
    bool SelectCoinsMinConf(const CAmount& nTargetValue, const CoinEligibilityFilter& eligibility_filter, std::vector<COutput> coins, std::set<CInputCoin>& setCoinsRet, CAmount& nValueRet, const CoinSelectionParams& coin_selection_params, bool& bnb_used, CoinType nCoinType = CoinType::ALL_COINS) const;

    // Coin selection
    //! `promised`: also of the coins of a payment that is not sent yet (PromiseCoins)
    bool SelectTxDSInsByDenomination(int nDenom, CAmount nValueMax, std::vector<CTxDSIn>& vecTxDSInRet, bool promised = true);
    bool SelectDenominatedAmounts(CAmount nValueMax, std::set<CAmount>& setAmountsRet) const;
    /** A fully mixed coin of each of these denominations (bits) that can go into a mix of others: it is confirmed, and fully mixed after one more round,
     *  too, whatever its new outpoint is. Only of amounts of which the wallet has no coin to mix, and never one that was promised to a payment, nor any with
     *  descriptors, in a wallet that watches addresses, or in one that avoids used ones. `rounds`: how many the user asks for */
    std::map<int, CTxDSIn> SelectCoinsToHelpWith(int bits, int rounds) const;
    //! A payment was made of these inputs that is not sent yet: the user is asked first, or a command gives it to whoever signs and sends it. No lock is on
    //! them meanwhile. The wallet helps nobody with these coins from then on, until it is loaded again, for it is not told if the payment is dropped.
    void PromiseCoins(const std::vector<CTxIn>& inputs) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    //! The same for one coin, also for one that was set aside to help others with but could not go in: it is left for the user
    void PromiseCoin(const COutPoint& coin, CAmount amount) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet) { m_promised_coins.emplace(coin, amount); }
    bool IsPromised(const COutPoint& coin) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet) { return m_promised_coins.count(coin) > 0; }
    //! Whether one of them would do as a collateral, and is not spent now
    bool IsCollateralPromised() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** The DFCN-scale mixing work (CJ4-B2b): for bits 5, 6 and 7, the sum of the wallet's coins of that amount that are
     *  not fully mixed and are durable mixing candidates (P2PKH, own key, spendable, not locked, an input the node takes
     *  now). No cut: a session's budget is cut where it chooses its queue and at the ready step. */
    std::array<CAmount, 3> GetDfcnScaleMixingWork() const;

    //! How much of this wallet's money is to be mixed, whether the wallet has chosen that, and in how many rounds: by the settings of one moment
    struct MixingTarget {
        CAmount target;
        bool automatic;
        int rounds;
    };
    MixingTarget GetMixingTarget() const;
    //! How many coins of 10000.1, 1000.01 and 100.001 count toward the target of mixing: all that mixing takes or has mixed, those too that are
    //! locked or not confirmed yet. Toward an automatic one not those that the user locked before they were fully mixed.
    std::array<int64_t, 3> CountDfcnScaleCoins(const MixingTarget& target = {}) const;

    std::vector<CompactTallyItem> SelectCoinsGroupedByAddresses(bool fSkipDenominated = true, bool fAnonymizable = true, bool fSkipUnconfirmed = true, int nMaxOupointsPerAddress = -1) const;

    bool HasCollateralInputs(bool fOnlyConfirmed = true) const;
    int  CountInputsWithAmount(CAmount nInputAmount) const;
    //! Whether the outputs of a transaction are the wallet's to mix, now or soon. They are not where it conflicts with the chain, was abandoned, or is somebody else's
    //! payment that has dropped out of the mempool, which may never come. An own transaction will be sent again: the wallet's money is in it.
    bool CountsForMixing(const CWalletTx& wtx) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    // get the CoinJoin chain depth for a given input; a caller that asks about many coins under one cs_wallet lock
    // passes its DfcnScaleRoundsMemo, so the DFCN-scale coins' histories are walked once for all of them (CJ4)
    int GetRealOutpointCoinJoinRounds(const COutPoint& outpoint, int nRounds = 0, DfcnScaleRoundsMemo* dfcn_scale_memo = nullptr) const;
    // respect current settings
    // drop the internal cache to let Get...Rounds recalculate CJ balance from scratch and notify UI
    void ClearCoinJoinRoundsCache();

    bool IsDenominated(const COutPoint& outpoint) const;
    //! Fully mixed by the given number of rounds, or by the one that is set now
    bool IsFullyMixed(const COutPoint& outpoint, DfcnScaleRoundsMemo* dfcn_scale_memo = nullptr, std::optional<int> rounds = std::nullopt) const;
    //! How many of the inputs are fully mixed, all of them by one number of rounds and one salt
    int CountFullyMixed(const std::vector<CTxIn>& inputs) const;

    bool IsSpent(const uint256& hash, unsigned int n) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    // Whether this or any known UTXO with the same single key has been spent.
    bool IsSpentKey(const uint256& hash, unsigned int n) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    void SetSpentKeyState(WalletBatch& batch, const uint256& hash, unsigned int n, bool used, std::set<CTxDestination>& tx_destinations) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    std::vector<OutputGroup> GroupOutputs(const std::vector<COutput>& outputs, bool separate_coins, const CFeeRate& effective_feerate, const CFeeRate& long_term_feerate, const CoinEligibilityFilter& filter, bool positive_only) const;

    void RecalculateMixedCredit(const uint256 hash) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    bool IsLockedCoin(uint256 hash, unsigned int n) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool LockCoin(const COutPoint& output, WalletBatch* batch = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool UnlockCoin(const COutPoint& output, WalletBatch* batch = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool UnlockAllCoins() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** Locks a coin for a mixing session, in memory only, and returns the id of the lock; nothing if the coin is locked. */
    std::optional<uint64_t> LockCoinForMixing(const COutPoint& output) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** Whether the coin still has the lock with this id. */
    bool IsLockedForMixing(const COutPoint& output, uint64_t id) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** Releases the lock with this id, if the coin still has it. */
    void UnlockCoinForMixing(const COutPoint& output, uint64_t id) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    std::vector<COutPoint> ListLockedCoins() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    std::vector<COutPoint> ListProTxCoins() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    std::vector<COutPoint> ListProTxCoins(const std::set<COutPoint>& utxos) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    void LockProTxCoins(const std::set<COutPoint>& utxos, WalletBatch* batch = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /*
     * Rescan abort properties
     */
    void AbortRescan() { fAbortRescan = true; }
    bool IsAbortingRescan() const { return fAbortRescan; }
    bool IsScanning() const { return fScanningWallet; }
    int64_t ScanningDuration() const { return fScanningWallet ? GetTimeMillis() - m_scanning_start : 0; }
    double ScanningProgress() const { return fScanningWallet ? (double) m_scanning_progress : 0; }

    //! Upgrade stored CKeyMetadata objects to store key origin info as KeyOriginInfo
    void UpgradeKeyMetadata() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    //! Upgrade DescriptorCaches
    void UpgradeDescriptorCache() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    bool LoadMinVersion(int nVersion) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet) { AssertLockHeld(cs_wallet); nWalletVersion = nVersion; return true; }

    //! Adds a destination data tuple to the store, without saving it to disk
    void LoadDestData(const CTxDestination& dest, const std::string& key, const std::string& value) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    //! Holds a timestamp at which point the wallet is scheduled (externally) to be relocked. Caller must arrange for actual relocking to occur via Lock().
    int64_t nRelockTime GUARDED_BY(cs_wallet){0};

    // Used to prevent concurrent calls to walletpassphrase RPC.
    Mutex m_unlock_mutex;
    bool Unlock(const SecureString& strWalletPassphrase, bool fForMixingOnly = false, bool accept_no_keys = false);
    //! If the wallet database reports an error for the new record, `error` says so, and the wallet goes on with the record that can be
    //! read back, if there is one. `error` is empty after any other failure, as with a wrong passphrase.
    bool ChangeWalletPassphrase(const SecureString& strOldWalletPassphrase, const SecureString& strNewWalletPassphrase, bilingual_str* error = nullptr);
    bool EncryptWallet(const SecureString& strWalletPassphrase);
    //! The part of EncryptWallet that encrypts the keys, in memory and in the transaction of the batch. False if a key's record
    //! could not be written, or a plaintext one not erased. The wallet in memory then has a master key that is not on disk, and
    //! maybe some keys encrypted with it, so it must not be used any more. Its file keeps it unencrypted if the transaction is
    //! aborted.
    bool EncryptRecords(const CKeyingMaterial& master_key, const CMasterKey& record, WalletBatch& batch) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    void GetKeyBirthTimes(std::map<CKeyID, int64_t> &mapKeyBirth) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    unsigned int ComputeTimeSmart(const CWalletTx& wtx) const;

    /**
     * Increment the next transaction order id
     * @return next transaction order id
     */
    int64_t IncOrderPosNext(WalletBatch *batch = nullptr) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    DBErrors ReorderTransactions();

    void MarkDirty();
    /** How many times MarkDirty() dropped the transactions' cached amounts: a balance read before the last one can be old. */
    uint64_t GetDirtyCount() const { return m_dirty_count; }

    //! Callback for updating transaction metadata in mapWallet.
    //!
    //! @param wtx - reference to mapWallet transaction to update
    //! @param new_tx - true if wtx is newly inserted, false if it previously existed
    //!
    //! @return true if wtx is changed and needs to be saved to disk, otherwise false
    using UpdateWalletTxFn = std::function<bool(CWalletTx& wtx, bool new_tx)>;

    CWalletTx* AddToWallet(CTransactionRef tx, const CWalletTx::Confirmation& confirm, const UpdateWalletTxFn& update_wtx=nullptr, bool fFlushOnClose=true);
    bool LoadToWallet(const uint256& hash, const UpdateWalletTxFn& fill_wtx) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    void transactionAddedToMempool(const CTransactionRef& tx, int64_t nAcceptTime, uint64_t mempool_sequence) override;
    void blockConnected(const CBlock& block, int height) override;
    void blockDisconnected(const CBlock& block, int height) override;
    void updatedBlockTip() override;
    int64_t RescanFromTime(int64_t startTime, const WalletRescanReserver& reserver, bool update);

    struct ScanResult {
        enum { SUCCESS, FAILURE, USER_ABORT } status = SUCCESS;

        //! Hash and height of most recent block that was successfully scanned.
        //! Unset if no blocks were scanned due to read errors or the chain
        //! being empty.
        uint256 last_scanned_block;
        std::optional<int> last_scanned_height;

        //! Height of the most recent block that could not be scanned due to
        //! read errors or pruning, or whose transactions could not all be
        //! written to the wallet database. Will be set if status is FAILURE,
        //! unset if status is SUCCESS, and may or may not be set if status is
        //! USER_ABORT.
        uint256 last_failed_block;
    };
    ScanResult ScanForWalletTransactions(const uint256& start_block, int start_height, std::optional<int> max_height, const WalletRescanReserver& reserver, bool fUpdate);
    void transactionRemovedFromMempool(const CTransactionRef& tx, MemPoolRemovalReason reason, uint64_t mempool_sequence) override;
    void ReacceptWalletTransactions() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    void ResendWalletTransactions();
    void AbandonOrphanedCoinstakes();
    struct Balance {
        CAmount m_mine_trusted{0};           //!< Trusted, at depth=GetBalance.min_depth or more
        CAmount m_mine_untrusted_pending{0}; //!< Untrusted, but in mempool (pending)
        CAmount m_mine_immature{0};          //!< Immature generated coins in the main chain -- coinstakes as well as coinbases, since consensus holds both back
        CAmount m_watchonly_trusted{0};
        CAmount m_watchonly_untrusted_pending{0};
        CAmount m_watchonly_immature{0};
        CAmount m_anonymized{0};             //!< Fully mixed coins of the five v23.0.0 amounts
        CAmount m_denominated_trusted{0};
        CAmount m_denominated_untrusted_pending{0};
    };
    /** CJ4: the DFCN-scale coins are never part of the figures of mixing. A caller that shows or guards them
     *  asks for them through `dfcn_scale_anonymized` (fully mixed, with `coinControl`'s selection, as m_anonymized) or
     *  `dfcn_scale_denominated` (all, mixed or not), filled in the same walk under the same lock; zero while CoinJoin is
     *  disabled, as the mixing fields. A caller that asks for neither gets no DFCN-scale work. */
    Balance GetBalance(const int min_depth = 0, const bool avoid_reuse = true, const bool fAddLocked = false, const CCoinControl* coinControl = nullptr,
                       CAmount* dfcn_scale_anonymized = nullptr, CAmount* dfcn_scale_denominated = nullptr) const;

    CAmount GetAnonymizableBalance(bool fSkipDenominated = false, bool fSkipUnconfirmed = true) const;
    /** Whether the mixing client may mix the DFCN-scale amounts on the tip that the wallet has seen, and make coins of them (U). */
    bool IsDfcnScaleMixingOpen() const;
    /** The mixing target that this wallet chooses by its balance: also by what is immature in it, but not by coins that are locked, by the user
     *  or as the collateral of a masternode. Those that a mixing session has locked count. */
    CAmount GetAutomaticMixingTarget() const;
    /** What the progress of mixing shows; but for the target, zero while CoinJoin is disabled. The coins of the DFCN-scale
     *  amounts are mixed whatever the target is, so they are kept apart from those of the five small amounts. Of
     *  them only those count that are fully mixed or that mixing takes: not one that the user locked before, nor one that
     *  this wallet cannot mix, which GetAnonymizableBalance counts as ordinary funds. */
    struct MixingProgress {
        CAmount m_normalized{0};            //! small coins, each counted by its share of the rounds the user asks for
        CAmount m_dfcn_scale{0};            //! DFCN-scale coins
        CAmount m_dfcn_scale_normalized{0}; //! the same by their rounds
        CAmount m_dfcn_scale_mixed{0};      //! the fully mixed ones of them
        float m_average_rounds{0};          //! of all these coins, small ones too
        CAmount m_target{0};                //! how much the user wants to be mixed
        bool m_automatic_target{false};     //! whether the wallet has chosen that by its balance
        CAmount m_small_target{0};          //! the part of it for small coins: where the wallet makes DFCN-scale coins, too, what those leave
        CAmount m_large_part{0};            //! what DFCN-scale coins that are mixed or that mixing takes are of the other part
    };
    MixingProgress GetMixingProgress() const;

    bool GetBudgetSystemCollateralTX(CTransactionRef& tx, uint256 hash, CAmount amount, const COutPoint& outpoint=COutPoint()/*defaults null*/);
    CAmount GetAvailableBalance(const CCoinControl* coinControl = nullptr) const;

    /**
     * Insert additional inputs into the transaction by
     * calling CreateTransaction();
     */
    bool FundTransaction(CMutableTransaction& tx, CAmount& nFeeRet, int& nChangePosInOut, bilingual_str& error, bool lockUnspents, const std::set<int>& setSubtractFeeFromOutputs, CCoinControl);
    /** Fetch the inputs and sign with SIGHASH_ALL. */
    bool SignTransaction(CMutableTransaction& tx) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** Sign the tx given the input coins and sighash. */
    bool SignTransaction(CMutableTransaction& tx, const std::map<COutPoint, Coin>& coins, int sighash, std::map<int, bilingual_str>& input_errors) const;
    SigningResult SignMessage(const std::string& message, const PKHash& pkhash, std::string& str_sig) const;
    /** Sign the payload of special transaction.
      * Because wallet is not aware about special transactions entity,
      * but it should work for any its type, we pass there directly a hash of payload.
      */
    bool SignSpecialTxPayload(const uint256& hash, const CKeyID& keyid, std::vector<unsigned char>& vchSig) const;

    /**
     * Fills out a PSBT with information from the wallet. Fills in UTXOs if we have
     * them. Tries to sign if sign=true. Sets `complete` if the PSBT is now complete
     * (i.e. has all required signatures or signature-parts, and is ready to
     * finalize.) Sets `error` and returns false if something goes wrong.
     *
     * @param[in]  psbtx PartiallySignedTransaction to fill in
     * @param[out] complete indicates whether the PSBT is now complete
     * @param[in]  sighash_type the sighash type to use when signing (if PSBT does not specify)
     * @param[in]  sign whether to sign or not
     * @param[in]  bip32derivs whether to fill in bip32 derivation information if available
     * @param[out] n_signed the number of inputs signed by this wallet
     * @param[in] finalize whether to create the final scriptSig
     * return error
     */
    [[nodiscard]] TransactionError FillPSBT(PartiallySignedTransaction& psbtx,
                  bool& complete,
                  int sighash_type = 1 /* SIGHASH_ALL */,
                  bool sign = true,
                  bool bip32derivs = true,
                  size_t* n_signed = nullptr,
                  bool finalize = true) const;

    /**
       Proof of Stake Variables
     */
    CAmount nReserveBalance{0};
    //! The size a coinstake lays its credit out in (-staketarget). Zero lets
    //! the wallet derive it from the network's stake weight: StakeTargetSize.
    CAmount m_stake_target{0};
    //! -stakecombinescope: true (wallet) combines outputs of any of this
    //! wallet's keys, which links their addresses; false (key, the default)
    //! only the winning key's.
    bool m_stake_combine_wallet{false};
    //! Whether a winning coinstake also spends small outputs of this wallet
    //! (-stakecombine); never a CoinJoin denomination or collateral amount.
    bool m_stake_combine{DEFAULT_STAKE_COMBINE};
    int64_t nLastCoinStakeSearchTime{0};
    std::atomic<int> m_is_staking{NOT_STAKING};

    /**
     * Create a new transaction paying the recipients with a set of coins
     * selected by SelectCoins(); Also create the change output, when needed
     * @note passing nChangePosInOut as -1 will result in setting a random position
     */
    bool CreateTransaction(const std::vector<CRecipient>& vecSend, CTransactionRef& tx, CAmount& nFeeRet, int& nChangePosInOut, bilingual_str& error, const CCoinControl& coin_control, FeeCalculation& fee_calc_out, bool sign = true, int nExtraPayloadSize = 0);
    /** For an amount that is being typed, to be paid by fully mixed coins without change: if they are enough for it but do not make it up, the round
     *  amounts near it that they do, below and above, 0 where there is none. Otherwise, and where that is not certain, both are 0. It is certain only if no
     *  sum of all these coins does, those that are locked or not confirmed among them. The amounts are of the others.
     *  This goes by the wallet's own records, tries no payment and asks the node only for a setting, without a lock: the thread of the user interface must not wait. */
    std::pair<CAmount, CAmount> MixedAmountsInstead(const CRecipient& recipient, const CFeeRate& rate) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    //! Result of recording and optionally submitting a transaction. REFUSED: it was a payment from mixed coins with a fee above the limit of all others,
    //! and the node was not asked: it could not be saved, and counts as abandoned, or the wallet has it already or lacks the transaction of one of its coins,
    //! and nothing was recorded.
    enum class CommitResult { RECORDED, SUBMITTED, REJECTED, UNKNOWN, REFUSED };

    /**
     * Submit the transaction to the node's mempool and then relay to peers.
     * Should be called after CreateTransaction unless you want to abort
     * broadcasting the transaction.
     *
     * @param[in] tx The transaction to be broadcast.
     * @param[in] mapValue key-values to be set on the transaction.
     * @param[in] orderForm BIP 70 / BIP 21 order form details to be set on the transaction.
     * @param[out] refused what to tell the user, if it is REFUSED, or if it is REJECTED and has a fee with which the wallet does not send it again.
     */
    CommitResult CommitTransaction(CTransactionRef tx, mapValue_t mapValue, std::vector<std::pair<std::string, std::string>> orderForm, bilingual_str* refused = nullptr);

    bool DummySignTx(CMutableTransaction &txNew, const std::set<CTxOut> &txouts, bool use_max_sig = false) const
    {
        std::vector<CTxOut> v_txouts(txouts.size());
        std::copy(txouts.begin(), txouts.end(), v_txouts.begin());
        return DummySignTx(txNew, v_txouts, use_max_sig);
    }
    bool DummySignTx(CMutableTransaction &txNew, const std::vector<CTxOut> &txouts, bool use_max_sig = false) const;
    bool DummySignInput(CTxIn &tx_in, const CTxOut &txout, bool use_max_sig = false) const;

    bool ImportScripts(const std::set<CScript> scripts, int64_t timestamp) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool ImportPrivKeys(const std::map<CKeyID, CKey>& privkey_map, const int64_t timestamp) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool ImportPubKeys(const std::vector<CKeyID>& ordered_pubkeys, const std::map<CKeyID, CPubKey>& pubkey_map, const std::map<CKeyID, std::pair<CPubKey, KeyOriginInfo>>& key_origins, const bool add_keypool, const bool internal, const int64_t timestamp) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool ImportScriptPubKeys(const std::string& label, const std::set<CScript>& script_pub_keys, const bool have_solving_data, const bool apply_label, const int64_t timestamp) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    CFeeRate m_pay_tx_fee{DEFAULT_PAY_TX_FEE};
    unsigned int m_confirm_target{DEFAULT_TX_CONFIRM_TARGET};
    /** Allow Coin Selection to pick unconfirmed UTXOs that were sent from our own wallet if it
     * cannot fund the transaction otherwise. */
    bool m_spend_zero_conf_change{DEFAULT_SPEND_ZEROCONF_CHANGE};
    bool m_allow_fallback_fee{true}; //!< will be false if -fallbackfee=0
    CFeeRate m_min_fee{DEFAULT_TRANSACTION_MINFEE}; //!< Override with -mintxfee
    /**
     * If fee estimation does not have enough data to provide estimates, use this fee instead.
     * Has no effect if not using fee estimation
     * Override with -fallbackfee
     */
    CFeeRate m_fallback_fee{DEFAULT_FALLBACK_FEE};

     /** If the cost to spend a change output at this feerate is greater than the value of the
      * output itself, just drop it to fees. */
    CFeeRate m_discard_rate{DEFAULT_DISCARD_FEE};

    /** The maximum fee amount we're willing to pay to prioritize partial spend avoidance. */
    CAmount m_max_aps_fee{DEFAULT_MAX_AVOIDPARTIALSPEND_FEE}; //!< note: this is absolute fee, not fee rate
    /** Absolute maximum transaction fee (in satoshis) used by default for the wallet */
    CAmount m_default_max_tx_fee{DEFAULT_TRANSACTION_MAXFEE};
    CAmount m_max_mixed_surplus{DEFAULT_MAX_MIXED_SURPLUS};
    //! The most that the fee of a payment can be, of one from fully mixed coins only or of another. Whoever sends it later has the limit of all others: this
    //! wallet, too, and so it is that one with -walletbroadcast=0, or where another wallet signs.
    CAmount GetMaxTxFee(bool mixed) const
    {
        return m_default_max_tx_fee + (mixed && fBroadcastTransactions && !IsWalletFlagSet(WALLET_FLAG_DISABLE_PRIVATE_KEYS) ? m_max_mixed_surplus : 0);
    }
    //! The same for a payment of this much from fully mixed coins only
    CAmount GetMaxMixedFee(CAmount paid) const { return std::min(GetMaxTxFee(/*mixed=*/true), m_default_max_tx_fee + paid / 100); }

    size_t KeypoolCountExternalKeys() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool TopUpKeyPool(unsigned int kpSize = 0);

    int64_t GetOldestKeyPoolTime() const;

    std::set<std::set<CTxDestination>> GetAddressGroupings() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    std::map<CTxDestination, CAmount> GetAddressBalances() const;

    std::set<CTxDestination> GetLabelAddresses(const std::string& label) const;

    /**
     * Marks all outputs in each one of the destinations dirty, so their cache is
     * reset and does not return outdated information.
     */
    void MarkDestinationsDirty(const std::set<CTxDestination>& destinations) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    bool GetNewDestination(const std::string label, CTxDestination& dest, bilingual_str& error);
    bool GetNewChangeDestination(CTxDestination& dest, bilingual_str& error);

    isminetype IsMine(const CTxDestination& dest) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    isminetype IsMine(const CScript& script) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    isminetype IsMine(const CTxIn& txin) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /**
     * Returns amount of debit if the input matches the
     * filter, otherwise returns 0
     */
    CAmount GetDebit(const CTxIn& txin, const isminefilter& filter) const;
    isminetype IsMine(const CTxOut& txout) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    CAmount GetCredit(const CTxOut& txout, const isminefilter& filter) const;
    bool IsChange(const CTxOut& txout) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool IsChange(const CScript& script) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    CAmount GetChange(const CTxOut& txout) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool IsMine(const CTransaction& tx) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** should probably be renamed to IsRelevantToMe */
    bool IsFromMe(const CTransaction& tx) const;
    CAmount GetDebit(const CTransaction& tx, const isminefilter& filter) const;
    /** Returns whether all of the inputs match the filter */
    bool IsAllFromMe(const CTransaction& tx, const isminefilter& filter) const;
    CAmount GetCredit(const CTransaction& tx, const isminefilter& filter) const;
    CAmount GetChange(const CTransaction& tx) const;
    void chainStateFlushed(const CBlockLocator& loc) override;

    DBErrors LoadWallet();
    void AutoLockMasternodeCollaterals();
    DBErrors ZapSelectTx(std::vector<uint256>& vHashIn, std::vector<uint256>& vHashOut) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    bool SetAddressBook(const CTxDestination& address, const std::string& strName, const std::string& purpose);

    bool DelAddressBook(const CTxDestination& address);

    bool IsAddressUsed(const CTxDestination& dest) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool SetAddressUsed(WalletBatch& batch, const CTxDestination& dest, bool used) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    //! Whether `script` pays an address kept out of staking. A pay-to-pubkey output and the
    //! pay-to-pubkey-hash address of its key are one address here (ExtractDestination).
    bool IsStakingExcluded(const CScript& script) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    //! Keeps `dest` out of staking, or lets it stake again, and stores that in the wallet.
    bool SetStakingExcluded(const CTxDestination& dest, bool excluded) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    std::set<CTxDestination> GetStakingExclusions() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    std::vector<std::string> GetAddressReceiveRequests() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    bool SetAddressReceiveRequest(WalletBatch& batch, const CTxDestination& dest, const std::string& id, const std::string& value) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    unsigned int GetKeyPoolSize() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    //! signify that a particular wallet feature is now used.
    void SetMinVersion(enum WalletFeature, WalletBatch* batch_in = nullptr) override;

    //! get the current wallet format (the oldest client version guaranteed to understand this wallet)
    int GetVersion() const { LOCK(cs_wallet); return nWalletVersion; }

    //! Get wallet transactions that conflict with given transaction (spend same outputs)
    std::set<uint256> GetConflicts(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    //! Check if a given transaction has any of its outputs spent by another transaction in the wallet
    bool HasWalletSpend(const uint256& txid) const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    //! Flush wallet (bitdb flush)
    void Flush();

    //! Close wallet database
    void Close();

    /** Wallet is about to be unloaded */
    boost::signals2::signal<void ()> NotifyUnload;

    /**
     * Address book entry changed.
     * @note called without lock cs_wallet held.
     */
    boost::signals2::signal<void(const CTxDestination& address,
                                 const std::string& label, bool isMine,
                                 const std::string& purpose, ChangeType status)>
        NotifyAddressBookChanged;

    /**
     * Wallet transaction added, removed or updated.
     * @note called with lock cs_wallet held.
     */
    boost::signals2::signal<void(const uint256& hashTx, ChangeType status)> NotifyTransactionChanged;

    /** Show progress e.g. for rescan */
    boost::signals2::signal<void (const std::string &title, int nProgress)> ShowProgress;

    /** Watch-only address added */
    boost::signals2::signal<void (bool fHaveWatchOnly)> NotifyWatchonlyChanged;

    /** Keypool has new keys */
    boost::signals2::signal<void ()> NotifyCanGetAddressesChanged;

    /** IS-lock received */
    boost::signals2::signal<void ()> NotifyISLockReceived;

    /** ChainLock received */
    boost::signals2::signal<void (int height)> NotifyChainLockReceived;

    /**
     * Wallet status (encrypted, locked) changed.
     * Note: Called without locks held.
     */
    boost::signals2::signal<void (CWallet* wallet)> NotifyStatusChanged;

    /** Inquire whether this wallet broadcasts transactions. */
    bool GetBroadcastTransactions() const { return fBroadcastTransactions; }
    /** Set whether this wallet broadcasts transactions. */
    void SetBroadcastTransactions(bool broadcast) { fBroadcastTransactions = broadcast; }

    /** Return whether transaction can be abandoned */
    bool TransactionCanBeAbandoned(const uint256& hashTx) const;

    /** Return whether transaction can be resent */
    bool TransactionCanBeResent(const uint256& hashTx) const;

    /* Mark a transaction (and it in-wallet descendants) as abandoned so its inputs may be respent. */
    bool AbandonTransaction(const uint256& hashTx);

    /* Resend a transaction */
    bool ResendTransaction(const uint256& hashTx);

    /* Initializes the wallet, returns a new CWallet instance or a null pointer in case of an error */
    //! A new legacy HD chain is made from hd_args, which the caller has checked (NewHDChainArgs::Error), or from the
    //! arguments read and checked here without them.
    static std::shared_ptr<CWallet> Create(interfaces::Chain* chain, interfaces::CoinJoin::Loader* coinjoin_loader, const std::string& name, std::unique_ptr<WalletDatabase> database, uint64_t wallet_creation_flags, bilingual_str& error, std::vector<bilingual_str>& warnings, const std::optional<NewHDChainArgs>& hd_args = std::nullopt);

    /**
     * Wallet post-init setup
     * Gives the wallet a chance to register repetitive tasks and complete post-init tasks
     */
    void postInitProcess();

    /* AutoBackup functionality */
    static bool InitAutoBackup();
    //! What the file system throws on the way is a warning too, not a reason to stop loading or creating the wallet.
    //! `made`, if given, tells whether there is a new backup: false is returned for one that is made, too, if there is
    //! something to warn of. With `in_use`, an open wallet whose database something else uses is not backed up, and `in_use`
    //! is true, else false: the user of the database, as a rescan, may wait for cs_wallet, which the copy holds.
    //! `early` is for one of an open wallet that is not due yet: its name has the seconds, too, so it is no other one's file. None is made of a locked
    //! wallet, whose backup turns mixing off for all.
    bool AutoBackupWallet(const fs::path& wallet_path, bilingual_str& error_string, std::vector<bilingual_str>& warnings, bool* made = nullptr, bool* in_use = nullptr, bool early = false);

    bool BackupWallet(const std::string& strDest) const;

    /**
     * HD Wallet Functions
     */

    /* Returns true if HD is enabled */
    bool IsHDEnabled() const;

    // TODO: move it to scriptpubkeyman
    /* Generates a new HD chain */
    bool GenerateNewHDChain(const SecureString& secureMnemonic, const SecureString& secureMnemonicPassphrase, const SecureString& secureWalletPassphrase = "");

    /* Returns true if the wallet can give out new addresses. This means it has keys in the keypool or can generate new keys */
    bool CanGetAddresses(bool internal = false) const;

    void notifyTransactionLock(const CTransactionRef &tx, const std::shared_ptr<const llmq::CInstantSendLock>& islock) override;
    void notifyChainLock(const CBlockIndex* pindexChainLock, const std::shared_ptr<const llmq::CChainLockSig>& clsig) override;

    /** Load a CGovernanceObject into m_gobjects. */
    bool LoadGovernanceObject(const Governance::Object& obj) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** Store a CGovernanceObject in the wallet database. This should only be used by governance objects that are created by this wallet via `gobject prepare`. */
    bool WriteGovernanceObject(const Governance::Object& obj) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);
    /** Returns a vector containing pointers to the governance objects in m_gobjects */
    std::vector<const Governance::Object*> GetGovernanceObjects() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    /**
     * Blocks until the wallet state is up-to-date to /at least/ the current
     * chain at the time this function is entered
     * Obviously holding cs_main/cs_wallet when going into this call may cause
     * deadlock
     */
    void BlockUntilSyncedToCurrentChain() const LOCKS_EXCLUDED(::cs_main) EXCLUSIVE_LOCKS_REQUIRED(!cs_wallet);

    /** set a single wallet flag */
    void SetWalletFlag(uint64_t flags);

    /** Unsets a single wallet flag */
    void UnsetWalletFlag(uint64_t flag);

    /** check if a certain wallet flag is set */
    bool IsWalletFlagSet(uint64_t flag) const override;

    /** overwrite all flags by the given uint64_t
       returns false if unknown, non-tolerable flags are present */
    bool AddWalletFlags(uint64_t flags);
    /** Loads the flags into the wallet. (used by LoadWallet) */
    bool LoadWalletFlags(uint64_t flags);

    /** Determine if we are a legacy wallet */
    bool IsLegacy() const;

    /** Returns a bracketed wallet name for displaying in logs, will return [default wallet] if the wallet has no name */
    const std::string GetDisplayName() const override {
        std::string wallet_name = GetName().length() == 0 ? "default wallet" : GetName();
        return strprintf("[%s]", wallet_name);
    };

    /** Prepends the wallet name in logging output to ease debugging in multi-wallet use cases */
    template<typename... Params>
    void WalletLogPrintf(std::string fmt, Params... parameters) const {
        LogPrintf(("%s " + fmt).c_str(), GetDisplayName(), parameters...);
    };

    /** Upgrade the wallet */
    bool UpgradeWallet(int version, bilingual_str& error);

    /** Upgrade non-HD wallet to HD wallet */
    bool UpgradeToHD(const SecureString& secureMnemonic, const SecureString& secureMnemonicPassphrase, const SecureString& secureWalletPassphrase, bilingual_str& error);

    //! Returns all unique ScriptPubKeyMans in m_internal_spk_managers and m_external_spk_managers
    std::set<ScriptPubKeyMan*> GetActiveScriptPubKeyMans() const;

    //! Returns all unique ScriptPubKeyMans
    std::set<ScriptPubKeyMan*> GetAllScriptPubKeyMans() const;

    //! Get the ScriptPubKeyMan for internal/external chain.
    ScriptPubKeyMan* GetScriptPubKeyMan(bool internal) const;

    //! Get the ScriptPubKeyMan for a script
    ScriptPubKeyMan* GetScriptPubKeyMan(const CScript& script) const;
    //! Get the ScriptPubKeyMan by id
    ScriptPubKeyMan* GetScriptPubKeyMan(const uint256& id) const;

    //! Get all of the ScriptPubKeyMans for a script given additional information in sigdata (populated by e.g. a psbt)
    std::set<ScriptPubKeyMan*> GetScriptPubKeyMans(const CScript& script, SignatureData& sigdata) const;

    //! Get the SigningProvider for a script
    std::unique_ptr<SigningProvider> GetSolvingProvider(const CScript& script) const;
    std::unique_ptr<SigningProvider> GetSolvingProvider(const CScript& script, SignatureData& sigdata) const;

    //! Get the LegacyScriptPubKeyMan which is used for all types, internal, and external.
    LegacyScriptPubKeyMan* GetLegacyScriptPubKeyMan() const;
    LegacyScriptPubKeyMan* GetOrCreateLegacyScriptPubKeyMan();

    //! Make a LegacyScriptPubKeyMan and set it for all types, internal, and external.
    void SetupLegacyScriptPubKeyMan();

    bool WithEncryptionKey(std::function<bool (const CKeyingMaterial&)> cb) const override;

    bool HasEncryptionKeys() const override;

    /** Get last block processed height */
    int GetLastBlockHeight() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet)
    {
        AssertLockHeld(cs_wallet);
        assert(m_last_block_processed_height >= 0);
        return m_last_block_processed_height;
    };
    uint256 GetLastBlockHash() const EXCLUSIVE_LOCKS_REQUIRED(cs_wallet)
    {
        AssertLockHeld(cs_wallet);
        assert(m_last_block_processed_height >= 0);
        return m_last_block_processed;
    }
    /** Set last block processed height, currently only use in unit test */
    void SetLastBlockProcessed(int block_height, uint256 block_hash) EXCLUSIVE_LOCKS_REQUIRED(cs_wallet)
    {
        AssertLockHeld(cs_wallet);
        if (block_height < m_last_block_processed_height) m_rescan_coinstakes = true;
        m_last_block_processed_height = block_height;
        m_last_block_processed = block_hash;
    };

    //! Connect the signals from ScriptPubKeyMans to the signals in CWallet
    void ConnectScriptPubKeyManNotifiers();

    //! Instantiate a descriptor ScriptPubKeyMan from the WalletDescriptor and load it
    void LoadDescriptorScriptPubKeyMan(uint256 id, WalletDescriptor& desc);

    //! Adds the active ScriptPubKeyMan for the specified type and internal. Writes it to the wallet file
    //! @param[in] id The unique id for the ScriptPubKeyMan
    //! @param[in] internal Whether this ScriptPubKeyMan provides change addresses
    void AddActiveScriptPubKeyMan(uint256 id, bool internal);

    //! Loads an active ScriptPubKeyMan for the specified type and internal. (used by LoadWallet)
    //! @param[in] id The unique id for the ScriptPubKeyMan
    //! @param[in] internal Whether this ScriptPubKeyMan provides change addresses
    void LoadActiveScriptPubKeyMan(uint256 id, bool internal);

    //! Remove specified ScriptPubKeyMan from set of active SPK managers. Writes the change to the wallet file.
    //! @param[in] id The unique id for the ScriptPubKeyMan
    //! @param[in] internal Whether this ScriptPubKeyMan provides change addresses
    void DeactivateScriptPubKeyMan(uint256 id, bool internal);

    //! Create new DescriptorScriptPubKeyMans and add them to the wallet
    void SetupDescriptorScriptPubKeyMans() EXCLUSIVE_LOCKS_REQUIRED(cs_wallet);

    //! Return the DescriptorScriptPubKeyMan for a WalletDescriptor if it is already in the wallet
    DescriptorScriptPubKeyMan* GetDescriptorScriptPubKeyMan(const WalletDescriptor& desc) const;

    //! Add a descriptor to the wallet, return a ScriptPubKeyMan & associated output type
    ScriptPubKeyMan* AddWalletDescriptor(WalletDescriptor& desc, const FlatSigningProvider& signing_provider, const std::string& label, bool internal);

    //! BLS Key Functions
    bool WriteToBLSWallet(const std::string& keydata);
    std::map<unsigned int, std::string> GetBLSAddresses();
    std::vector<BlsWalletEntry> GetBLSKeypairs();
    bool IsSolvableBLS(CScript& scriptPubKey);
    bool GetBLSKey(const CKeyID& keyID, CKey& key);
    //! This wallet's own BLS signing keys; empty while an encrypted wallet is locked.
    FlatSigningProvider GetBLSSigningProvider() const;
    bool BLSWalletInit();
    CScript GenerateNewBLSChangeAddress();
    bool ContainsExistingBLSPrivKey(std::string& rpcBlsKey);
};

/**
 * Called periodically by the schedule thread. Prompts individual wallets to resend
 * their transactions. Actual rebroadcast schedule is managed by the wallets themselves.
 */
void MaybeResendWalletTxs();

/** RAII object to check and reserve a wallet rescan */
class WalletRescanReserver
{
private:
    CWallet& m_wallet;
    bool m_could_reserve;
public:
    explicit WalletRescanReserver(CWallet& w) : m_wallet(w), m_could_reserve(false) {}

    bool reserve()
    {
        assert(!m_could_reserve);
        if (m_wallet.fScanningWallet.exchange(true)) {
            return false;
        }
        m_wallet.m_scanning_start = GetTimeMillis();
        m_wallet.m_scanning_progress = 0;
        m_wallet.fAbortRescan = false;
        m_could_reserve = true;
        return true;
    }

    bool isReserved() const
    {
        return (m_could_reserve && m_wallet.fScanningWallet);
    }

    ~WalletRescanReserver()
    {
        if (m_could_reserve) {
            m_wallet.fScanningWallet = false;
        }
    }

};

/** Calculate the size of the transaction assuming all signatures are max size
* Use DummySignatureCreator, which inserts 71 byte signatures everywhere.
* NOTE: this requires that all inputs must be in mapWallet (eg the tx should
* be IsAllFromMe). */
int64_t CalculateMaximumSignedTxSize(const CTransaction &tx, const CWallet *wallet, bool use_max_sig = false) EXCLUSIVE_LOCKS_REQUIRED(wallet->cs_wallet);
int64_t CalculateMaximumSignedTxSize(const CTransaction &tx, const CWallet *wallet, const std::vector<CTxOut>& txouts, bool use_max_sig = false);

//! Add wallet name to persistent configuration so it will be loaded on startup.
bool AddWalletSetting(interfaces::Chain& chain, const std::string& wallet_name);

//! Remove wallet name from persistent configuration so it will not be loaded on startup.
bool RemoveWalletSetting(interfaces::Chain& chain, const std::string& wallet_name);

#endif // BITCOIN_WALLET_WALLET_H
