// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_WALLET_TEST_FORWARDING_CHAIN_H
#define BITCOIN_WALLET_TEST_FORWARDING_CHAIN_H

#include <interfaces/chain.h>
#include <interfaces/handler.h>
#include <policy/feerate.h>
#include <primitives/block.h>
#include <rpc/server.h>
#include <util/translation.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/**
 * A chain interface that passes every call on to another one: the base of a
 * test's chain that answers, or watches, a few of the calls itself.
 */
class ForwardingChain : public interfaces::Chain
{
public:
    explicit ForwardingChain(interfaces::Chain& inner) : m_inner(inner) {}

    bool findBlock(const uint256& hash, const interfaces::FoundBlock& block) override { return m_inner.findBlock(hash, block); }
    std::optional<int> getHeight() override { return m_inner.getHeight(); }
    uint256 getBlockHash(int height) override { return m_inner.getBlockHash(height); }
    bool haveBlockOnDisk(int height) override { return m_inner.haveBlockOnDisk(height); }
    std::optional<int> findFork(const uint256& hash, std::optional<int>* height) override { return m_inner.findFork(hash, height); }
    CBlockLocator getTipLocator() override { return m_inner.getTipLocator(); }
    std::optional<int> findLocatorFork(const CBlockLocator& locator) override { return m_inner.findLocatorFork(locator); }
    bool checkFinalTx(const CTransaction& tx) override { return m_inner.checkFinalTx(tx); }
    bool isInstantSendLockedTx(const uint256& hash) override { return m_inner.isInstantSendLockedTx(hash); }
    bool hasChainLock(int height, const uint256& hash) override { return m_inner.hasChainLock(height, hash); }
    std::vector<COutPoint> listMNCollaterials(const std::vector<std::pair<const CTransactionRef&, uint32_t>>& outputs) override { return m_inner.listMNCollaterials(outputs); }
    bool findFirstBlockWithTimeAndHeight(int64_t min_time, int min_height, const interfaces::FoundBlock& block) override { return m_inner.findFirstBlockWithTimeAndHeight(min_time, min_height, block); }
    bool findAncestorByHeight(const uint256& block_hash, int ancestor_height, const interfaces::FoundBlock& ancestor_out) override { return m_inner.findAncestorByHeight(block_hash, ancestor_height, ancestor_out); }
    bool findAncestorByHash(const uint256& block_hash, const uint256& ancestor_hash, const interfaces::FoundBlock& ancestor_out) override { return m_inner.findAncestorByHash(block_hash, ancestor_hash, ancestor_out); }
    bool findCommonAncestor(const uint256& block_hash1, const uint256& block_hash2, const interfaces::FoundBlock& ancestor_out, const interfaces::FoundBlock& block1_out, const interfaces::FoundBlock& block2_out) override { return m_inner.findCommonAncestor(block_hash1, block_hash2, ancestor_out, block1_out, block2_out); }
    void findCoins(std::map<COutPoint, Coin>& coins) override { m_inner.findCoins(coins); }
    void findMixingInputs(std::map<COutPoint, bool>& inputs) override { m_inner.findMixingInputs(inputs); }
    double guessVerificationProgress(const uint256& block_hash) override { return m_inner.guessVerificationProgress(block_hash); }
    bool hasBlocks(const uint256& block_hash, int min_height, std::optional<int> max_height) override { return m_inner.hasBlocks(block_hash, min_height, max_height); }
    bool isInMempool(const uint256& txid) override { return m_inner.isInMempool(txid); }
    bool hasDescendantsInMempool(const uint256& txid) override { return m_inner.hasDescendantsInMempool(txid); }
    bool broadcastTransaction(const CTransactionRef& tx, const CAmount& max_tx_fee, bool relay, bilingual_str& err_string) override { return m_inner.broadcastTransaction(tx, max_tx_fee, relay, err_string); }
    void getTransactionAncestry(const uint256& txid, size_t& ancestors, size_t& descendants) override { m_inner.getTransactionAncestry(txid, ancestors, descendants); }
    void getPackageLimits(unsigned int& limit_ancestor_count, unsigned int& limit_descendant_count) override { m_inner.getPackageLimits(limit_ancestor_count, limit_descendant_count); }
    bool checkChainLimits(const CTransactionRef& tx) override { return m_inner.checkChainLimits(tx); }
    CFeeRate estimateSmartFee(int num_blocks, bool conservative, FeeCalculation* calc) override { return m_inner.estimateSmartFee(num_blocks, conservative, calc); }
    unsigned int estimateMaxBlocks() override { return m_inner.estimateMaxBlocks(); }
    CFeeRate mempoolMinFee() override { return m_inner.mempoolMinFee(); }
    CFeeRate relayMinFee() override { return m_inner.relayMinFee(); }
    CFeeRate relayIncrementalFee() override { return m_inner.relayIncrementalFee(); }
    CFeeRate relayDustFee() override { return m_inner.relayDustFee(); }
    bool havePruned() override { return m_inner.havePruned(); }
    bool isReadyToBroadcast() override { return m_inner.isReadyToBroadcast(); }
    bool isInitialBlockDownload() override { return m_inner.isInitialBlockDownload(); }
    bool shutdownRequested() override { return m_inner.shutdownRequested(); }
    void initMessage(const std::string& message) override { m_inner.initMessage(message); }
    void initWarning(const bilingual_str& message) override { m_inner.initWarning(message); }
    void initError(const bilingual_str& message) override { m_inner.initError(message); }
    void showProgress(const std::string& title, int progress, bool resume_possible) override { m_inner.showProgress(title, progress, resume_possible); }
    std::unique_ptr<interfaces::Handler> handleNotifications(std::shared_ptr<Notifications> notifications) override { return m_inner.handleNotifications(std::move(notifications)); }
    void waitForNotificationsIfTipChanged(const uint256& old_tip) override { m_inner.waitForNotificationsIfTipChanged(old_tip); }
    std::unique_ptr<interfaces::Handler> handleRpc(const CRPCCommand& command) override { return m_inner.handleRpc(command); }
    bool rpcEnableDeprecated(const std::string& method) override { return m_inner.rpcEnableDeprecated(method); }
    void rpcRunLater(const std::string& name, std::function<void()> fn, int64_t seconds) override { m_inner.rpcRunLater(name, std::move(fn), seconds); }
    util::SettingsValue getSetting(const std::string& arg) override { return m_inner.getSetting(arg); }
    std::vector<util::SettingsValue> getSettingsList(const std::string& arg) override { return m_inner.getSettingsList(arg); }
    util::SettingsValue getRwSetting(const std::string& name) override { return m_inner.getRwSetting(name); }
    bool updateRwSetting(const std::string& name, const util::SettingsValue& value, bool write) override { return m_inner.updateRwSetting(name, value, write); }
    void requestMempoolTransactions(Notifications& notifications) override { m_inner.requestMempoolTransactions(notifications); }
    bool hasAssumedValidChain() override { return m_inner.hasAssumedValidChain(); }

protected:
    interfaces::Chain& m_inner;
};

#endif // BITCOIN_WALLET_TEST_FORWARDING_CHAIN_H
