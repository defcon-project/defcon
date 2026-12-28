// Copyright (c) 2018-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <base58.h>
#include <bls/bls.h>
#include <chainparams.h>
#include <consensus/validation.h>
#include <core_io.h>
#include <deploymentstatus.h>
#include <evo/chainhelper.h>
#include <evo/deterministicmns.h>
#include <evo/dmn_types.h>
#include <evo/pose_service_manager.h>
#include <evo/pose_service_faults.h>
#include <hash.h>
#include <evo/pose_service_sentinels.h>
#include <evo/pose_service_metrics.h>
#include <evo/providertx.h>
#include <evo/simplifiedmns.h>
#include <evo/specialtx.h>
#include <evo/specialtxman.h>
#include <index/txindex.h>
#include <llmq/blockprocessor.h>
#include <llmq/context.h>
#include <masternode/meta.h>
#include <messagesigner.h>
#include <netbase.h>
#include <node/context.h>
#include <rpc/blockchain.h>
#include <rpc/server.h>
#include <rpc/server_util.h>
#include <rpc/util.h>
#include <util/check.h>
#include <policy/feerate.h>
#include <util/moneystr.h>
#include <util/translation.h>
#include <validation.h>

#ifdef ENABLE_WALLET
#include <wallet/coincontrol.h>
#include <wallet/rpcwallet.h>
#include <wallet/wallet.h>
#endif//ENABLE_WALLET

#ifdef ENABLE_WALLET
extern RPCHelpMan signrawtransaction();
extern RPCHelpMan sendrawtransaction();
#else
class CWallet;
#endif//ENABLE_WALLET

static RPCArg GetRpcArg(const std::string& strParamName)
{
    static const std::map<std::string, RPCArg> mapParamHelp = {
        {"collateralAddress",
            {"collateralAddress", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The DeFCoN address to send the collateral to."}
        },
        {"collateralHash",
            {"collateralHash", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The collateral transaction hash."}
        },
        {"collateralIndex",
            {"collateralIndex", RPCArg::Type::NUM, RPCArg::Optional::NO,
                "The collateral transaction output index."}
        },
        {"feeSourceAddress",
            {"feeSourceAddress", RPCArg::Type::STR, RPCArg::Default{""},
                "If specified wallet will only use coins from this address to fund ProTx.\n"
                "If not specified, payoutAddress is the one that is going to be used.\n"
                "The private key belonging to this address must be known in your wallet."}
        },
        {"fundAddress",
            {"fundAddress", RPCArg::Type::STR, RPCArg::Default{""},
                "If specified wallet will only use coins from this address to fund ProTx.\n"
                "If not specified, payoutAddress is the one that is going to be used.\n"
                "The private key belonging to this address must be known in your wallet."}
        },
        {"ipAndPort",
            {"ipAndPort", RPCArg::Type::STR, RPCArg::Optional::NO,
                "IP and port in the form \"IP:PORT\". Must be unique on the network.\n"
                "Can be set to an empty string, which will require a ProUpServTx afterwards."}
        },
        {"ipAndPort_update",
            {"ipAndPort", RPCArg::Type::STR, RPCArg::Optional::NO,
                "IP and port in the form \"IP:PORT\". Must be unique on the network."}
        },
        {"operatorKey",
            {"operatorKey", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The operator BLS private key associated with the\n"
                "registered operator public key."}
        },
        {"operatorPayoutAddress",
            {"operatorPayoutAddress", RPCArg::Type::STR, RPCArg::Default{""},
                "The address used for operator reward payments.\n"
                "Only allowed when the ProRegTx had a non-zero operatorReward value.\n"
                "If set to an empty string, the currently active payout address is reused."}
        },
        {"operatorPubKey_register",
            {"operatorPubKey", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The operator BLS public key in the basic scheme, which the chain takes once V19 is active.\n"
                "The BLS private key does not have to be known.\n"
                "It has to match the BLS private key which is later used when operating the masternode."}
        },
        {"operatorPubKey_register_legacy",
            {"operatorPubKey", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The operator BLS public key in legacy scheme. The BLS private key does not have to be known.\n"
                "It has to match the BLS private key which is later used when operating the masternode.\n"
                "A key shown in the basic scheme (the default of \"bls generate\" and \"bls fromsecret\") can be read here as\n"
                "a different key: take the legacy one from \"bls fromsecret <secret> true\".\n"}
        },
        {"operatorPubKey_update",
            {"operatorPubKey", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The operator BLS public key in the basic scheme, which the chain takes once V19 is active.\n"
                "The BLS private key does not have to be known.\n"
                "It has to match the BLS private key which is later used when operating the masternode.\n"
                "If set to an empty string, the currently active operator BLS public key is reused; this command does that only\n"
                "for a key of the basic scheme."}
        },
        {"operatorPubKey_update_legacy",
            {"operatorPubKey", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The operator BLS public key in legacy scheme. The BLS private key does not have to be known.\n"
                "It has to match the BLS private key which is later used when operating the masternode.\n"
                "A key shown in the basic scheme (the default of \"bls generate\" and \"bls fromsecret\") can be read here as\n"
                "a different key: take the legacy one from \"bls fromsecret <secret> true\".\n"
                "If set to an empty string, the currently active operator BLS public key is reused; this command does that only\n"
                "for a key of the legacy scheme."}
        },
        {"operatorReward",
            {"operatorReward", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The fraction in % to share with the operator.\n"
                "The value must be between 0 and 100, with at most two decimals."}
        },
        {"ownerAddress",
            {"ownerAddress", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The DeFCoN address to use for payee updates and proposal voting.\n"
                "The corresponding private key does not have to be known by your wallet.\n"
                "The address must be unused and must differ from the collateralAddress."}
        },
        {"payoutAddress_register",
            {"payoutAddress", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The DeFCoN address to use for masternode reward payments."}
        },
        {"payoutAddress_update",
            {"payoutAddress", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The DeFCoN address to use for masternode reward payments.\n"
                "If set to an empty string, the currently active payout address is reused."}
        },
        {"proTxHash",
            {"proTxHash", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The hash of the initial ProRegTx."}
        },
        {"reason",
            {"reason", RPCArg::Type::NUM, RPCArg::DefaultHint{"Reason is not specified"},
                "The reason for masternode service revocation."}
        },
        {"submit",
            {"submit", RPCArg::Type::BOOL, RPCArg::Default{true},
                "If true, the resulting transaction is sent to the network. If false, it is returned unsent, and the\n"
                "coins it pays its fee with are not reserved: until it is sent, the wallet can spend them, staking included."}
        },
        {"votingAddress_register",
            {"votingAddress", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The voting key address. The private key does not have to be known by your wallet.\n"
                "It has to match the private key which is later used when voting on proposals.\n"
                "If set to an empty string, ownerAddress will be used."}
        },
        {"votingAddress_update",
            {"votingAddress", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The voting key address. The private key does not have to be known by your wallet.\n"
                "It has to match the private key which is later used when voting on proposals.\n"
                "If set to an empty string, the currently active voting key address is reused."}
        },
        {"oracleKey",
            {"oracleKey", RPCArg::Type::STR_HEX, RPCArg::Optional::NO,
                "The compressed secp256k1 oracle identity key of the Compute masternode."}
        },
        {"oracleEndpoint",
            {"oracleEndpoint", RPCArg::Type::STR, RPCArg::Optional::NO,
                "The oracle service endpoint, e.g. host:port. May be empty until the service goes live."}
        },
        {"oracleCertHash",
            {"oracleCertHash", RPCArg::Type::STR_HEX, RPCArg::Optional::NO,
                "Hash of the service certificate, or an empty string for none."}
        },
        {"oracleCertExpiryHeight",
            {"oracleCertExpiryHeight", RPCArg::Type::NUM, RPCArg::Optional::NO,
                "Block height at which the service certificate expires; 0 for none."}
        },
    };

    auto it = mapParamHelp.find(strParamName);
    if (it == mapParamHelp.end())
        throw std::runtime_error(strprintf("FIXME: WRONG PARAM NAME %s!", strParamName));

    return it->second;
}

static CKeyID ParsePubKeyIDFromAddress(const std::string& strAddress, const std::string& paramName)
{
    CTxDestination dest = DecodeDestination(strAddress);
    const PKHash *pkhash = std::get_if<PKHash>(&dest);
    if (!pkhash) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("%s must be a valid P2PKH address, not %s", paramName, strAddress));
    }
    return ToKeyID(*pkhash);
}

//! Whether the next block takes the basic BLS scheme (V19). Until then the chain takes the legacy scheme only.
static bool IsBasicBLSSchemeActive(const ChainstateManager& chainman)
{
    return DeploymentActiveAfter(WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()), Params().GetConsensus(),
                                 Consensus::DEPLOYMENT_V19);
}

//! For the commands that use the basic scheme: before V19 the chain refuses what they make (bad-protx-version). They do
//! not change over to the legacy scheme by themselves, because the bytes of a key do not tell its scheme: read in the
//! other one, a key can be valid and be another key, which the operator's secret does not match.
static void EnsureBasicBLSSchemeActive(const ChainstateManager& chainman, const std::string& command, bool has_legacy_command)
{
    if (IsBasicBLSSchemeActive(chainman)) return;
    std::string error = strprintf("\"%s\" uses the basic BLS scheme, which this chain does not take before V19 is active.", command);
    if (has_legacy_command) {
        error += strprintf(" Use \"%s_legacy\", with the operator public key in the legacy scheme (\"bls fromsecret <secret> true\" shows it).", command);
    }
    throw JSONRPCError(RPC_MISC_ERROR, error);
}

static CBLSPublicKey ParseBLSPubKey(const std::string& hexKey, const std::string& paramName, bool specific_legacy_bls_scheme)
{
    CBLSPublicKey pubKey;
    if (!pubKey.SetHexStr(hexKey, specific_legacy_bls_scheme)) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("%s must be a valid BLS public key, not %s", paramName, hexKey));
    }
    return pubKey;
}

static CBLSSecretKey ParseBLSSecretKey(const std::string& hexKey, const std::string& paramName)
{
    CBLSSecretKey secKey;

    // Actually, bool flag for bls::PrivateKey has other meaning (modOrder)
    if (!secKey.SetHexStr(hexKey, false)) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("%s must be a valid BLS secret key", paramName));
    }
    return secKey;
}

#ifdef ENABLE_WALLET

template <typename SpecialTxPayload>
static void FundSpecialTx(CWallet& wallet, CMutableTransaction& tx, const SpecialTxPayload& payload,
                          const CTxDestination& fundDest) EXCLUSIVE_LOCKS_REQUIRED(!wallet.cs_wallet)
{
    // Make sure the results are valid at least up to the most recent block
    // the user could have gotten from another RPC command prior to now
    wallet.BlockUntilSyncedToCurrentChain();

    LOCK(wallet.cs_wallet);

    CTxDestination nodest = CNoDestination();
    if (fundDest == nodest) {
        throw JSONRPCError(RPC_INTERNAL_ERROR, "No source of funds specified");
    }

    CDataStream ds(SER_NETWORK, PROTOCOL_VERSION);
    ds << payload;
    tx.vExtraPayload.assign(UCharCast(ds.data()), UCharCast(ds.data() + ds.size()));

    static const CTxOut dummyTxOut(0, CScript() << OP_RETURN);
    std::vector<CRecipient> vecSend;
    bool dummyTxOutAdded = false;

    if (tx.vout.empty()) {
        // add dummy txout as CreateTransaction requires at least one recipient
        tx.vout.emplace_back(dummyTxOut);
        dummyTxOutAdded = true;
    }

    for (const auto& txOut : tx.vout) {
        CRecipient recipient = {txOut.scriptPubKey, txOut.nValue, false};
        vecSend.push_back(recipient);
    }

    CCoinControl coinControl;
    coinControl.destChange = fundDest;
    coinControl.fRequireAllInputs = false;

    std::vector<COutput> vecOutputs;
    wallet.AvailableCoins(vecOutputs);

    for (const auto& out : vecOutputs) {
        CTxDestination txDest;
        if (ExtractDestination(out.tx->tx->vout[out.i].scriptPubKey, txDest) && txDest == fundDest) {
            coinControl.Select(COutPoint(out.tx->tx->GetHash(), out.i));
        }
    }

    if (!coinControl.HasSelected()) {
        throw JSONRPCError(RPC_INTERNAL_ERROR, strprintf("No funds at specified address %s", EncodeDestination(fundDest)));
    }

    CTransactionRef newTx;
    CAmount nFee;
    int nChangePos = -1;
    bilingual_str strFailReason;

    FeeCalculation fee_calc_out;
    if (!wallet.CreateTransaction(vecSend, newTx, nFee, nChangePos, strFailReason, coinControl, fee_calc_out, false, tx.vExtraPayload.size())) {
        throw JSONRPCError(RPC_INTERNAL_ERROR, strFailReason.original);
    }

    tx.vin = newTx->vin;
    tx.vout = newTx->vout;
    wallet.PromiseCoins(tx.vin); // `protx register_prepare` only makes it

    if (dummyTxOutAdded && tx.vout.size() > 1) {
        // CreateTransaction added a change output, so we don't need the dummy txout anymore.
        // Removing it results in slight overpayment of fees, but we ignore this for now (as it's a very low amount).
        auto it = std::find(tx.vout.begin(), tx.vout.end(), dummyTxOut);
        CHECK_NONFATAL(it != tx.vout.end());
        tx.vout.erase(it);
    }
}

template<typename SpecialTxPayload>
static void UpdateSpecialTxInputsHash(const CMutableTransaction& tx, SpecialTxPayload& payload)
{
    payload.inputsHash = CalcTxInputsHash(CTransaction(tx));
}

template<typename SpecialTxPayload>
static void SignSpecialTxPayloadByHash(const CMutableTransaction& tx, SpecialTxPayload& payload, const CKeyID& keyID, const CWallet& wallet)
{
    UpdateSpecialTxInputsHash(tx, payload);
    payload.vchSig.clear();

    const uint256 hash = ::SerializeHash(payload);
    if (!wallet.SignSpecialTxPayload(hash, keyID, payload.vchSig)) {
        throw JSONRPCError(RPC_INTERNAL_ERROR, "failed to sign special tx");
    }
}

template <typename SpecialTxPayload>
static void SignSpecialTxPayloadByHash(const CMutableTransaction& tx, SpecialTxPayload& payload,
                                       const CBLSSecretKey& key, bool use_legacy)
{
    UpdateSpecialTxInputsHash(tx, payload);

    uint256 hash = ::SerializeHash(payload);
    payload.sig = key.Sign(hash, use_legacy);
}

static std::string SignAndSendSpecialTx(const JSONRPCRequest& request, CChainstateHelper& chain_helper, const ChainstateManager& chainman, const CMutableTransaction& tx, bool fSubmit = true)
{
    {
    LOCK(cs_main);

    const CBlockIndex* tip{chainman.ActiveChain().Tip()};
    const Consensus::Params& consensus_params{Params().GetConsensus()};
    // Before DIP3 the consensus answer is a bare "bad-tx-type"; on a fresh
    // regtest or devnet that reads like a malformed transaction when the only
    // problem is the height. Say so, with the numbers. (dash#7342)
    if (!DeploymentActiveAfter(tip, consensus_params, Consensus::DEPLOYMENT_DIP0003)) {
        const int current_height{tip ? tip->nHeight : -1};
        const int next_block_height{current_height + 1};
        const int activation_height{consensus_params.DIP0003Height};
        const int blocks_to_mine{
            activation_height > next_block_height ? activation_height - next_block_height : 0
        };
        throw JSONRPCError(RPC_VERIFY_ERROR, strprintf(
            "DIP0003 is not active yet; ProTx transactions are valid starting at block height %d "
            "(current chain height %d, next block height %d). Mine %d more block%s or restart "
            "this regtest/devnet chain with DIP3 activation parameters that are already active.",
            activation_height, current_height, next_block_height, blocks_to_mine,
            blocks_to_mine == 1 ? "" : "s"));
    }

    TxValidationState state;
    if (!chain_helper.special_tx->CheckSpecialTx(CTransaction(tx), tip, chainman.ActiveChainstate().CoinsTip(), true, state)) {
        throw std::runtime_error(state.ToString());
    }
    } // cs_main

    CDataStream ds(SER_NETWORK, PROTOCOL_VERSION);
    ds << tx;

    JSONRPCRequest signRequest(request);
    signRequest.params.setArray();
    signRequest.params.push_back(HexStr(ds));
    UniValue signResult = signrawtransactionwithwallet().HandleRequest(signRequest);

    if (!fSubmit) {
        return signResult["hex"].get_str();
    }

    JSONRPCRequest sendRequest(request);
    sendRequest.params.setArray();
    sendRequest.params.push_back(signResult["hex"].get_str());
    return sendrawtransaction().HandleRequest(sendRequest).get_str();
}

// forward declaration
namespace {
enum class ProTxRegisterAction
{
    External,
    Fund,
    Prepare,
};
} // anonumous namespace

static UniValue protx_register_common_wrapper(const JSONRPCRequest& request,
                                              const bool specific_legacy_bls_scheme,
                                              ProTxRegisterAction action,
                                              MnType mnType);

static UniValue protx_update_service_common_wrapper(const JSONRPCRequest& request, MnType mnType);


static RPCHelpMan protx_register_fund_wrapper(const bool legacy)
{
    std::string rpc_name = legacy ? "register_fund_legacy" : "register_fund";
    std::string rpc_full_name = std::string("protx ").append(rpc_name);
    std::string pubkey_operator = legacy ? "\"0532646990082f4fd639f90387b1551f2c7c39d37392cb9055a06a7e85c1d23692db8f87f827886310bccc1e29db9aee\"" : "\"8532646990082f4fd639f90387b1551f2c7c39d37392cb9055a06a7e85c1d23692db8f87f827886310bccc1e29db9aee\"";
    std::string rpc_example = rpc_name.append(" \"" + EXAMPLE_ADDRESS[0] + "\" \"1.2.3.4:1234\" \"" + EXAMPLE_ADDRESS[1] + "\" ").append(pubkey_operator).append(" \"" + EXAMPLE_ADDRESS[1] + "\" 0 \"" + EXAMPLE_ADDRESS[0] + "\"");
    return RPCHelpMan{rpc_full_name,
        "\nCreates, funds and sends a ProTx to the network. The resulting transaction will move the regular\n"
        "masternode collateral, " + FormatMoney(GetMnType(MnType::Regular).collat_amount) + " " + CURRENCY_UNIT + " on this network, to the address\n"
        "specified by collateralAddress, where it will then function as the collateral of your masternode.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            GetRpcArg("collateralAddress"),
            GetRpcArg("ipAndPort"),
            GetRpcArg("ownerAddress"),
            legacy ? GetRpcArg("operatorPubKey_register_legacy") : GetRpcArg("operatorPubKey_register"),
            GetRpcArg("votingAddress_register"),
            GetRpcArg("operatorReward"),
            GetRpcArg("payoutAddress_register"),
            GetRpcArg("fundAddress"),
            GetRpcArg("submit"),
        },
        {
            RPCResult{"if \"submit\" is not set or set to true",
                RPCResult::Type::STR_HEX, "txid", "The transaction id"},
            RPCResult{"if \"submit\" is set to false",
                RPCResult::Type::STR_HEX, "hex", "The serialized signed ProTx in hex format"},
        },
        RPCExamples{
            HelpExampleCli("protx",  rpc_example)
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return protx_register_common_wrapper(request, self.m_name == "protx register_fund_legacy", ProTxRegisterAction::Fund, MnType::Regular);
},
    };
}

static RPCHelpMan protx_register_fund() {
    return protx_register_fund_wrapper(false);
}

static RPCHelpMan protx_register_fund_legacy() {
    return protx_register_fund_wrapper(true);
}

static RPCHelpMan protx_register_wrapper(bool legacy)
{
    std::string rpc_name = legacy ? "register_legacy" : "register";
    std::string rpc_full_name = std::string("protx ").append(rpc_name);
    std::string pubkey_operator = legacy ? "\"0532646990082f4fd639f90387b1551f2c7c39d37392cb9055a06a7e85c1d23692db8f87f827886310bccc1e29db9aee\"" : "\"8532646990082f4fd639f90387b1551f2c7c39d37392cb9055a06a7e85c1d23692db8f87f827886310bccc1e29db9aee\"";
    std::string rpc_example = rpc_name.append(" \"0123456701234567012345670123456701234567012345670123456701234567\" 0 \"1.2.3.4:1234\" \"" + EXAMPLE_ADDRESS[1] + "\" ").append(pubkey_operator).append(" \"" + EXAMPLE_ADDRESS[1] + "\" 0 \"" + EXAMPLE_ADDRESS[0] + "\"");
    return RPCHelpMan{rpc_full_name,
        "\nSame as \"protx register_fund\", but with an externally referenced collateral.\n"
        "The collateral is specified through \"collateralHash\" and \"collateralIndex\" and must be an unspent\n"
        "transaction output spendable by this wallet. It must also not be used by any other masternode.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            GetRpcArg("collateralHash"),
            GetRpcArg("collateralIndex"),
            GetRpcArg("ipAndPort"),
            GetRpcArg("ownerAddress"),
            legacy ? GetRpcArg("operatorPubKey_register_legacy") : GetRpcArg("operatorPubKey_register"),
            GetRpcArg("votingAddress_register"),
            GetRpcArg("operatorReward"),
            GetRpcArg("payoutAddress_register"),
            GetRpcArg("feeSourceAddress"),
            GetRpcArg("submit"),
        },
        {
            RPCResult{"if \"submit\" is not set or set to true",
                RPCResult::Type::STR_HEX, "txid", "The transaction id"},
            RPCResult{"if \"submit\" is set to false",
                RPCResult::Type::STR_HEX, "hex", "The serialized signed ProTx in hex format"},
        },
        RPCExamples{
            HelpExampleCli("protx", rpc_example),
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return protx_register_common_wrapper(request, self.m_name == "protx register_legacy", ProTxRegisterAction::External, MnType::Regular);
},
    };
}

static RPCHelpMan protx_register()
{
    return protx_register_wrapper(false);
}

static RPCHelpMan protx_register_legacy()
{
    return protx_register_wrapper(true);
}

static RPCHelpMan protx_register_prepare_wrapper(const bool legacy)
{
    std::string rpc_name = legacy ? "register_prepare_legacy" : "register_prepare";
    std::string rpc_full_name = std::string("protx ").append(rpc_name);
    std::string pubkey_operator = legacy ? "\"0532646990082f4fd639f90387b1551f2c7c39d37392cb9055a06a7e85c1d23692db8f87f827886310bccc1e29db9aee\"" : "\"8532646990082f4fd639f90387b1551f2c7c39d37392cb9055a06a7e85c1d23692db8f87f827886310bccc1e29db9aee\"";
    std::string rpc_example = rpc_name.append(" \"0123456701234567012345670123456701234567012345670123456701234567\" 0 \"1.2.3.4:1234\" \"" + EXAMPLE_ADDRESS[1] + "\" ").append(pubkey_operator).append(" \"" + EXAMPLE_ADDRESS[1] + "\" 0 \"" + EXAMPLE_ADDRESS[0] + "\"");
    return RPCHelpMan{rpc_full_name,
        "\nCreates an unsigned ProTx and a message that must be signed externally\n"
        "with the private key that corresponds to collateralAddress to prove collateral ownership.\n"
        "The prepared transaction will also contain inputs and outputs to cover fees. Those coins are not reserved:\n"
        "until the transaction is submitted, the wallet can spend them, staking included.\n",
        {
            GetRpcArg("collateralHash"),
            GetRpcArg("collateralIndex"),
            GetRpcArg("ipAndPort"),
            GetRpcArg("ownerAddress"),
            legacy ? GetRpcArg("operatorPubKey_register_legacy") : GetRpcArg("operatorPubKey_register"),
            GetRpcArg("votingAddress_register"),
            GetRpcArg("operatorReward"),
            GetRpcArg("payoutAddress_register"),
            GetRpcArg("feeSourceAddress"),
        },
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::STR_HEX, "tx", "The serialized unsigned ProTx in hex format"},
                {RPCResult::Type::STR_HEX, "collateralAddress", "The collateral address"},
                {RPCResult::Type::STR_HEX, "signMessage", "The string message that needs to be signed with the collateral key"},
            }},
        RPCExamples{
            HelpExampleCli("protx", rpc_example)
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return protx_register_common_wrapper(request, self.m_name == "protx register_prepare_legacy", ProTxRegisterAction::Prepare, MnType::Regular);
},
    };
}

static RPCHelpMan protx_register_prepare()
{
    return protx_register_prepare_wrapper(false);
}

static RPCHelpMan protx_register_prepare_legacy()
{
    return protx_register_prepare_wrapper(true);
}

static RPCHelpMan protx_register_fund_compute()
{
    return RPCHelpMan{"protx register_fund_compute",
        "\nSame as \"protx register_fund\", but registers a Compute masternode carrying its oracle service\n"
        "descriptor, and moves the Compute masternode collateral, " + FormatMoney(GetMnType(MnType::Compute).collat_amount) + " " + CURRENCY_UNIT + " on\n"
        "this network. Only accepted once the Compute activation height is reached.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            GetRpcArg("collateralAddress"),
            GetRpcArg("ipAndPort"),
            GetRpcArg("ownerAddress"),
            GetRpcArg("operatorPubKey_register"),
            GetRpcArg("votingAddress_register"),
            GetRpcArg("operatorReward"),
            GetRpcArg("payoutAddress_register"),
            GetRpcArg("oracleKey"),
            GetRpcArg("oracleEndpoint"),
            GetRpcArg("fundAddress"),
            GetRpcArg("submit"),
        },
        {
            RPCResult{"if \"submit\" is not set or set to true",
                RPCResult::Type::STR_HEX, "txid", "The transaction id"},
            RPCResult{"if \"submit\" is set to false",
                RPCResult::Type::STR_HEX, "hex", "The serialized signed ProTx in hex format"},
        },
        RPCExamples{""},
        [](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return protx_register_common_wrapper(request, false, ProTxRegisterAction::Fund, MnType::Compute);
},
    };
}

static RPCHelpMan protx_register_compute()
{
    return RPCHelpMan{"protx register_compute",
        "\nSame as \"protx register\", but registers a Compute masternode carrying its oracle service\n"
        "descriptor. Only accepted once the Compute activation height is reached.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            GetRpcArg("collateralHash"),
            GetRpcArg("collateralIndex"),
            GetRpcArg("ipAndPort"),
            GetRpcArg("ownerAddress"),
            GetRpcArg("operatorPubKey_register"),
            GetRpcArg("votingAddress_register"),
            GetRpcArg("operatorReward"),
            GetRpcArg("payoutAddress_register"),
            GetRpcArg("oracleKey"),
            GetRpcArg("oracleEndpoint"),
            GetRpcArg("feeSourceAddress"),
            GetRpcArg("submit"),
        },
        {
            RPCResult{"if \"submit\" is not set or set to true",
                RPCResult::Type::STR_HEX, "txid", "The transaction id"},
            RPCResult{"if \"submit\" is set to false",
                RPCResult::Type::STR_HEX, "hex", "The serialized signed ProTx in hex format"},
        },
        RPCExamples{""},
        [](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return protx_register_common_wrapper(request, false, ProTxRegisterAction::External, MnType::Compute);
},
    };
}

static RPCHelpMan protx_register_prepare_compute()
{
    return RPCHelpMan{"protx register_prepare_compute",
        "\nSame as \"protx register_prepare\", but for a Compute masternode carrying its oracle service\n"
        "descriptor. Only accepted once the Compute activation height is reached.\n",
        {
            GetRpcArg("collateralHash"),
            GetRpcArg("collateralIndex"),
            GetRpcArg("ipAndPort"),
            GetRpcArg("ownerAddress"),
            GetRpcArg("operatorPubKey_register"),
            GetRpcArg("votingAddress_register"),
            GetRpcArg("operatorReward"),
            GetRpcArg("payoutAddress_register"),
            GetRpcArg("oracleKey"),
            GetRpcArg("oracleEndpoint"),
            GetRpcArg("feeSourceAddress"),
        },
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::STR_HEX, "tx", "The serialized unsigned ProTx in hex format"},
                {RPCResult::Type::STR_HEX, "collateralAddress", "The collateral address"},
                {RPCResult::Type::STR_HEX, "signMessage", "The string message that needs to be signed with the collateral key"},
            }},
        RPCExamples{""},
        [](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return protx_register_common_wrapper(request, false, ProTxRegisterAction::Prepare, MnType::Compute);
},
    };
}

static UniValue protx_register_common_wrapper(const JSONRPCRequest& request,
                                              const bool specific_legacy_bls_scheme,
                                              const ProTxRegisterAction action,
                                              const MnType mnType)
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CChainstateHelper& chain_helper = *CHECK_NONFATAL(node.chain_helper);


    std::shared_ptr<CWallet> const pwallet = GetWalletForJSONRPCRequest(request);
    if (!pwallet) return NullUniValue;

    const bool compute{mnType == MnType::Compute};
    const std::string command{action == ProTxRegisterAction::Fund ? "protx register_fund" :
                              action == ProTxRegisterAction::Prepare ? "protx register_prepare" : "protx register"};
    if (!specific_legacy_bls_scheme) {
        EnsureBasicBLSSchemeActive(chainman, command + (compute ? "_compute" : ""), /*has_legacy_command=*/!compute);
    }

    EnsureWalletIsUnlocked(*pwallet);

    size_t paramIdx = 0;

    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_PROVIDER_REGISTER;

    const bool use_legacy = specific_legacy_bls_scheme;

    CProRegTx ptx;
    ptx.nType = mnType;

    if (action == ProTxRegisterAction::Fund) {
        CTxDestination collateralDest = DecodeDestination(request.params[paramIdx].get_str());
        if (!IsValidDestination(collateralDest)) {
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("invalid collaterall address: %s", request.params[paramIdx].get_str()));
        }
        CScript collateralScript = GetScriptForDestination(collateralDest);

        CAmount fundCollateral = GetMnType(mnType).collat_amount;
        CTxOut collateralTxOut(fundCollateral, collateralScript);
        tx.vout.emplace_back(collateralTxOut);

        paramIdx++;
    } else {
        uint256 collateralHash(ParseHashV(request.params[paramIdx], "collateralHash"));
        int32_t collateralIndex = ParseInt32V(request.params[paramIdx + 1], "collateralIndex");
        if (collateralHash.IsNull() || collateralIndex < 0) {
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("invalid hash or index: %s-%d", collateralHash.ToString(), collateralIndex));
        }

        ptx.collateralOutpoint = COutPoint(collateralHash, (uint32_t)collateralIndex);
        paramIdx += 2;
    }

    if (request.params[paramIdx].get_str() != "") {
        if (auto addr = Lookup(request.params[paramIdx].get_str(), Params().GetDefaultPort(), false); addr.has_value()) {
            ptx.addr = addr.value();
        } else {
            throw std::runtime_error(strprintf("invalid network address %s", request.params[paramIdx].get_str()));
        }
    }

    ptx.keyIDOwner = ParsePubKeyIDFromAddress(request.params[paramIdx + 1].get_str(), "owner address");
    ptx.pubKeyOperator.Set(ParseBLSPubKey(request.params[paramIdx + 2].get_str(), "operator BLS address", use_legacy), use_legacy);
    ptx.nVersion = use_legacy ? CProRegTx::LEGACY_BLS_VERSION : CProRegTx::BASIC_BLS_VERSION;
    CHECK_NONFATAL(ptx.pubKeyOperator.IsLegacy() == (ptx.nVersion == CProRegTx::LEGACY_BLS_VERSION));

    CKeyID keyIDVoting = ptx.keyIDOwner;

    if (request.params[paramIdx + 3].get_str() != "") {
        keyIDVoting = ParsePubKeyIDFromAddress(request.params[paramIdx + 3].get_str(), "voting address");
    }

    int64_t operatorReward;
    if (!ParseFixedPoint(request.params[paramIdx + 4].getValStr(), 2, &operatorReward)) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "operatorReward must be a number");
    }
    if (operatorReward < 0 || operatorReward > 10000) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "operatorReward must be between 0 and 100");
    }
    ptx.nOperatorReward = operatorReward;

    CTxDestination payoutDest = DecodeDestination(request.params[paramIdx + 5].get_str());
    if (!IsValidDestination(payoutDest)) {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("invalid payout address: %s", request.params[paramIdx + 5].get_str()));
    }

    if (mnType == MnType::Compute) {
        if (!IsHex(request.params[paramIdx + 6].get_str())) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "oracleKey must be a hexadecimal string");
        }
        ptx.computeDescriptor.vchOracleKey = ParseHex(request.params[paramIdx + 6].get_str());
        ptx.computeDescriptor.endpoint = request.params[paramIdx + 7].get_str();
        paramIdx += 2;
    }

    ptx.keyIDVoting = keyIDVoting;
    ptx.scriptPayout = GetScriptForDestination(payoutDest);

    if (action != ProTxRegisterAction::Fund) {
        // make sure fee calculation works
        ptx.vchSig.resize(65);
    }

    CTxDestination fundDest = payoutDest;
    if (!request.params[paramIdx + 6].isNull()) {
        fundDest = DecodeDestination(request.params[paramIdx + 6].get_str());
        if (!IsValidDestination(fundDest))
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, std::string("Invalid DeFCoN address: ") + request.params[paramIdx + 6].get_str());
    }

    bool fSubmit{true};
    if ((action == ProTxRegisterAction::External || action == ProTxRegisterAction::Fund) && !request.params[paramIdx + 7].isNull()) {
        fSubmit = ParseBoolV(request.params[paramIdx + 7], "submit");
    }

    if (action == ProTxRegisterAction::Fund) {
        FundSpecialTx(*pwallet, tx, ptx, fundDest);
        UpdateSpecialTxInputsHash(tx, ptx);
        CAmount fundCollateral = GetMnType(mnType).collat_amount;
        uint32_t collateralIndex = (uint32_t) -1;
        for (uint32_t i = 0; i < tx.vout.size(); i++) {
            if (tx.vout[i].nValue == fundCollateral) {
                collateralIndex = i;
                break;
            }
        }
        CHECK_NONFATAL(collateralIndex != (uint32_t) -1);
        ptx.collateralOutpoint.n = collateralIndex;

        SetTxPayload(tx, ptx);
        return SignAndSendSpecialTx(request, chain_helper, chainman, tx, fSubmit);
    } else {
        // referencing external collateral

        const bool unlockOnError = [&]() {
            if (LOCK(pwallet->cs_wallet); !pwallet->IsLockedCoin(ptx.collateralOutpoint.hash, ptx.collateralOutpoint.n)) {
                pwallet->LockCoin(ptx.collateralOutpoint);
                return true;
            }
            return false;
        }();
        try {
            FundSpecialTx(*pwallet, tx, ptx, fundDest);
            UpdateSpecialTxInputsHash(tx, ptx);
            Coin coin;
            if (!GetUTXOCoin(chainman.ActiveChainstate(), ptx.collateralOutpoint, coin)) {
                throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("collateral not found: %s", ptx.collateralOutpoint.ToStringShort()));
            }
            CTxDestination txDest;
            ExtractDestination(coin.out.scriptPubKey, txDest);
            const PKHash* pkhash = std::get_if<PKHash>(&txDest);
            if (!pkhash) {
                throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("collateral type not supported: %s", ptx.collateralOutpoint.ToStringShort()));
            }

            if (action == ProTxRegisterAction::Prepare) {
                // external signing with collateral key
                ptx.vchSig.clear();
                SetTxPayload(tx, ptx);

                UniValue ret(UniValue::VOBJ);
                ret.pushKV("tx", EncodeHexTx(CTransaction(tx)));
                ret.pushKV("collateralAddress", EncodeDestination(txDest));
                ret.pushKV("signMessage", ptx.MakeSignString());
                return ret;
            } else {
                {
                    LOCK(pwallet->cs_wallet);
                    // lets prove we own the collateral
                    CScript scriptPubKey = GetScriptForDestination(txDest);
                    std::unique_ptr<SigningProvider> provider = pwallet->GetSolvingProvider(scriptPubKey);

                    std::string signed_payload;
                    SigningResult err = pwallet->SignMessage(ptx.MakeSignString(), *pkhash, signed_payload);
                    if (err == SigningResult::SIGNING_FAILED) {
                        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, SigningResultString(err));
                    } else if (err != SigningResult::OK){
                        throw JSONRPCError(RPC_WALLET_ERROR, SigningResultString(err));
                    }
                    auto opt_vchSig = DecodeBase64(signed_payload);
                    if (!opt_vchSig.has_value()) throw JSONRPCError(RPC_INTERNAL_ERROR, "failed to decode base64 ready signature for protx");
                    ptx.vchSig = opt_vchSig.value();
                } // cs_wallet
                SetTxPayload(tx, ptx);
                return SignAndSendSpecialTx(request, chain_helper, chainman, tx, fSubmit);
            }
        } catch (...) {
            if (unlockOnError) {
                WITH_LOCK(pwallet->cs_wallet, pwallet->UnlockCoin(ptx.collateralOutpoint));
            }
            throw;
        }
    }
}

static RPCHelpMan protx_register_submit()
{
    return RPCHelpMan{"protx register_submit",
        "\nCombines the unsigned ProTx and a signature of the signMessage, signs all inputs\n"
        "which were added to cover fees and submits the resulting transaction to the network.\n"
        "Note: See \"help protx register_prepare\" for more info about creating a ProTx and a message to sign.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            {"tx", RPCArg::Type::STR_HEX, RPCArg::Optional::NO, "The serialized unsigned ProTx in hex format."},
            {"sig", RPCArg::Type::STR, RPCArg::Optional::NO, "The signature signed with the collateral key. Must be in base64 format."},
        },
        RPCResult{
            RPCResult::Type::STR_HEX, "txid", "The transaction id"
        },
        RPCExamples{
            HelpExampleCli("protx", "register_submit \"tx\" \"sig\"")
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CChainstateHelper& chain_helper = *CHECK_NONFATAL(node.chain_helper);

    std::shared_ptr<CWallet> const wallet = GetWalletForJSONRPCRequest(request);
    if (!wallet) return NullUniValue;

    EnsureWalletIsUnlocked(*wallet);

    CMutableTransaction tx;
    if (!DecodeHexTx(tx, request.params[0].get_str())) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "transaction not deserializable");
    }
    if (tx.nType != TRANSACTION_PROVIDER_REGISTER) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "transaction not a ProRegTx");
    }
    auto ptx = [&tx]() {
        if (const auto opt_ptx = GetTxPayload<CProRegTx>(tx); opt_ptx.has_value()) {
            return *opt_ptx;
        }
        throw JSONRPCError(RPC_INVALID_PARAMETER, "transaction payload not deserializable");
    }();
    if (!ptx.vchSig.empty()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "payload signature not empty");
    }

    auto opt_vchSig= DecodeBase64(request.params[1].get_str());
    if (!opt_vchSig.has_value()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "malformed base64 encoding");
    }
    ptx.vchSig = opt_vchSig.value();

    SetTxPayload(tx, ptx);
    return SignAndSendSpecialTx(request, chain_helper, chainman, tx);
},
    };
}

static RPCHelpMan protx_update_service()
{
    return RPCHelpMan{"protx update_service",
        "\nCreates and sends a ProUpServTx to the network. This will update the IP address\n"
        "of a masternode.\n"
        "If this is done for a masternode that got PoSe-banned, the ProUpServTx will also revive this masternode.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            GetRpcArg("proTxHash"),
            GetRpcArg("ipAndPort_update"),
            GetRpcArg("operatorKey"),
            GetRpcArg("operatorPayoutAddress"),
            GetRpcArg("feeSourceAddress"),
        },
        RPCResult{
            RPCResult::Type::STR_HEX, "txid", "The transaction id"
        },
        RPCExamples{
            HelpExampleCli("protx", "update_service \"0123456701234567012345670123456701234567012345670123456701234567\" \"1.2.3.4:1234\" 5a2e15982e62f1e0b7cf9783c64cf7e3af3f90a52d6c40f6f95d624c0b1621cd")
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return protx_update_service_common_wrapper(request, MnType::Regular);
},
    };
}

static RPCHelpMan protx_update_service_compute()
{
    return RPCHelpMan{"protx update_service_compute",
        "\nSame as \"protx update_service\", but for a Compute masternode: replaces its oracle service\n"
        "descriptor, which is how a service certificate is renewed.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            GetRpcArg("proTxHash"),
            GetRpcArg("ipAndPort_update"),
            GetRpcArg("operatorKey"),
            GetRpcArg("oracleKey"),
            GetRpcArg("oracleEndpoint"),
            GetRpcArg("oracleCertHash"),
            GetRpcArg("oracleCertExpiryHeight"),
            GetRpcArg("operatorPayoutAddress"),
            GetRpcArg("feeSourceAddress"),
        },
        RPCResult{
            RPCResult::Type::STR_HEX, "txid", "The transaction id"
        },
        RPCExamples{""},
        [](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return protx_update_service_common_wrapper(request, MnType::Compute);
},
    };
}

static UniValue protx_update_service_common_wrapper(const JSONRPCRequest& request, const MnType mnType)
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CDeterministicMNManager& dmnman = *CHECK_NONFATAL(node.dmnman);
    CChainstateHelper& chain_helper = *CHECK_NONFATAL(node.chain_helper);

    std::shared_ptr<CWallet> const wallet = GetWalletForJSONRPCRequest(request);
    if (!wallet) return NullUniValue;

    EnsureWalletIsUnlocked(*wallet);

    CProUpServTx ptx;
    ptx.nType = mnType;
    ptx.proTxHash = ParseHashV(request.params[0], "proTxHash");

    if (auto addr = Lookup(request.params[1].get_str().c_str(), Params().GetDefaultPort(), false); addr.has_value()) {
        ptx.addr = addr.value();
    } else {
        throw std::runtime_error(strprintf("invalid network address %s", request.params[1].get_str()));
    }

    CBLSSecretKey keyOperator = ParseBLSSecretKey(request.params[2].get_str(), "operatorKey");

    size_t paramIdx = 3;

    if (mnType == MnType::Compute) {
        if (!IsHex(request.params[paramIdx].get_str())) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "oracleKey must be a hexadecimal string");
        }
        ptx.computeDescriptor.vchOracleKey = ParseHex(request.params[paramIdx].get_str());
        ptx.computeDescriptor.endpoint = request.params[paramIdx + 1].get_str();
        if (!request.params[paramIdx + 2].get_str().empty()) {
            ptx.computeDescriptor.certHash = ParseHashV(request.params[paramIdx + 2], "oracleCertHash");
        }
        ptx.computeDescriptor.certExpiryHeight = ParseInt32V(request.params[paramIdx + 3], "oracleCertExpiryHeight");
        paramIdx += 4;
    }

    auto dmn = dmnman.GetListAtChainTip().GetMN(ptx.proTxHash);
    if (!dmn) {
        throw std::runtime_error(strprintf("masternode with proTxHash %s not found", ptx.proTxHash.ToString()));
    }
    if (dmn->nType != mnType) {
        throw std::runtime_error(strprintf("masternode with proTxHash %s is not a %s", ptx.proTxHash.ToString(), GetMnType(mnType).description));
    }
    // Validation uses the deployment's BLS scheme, even for legacy MN state.
    // Only the payload version changes; this does not migrate the MN state.
    const bool isV19active = DeploymentActiveAfter(WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()),
                                                  Params().GetConsensus(), Consensus::DEPLOYMENT_V19);
    ptx.nVersion = CProUpServTx::GetVersion(isV19active);

    if (keyOperator.GetPublicKey() != dmn->pdmnState->pubKeyOperator.Get()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("the operator key does not belong to the registered public key"));
    }

    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_PROVIDER_UPDATE_SERVICE;

    // param operatorPayoutAddress
    if (!request.params[paramIdx].isNull()) {
        if (request.params[paramIdx].get_str().empty()) {
            ptx.scriptOperatorPayout = dmn->pdmnState->scriptOperatorPayout;
        } else {
            CTxDestination payoutDest = DecodeDestination(request.params[paramIdx].get_str());
            if (!IsValidDestination(payoutDest)) {
                throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("invalid operator payout address: %s", request.params[paramIdx].get_str()));
            }
            ptx.scriptOperatorPayout = GetScriptForDestination(payoutDest);
        }
    } else {
        ptx.scriptOperatorPayout = dmn->pdmnState->scriptOperatorPayout;
    }

    CTxDestination feeSource;

    // param feeSourceAddress
    if (!request.params[paramIdx + 1].isNull()) {
        feeSource = DecodeDestination(request.params[paramIdx + 1].get_str());
        if (!IsValidDestination(feeSource))
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, std::string("Invalid DeFCoN address: ") + request.params[paramIdx + 1].get_str());
    } else {
        if (ptx.scriptOperatorPayout != CScript()) {
            // use operator reward address as default source for fees
            ExtractDestination(ptx.scriptOperatorPayout, feeSource);
        } else {
            // use payout address as default source for fees
            ExtractDestination(dmn->pdmnState->scriptPayout, feeSource);
        }
    }

    FundSpecialTx(*wallet, tx, ptx, feeSource);

    SignSpecialTxPayloadByHash(tx, ptx, keyOperator, ptx.nVersion == CProUpServTx::LEGACY_BLS_VERSION);
    SetTxPayload(tx, ptx);

    return SignAndSendSpecialTx(request, chain_helper, chainman, tx);
}

static RPCHelpMan protx_update_registrar_wrapper(const bool specific_legacy_bls_scheme)
{
    std::string rpc_name = specific_legacy_bls_scheme ? "update_registrar_legacy" : "update_registrar";
    std::string rpc_full_name = std::string("protx ").append(rpc_name);
    std::string pubkey_operator = specific_legacy_bls_scheme ? "\"0532646990082f4fd639f90387b1551f2c7c39d37392cb9055a06a7e85c1d23692db8f87f827886310bccc1e29db9aee\"" : "\"8532646990082f4fd639f90387b1551f2c7c39d37392cb9055a06a7e85c1d23692db8f87f827886310bccc1e29db9aee\"";
    std::string rpc_example = rpc_name.append(" \"0123456701234567012345670123456701234567012345670123456701234567\" ").append(pubkey_operator).append(" \"" + EXAMPLE_ADDRESS[1] + "\"");
    return RPCHelpMan{rpc_full_name,
        "\nCreates and sends a ProUpRegTx to the network. This will update the operator key, voting key and payout\n"
        "address of the masternode specified by \"proTxHash\".\n"
        "The owner key of the masternode must be known to your wallet.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            GetRpcArg("proTxHash"),
            specific_legacy_bls_scheme ? GetRpcArg("operatorPubKey_update_legacy") : GetRpcArg("operatorPubKey_update"),
            GetRpcArg("votingAddress_update"),
            GetRpcArg("payoutAddress_update"),
            GetRpcArg("feeSourceAddress"),
        },
        RPCResult{
            RPCResult::Type::STR_HEX, "txid", "The transaction id"
        },
        RPCExamples{
            HelpExampleCli("protx", rpc_example)
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const bool use_legacy{self.m_name == "protx update_registrar_legacy"};
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CDeterministicMNManager& dmnman = *CHECK_NONFATAL(node.dmnman);
    CChainstateHelper& chain_helper = *CHECK_NONFATAL(node.chain_helper);

    std::shared_ptr<CWallet> const wallet = GetWalletForJSONRPCRequest(request);
    if (!wallet) return NullUniValue;

    if (!use_legacy) EnsureBasicBLSSchemeActive(chainman, "protx update_registrar", /*has_legacy_command=*/true);

    EnsureWalletIsUnlocked(*wallet);

    CProUpRegTx ptx;
    ptx.proTxHash = ParseHashV(request.params[0], "proTxHash");

    auto dmn = dmnman.GetListAtChainTip().GetMN(ptx.proTxHash);
    if (!dmn) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("masternode %s not found", ptx.proTxHash.ToString()));
    }
    ptx.keyIDVoting = dmn->pdmnState->keyIDVoting;
    ptx.scriptPayout = dmn->pdmnState->scriptPayout;

    if (request.params[1].get_str() != "") {
        // new pubkey
        ptx.pubKeyOperator.Set(ParseBLSPubKey(request.params[1].get_str(), "operator BLS address", use_legacy), use_legacy);
    } else {
        // same pubkey, reuse as is
        ptx.pubKeyOperator = dmn->pdmnState->pubKeyOperator;
    }

    ptx.nVersion = use_legacy ? CProUpRegTx::LEGACY_BLS_VERSION : CProUpRegTx::BASIC_BLS_VERSION;
    CHECK_NONFATAL(ptx.pubKeyOperator.IsLegacy() == (ptx.nVersion == CProUpRegTx::LEGACY_BLS_VERSION));

    if (request.params[2].get_str() != "") {
        ptx.keyIDVoting = ParsePubKeyIDFromAddress(request.params[2].get_str(), "voting address");
    }

    CTxDestination payoutDest;
    ExtractDestination(ptx.scriptPayout, payoutDest);
    if (request.params[3].get_str() != "") {
        payoutDest = DecodeDestination(request.params[3].get_str());
        if (!IsValidDestination(payoutDest)) {
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, strprintf("invalid payout address: %s", request.params[3].get_str()));
        }
        ptx.scriptPayout = GetScriptForDestination(payoutDest);
    }

    {
        const auto pkhash{PKHash(dmn->pdmnState->keyIDOwner)};
        LOCK(wallet->cs_wallet);
        if (wallet->IsMine(GetScriptForDestination(pkhash)) != isminetype::ISMINE_SPENDABLE) {
            throw std::runtime_error(strprintf("Private key for owner address %s not found in your wallet", EncodeDestination(pkhash)));
        }
    }

    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_PROVIDER_UPDATE_REGISTRAR;

    // make sure we get anough fees added
    ptx.vchSig.resize(65);

    CTxDestination feeSourceDest = payoutDest;
    if (!request.params[4].isNull()) {
        feeSourceDest = DecodeDestination(request.params[4].get_str());
        if (!IsValidDestination(feeSourceDest))
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, std::string("Invalid DeFCoN address: ") + request.params[4].get_str());
    }

    FundSpecialTx(*wallet, tx, ptx, feeSourceDest);
    SignSpecialTxPayloadByHash(tx, ptx, dmn->pdmnState->keyIDOwner, *wallet);
    SetTxPayload(tx, ptx);

    return SignAndSendSpecialTx(request, chain_helper, chainman, tx);
},
    };
}

static RPCHelpMan protx_update_registrar()
{
    return protx_update_registrar_wrapper(false);
}

static RPCHelpMan protx_update_registrar_legacy()
{
    return protx_update_registrar_wrapper(true);
}

static RPCHelpMan protx_revoke()
{
    return RPCHelpMan{"protx revoke",
        "\nCreates and sends a ProUpRevTx to the network. This will revoke the operator key of the masternode and\n"
        "put it into the PoSe-banned state. It will also set the service field of the masternode\n"
        "to zero. Use this in case your operator key got compromised or you want to stop providing your service\n"
        "to the masternode owner.\n"
        + HELP_REQUIRING_PASSPHRASE,
        {
            GetRpcArg("proTxHash"),
            GetRpcArg("operatorKey"),
            GetRpcArg("reason"),
            GetRpcArg("feeSourceAddress"),
        },
        RPCResult{
            RPCResult::Type::STR_HEX, "txid", "The transaction id"
        },
        RPCExamples{
            HelpExampleCli("protx", "revoke \"0123456701234567012345670123456701234567012345670123456701234567\" \"072f36a77261cdd5d64c32d97bac417540eddca1d5612f416feb07ff75a8e240\"")
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CDeterministicMNManager& dmnman = *CHECK_NONFATAL(node.dmnman);
    CChainstateHelper& chain_helper = *CHECK_NONFATAL(node.chain_helper);

    std::shared_ptr<CWallet> const pwallet = GetWalletForJSONRPCRequest(request);
    if (!pwallet) return NullUniValue;

    EnsureWalletIsUnlocked(*pwallet);

    CProUpRevTx ptx;
    ptx.proTxHash = ParseHashV(request.params[0], "proTxHash");

    CBLSSecretKey keyOperator = ParseBLSSecretKey(request.params[1].get_str(), "operatorKey");

    if (!request.params[2].isNull()) {
        int32_t nReason = ParseInt32V(request.params[2], "reason");
        if (nReason < 0 || nReason > CProUpRevTx::REASON_LAST) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("invalid reason %d, must be between 0 and %d", nReason, CProUpRevTx::REASON_LAST));
        }
        ptx.nReason = (uint16_t)nReason;
    }

    auto dmn = dmnman.GetListAtChainTip().GetMN(ptx.proTxHash);
    if (!dmn) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("masternode %s not found", ptx.proTxHash.ToString()));
    }

    if (keyOperator.GetPublicKey() != dmn->pdmnState->pubKeyOperator.Get()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("the operator key does not belong to the registered public key"));
    }

    // Match the deployment's verification scheme without changing MN state.
    const bool isV19active = DeploymentActiveAfter(WITH_LOCK(::cs_main, return chainman.ActiveChain().Tip()),
                                                  Params().GetConsensus(), Consensus::DEPLOYMENT_V19);
    ptx.nVersion = CProUpRevTx::GetVersion(isV19active);

    CMutableTransaction tx;
    tx.nVersion = 3;
    tx.nType = TRANSACTION_PROVIDER_UPDATE_REVOKE;

    if (!request.params[3].isNull()) {
        CTxDestination feeSourceDest = DecodeDestination(request.params[3].get_str());
        if (!IsValidDestination(feeSourceDest))
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, std::string("Invalid DeFCoN address: ") + request.params[3].get_str());
        FundSpecialTx(*pwallet, tx, ptx, feeSourceDest);
    } else if (dmn->pdmnState->scriptOperatorPayout != CScript()) {
        // Using funds from previousely specified operator payout address
        CTxDestination txDest;
        ExtractDestination(dmn->pdmnState->scriptOperatorPayout, txDest);
        FundSpecialTx(*pwallet, tx, ptx, txDest);
    } else if (dmn->pdmnState->scriptPayout != CScript()) {
        // Using funds from previousely specified masternode payout address
        CTxDestination txDest;
        ExtractDestination(dmn->pdmnState->scriptPayout, txDest);
        FundSpecialTx(*pwallet, tx, ptx, txDest);
    } else {
        throw JSONRPCError(RPC_INTERNAL_ERROR, "No payout or fee source addresses found, can't revoke");
    }

    SignSpecialTxPayloadByHash(tx, ptx, keyOperator, ptx.nVersion == CProUpRevTx::LEGACY_BLS_VERSION);
    SetTxPayload(tx, ptx);

    return SignAndSendSpecialTx(request, chain_helper, chainman, tx);
},
    };
}

#endif//ENABLE_WALLET

#ifdef ENABLE_WALLET
static bool CheckWalletOwnsScript(const CWallet* const pwallet, const CScript& script) {
    if (!pwallet) {
        return false;
    }
    return WITH_LOCK(pwallet->cs_wallet, return pwallet->IsMine(script)) == isminetype::ISMINE_SPENDABLE;
}

static bool CheckWalletOwnsKey(const CWallet* const pwallet, const CKeyID& keyID) {
    return CheckWalletOwnsScript(pwallet, GetScriptForDestination(PKHash(keyID)));
}
#endif

static int GetDMNCollateralConfirmations(const CDeterministicMN& dmn, const ChainstateManager& chainman, const CBlockIndex* pindex = nullptr, CTransactionRef* collateral_tx_out = nullptr)
{
    CTransactionRef collateralTx{nullptr};
    int confirmations = GetUTXOConfirmations(chainman.ActiveChainstate(), dmn.collateralOutpoint);

    if (pindex != nullptr) {
        if (confirmations > -1) {
            confirmations -= WITH_LOCK(cs_main, return chainman.ActiveChain().Height()) - pindex->nHeight;
        } else {
            uint256 minedBlockHash;
            collateralTx = GetTransaction(/* pindex */ nullptr, /* mempool */ nullptr, dmn.collateralOutpoint.hash, Params().GetConsensus(), minedBlockHash);
            const CBlockIndex* const pindexMined = WITH_LOCK(cs_main, return chainman.m_blockman.LookupBlockIndex(minedBlockHash));
            CHECK_NONFATAL(pindexMined != nullptr);
            CHECK_NONFATAL(pindex->GetAncestor(pindexMined->nHeight) == pindexMined);
            confirmations = pindex->nHeight - pindexMined->nHeight + 1;
        }
    }

    if (collateral_tx_out != nullptr) {
        *collateral_tx_out = collateralTx;
    }
    return confirmations;
}

static UniValue BuildDMNListEntry(const CWallet* const pwallet, const CDeterministicMN& dmn, CMasternodeMetaMan& mn_metaman, bool detailed, const ChainstateManager& chainman, const CBlockIndex* pindex = nullptr)
{
    if (!detailed) {
        return dmn.proTxHash.ToString();
    }

    UniValue o = dmn.ToJson();

    CTransactionRef collateralTx{nullptr};
    const int confirmations = GetDMNCollateralConfirmations(dmn, chainman, pindex, &collateralTx);
    o.pushKV("confirmations", confirmations);

#ifdef ENABLE_WALLET
    bool hasOwnerKey = CheckWalletOwnsKey(pwallet, dmn.pdmnState->keyIDOwner);
    bool hasVotingKey = CheckWalletOwnsKey(pwallet, dmn.pdmnState->keyIDVoting);

    bool ownsCollateral = false;
    if (Coin coin; GetUTXOCoin(chainman.ActiveChainstate(), dmn.collateralOutpoint, coin)) {
        ownsCollateral = CheckWalletOwnsScript(pwallet, coin.out.scriptPubKey);
    } else if (collateralTx != nullptr) {
        ownsCollateral = CheckWalletOwnsScript(pwallet, collateralTx->vout[dmn.collateralOutpoint.n].scriptPubKey);
    }

    if (pwallet) {
        UniValue walletObj(UniValue::VOBJ);
        walletObj.pushKV("hasOwnerKey", hasOwnerKey);
        walletObj.pushKV("hasOperatorKey", false);
        walletObj.pushKV("hasVotingKey", hasVotingKey);
        walletObj.pushKV("ownsCollateral", ownsCollateral);
        walletObj.pushKV("ownsPayeeScript", CheckWalletOwnsScript(pwallet, dmn.pdmnState->scriptPayout));
        walletObj.pushKV("ownsOperatorRewardScript", CheckWalletOwnsScript(pwallet, dmn.pdmnState->scriptOperatorPayout));
        o.pushKV("wallet", walletObj);
    }
#endif

    const auto metaInfo = mn_metaman.GetMetaInfo(dmn.proTxHash);
    o.pushKV("metaInfo", metaInfo->ToJson());

    return o;
}

static RPCHelpMan protx_list()
{
    return RPCHelpMan{"protx list",
        "\nLists all ProTxs in your wallet or on-chain, depending on the given type.\n",
        {
            {"type", RPCArg::Type::STR, RPCArg::Default{"registered"},
                "\nAvailable types:\n"
                "  registered   - List all ProTx which are registered at the given chain height.\n"
                "                 This will also include ProTx which failed PoSe verification.\n"
                "  valid        - List only ProTx which are active/valid at the given chain height.\n"
#ifdef ENABLE_WALLET
                "  wallet       - List only ProTx which are found in your wallet at the given chain height.\n"
                "                 This will also include ProTx which failed PoSe verification.\n"
#endif
            },
            {"detailed", RPCArg::Type::BOOL, RPCArg::Default{false}, "If not specified, only the hashes of the ProTx will be returned."},
            {"height", RPCArg::Type::NUM, RPCArg::DefaultHint{"current chain-tip"}, ""},
            {"min_confirmations", RPCArg::Type::NUM, RPCArg::Default{0},
                "Minimum collateral confirmations required to include a ProTx in results. "
                "Set to 0 to disable filtering."},
        },
        RPCResults{},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CDeterministicMNManager& dmnman = *CHECK_NONFATAL(node.dmnman);
    CMasternodeMetaMan& mn_metaman = *CHECK_NONFATAL(node.mn_metaman);

    std::shared_ptr<CWallet> wallet{nullptr};
#ifdef ENABLE_WALLET
    try {
        wallet = GetWalletForJSONRPCRequest(request);
    } catch (...) {
    }
#endif

    std::string type = "registered";
    if (!request.params[0].isNull()) {
        type = request.params[0].get_str();
    }

    UniValue ret(UniValue::VARR);

    if (g_txindex) {
        g_txindex->BlockUntilSyncedToCurrentChain();
    }

    if (type == "wallet") {
        if (!wallet) {
            throw std::runtime_error("\"protx list wallet\" not supported when wallet is disabled");
        }
#ifdef ENABLE_WALLET

        if (request.params.size() > 4) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Too many arguments");
        }

        bool detailed = !request.params[1].isNull() ? ParseBoolV(request.params[1], "detailed") : false;

        LOCK2(wallet->cs_wallet, cs_main);
        int height = !request.params[2].isNull() ? ParseInt32V(request.params[2], "height") : chainman.ActiveChain().Height();
        if (height < 1 || height > chainman.ActiveChain().Height()) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "invalid height specified");
        }
        const int min_confirmations = !request.params[3].isNull() ? ParseInt32V(request.params[3], "min_confirmations") : 0;
        if (min_confirmations < 0) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "min_confirmations must be non-negative");
        }

        std::set<COutPoint> setOutpts;
        for (const auto& outpt : wallet->ListProTxCoins()) {
            setOutpts.emplace(outpt);
        }

        const CBlockIndex* const pindex = chainman.ActiveChain()[height];
        CDeterministicMNList mnList = dmnman.GetListForBlock(pindex);
        mnList.ForEachMN(false, [&](const auto& dmn) {
            if (setOutpts.count(dmn.collateralOutpoint) ||
                CheckWalletOwnsKey(wallet.get(), dmn.pdmnState->keyIDOwner) ||
                CheckWalletOwnsKey(wallet.get(), dmn.pdmnState->keyIDVoting) ||
                CheckWalletOwnsScript(wallet.get(), dmn.pdmnState->scriptPayout) ||
                CheckWalletOwnsScript(wallet.get(), dmn.pdmnState->scriptOperatorPayout)) {
                if (min_confirmations > 0 && GetDMNCollateralConfirmations(dmn, chainman, pindex) < min_confirmations) {
                    return;
                }
                ret.push_back(BuildDMNListEntry(wallet.get(), dmn, mn_metaman, detailed, chainman, pindex));
            }
        });
#endif
    } else if (type == "valid" || type == "registered") {
        if (request.params.size() > 4) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "Too many arguments");
        }

        bool detailed = !request.params[1].isNull() ? ParseBoolV(request.params[1], "detailed") : false;

#ifdef ENABLE_WALLET
        LOCK2(wallet ? wallet->cs_wallet : cs_main, cs_main);
#else
        LOCK(cs_main);
#endif
        int height = !request.params[2].isNull() ? ParseInt32V(request.params[2], "height") : chainman.ActiveChain().Height();
        if (height < 1 || height > chainman.ActiveChain().Height()) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "invalid height specified");
        }
        const int min_confirmations = !request.params[3].isNull() ? ParseInt32V(request.params[3], "min_confirmations") : 0;
        if (min_confirmations < 0) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "min_confirmations must be non-negative");
        }

        const CBlockIndex* const pindex = chainman.ActiveChain()[height];
        CDeterministicMNList mnList = dmnman.GetListForBlock(pindex);
        bool onlyValid = type == "valid";
        mnList.ForEachMN(onlyValid, [&](const auto& dmn) {
            if (min_confirmations > 0 && GetDMNCollateralConfirmations(dmn, chainman, pindex) < min_confirmations) return;
            ret.push_back(BuildDMNListEntry(wallet.get(), dmn, mn_metaman, detailed, chainman, pindex));
        });
    } else {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "invalid type specified");
    }

    return ret;
},
    };
}

//! For a block never connected there is no masternode list to build
//! (CDeterministicMNManager::ListAvailable); say so instead of failing on the missing list.
static void EnsureMasternodeListKnown(const CBlockIndex* pindex, const std::string& what) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    AssertLockHeld(cs_main);
    if (pindex != nullptr && !CDeterministicMNManager::ListAvailable(*pindex, Params().GetConsensus())) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("%s %s has not been connected, so it has no masternode list",
                                                         what, pindex->GetBlockHash().ToString()));
    }
}

static RPCHelpMan protx_info()
{
    return RPCHelpMan{"protx info",
        "\nReturns detailed information about a deterministic masternode.\n",
        {
            GetRpcArg("proTxHash"),
            {"blockHash", RPCArg::Type::STR_HEX, RPCArg::DefaultHint{"(chain tip)"}, "The hash of the block to get deterministic masternode state at"},
        },
        RPCResult{
            RPCResult::Type::OBJ, "", "Details about a specific deterministic masternode",
            {
                {RPCResult::Type::ELISION, "", ""}
            }
        },
        RPCExamples{
            HelpExampleCli("protx", "info \"0123456701234567012345670123456701234567012345670123456701234567\"")
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CDeterministicMNManager& dmnman = *CHECK_NONFATAL(node.dmnman);
    CMasternodeMetaMan& mn_metaman = *CHECK_NONFATAL(node.mn_metaman);

    std::shared_ptr<CWallet> wallet{nullptr};
#ifdef ENABLE_WALLET
    try {
        wallet = GetWalletForJSONRPCRequest(request);
    } catch (...) {
    }
#endif

    if (g_txindex) {
        g_txindex->BlockUntilSyncedToCurrentChain();
    }

    const CBlockIndex* pindex{nullptr};

    uint256 proTxHash(ParseHashV(request.params[0], "proTxHash"));

    if (request.params[1].isNull()) {
        LOCK(cs_main);
        pindex = chainman.ActiveChain().Tip();
    } else {
        LOCK(cs_main);
        uint256 blockHash(ParseHashV(request.params[1], "blockHash"));
        pindex = chainman.m_blockman.LookupBlockIndex(blockHash);
        if (pindex == nullptr) {
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found");
        }
        EnsureMasternodeListKnown(pindex, "Block");
    }

    auto mnList = dmnman.GetListForBlock(pindex);
    auto dmn = mnList.GetMN(proTxHash);
    if (!dmn) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("%s not found", proTxHash.ToString()));
    }
    return BuildDMNListEntry(wallet.get(), *dmn, mn_metaman, true, chainman, pindex);
},
    };
}

static uint256 ParseBlock(const UniValue& v, const ChainstateManager& chainman, const std::string& strName) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    AssertLockHeld(cs_main);

    try {
        return ParseHashV(v, strName);
    } catch (...) {
        int h = ParseInt32V(v, strName);
        if (h < 1 || h > chainman.ActiveChain().Height())
            throw std::runtime_error(strprintf("%s must be a block hash or chain height and not %s", strName, v.getValStr()));
        return *chainman.ActiveChain()[h]->phashBlock;
    }
}

static RPCHelpMan protx_diff()
{
    return RPCHelpMan{"protx diff",
        "\nCalculates a diff between two deterministic masternode lists. The result also contains proof data.\n",
        {
            {"baseBlock", RPCArg::Type::NUM, RPCArg::Optional::NO, "The starting block height."},
            {"block", RPCArg::Type::NUM, RPCArg::Optional::NO, "The ending block height."},
            {"extended", RPCArg::Type::BOOL, RPCArg::Optional::OMITTED, "Show additional fields."},
        },
        RPCResults{},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CDeterministicMNManager& dmnman = *CHECK_NONFATAL(node.dmnman);
    const LLMQContext& llmq_ctx = *CHECK_NONFATAL(node.llmq_ctx);

    LOCK(cs_main);
    uint256 baseBlockHash = ParseBlock(request.params[0], chainman, "baseBlock");
    uint256 blockHash = ParseBlock(request.params[1], chainman, "block");
    bool extended = false;
    if (!request.params[2].isNull()) {
        extended = ParseBoolV(request.params[2], "extended");
    }

    CSimplifiedMNListDiff mnListDiff;
    std::string strError;

    if (!BuildSimplifiedMNListDiff(dmnman, chainman, *llmq_ctx.quorum_block_processor, *llmq_ctx.qman, baseBlockHash,
                                   blockHash, mnListDiff, strError, extended))
    {
        throw std::runtime_error(strError);
    }

    return mnListDiff.ToJson(extended);
},
    };
}

static const CBlockIndex* ParseBlockIndex(const UniValue& v, const ChainstateManager& chainman, const std::string& strName) EXCLUSIVE_LOCKS_REQUIRED(cs_main)
{
    AssertLockHeld(cs_main);

    try {
        uint256 hash = ParseHashV(v, strName);
        const CBlockIndex* pblockindex = chainman.m_blockman.LookupBlockIndex(hash);
        if (!pblockindex)
            throw std::runtime_error(strprintf("Block %s with hash %s not found", strName, v.getValStr()));
        return pblockindex;
    } catch (...) {
        int h = ParseInt32V(v, strName);
        if (h < 1 || h > chainman.ActiveChain().Height())
            throw std::runtime_error(strprintf("%s must be a chain height and not %s", strName, v.getValStr()));
        return chainman.ActiveChain()[h];
    }
}

static RPCHelpMan protx_listdiff()
{
    return RPCHelpMan{"protx listdiff",
               "\nCalculate a full MN list diff between two masternode lists.\n",
               {
                       {"baseBlock", RPCArg::Type::NUM, RPCArg::Optional::NO, "The starting block height."},
                       {"block", RPCArg::Type::NUM, RPCArg::Optional::NO, "The ending block height."},
               },
               RPCResults{},
               RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);

    CDeterministicMNManager& dmnman = *CHECK_NONFATAL(node.dmnman);

    LOCK(cs_main);
    UniValue ret(UniValue::VOBJ);

    const CBlockIndex* pBaseBlockIndex = ParseBlockIndex(request.params[0], chainman, "baseBlock");
    const CBlockIndex* pTargetBlockIndex = ParseBlockIndex(request.params[1], chainman, "block");

    if (pBaseBlockIndex == nullptr) {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Base block not found");
    }

    if (pTargetBlockIndex == nullptr) {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "Block not found");
    }
    EnsureMasternodeListKnown(pBaseBlockIndex, "Base block");
    EnsureMasternodeListKnown(pTargetBlockIndex, "Block");

    ret.pushKV("baseHeight", pBaseBlockIndex->nHeight);
    ret.pushKV("blockHeight", pTargetBlockIndex->nHeight);

    auto baseBlockMNList = dmnman.GetListForBlock(pBaseBlockIndex);
    auto blockMNList = dmnman.GetListForBlock(pTargetBlockIndex);

    auto mnDiff = baseBlockMNList.BuildDiff(blockMNList);

    UniValue jaddedMNs(UniValue::VARR);
    for(const auto& mn : mnDiff.addedMNs) {
        jaddedMNs.push_back(mn->ToJson());
    }
    ret.pushKV("addedMNs", jaddedMNs);

    UniValue jremovedMNs(UniValue::VARR);
    for(const auto& internal_id : mnDiff.removedMns) {
        auto dmn = baseBlockMNList.GetMNByInternalId(internal_id);
        // BuildDiff will construct itself with MNs that we already have knowledge
        // of, meaning that fetch operations should never fail.
        CHECK_NONFATAL(dmn);
        jremovedMNs.push_back(dmn->proTxHash.ToString());
    }
    ret.pushKV("removedMNs", jremovedMNs);

    UniValue jupdatedMNs(UniValue::VARR);
    for(const auto& [internal_id, stateDiff] : mnDiff.updatedMNs) {
        auto dmn = baseBlockMNList.GetMNByInternalId(internal_id);
        // BuildDiff will construct itself with MNs that we already have knowledge
        // of, meaning that fetch operations should never fail.
        CHECK_NONFATAL(dmn);
        UniValue obj(UniValue::VOBJ);
        obj.pushKV(dmn->proTxHash.ToString(), stateDiff.ToJson(dmn->nType));
        jupdatedMNs.push_back(obj);
    }
    ret.pushKV("updatedMNs", jupdatedMNs);

    return ret;
},
    };
}

// Helper function for evodb verify/repair commands
static UniValue evodb_verify_or_repair_impl(const JSONRPCRequest& request, bool repair)
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    ChainstateManager& chainman = EnsureChainman(node);
    CDeterministicMNManager& dmnman = *CHECK_NONFATAL(node.dmnman);
    const LLMQContext& llmq_ctx = *CHECK_NONFATAL(node.llmq_ctx);

    const CBlockIndex* start_index;
    const CBlockIndex* stop_index;

    {
        LOCK(::cs_main);
        // Default to DIP0003 activation height if startBlock not specified
        if (request.params[0].isNull()) {
            const auto& consensus_params = Params().GetConsensus();
            start_index = chainman.ActiveChain()[consensus_params.DIP0003Height];
            if (!start_index) {
                throw JSONRPCError(RPC_INTERNAL_ERROR, "Cannot find DIP0003 activation block");
            }
        } else {
            uint256 start_block_hash = ParseBlock(request.params[0], chainman, "startBlock");
            start_index = chainman.m_blockman.LookupBlockIndex(start_block_hash);
            // both ends on the active chain, so that the stretch the check and the repair walk between them is the active chain's
            if (!start_index || !chainman.ActiveChain().Contains(start_index)) {
                throw JSONRPCError(RPC_INVALID_PARAMETER, "Start block not found in active chain");
            }
        }

        // Default to chain tip if stopBlock not specified
        if (request.params[1].isNull()) {
            stop_index = chainman.ActiveChain().Tip();
            if (!stop_index) {
                throw JSONRPCError(RPC_INTERNAL_ERROR, "Cannot find chain tip");
            }
        } else {
            uint256 stop_block_hash = ParseBlock(request.params[1], chainman, "stopBlock");
            stop_index = chainman.m_blockman.LookupBlockIndex(stop_block_hash);
            if (!stop_index || !chainman.ActiveChain().Contains(stop_index)) {
                throw JSONRPCError(RPC_INVALID_PARAMETER, "Stop block not found in active chain");
            }
        }
    }

    int start_height = start_index->nHeight;
    int stop_height = stop_index->nHeight;

    // Validation
    if (stop_height < start_height) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "stopBlock must be >= startBlock");
    }

    // Upstream reaches this through CSpecialTxProcessor; in this tree the
    // function still lives on CDeterministicMNManager, so the callback binds
    // there.
    auto build_list_func = [&dmnman](const CBlock& block, gsl::not_null<const CBlockIndex*> pindexPrev,
                                                const CDeterministicMNList& prevList, const CCoinsViewCache& view,
                                                bool debugLogs, BlockValidationState& state,
                                                CDeterministicMNList& mnListRet) -> bool {
        return dmnman.RebuildListFromBlock(block, pindexPrev, prevList, state, view, mnListRet, debugLogs);
    };

    // Call the dmnman method to do the work
    auto recalc_result = dmnman.RecalculateAndRepairDiffs(start_index, stop_index, chainman, build_list_func, repair);
    if (recalc_result.interrupted) {
        throw JSONRPCError(RPC_MISC_ERROR, "The node is shutting down: the check stopped without a verdict and wrote no diffs");
    }

    // Convert result to UniValue
    UniValue result(UniValue::VOBJ);
    UniValue verification_errors(UniValue::VARR);

    for (const auto& error : recalc_result.verification_errors) {
        verification_errors.push_back(error);
    }

    result.pushKV("startHeight", recalc_result.start_height);
    result.pushKV("stopHeight", recalc_result.stop_height);
    result.pushKV("verifiedThroughHeight", recalc_result.verified_through_height);
    result.pushKV("diffsRecalculated", recalc_result.diffs_recalculated);
    result.pushKV("snapshotsVerified", recalc_result.snapshots_verified);
    result.pushKV("verificationErrors", verification_errors);

    // Only include repair errors if we're in repair mode
    if (repair) {
        UniValue repair_errors(UniValue::VARR);
        for (const auto& error : recalc_result.repair_errors) {
            repair_errors.push_back(error);
        }
        result.pushKV("repairErrors", repair_errors);
    }

    return result;
}

static RPCHelpMan evodb_verify()
{
    return RPCHelpMan{"evodb verify",
        "\nVerifies evodb diff records between specified block heights.\n"
        "Checks that all diffs applied between snapshots in the range match the saved snapshots in evodb.\n"
        "This is a read-only operation that does not modify the database.\n"
        "If no heights are specified, defaults to the full range from DIP0003 activation to chain tip.\n",
        {
            {"startBlock", RPCArg::Type::NUM, RPCArg::Optional::OMITTED, "The starting block height (defaults to DIP0003 activation height)."},
            {"stopBlock", RPCArg::Type::NUM, RPCArg::Optional::OMITTED, "The ending block height (defaults to current chain tip)."},
        },
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::NUM, "startHeight", "Actual starting block height (may differ from input if clamped to DIP0003 activation)"},
                {RPCResult::Type::NUM, "stopHeight", "Ending block height"},
                {RPCResult::Type::NUM, "verifiedThroughHeight", "Height full snapshot-pair verification reached; diffs beyond it up to stopHeight are checked for readability and applicability only"},
                {RPCResult::Type::NUM, "diffsRecalculated", "Number of diffs recalculated (always 0 for verify-only mode)"},
                {RPCResult::Type::NUM, "snapshotsVerified", "Number of snapshot pairs that passed verification"},
                {RPCResult::Type::ARR, "verificationErrors", "List of verification errors (empty if verification passed)",
                    {
                        {RPCResult::Type::STR, "", "Error message"},
                    }
                },
            }
        },
        RPCExamples{
            HelpExampleCli("evodb verify", "")
            + HelpExampleCli("evodb verify", "1000 2000")
            + HelpExampleRpc("evodb", "\"verify\"")
            + HelpExampleRpc("evodb", "\"verify\", 1000, 2000")
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return evodb_verify_or_repair_impl(request, false);
},
    };
}

static RPCHelpMan evodb_repair()
{
    return RPCHelpMan{"evodb repair",
        "\nRepairs corrupted evodb diff records between specified block heights.\n"
        "First verifies all diffs applied between snapshots in the range.\n"
        "If verification fails, recalculates diffs from blockchain data and replaces corrupted records.\n"
        "If no heights are specified, defaults to the full range from DIP0003 activation to chain tip.\n",
        {
            {"startBlock", RPCArg::Type::NUM, RPCArg::Optional::OMITTED, "The starting block height (defaults to DIP0003 activation height)."},
            {"stopBlock", RPCArg::Type::NUM, RPCArg::Optional::OMITTED, "The ending block height (defaults to current chain tip)."},
        },
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::NUM, "startHeight", "Actual starting block height (may differ from input if clamped to DIP0003 activation)"},
                {RPCResult::Type::NUM, "stopHeight", "Ending block height"},
                {RPCResult::Type::NUM, "diffsRecalculated", "Number of diffs successfully recalculated and written to database"},
                {RPCResult::Type::NUM, "snapshotsVerified", "Number of snapshot pairs that passed verification"},
                {RPCResult::Type::ARR, "verificationErrors", "Errors encountered during verification phase (empty if verification passed)",
                    {
                        {RPCResult::Type::STR, "", "Error message"},
                    }
                },
                {RPCResult::Type::ARR, "repairErrors", "Critical errors encountered during repair phase (non-empty means full reindex required)",
                    {
                        {RPCResult::Type::STR, "", "Error message"},
                    }
                },
            }
        },
        RPCExamples{
            HelpExampleCli("evodb repair", "")
            + HelpExampleCli("evodb repair", "1000 2000")
            + HelpExampleRpc("evodb", "\"repair\"")
            + HelpExampleRpc("evodb", "\"repair\", 1000, 2000")
        },
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    return evodb_verify_or_repair_impl(request, true);
},
    };
}

static RPCHelpMan protx_help()
{
    return RPCHelpMan{
        "protx",
        "Set of commands to execute ProTx related actions.\n"
        "To get help on individual commands, use \"help protx command\".\n"
        "\nAvailable commands:\n"
#ifdef ENABLE_WALLET
        "  register                 - Create and send ProTx to network\n"
        "  register_fund            - Fund, create and send ProTx to network\n"
        "  register_prepare         - Create an unsigned ProTx\n"
        "  register_legacy          - Create a ProTx by parsing BLS using the legacy scheme and send it to network\n"
        "  register_fund_legacy     - Fund and create a ProTx by parsing BLS using the legacy scheme, then send it to network\n"
        "  register_prepare_legacy  - Create an unsigned ProTx by parsing BLS using the legacy scheme\n"
        "  register_compute         - Create and send ProTx to network for a Compute masternode\n"
        "  register_fund_compute    - Fund, create and send ProTx to network for a Compute masternode\n"
        "  register_prepare_compute - Create an unsigned ProTx for a Compute masternode\n"
        "  register_submit          - Sign and submit a ProTx\n"
#endif
        "  list                     - List ProTxs\n"
        "  info                     - Return information about a ProTx\n"
#ifdef ENABLE_WALLET
        "  update_service           - Create and send ProUpServTx to network\n"
        "  update_service_compute   - Create and send ProUpServTx to network for a Compute masternode\n"
        "  update_registrar         - Create and send ProUpRegTx to network\n"
        "  update_registrar_legacy  - Create ProUpRegTx by parsing BLS using the legacy scheme, then send it to network\n"
        "  revoke                   - Create and send ProUpRevTx to network\n"
#endif
        "  diff                     - Calculate a diff and a proof between two masternode lists\n"
        "  listdiff                 - Calculate a full MN list diff between two masternode lists\n",
        {
            {"command", RPCArg::Type::STR, RPCArg::Optional::NO, "The command to execute"},
        },
        RPCResults{},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    throw JSONRPCError(RPC_INVALID_PARAMETER, "Must be a valid command");
},
    };
}

static RPCHelpMan bls_generate()
{
    return RPCHelpMan{
        "bls generate",
        "\nGenerates a new BLS secret/public key pair and returns it.\n"
        "With the wallet built in, it needs a loaded wallet that holds private keys (not one created with\n"
        "disable_private_keys), unlocked if it is encrypted, and also stores the new secret key in that wallet's\n"
        "BLS key store. A descriptor wallet stores it too, but does not count payments to its BLS address as its\n"
        "own (see listblsaddresses).\n"
        "The reply shows the secret key: anyone who has it can sign as the masternode operator, so keep it private.\n",
        {
            {"legacy", RPCArg::Type::BOOL, RPCArg::Default{false}, "Show the public key in the legacy BLS scheme, which only the\n"
                "protx *_legacy commands read. The default, the basic scheme, is what the other protx commands read; until V19 is\n"
                "active on the chain, as on mainnet, only the *_legacy ones are taken. Give a key only to a command of its scheme:\n"
                "in the other one it can be read as a different key. The secret key is the same either way."},
        },
        RPCResult{RPCResult::Type::OBJ,
                  "",
                  "",
                  {{RPCResult::Type::STR_HEX, "secret", "BLS secret key"},
                   {RPCResult::Type::STR_HEX, "public", "BLS public key"},
                   {RPCResult::Type::STR, "scheme", "BLS scheme (valid schemes: legacy, basic)"}}},
        RPCExamples{HelpExampleCli("bls generate", "")},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue {

#ifdef ENABLE_WALLET
            std::shared_ptr<CWallet> const pwallet = GetWalletForJSONRPCRequest(request);
            if (!pwallet) return NullUniValue;

            // The key made here is saved in the wallet, which one made without private keys does not allow.
            if (pwallet->IsWalletFlagSet(WALLET_FLAG_DISABLE_PRIVATE_KEYS)) {
                throw JSONRPCError(RPC_WALLET_ERROR, "Cannot generate a BLS key in a wallet with private keys disabled");
            }

            EnsureWalletIsUnlocked(*pwallet);
#endif

            CBLSSecretKey sk;
            sk.MakeNewKey();
            bool bls_legacy_scheme{false};
            if (!request.params[0].isNull()) {
                bls_legacy_scheme = ParseBoolV(request.params[0], "bls_legacy_scheme");
            }
            std::string bls_secret = sk.ToString();
#ifdef ENABLE_WALLET
            if (!pwallet->WriteToBLSWallet(bls_secret)) {
                throw JSONRPCError(RPC_WALLET_ERROR, "Failed to write BLS private key to wallet.");
            }
#endif

            UniValue ret(UniValue::VOBJ);
            ret.pushKV("secret", bls_secret);
            ret.pushKV("public", sk.GetPublicKey().ToString(bls_legacy_scheme));
            std::string bls_scheme_str = bls_legacy_scheme ? "legacy" : "basic";
            ret.pushKV("scheme", bls_scheme_str);
            return ret;
        },
    };
}

static RPCHelpMan bls_fromsecret()
{
    return RPCHelpMan{
        "bls fromsecret",
        "\nParses a BLS secret key and returns the secret/public key pair.\n",
        {
            {"secret", RPCArg::Type::STR, RPCArg::Optional::NO, "The BLS secret key"},
            {"legacy", RPCArg::Type::BOOL, RPCArg::Default{false}, "Show the public key in the legacy BLS scheme, which the protx *_legacy commands read; see \"help bls generate\""},
        },
        RPCResult{RPCResult::Type::OBJ,
                  "",
                  "",
                  {
                      {RPCResult::Type::STR_HEX, "secret", "BLS secret key"},
                      {RPCResult::Type::STR_HEX, "public", "BLS public key"},
                      {RPCResult::Type::STR, "scheme", "BLS scheme (valid schemes: legacy, basic)"},
                  }},
        RPCExamples{
            HelpExampleCli("bls fromsecret", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f")},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue {
            bool bls_legacy_scheme{false};
            if (!request.params[1].isNull()) {
                bls_legacy_scheme = ParseBoolV(request.params[1], "bls_legacy_scheme");
            }
            CBLSSecretKey sk = ParseBLSSecretKey(request.params[0].get_str(), "secretKey");
            UniValue ret(UniValue::VOBJ);
            ret.pushKV("secret", sk.ToString());
            ret.pushKV("public", sk.GetPublicKey().ToString(bls_legacy_scheme));
            std::string bls_scheme_str = bls_legacy_scheme ? "legacy" : "basic";
            ret.pushKV("scheme", bls_scheme_str);
            return ret;
        },
    };
}

static RPCHelpMan bls_help()
{
    return RPCHelpMan{"bls",
        "Set of commands to execute BLS related actions.\n"
        "To get help on individual commands, use \"help bls command\".\n"
        "\nAvailable commands:\n"
        "  generate          - Create a BLS secret/public key pair\n"
        "  fromsecret        - Parse a BLS secret key and return the secret/public key pair\n",
        {
            {"command", RPCArg::Type::STR, RPCArg::Optional::NO, "The command to execute"},
        },
        RPCResults{},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    throw JSONRPCError(RPC_INVALID_PARAMETER, "Must be a valid command");
},
    };
}

static RPCHelpMan dslstatus()
{
    return RPCHelpMan{"dslstatus",
        "\nReturns this node's DeFCon Sentinel Layer probe state for the current epoch.\n"
        "The pool is off-chain observation state; nothing here is a consensus verdict.\n",
        {},
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::BOOL, "active", "Whether the chain has reached the DSL activation height"},
                {RPCResult::Type::NUM, "activationheight", "The height from which the protocol runs"},
                {RPCResult::Type::NUM, "enforcementheight", "The height from which a verdict suspends rewards and bans, rather than only being recorded. 2147483647 means unreachable, i.e. never"},
                {RPCResult::Type::BOOL, "enforcing", "Whether the chain has reached that height"},
                {RPCResult::Type::NUM, "epoch", "The epoch currently being probed"},
                {RPCResult::Type::STR_HEX, "epochblockhash", "The epoch's base block hash"},
                {RPCResult::Type::NUM, "respondedcount", "Masternodes whose liveness announcement this node has seen this epoch"},
                {RPCResult::Type::NUM, "epochreports", "Signed sentinel reports pooled for the current epoch"},
                {RPCResult::Type::NUM, "onlinereports", "Of those, reports that observed the target online"},
                {RPCResult::Type::NUM, "missedreports", "Of those, reports that observed the target missing"},
                {RPCResult::Type::NUM, "storesize", "Reports held across the whole retained epoch window"},
                {RPCResult::Type::STR_HEX, "poolhash", "Order-independent digest of the reports pooled for the current epoch; equal on two nodes iff their pools hold the same reports"},
                {RPCResult::Type::OBJ, "candidate", "The verdict this node would aggregate from its own pool right now, before any quorum signs anything",
                {
                    {RPCResult::Type::NUM, "version", "The commitment format the epoch's boundary block requires: 1 = missed bitfield only, 2 = missed and observed"},
                    {RPCResult::Type::NUM, "missedcount", "Masternodes the local pool would mark MISSED"},
                    {RPCResult::Type::ARR, "missedprotxhashes", "Which ones, resolved against the epoch-base list in canonical order",
                    {
                        {RPCResult::Type::STR_HEX, "", "proTxHash"},
                    }},
                    {RPCResult::Type::NUM, "unobservedcount", "Masternodes the local pool reaches no verdict on, either way (version 2; always 0 on version 1, which judges everyone)"},
                    {RPCResult::Type::ARR, "unobservedprotxhashes", "Which ones, in canonical order",
                    {
                        {RPCResult::Type::STR_HEX, "", "proTxHash"},
                    }},
                }},
                {RPCResult::Type::ARR, "faults", "Injected faults active on this node (test networks only; empty elsewhere)",
                {
                    {RPCResult::Type::OBJ, "", "",
                    {
                        {RPCResult::Type::NUM, "id", "The fault id"},
                        {RPCResult::Type::STR, "kind", "The fault kind"},
                        {RPCResult::Type::STR, "scenarioId", "The scenario that asked for it"},
                        {RPCResult::Type::NUM, "expiryHeight", "First height at which it no longer applies"},
                        {RPCResult::Type::NUM, "hits", "How many times it held an action back"},
                    }},
                }},
            }},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    const ChainstateManager& chainman = EnsureChainman(node);
    dsl::CPoSeServiceManager& mgr = *CHECK_NONFATAL(node.dslman);

    const int tip_height = WITH_LOCK(cs_main, return chainman.ActiveChain().Height());
    const uint32_t epoch = mgr.CurrentEpoch();
    const auto reports = mgr.Store().GetReportsForEpoch(epoch);
    int64_t online{0}, missed{0};
    for (const auto& report : reports) {
        if (report.status == static_cast<uint8_t>(dsl::ServiceStatus::ONLINE)) ++online;
        if (report.status == static_cast<uint8_t>(dsl::ServiceStatus::MISSED)) ++missed;
    }

    // Both heights are reported, not just whether they have been reached.
    //
    // They are consensus parameters that arrive from the configuration file,
    // and until now nothing could be asked which values a running daemon
    // actually holds -- the conf on disk was the only evidence, and a conf is
    // not proof that the daemon read it. That distinction is not academic
    // here: a node started without -dslactivationheight rejects the first
    // service-commitment transaction as bad-txns-type and strands, and that
    // took an hour to diagnose precisely because no RPC would say what the
    // node believed.
    //
    // It also decides whether a fleet-wide roll of the enforcement height can
    // be verified at all. Below the height, and above it while nobody is
    // delinquent, a daemon that received the setting and one that did not
    // behave identically -- so no observation of the chain can separate them.
    // Asking each daemon is the only way, which makes this the difference
    // between checking the input and checking the state.
    const auto& consensus = Params().GetConsensus();
    UniValue ret(UniValue::VOBJ);
    ret.pushKV("active", tip_height >= consensus.nDSLActivationHeight);
    ret.pushKV("activationheight", consensus.nDSLActivationHeight);
    ret.pushKV("enforcementheight", consensus.nDSLEnforcementHeight);
    ret.pushKV("enforcing", tip_height >= consensus.nDSLEnforcementHeight);
    ret.pushKV("epoch", static_cast<int64_t>(epoch));
    ret.pushKV("epochblockhash", mgr.CurrentEpochHash().ToString());
    ret.pushKV("respondedcount", static_cast<int64_t>(mgr.RespondedCount()));
    ret.pushKV("epochreports", static_cast<int64_t>(reports.size()));
    ret.pushKV("onlinereports", online);
    ret.pushKV("missedreports", missed);
    ret.pushKV("storesize", static_cast<int64_t>(mgr.Store().Size()));

    // Convergence telemetry. The shadow phase has one open question -- does
    // every quorum member hold the same pool and so sign the same bitfield --
    // and until now the only witness was the miner's "pool diverged" log line
    // after the fact. These two fields let an observer compare hosts before
    // the boundary: the pool digest says whether the reports are the same,
    // and the candidate says whether the verdict is, which can differ (a
    // report that arrives after the signing offset changes the first and may
    // or may not change the second).
    {
        std::vector<uint256> hashes;
        hashes.reserve(reports.size());
        for (const auto& report : reports) hashes.push_back(::SerializeHash(report));
        std::sort(hashes.begin(), hashes.end());
        CHashWriter hw(SER_GETHASH, 0);
        for (const auto& h : hashes) hw << h;
        ret.pushKV("poolhash", hw.GetHash().ToString());
    }
    {
        UniValue candidate(UniValue::VOBJ);
        UniValue missedHashes(UniValue::VARR);
        UniValue unobservedHashes(UniValue::VARR);
        int64_t missedCount = 0;
        int64_t unobservedCount = 0;
        int64_t version = 0;
        CDeterministicMNManager* dmnman = node.dmnman.get();
        const CBlockIndex* base = nullptr;
        if (dmnman != nullptr && consensus.nDSLEpochInterval > 0) {
            const int64_t baseHeight = static_cast<int64_t>(epoch) * consensus.nDSLEpochInterval;
            LOCK(cs_main);
            if (baseHeight >= 0 && baseHeight <= chainman.ActiveChain().Height()) {
                base = chainman.ActiveChain()[static_cast<int>(baseHeight)];
            }
        }
        if (base != nullptr) {
            const auto list = dmnman->GetListForBlock(base);
            dsl::PerfTimer rpc_timer(epoch, base->GetBlockHash(), dsl::PerfMetric::RPC_BUILD);
            const auto built = dsl::BuildServiceCommitment(epoch, base->GetBlockHash(), Consensus::LLMQType::LLMQ_NONE,
                                                            uint256(), reports, list, consensus);
            rpc_timer.Stop();
            // the same canonical order ApplyServiceCommitment resolves bits by
            std::vector<uint256> order;
            order.reserve(list.GetAllMNsCount());
            list.ForEachMN(false, [&](const auto& dmn) { order.push_back(dmn.proTxHash); });
            std::sort(order.begin(), order.end());
            version = built.nVersion;
            for (size_t i = 0; i < order.size() && i < built.missed.size(); ++i) {
                if (built.missed[i]) {
                    ++missedCount;
                    missedHashes.push_back(order[i].ToString());
                }
                if (!built.IsObserved(i)) {
                    ++unobservedCount;
                    unobservedHashes.push_back(order[i].ToString());
                }
            }
        }
        candidate.pushKV("version", version);
        candidate.pushKV("missedcount", missedCount);
        candidate.pushKV("missedprotxhashes", missedHashes);
        candidate.pushKV("unobservedcount", unobservedCount);
        candidate.pushKV("unobservedprotxhashes", unobservedHashes);
        ret.pushKV("candidate", candidate);
    }
    {
        UniValue faults(UniValue::VARR);
        if (node.faultinjector != nullptr && node.faultinjector->Enabled()) {
            for (const auto& fault : node.faultinjector->List(tip_height)) {
                UniValue obj(UniValue::VOBJ);
                obj.pushKV("id", fault.id);
                obj.pushKV("kind", std::string{dsl::FaultKindName(fault.kind)});
                obj.pushKV("scenarioId", fault.scenarioId);
                obj.pushKV("expiryHeight", fault.expiryHeight);
                obj.pushKV("hits", fault.hits);
                faults.push_back(obj);
            }
        }
        ret.pushKV("faults", faults);
    }
    return ret;
},
    };
}


// ---------------------------------------------------------------------------
// DSL fault injection: `faultinject set|list|clear`. Test networks only.
//
// Two gates, both fail-closed and both independent of the caller's intent. The
// injector exists only when the node was started with -enablefaultinjection=1,
// which startup refuses outside devnet and regtest; and the RPC answers only a
// caller authenticated with the datadir cookie -- an operator on the machine,
// never an rpcuser/rpcauth credential that a remote orchestrator might hold.
// The explorer's simulator therefore talks to this through its node-local
// wrapper, exactly as it does for service and network faults.
// ---------------------------------------------------------------------------

static const std::string FAULT_RPC_COOKIE_USER = "__cookie__";

static dsl::CFaultInjector& EnsureFaultInjector(const JSONRPCRequest& request, const NodeContext& node)
{
    if (request.authUser != FAULT_RPC_COOKIE_USER) {
        throw JSONRPCError(RPC_INVALID_REQUEST,
                           "faultinject is only available to a caller authenticated with the datadir cookie");
    }
    if (node.faultinjector == nullptr || !node.faultinjector->Enabled()) {
        throw JSONRPCError(RPC_MISC_ERROR,
                           strprintf("fault injection is disabled: start with %s=1, which only devnet and regtest accept",
                                     dsl::FAULT_INJECTION_ARG));
    }
    return *node.faultinjector;
}

static UniValue FaultToJson(const dsl::Fault& fault)
{
    UniValue obj(UniValue::VOBJ);
    obj.pushKV("id", fault.id);
    obj.pushKV("kind", std::string{dsl::FaultKindName(fault.kind)});
    obj.pushKV("setAtHeight", fault.setAtHeight);
    obj.pushKV("expiryHeight", fault.expiryHeight);
    obj.pushKV("param", static_cast<int64_t>(fault.param));
    obj.pushKV("scenarioId", fault.scenarioId);
    obj.pushKV("hits", fault.hits);
    return obj;
}

static std::string FaultKindHelp()
{
    std::string s;
    for (const auto kind : dsl::AllFaultKinds()) {
        if (!s.empty()) s += ", ";
        s += dsl::FaultKindName(kind);
    }
    return s;
}

static RPCHelpMan faultinject_help()
{
    return RPCHelpMan{
        "faultinject",
        "DSL fault injection on devnet and regtest (requires -enablefaultinjection=1 and cookie authentication).\n"
        "To get help on individual commands, use \"help faultinject command\".\n"
        "\nAvailable commands:\n"
        "  set    - Arm a fault until an expiry height\n"
        "  list   - List the faults still active\n"
        "  clear  - Drop one fault by id, or all of them\n",
        {
            {"command", RPCArg::Type::STR, RPCArg::Optional::NO, "The command to execute"},
        },
        RPCResults{},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    throw JSONRPCError(RPC_INVALID_PARAMETER, "Must be a valid command");
},
    };
}

static RPCHelpMan faultinject_set()
{
    return RPCHelpMan{"faultinject set",
        "Arm a DSL fault on this node until the given height. The fault is process-local: it is never written\n"
        "to disk and does not survive a restart. The expiry block itself is already clean.\n",
        {
            {"kind", RPCArg::Type::STR, RPCArg::Optional::NO, "One of: " + FaultKindHelp()},
            {"expiryHeight", RPCArg::Type::NUM, RPCArg::Optional::NO, "First height at which the fault no longer applies; must be above the current height"},
            {"scenarioId", RPCArg::Type::STR, RPCArg::Optional::NO, "The experiment this fault belongs to, recorded on the fault for telemetry and audit"},
            {"param", RPCArg::Type::NUM, RPCArg::Default{0}, "Delay in blocks for the *-delay kinds; unused otherwise"},
        },
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::NUM, "id", "The fault id, unique for this process"},
                {RPCResult::Type::STR, "kind", "The fault kind"},
                {RPCResult::Type::NUM, "setAtHeight", "The chain height when the fault was armed"},
                {RPCResult::Type::NUM, "expiryHeight", "First height at which it no longer applies"},
                {RPCResult::Type::NUM, "param", "The kind-specific parameter"},
                {RPCResult::Type::STR, "scenarioId", "The scenario that asked for it"},
                {RPCResult::Type::NUM, "hits", "How many times the fault held an action back"},
            }},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    dsl::CFaultInjector& injector = EnsureFaultInjector(request, node);
    const ChainstateManager& chainman = EnsureChainman(node);

    const std::string kindName = request.params[0].get_str();
    const auto kind = dsl::FaultKindFromName(kindName);
    if (!kind.has_value()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, strprintf("unknown fault kind '%s'; expected one of: %s", kindName, FaultKindHelp()));
    }
    const int expiryHeight = ParseInt32V(request.params[1], "expiryHeight");
    const std::string scenarioId = request.params[2].get_str();
    if (scenarioId.empty()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "scenarioId must not be empty");
    }
    // ParseInt64V, not get_int64(): defcon-cli has no conversion entry for a
    // subcommand whose argument types differ by subcommand (`set` takes a kind
    // string where `clear` takes an id), so a cli caller sends every argument
    // as a string. The lab wrapper is exactly that caller, and it was refused
    // with "JSON value is not an integer" until this accepted numeric strings.
    const int64_t param = request.params[3].isNull() ? 0 : ParseInt64V(request.params[3], "param");
    if (param < 0 || param > std::numeric_limits<uint32_t>::max()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "param is out of range");
    }
    const int currentHeight = WITH_LOCK(cs_main, return chainman.ActiveChain().Height());
    if (expiryHeight <= currentHeight) {
        throw JSONRPCError(RPC_INVALID_PARAMETER,
                           strprintf("expiryHeight %d must be above the current height %d", expiryHeight, currentHeight));
    }
    const auto fault = injector.Set(*kind, currentHeight, expiryHeight, static_cast<uint32_t>(param), scenarioId);
    if (!fault.has_value()) {
        // every reason is checked above except the kind-specific ones
        throw JSONRPCError(RPC_INVALID_PARAMETER, "the fault was refused: a delay kind needs a non-zero param");
    }
    LogPrintf("FAULTINJECT armed id=%d kind=%s expiry=%d scenario=%s\n", fault->id,
              dsl::FaultKindName(fault->kind), fault->expiryHeight, fault->scenarioId);
    return FaultToJson(*fault);
},
    };
}

static RPCHelpMan faultinject_list()
{
    return RPCHelpMan{"faultinject list",
        "List the DSL faults still active on this node at the current height.\n",
        {},
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::BOOL, "enabled", "Whether the node was started with fault injection enabled"},
                {RPCResult::Type::NUM, "height", "The chain height the list was evaluated at"},
                {RPCResult::Type::ARR, "faults", "The active faults, oldest first",
                {
                    {RPCResult::Type::OBJ, "", "",
                    {
                        {RPCResult::Type::NUM, "id", "The fault id"},
                        {RPCResult::Type::STR, "kind", "The fault kind"},
                        {RPCResult::Type::NUM, "setAtHeight", "The chain height when the fault was armed"},
                        {RPCResult::Type::NUM, "expiryHeight", "First height at which it no longer applies"},
                        {RPCResult::Type::NUM, "param", "The kind-specific parameter"},
                        {RPCResult::Type::STR, "scenarioId", "The scenario that asked for it"},
                        {RPCResult::Type::NUM, "hits", "How many times the fault held an action back"},
                    }},
                }},
            }},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    dsl::CFaultInjector& injector = EnsureFaultInjector(request, node);
    const ChainstateManager& chainman = EnsureChainman(node);
    const int currentHeight = WITH_LOCK(cs_main, return chainman.ActiveChain().Height());
    UniValue faults(UniValue::VARR);
    for (const auto& fault : injector.List(currentHeight)) faults.push_back(FaultToJson(fault));
    UniValue ret(UniValue::VOBJ);
    ret.pushKV("enabled", injector.Enabled());
    ret.pushKV("height", currentHeight);
    ret.pushKV("faults", faults);
    return ret;
},
    };
}

static RPCHelpMan faultinject_clear()
{
    return RPCHelpMan{"faultinject clear",
        "Drop one DSL fault by id, or every fault when no id is given.\n",
        {
            {"id", RPCArg::Type::NUM, RPCArg::DefaultHint{"all faults"}, "The fault id to drop"},
        },
        RPCResult{
            RPCResult::Type::OBJ, "", "",
            {
                {RPCResult::Type::NUM, "cleared", "How many faults were dropped"},
            }},
        RPCExamples{""},
        [&](const RPCHelpMan& self, const JSONRPCRequest& request) -> UniValue
{
    const NodeContext& node = EnsureAnyNodeContext(request.context);
    dsl::CFaultInjector& injector = EnsureFaultInjector(request, node);
    size_t cleared = 0;
    if (request.params[0].isNull()) {
        cleared = injector.Clear();
    } else {
        const int64_t id = ParseInt64V(request.params[0], "id");
        if (id < 1) throw JSONRPCError(RPC_INVALID_PARAMETER, "id must be positive");
        cleared = injector.Clear(static_cast<uint64_t>(id)) ? 1 : 0;
    }
    LogPrintf("FAULTINJECT cleared %d fault(s)\n", cleared);
    UniValue ret(UniValue::VOBJ);
    ret.pushKV("cleared", static_cast<int64_t>(cleared));
    return ret;
},
    };
}

void RegisterEvoRPCCommands(CRPCTable &tableRPC)
{
// clang-format off
static const CRPCCommand commands[] =
{ //  category              actor (function)                   status
  //  --------------------- ---------------------------------- ----------------------
    { "keys and signatures", &bls_help,                        },
    { "keys and signatures", &bls_generate,                    },
    { "keys and signatures", &bls_fromsecret,                  },
    { "masternodes",        &protx_help,                       },
#ifdef ENABLE_WALLET
    { "masternodes",        &protx_register,                   },
    { "masternodes",        &protx_register_compute,           },
    { "masternodes",        &protx_register_legacy,            },
    { "masternodes",        &protx_register_fund,              },
    { "masternodes",        &protx_register_fund_compute,      },
    { "masternodes",        &protx_register_fund_legacy,       },
    { "masternodes",        &protx_register_prepare,           },
    { "masternodes",        &protx_register_prepare_compute,   },
    { "masternodes",        &protx_register_prepare_legacy,    },
    { "masternodes",        &protx_update_service,             },
    { "masternodes",        &protx_update_service_compute,     },
    { "masternodes",        &protx_register_submit,            },
    { "masternodes",        &protx_update_registrar,           },
    { "masternodes",        &protx_update_registrar_legacy,    },
    { "masternodes",        &protx_revoke,                     },
#endif
    { "sentinel",           &dslstatus,                        },
    // The fault injector is a lab instrument: the node refuses to start with it outside regtest and devnet.
    { "sentinel",           &faultinject_help,                 RPCStatus::DEVELOPER },
    { "sentinel",           &faultinject_set,                  RPCStatus::DEVELOPER },
    { "sentinel",           &faultinject_list,                 RPCStatus::DEVELOPER },
    { "sentinel",           &faultinject_clear,                RPCStatus::DEVELOPER },
    { "masternodes",        &protx_list,                       },
    { "masternodes",        &protx_info,                       },
    { "masternodes",        &protx_diff,                       },
    { "masternodes",        &protx_listdiff,                   },
    { "hidden",             &evodb_verify,                     },
    { "hidden",             &evodb_repair,                     },
};
// clang-format on
    for (const auto& command : commands) {
        tableRPC.appendCommand(command.name, &command);
    }
}
