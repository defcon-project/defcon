// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2020 The Bitcoin Core developers
// Copyright (c) 2014-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <node/miner.h>

#include <chain.h>
#include <chainparams.h>
#include <consensus/amount.h>
#include <consensus/consensus.h>
#include <consensus/merkle.h>
#include <consensus/tx_verify.h>
#include <consensus/validation.h>
#include <deploymentstatus.h>
#include <node/context.h>
#include <policy/feerate.h>
#include <policy/policy.h>
#include <pow.h>
#include <primitives/transaction.h>
#include <timedata.h>
#include <util/moneystr.h>
#include <util/system.h>
#include <validation.h>

#include <evo/specialtx.h>
#include <evo/cbtx.h>
#include <evo/chainhelper.h>
#include <evo/specialtxman.h>
#include <evo/creditpool.h>
#include <evo/deterministicmns.h>
#include <evo/mnhftx.h>
#include <evo/pose_service.h>
#include <evo/pose_service_manager.h>
#include <evo/pose_service_metrics.h>
#include <evo/pose_service_faults.h>
#include <evo/simplifiedmns.h>
#include <governance/governance.h>
#include <llmq/blockprocessor.h>
#include <llmq/chainlocks.h>
#include <llmq/context.h>
#include <llmq/instantsend.h>
#include <llmq/options.h>
#include <llmq/signing.h>
#include <masternode/payments.h>
#include <spork.h>

#include <algorithm>
#include <utility>

int64_t UpdateTime(CBlockHeader* pblock, const Consensus::Params& consensusParams, const CBlockIndex* pindexPrev)
{
    int64_t nOldTime = pblock->nTime;
    int64_t nNewTime = std::max(pindexPrev->GetMedianTimePast() + 1, GetAdjustedTime());

    if (nOldTime < nNewTime) {
        pblock->nTime = nNewTime;
    }

    // Updating time can change work required on testnet:
    if (consensusParams.fPowAllowMinDifficultyBlocks) {
        pblock->nBits = GetNextWorkRequired(pindexPrev, pblock, consensusParams);
    }

    return nNewTime - nOldTime;
}

BlockAssembler::Options::Options()
{
    blockMinFeeRate = CFeeRate(DEFAULT_BLOCK_MIN_TX_FEE);
    nBlockMaxSize = DEFAULT_BLOCK_MAX_SIZE;
}

BlockAssembler::BlockAssembler(CChainState& chainstate, const NodeContext& node, const CTxMemPool& mempool, const CChainParams& params, const Options& options) :
      m_blockman(chainstate.m_blockman),
      m_cpoolman(*Assert(node.cpoolman)),
      m_chain_helper(chainstate.ChainHelper()),
      m_chainstate(chainstate),
      m_dmnman(*Assert(node.dmnman)),
      m_evoDb(*Assert(node.evodb)),
      m_mnhfman(*Assert(node.mnhf_manager)),
      m_clhandler(*Assert(Assert(node.llmq_ctx)->clhandler)),
      m_isman(*Assert(Assert(node.llmq_ctx)->isman)),
      chainparams(params),
      m_mempool(mempool),
      m_quorum_block_processor(*Assert(Assert(node.llmq_ctx)->quorum_block_processor)),
      m_qman(*Assert(Assert(node.llmq_ctx)->qman)),
      m_dslman(node.dslman.get()),
      m_faultinjector(node.faultinjector.get()),
      m_sigman(node.llmq_ctx->sigman.get())
{
    blockMinFeeRate = options.blockMinFeeRate;
    nBlockMaxSize = options.nBlockMaxSize;
}

static BlockAssembler::Options DefaultOptions()
{
    // Block resource limits
    BlockAssembler::Options options;
    options.nBlockMaxSize = DEFAULT_BLOCK_MAX_SIZE;
    if (gArgs.IsArgSet("-blockmaxsize")) {
        options.nBlockMaxSize = gArgs.GetArg("-blockmaxsize", DEFAULT_BLOCK_MAX_SIZE);
    }
    if (gArgs.IsArgSet("-blockmintxfee")) {
        std::optional<CAmount> parsed = ParseMoney(gArgs.GetArg("-blockmintxfee", ""));
        options.blockMinFeeRate = CFeeRate{parsed.value_or(DEFAULT_BLOCK_MIN_TX_FEE)};
    } else {
        options.blockMinFeeRate = CFeeRate{DEFAULT_BLOCK_MIN_TX_FEE};
    }
    return options;
}

BlockAssembler::BlockAssembler(CChainState& chainstate, const NodeContext& node, const CTxMemPool& mempool, const CChainParams& params)
    : BlockAssembler(chainstate, node, mempool, params, DefaultOptions()) {}

void BlockAssembler::resetBlock()
{
    inBlock.clear();

    // Reserve space for coinbase tx
    nBlockSize = 1000;
    nBlockSigOps = 100;

    // These counters do not include coinbase tx
    nBlockTx = 0;
    nFees = 0;
}

std::unique_ptr<CBlockTemplate> BlockAssembler::CreateNewBlock(const CScript& scriptPubKeyIn, bool fProofOfStake)
{
    int64_t nTimeStart = GetTimeMicros();

    resetBlock();

    pblocktemplate.reset(new CBlockTemplate());

    if (!pblocktemplate.get()) {
        return nullptr;
    }
    CBlock* const pblock = &pblocktemplate->block; // pointer for convenience

    // Add dummy coinbase tx as first transaction
    pblock->vtx.emplace_back();
    pblocktemplate->vTxFees.push_back(-1); // updated at end
    pblocktemplate->vTxSigOps.push_back(-1); // updated at end

    LOCK2(cs_main, m_mempool.cs);
    CBlockIndex* pindexPrev = m_chainstate.m_chain.Tip();
    assert(pindexPrev != nullptr);
    // A block the best ChainLock does not build on is orphaned as soon as the locked block arrives.
    if (!m_clhandler.CanBuildOn(*pindexPrev)) {
        const std::string why{strprintf("%s: a block on %s would conflict with %s", __func__,
                                        pindexPrev->GetBlockHash().ToString(), m_clhandler.GetBestChainLock().ToString())};
        if (fProofOfStake) {
            // The minter takes no template as nothing to stake on yet, and looks again shortly.
            LogPrint(BCLog::POS, "%s\n", why);
            return nullptr;
        }
        throw std::runtime_error(why);
    }
    nHeight = pindexPrev->nHeight + 1;

    const bool fDIP0001Active_context{DeploymentActiveAfter(pindexPrev, chainparams.GetConsensus(), Consensus::DEPLOYMENT_DIP0001)};
    const bool fDIP0003Active_context{DeploymentActiveAfter(pindexPrev, chainparams.GetConsensus(), Consensus::DEPLOYMENT_DIP0003)};
    const bool fDIP0008Active_context{DeploymentActiveAfter(pindexPrev, chainparams.GetConsensus(), Consensus::DEPLOYMENT_DIP0008)};
    const bool fV20Active_context{DeploymentActiveAfter(pindexPrev, chainparams.GetConsensus(), Consensus::DEPLOYMENT_V20)};

    // Limit size to between 1K and MaxBlockSize()-1K for sanity:
    nBlockMaxSize = std::max<unsigned int>(1000, std::min<unsigned int>(MaxBlockSize(fDIP0001Active_context) - 1000, nBlockMaxSize));
    nBlockMaxSigOps = MaxBlockSigOps(fDIP0001Active_context);

    pblock->nVersion = g_versionbitscache.ComputeBlockVersion(pindexPrev, chainparams.GetConsensus());
    // Non-mainnet only: allow overriding block.nVersion with
    // -blockversion=N to test forking scenarios
    if (Params().NetworkIDString() != CBaseChainParams::MAIN) {
        pblock->nVersion = gArgs.GetArg("-blockversion", pblock->nVersion);
    }

    pblock->nTime = GetAdjustedTime();
    m_lock_time_cutoff = pindexPrev->GetMedianTimePast();

    if (fDIP0003Active_context) {
        for (const Consensus::LLMQParams& params : llmq::GetEnabledQuorumParams(pindexPrev)) {
            std::vector<CTransactionRef> vqcTx;
            if (m_quorum_block_processor.GetMineableCommitmentsTx(params,
                                                                  nHeight,
                                                                  vqcTx)) {
                for (const auto& qcTx : vqcTx) {
                    pblock->vtx.emplace_back(qcTx);
                    pblocktemplate->vTxFees.emplace_back(0);
                    pblocktemplate->vTxSigOps.emplace_back(0);
                    nBlockSize += qcTx->GetTotalSize();
                    ++nBlockTx;
                }
            }
        }

        // A DSL service commitment closes the observation epoch that ended at
        // this boundary. The miner rebuilds the commitment from its own report
        // pool and attaches the quorum's recovered signature when the hash it
        // signed matches. When its own pool no longer reproduces that hash, or
        // no recovered signature reached it, it attaches the commitment the
        // quorum's members relayed -- the bytes the signature covers -- once the
        // block rule has accepted it at this height. Without either, the epoch
        // closes without a commitment, never with a wrong one.
        const auto& consensus = chainparams.GetConsensus();
        if (m_dslman != nullptr && m_sigman != nullptr && consensus.nDSLEpochInterval > 0 &&
            nHeight >= consensus.nDSLActivationHeight &&
            nHeight - consensus.nDSLEpochInterval >= consensus.nDSLActivationHeight &&
            nHeight % consensus.nDSLEpochInterval == 0) {
            const uint32_t closedEpoch = static_cast<uint32_t>(nHeight / consensus.nDSLEpochInterval) - 1;
            const CBlockIndex* pindexEpochBase = pindexPrev->GetAncestor(nHeight - consensus.nDSLEpochInterval);
            // An injected commitment-skip fault (test networks only) makes this
            // producer leave the epoch's commitment out of its block. The template
            // is otherwise unchanged, and the next producer without the fault
            // attaches it -- a commitment is per (type, epoch), not per height.
            const std::optional<dsl::Fault> skip = m_faultinjector != nullptr
                ? m_faultinjector->Apply(dsl::FaultKind::COMMITMENT_SKIP, pindexPrev->nHeight)
                : std::nullopt;
            if (skip.has_value()) {
                LogPrintf("FAULTINJECT commitment for epoch %d withheld from the block template at height %d: fault %d (%s)\n",
                          closedEpoch, nHeight, skip->id, skip->scenarioId);
            }
            const auto llmqType = llmq::GetChainLocksLLMQType(consensus, nHeight);
            llmq::CRecoveredSig recSig;
            CPoSeServiceCommitment requestProbe;
            requestProbe.nEpoch = closedEpoch;
            // The request id is bound to the epoch base, so the probe must carry
            // it too or it would look for a session that was never opened.
            if (pindexEpochBase != nullptr) requestProbe.epochBlockHash = pindexEpochBase->GetBlockHash();
            // A commitment the quorum's members relayed, attached only if this
            // block can carry it: the transaction rule, plus the bitfield size
            // against the epoch-base list, which the block rule checks only when
            // the block is connected -- a template failing it would throw at the
            // CbTx merkle root instead of leaving the commitment out. Either
            // refusal costs this producer the commitment, never the block.
            const auto attach_relayed = [&](const std::optional<CPoSeServiceCommitment>& relayed, const char* why) {
                if (!relayed.has_value()) return false;
                const size_t list_size = m_dmnman.GetListForBlock(pindexEpochBase).GetAllMNsCount();
                if (relayed->missed.size() != list_size) {
                    LogPrintf("%s: relayed DSL service commitment for epoch %d refused: a bitfield of %d for a list of %d\n",
                              __func__, closedEpoch, relayed->missed.size(), list_size);
                    return false;
                }
                CMutableTransaction tx = dsl::MakeServiceCommitmentTx(*relayed).tx;
                CPoSeServiceCommitmentTxPayload payload;
                payload.commitment = *relayed;
                SetTxPayload(tx, payload);
                TxValidationState state;
                if (!CheckPoSeServiceCommitmentTx(m_chainstate.m_chainman, m_qman, CTransaction(tx), pindexPrev, state)) {
                    LogPrintf("%s: relayed DSL service commitment for epoch %d refused by the block rule: %s\n",
                              __func__, closedEpoch, state.ToString());
                    return false;
                }
                const CTransactionRef dslTx = MakeTransactionRef(tx);
                pblock->vtx.emplace_back(dslTx);
                pblocktemplate->vTxFees.emplace_back(0);
                pblocktemplate->vTxSigOps.emplace_back(0);
                nBlockSize += dslTx->GetTotalSize();
                ++nBlockTx;
                LogPrintf("%s: attached the DSL service commitment the quorum signed for epoch %d, relayed by its members (%s), missed=%d, unobserved=%d\n",
                          __func__, closedEpoch, why, relayed->CountMissed(), relayed->CountUnobserved());
                return true;
            };
            if (!skip.has_value() && pindexEpochBase != nullptr &&
                m_sigman->GetRecoveredSigForId(llmqType, requestProbe.GetRequestId(), recSig)) {
                dsl::PerfTimer miner_timer(closedEpoch, pindexEpochBase->GetBlockHash(), dsl::PerfMetric::MINER_BUILD);
                auto candidate = dsl::BuildServiceCommitmentTx(
                    closedEpoch, pindexEpochBase->GetBlockHash(), llmqType, recSig.getQuorumHash(),
                    m_dslman->Store().GetReportsForEpoch(closedEpoch),
                    m_dmnman.GetListForBlock(pindexEpochBase), consensus);
                miner_timer.Stop();
                if (candidate.msgHash == recSig.getMsgHash()) {
                    CPoSeServiceCommitmentTxPayload payload;
                    payload.commitment = candidate.commitment;
                    payload.commitment.quorumSig = recSig.sig.Get();
                    SetTxPayload(candidate.tx, payload);
                    const CTransactionRef dslTx = MakeTransactionRef(candidate.tx);
                    pblock->vtx.emplace_back(dslTx);
                    pblocktemplate->vTxFees.emplace_back(0);
                    pblocktemplate->vTxSigOps.emplace_back(0);
                    nBlockSize += dslTx->GetTotalSize();
                    ++nBlockTx;
                    LogPrintf("%s: attached DSL service commitment for epoch %d (format v%d), missed=%d, unobserved=%d\n",
                              __func__, closedEpoch, candidate.commitment.nVersion,
                              candidate.commitment.CountMissed(), candidate.commitment.CountUnobserved());
                } else if (!attach_relayed(m_dslman->SignedCommitment(closedEpoch, pindexEpochBase->GetBlockHash(),
                                                                      recSig.getMsgHash()),
                                           "this producer's own pool diverged")) {
                    LogPrintf("%s: DSL report pool diverged from the quorum for epoch %d, no commitment\n",
                              __func__, closedEpoch);
                }
            } else if (!skip.has_value() &&
                       !(pindexEpochBase != nullptr &&
                         attach_relayed(m_dslman->SignedCommitment(closedEpoch, pindexEpochBase->GetBlockHash(),
                                                                   std::nullopt),
                                        "no recovered signature reached this producer"))) {
                // The branch the field met and could not explain (F-2026-140):
                // the boundary block goes out without the epoch's commitment,
                // and until now without a word. Same verbosity as its two
                // siblings above, because it is the same decision.
                if (pindexEpochBase == nullptr) {
                    LogPrintf("%s: DSL epoch %d closes at height %d but its base block is not on this branch; block built without the commitment\n",
                              __func__, closedEpoch, nHeight);
                } else {
                    LogPrintf("%s: DSL epoch %d closes at height %d with no threshold signature from %s (request %s); block built without the commitment\n",
                              __func__, closedEpoch, nHeight,
                              chainparams.GetLLMQ(llmqType).has_value() ? std::string(chainparams.GetLLMQ(llmqType)->name) : "an unregistered profile",
                              requestProbe.GetRequestId().ToString());
                }
            }
        }
    }

    int nPackagesSelected = 0;
    int nDescendantsUpdated = 0;

    addPackageTxs(nPackagesSelected, nDescendantsUpdated, pindexPrev);

    int64_t nTime1 = GetTimeMicros();

    m_last_block_num_txs = nBlockTx;
    m_last_block_size = nBlockSize;
    LogPrintf("CreateNewBlock(): total size %u txs: %u fees: %ld sigops %d\n", nBlockSize, nBlockTx, nFees, nBlockSigOps);

    // Create coinbase transaction.
    CMutableTransaction coinbaseTx;
    coinbaseTx.vin.resize(1);
    coinbaseTx.vin[0].prevout.SetNull();
    coinbaseTx.vout.resize(1);

    // First 900 blocks to premine BLS address (except regtest, where tests need wallet-funded setup).
    if (Params().NetworkIDString() != CBaseChainParams::REGTEST && nHeight <= 900) {
        coinbaseTx.vout[0].scriptPubKey = Params().GetConsensus().premineAddress;
    } else {
        coinbaseTx.vout[0].scriptPubKey = scriptPubKeyIn;
    }

    // NOTE: unlike in bitcoin, we need to pass PREVIOUS block height here
    CAmount blockSubsidy = GetBlockSubsidyInner(pindexPrev->nBits, pindexPrev->nHeight, Params().GetConsensus(), fV20Active_context);
    CAmount blockReward = blockSubsidy + nFees;

    // Compute regular coinbase transaction.
    coinbaseTx.vout[0].nValue = blockReward;

    if (fProofOfStake) {
        coinbaseTx.vin[0].prevout.SetNull();
        coinbaseTx.vout[0].SetEmpty();
    }

    if (!fDIP0003Active_context) {
        coinbaseTx.vin[0].scriptSig = CScript() << nHeight << OP_0;
    } else {
        coinbaseTx.vin[0].scriptSig = CScript() << OP_RETURN;

        coinbaseTx.nVersion = 3;
        coinbaseTx.nType = TRANSACTION_COINBASE;

        CCbTx cbTx;

        if (fV20Active_context) {
            cbTx.nVersion = CCbTx::Version::CLSIG_AND_BALANCE;
        } else if (fDIP0008Active_context) {
            cbTx.nVersion = CCbTx::Version::MERKLE_ROOT_QUORUMS;
        } else {
            cbTx.nVersion = CCbTx::Version::MERKLE_ROOT_MNLIST;
        }

        cbTx.nHeight = nHeight;

        BlockValidationState state;
        if (!CalcCbTxMerkleRootMNList(*pblock, pindexPrev, cbTx.merkleRootMNList, state, m_dmnman, m_chainstate.CoinsTip())) {
            throw std::runtime_error(strprintf("%s: CalcCbTxMerkleRootMNList failed: %s", __func__, state.ToString()));
        }
        if (fDIP0008Active_context) {
            if (!CalcCbTxMerkleRootQuorums(*pblock, pindexPrev, m_quorum_block_processor, cbTx.merkleRootQuorums, state)) {
                throw std::runtime_error(strprintf("%s: CalcCbTxMerkleRootQuorums failed: %s", __func__, state.ToString()));
            }
            if (fV20Active_context) {
                if (CalcCbTxBestChainlock(m_clhandler, pindexPrev, cbTx.bestCLHeightDiff, cbTx.bestCLSignature)) {
                    LogPrintf("CreateNewBlock() h[%d] CbTx bestCLHeightDiff[%d] CLSig[%s]\n", nHeight, cbTx.bestCLHeightDiff, cbTx.bestCLSignature.ToString());
                } else {
                    // not an error
                    LogPrintf("CreateNewBlock() h[%d] CbTx failed to find best CL. Inserting null CL\n", nHeight);
                }
                BlockValidationState state;
                const auto creditPoolDiff = GetCreditPoolDiffForBlock(m_cpoolman, m_blockman, m_qman, *pblock, pindexPrev, chainparams.GetConsensus(), blockSubsidy, state);
                if (creditPoolDiff == std::nullopt) {
                    throw std::runtime_error(strprintf("%s: GetCreditPoolDiffForBlock failed: %s", __func__, state.ToString()));
                }

                cbTx.creditPoolBalance = creditPoolDiff->GetTotalLocked();
            }
        }

        SetTxPayload(coinbaseTx, cbTx);
    }

    // Update coinbase transaction with additional info about masternode and governance payments,
    // get some info back to pass to getblocktemplate
    m_chain_helper.mn_payments->FillBlockPayments(coinbaseTx, pindexPrev, blockSubsidy, nFees, pblocktemplate->voutMasternodePayments, pblocktemplate->voutSuperblockPayments);

    pblock->vtx[0] = MakeTransactionRef(std::move(coinbaseTx));
    pblocktemplate->vTxFees[0] = -nFees;

    // Fill in header
    pblock->hashPrevBlock  = pindexPrev->GetBlockHash();
    if (!fProofOfStake) {
        UpdateTime(pblock, chainparams.GetConsensus(), pindexPrev);
    }
    pblock->nBits          = GetNextWorkRequired(pindexPrev, pblock, chainparams.GetConsensus());
    pblock->nNonce         = !fProofOfStake;
    pblocktemplate->nPrevBits = pindexPrev->nBits;
    pblocktemplate->vTxSigOps[0] = GetLegacySigOpCount(*pblock->vtx[0]);

    BlockValidationState state;
    if (!fProofOfStake && !TestBlockValidity(state, m_clhandler, m_evoDb, chainparams, m_chainstate, *pblock, pindexPrev, false, false)) {
        throw std::runtime_error(strprintf("%s: TestBlockValidity failed: %s", __func__, state.ToString()));
    }
    int64_t nTime2 = GetTimeMicros();

    LogPrint(BCLog::BENCHMARK, "CreateNewBlock() packages: %.2fms (%d packages, %d updated descendants), validity: %.2fms (total %.2fms)\n", 0.001 * (nTime1 - nTimeStart), nPackagesSelected, nDescendantsUpdated, 0.001 * (nTime2 - nTime1), 0.001 * (nTime2 - nTimeStart));

    return std::move(pblocktemplate);
}

void BlockAssembler::onlyUnconfirmed(CTxMemPool::setEntries& testSet)
{
    for (CTxMemPool::setEntries::iterator iit = testSet.begin(); iit != testSet.end(); ) {
        // Only test txs not already in the block
        if (inBlock.count(*iit)) {
            testSet.erase(iit++);
        } else {
            iit++;
        }
    }
}

bool BlockAssembler::TestPackage(uint64_t packageSize, unsigned int packageSigOps) const
{
    if (nBlockSize + packageSize >= nBlockMaxSize) {
        return false;
    }

    if (nBlockSigOps + packageSigOps >= nBlockMaxSigOps) {
        return false;
    }
    return true;
}

// Perform transaction-level checks before adding to block:
// - transaction finality (locktime)
// - safe TXs in regard to ChainLocks
bool BlockAssembler::TestPackageTransactions(const CTxMemPool::setEntries& package) const
{
    for (CTxMemPool::txiter it : package) {
        if (!IsFinalTx(it->GetTx(), nHeight, m_lock_time_cutoff)) {
            return false;
        }

        // A special transaction that was valid when it entered the mempool can be invalidated by
        // intervening state, most sharply by a fork activating a rule it violates, and nothing
        // evicts it. Selection otherwise trusts mempool validity, so the entry would be picked into
        // every template and TestBlockValidity would then reject the whole block, leaving an honest
        // producer unable to build one at all. Recheck here, at package granularity: the caller adds
        // every member of a package that passes, so dropping one member while keeping its
        // descendants would itself yield an invalid template. check_sigs, which is about provider
        // transactions only, is off because their signatures were verified on entry; the keys can
        // change with a reorg, and MaybeUpdateMempoolForReorg() then checks the signatures again.
        if (it->GetTx().IsSpecialTxVersion()) {
            TxValidationState tx_state;
            if (!m_chain_helper.special_tx->CheckSpecialTx(it->GetTx(), m_chainstate.m_chain.Tip(),
                                                           m_chainstate.CoinsTip(), /*check_sigs=*/false, tx_state)) {
                return false;
            }
        }
        // The same for the rule against a negative version, from DIP3 on (ContextualCheckTransaction()): an entry that
        // came in before (where non-standard transactions are taken) would otherwise fail every template after it.
        if (it->GetTx().nVersion < 0 && nHeight >= chainparams.GetConsensus().DIP0003Height) {
            return false;
        }

        const auto& txid = it->GetTx().GetHash();
        if (!m_isman.RejectConflictingBlocks() || !m_isman.IsInstantSendEnabled() || m_isman.IsLocked(txid)) {
            continue;
        }

        if (!it->GetTx().vin.empty() && !m_clhandler.IsTxSafeForMining(txid)) {
            return false;
        }
    }
    return true;
}

void BlockAssembler::AddToBlock(CTxMemPool::txiter iter)
{
    pblocktemplate->block.vtx.emplace_back(iter->GetSharedTx());
    pblocktemplate->vTxFees.push_back(iter->GetFee());
    pblocktemplate->vTxSigOps.push_back(iter->GetSigOpCount());
    nBlockSize += iter->GetTxSize();
    ++nBlockTx;
    nBlockSigOps += iter->GetSigOpCount();
    nFees += iter->GetFee();
    inBlock.insert(iter);

    bool fPrintPriority = gArgs.GetBoolArg("-printpriority", DEFAULT_PRINTPRIORITY);
    if (fPrintPriority) {
        LogPrintf("fee rate %s txid %s\n",
                  CFeeRate(iter->GetModifiedFee(), iter->GetTxSize()).ToString(),
                  iter->GetTx().GetHash().ToString());
    }
}

int BlockAssembler::UpdatePackagesForAdded(const CTxMemPool::setEntries& alreadyAdded,
        indexed_modified_transaction_set &mapModifiedTx)
{
    AssertLockHeld(m_mempool.cs);

    int nDescendantsUpdated = 0;
    for (CTxMemPool::txiter it : alreadyAdded) {
        CTxMemPool::setEntries descendants;
        m_mempool.CalculateDescendants(it, descendants);
        // Insert all descendants (not yet in block) into the modified set
        for (CTxMemPool::txiter desc : descendants) {
            if (alreadyAdded.count(desc)) {
                continue;
            }
            ++nDescendantsUpdated;
            modtxiter mit = mapModifiedTx.find(desc);
            if (mit == mapModifiedTx.end()) {
                CTxMemPoolModifiedEntry modEntry(desc);
                modEntry.nSizeWithAncestors -= it->GetTxSize();
                modEntry.nModFeesWithAncestors -= it->GetModifiedFee();
                modEntry.nSigOpCountWithAncestors -= it->GetSigOpCount();
                mapModifiedTx.insert(modEntry);
            } else {
                mapModifiedTx.modify(mit, update_for_parent_inclusion(it));
            }
        }
    }
    return nDescendantsUpdated;
}

// Skip entries in mapTx that are already in a block or are present
// in mapModifiedTx (which implies that the mapTx ancestor state is
// stale due to ancestor inclusion in the block)
// Also skip transactions that we've already failed to add. This can happen if
// we consider a transaction in mapModifiedTx and it fails: we can then
// potentially consider it again while walking mapTx.  It's currently
// guaranteed to fail again, but as a belt-and-suspenders check we put it in
// failedTx and avoid re-evaluation, since the re-evaluation would be using
// cached size/sigops/fee values that are not actually correct.
bool BlockAssembler::SkipMapTxEntry(CTxMemPool::txiter it, indexed_modified_transaction_set& mapModifiedTx, CTxMemPool::setEntries& failedTx)
{
    AssertLockHeld(m_mempool.cs);

    assert(it != m_mempool.mapTx.end());
    return mapModifiedTx.count(it) || inBlock.count(it) || failedTx.count(it);
}

void BlockAssembler::SortForBlock(const CTxMemPool::setEntries& package, std::vector<CTxMemPool::txiter>& sortedEntries)
{
    // Sort package by ancestor count
    // If a transaction A depends on transaction B, then A's ancestor count
    // must be greater than B's.  So this is sufficient to validly order the
    // transactions for block inclusion.
    sortedEntries.clear();
    sortedEntries.insert(sortedEntries.begin(), package.begin(), package.end());
    std::sort(sortedEntries.begin(), sortedEntries.end(), CompareTxIterByAncestorCount());
}

// This transaction selection algorithm orders the mempool based
// on feerate of a transaction including all unconfirmed ancestors.
// Since we don't remove transactions from the mempool as we select them
// for block inclusion, we need an alternate method of updating the feerate
// of a transaction with its not-yet-selected ancestors as we go.
// This is accomplished by walking the in-mempool descendants of selected
// transactions and storing a temporary modified state in mapModifiedTxs.
// Each time through the loop, we compare the best transaction in
// mapModifiedTxs with the next transaction in the mempool to decide what
// transaction package to work on next.
void BlockAssembler::addPackageTxs(int& nPackagesSelected, int& nDescendantsUpdated, const CBlockIndex* const pindexPrev)
{
    AssertLockHeld(m_mempool.cs);

    // This credit pool is used only to check withdrawal limits and to find
    // duplicates of indexes. There's used `BlockSubsidy` equaled to 0
    std::optional<CCreditPoolDiff> creditPoolDiff;
    if (DeploymentActiveAfter(pindexPrev, chainparams.GetConsensus(), Consensus::DEPLOYMENT_V20)) {
        CCreditPool creditPool = m_cpoolman.GetCreditPool(pindexPrev, chainparams.GetConsensus());
        creditPoolDiff.emplace(std::move(creditPool), pindexPrev, chainparams.GetConsensus(), 0);
    }

    // This map with signals is used only to find duplicates
    std::unordered_map<uint8_t, int> signals = m_mnhfman.GetSignalsStage(pindexPrev);

    // mapModifiedTx will store sorted packages after they are modified
    // because some of their txs are already in the block
    indexed_modified_transaction_set mapModifiedTx;
    // Keep track of entries that failed inclusion, to avoid duplicate work
    CTxMemPool::setEntries failedTx;

    CTxMemPool::indexed_transaction_set::index<ancestor_score>::type::iterator mi = m_mempool.mapTx.get<ancestor_score>().begin();
    CTxMemPool::txiter iter;

    // Limit the number of attempts to add transactions to the block when it is
    // close to full; this is just a simple heuristic to finish quickly if the
    // mempool has a lot of entries.
    const int64_t MAX_CONSECUTIVE_FAILURES = 1000;
    int64_t nConsecutiveFailed = 0;

    while (mi != m_mempool.mapTx.get<ancestor_score>().end() || !mapModifiedTx.empty()) {
        // First try to find a new transaction in mapTx to evaluate.
        if (mi != m_mempool.mapTx.get<ancestor_score>().end() &&
            SkipMapTxEntry(m_mempool.mapTx.project<0>(mi), mapModifiedTx, failedTx)) {
            ++mi;
            continue;
        }

        // Now that mi is not stale, determine which transaction to evaluate:
        // the next entry from mapTx, or the best from mapModifiedTx?
        bool fUsingModified = false;

        modtxscoreiter modit = mapModifiedTx.get<ancestor_score>().begin();
        if (mi == m_mempool.mapTx.get<ancestor_score>().end()) {
            // We're out of entries in mapTx; use the entry from mapModifiedTx
            iter = modit->iter;
            fUsingModified = true;
        } else {
            // Try to compare the mapTx entry to the mapModifiedTx entry
            iter = m_mempool.mapTx.project<0>(mi);
            if (modit != mapModifiedTx.get<ancestor_score>().end() &&
                    CompareTxMemPoolEntryByAncestorFee()(*modit, CTxMemPoolModifiedEntry(iter))) {
                // The best entry in mapModifiedTx has higher score
                // than the one from mapTx.
                // Switch which transaction (package) to consider
                iter = modit->iter;
                fUsingModified = true;
            } else {
                // Either no entry in mapModifiedTx, or it's worse than mapTx.
                // Increment mi for the next loop iteration.
                ++mi;
            }
        }

        // Credit pool and EHF checks run per package, after the ancestor set
        // is known: Asset Unlock limits are cumulative, so a package can
        // exceed the block's limit even though its transactions were accepted
        // individually. Checking the entry alone here would commit state its
        // package later fails to honour. (dash#7570)

        // We skip mapTx entries that are inBlock, and mapModifiedTx shouldn't
        // contain anything that is inBlock.
        assert(!inBlock.count(iter));

        uint64_t packageSize = iter->GetSizeWithAncestors();
        CAmount packageFees = iter->GetModFeesWithAncestors();
        unsigned int packageSigOps = iter->GetSigOpCountWithAncestors();
        if (fUsingModified) {
            packageSize = modit->nSizeWithAncestors;
            packageFees = modit->nModFeesWithAncestors;
            packageSigOps = modit->nSigOpCountWithAncestors;
        }

        if (packageFees < blockMinFeeRate.GetFee(packageSize)) {
            // Everything else we might consider has a lower fee rate
            return;
        }

        if (!TestPackage(packageSize, packageSigOps)) {
            if (fUsingModified) {
                // Since we always look at the best entry in mapModifiedTx,
                // we must erase failed entries so that we can consider the
                // next best entry on the next loop iteration
                mapModifiedTx.get<ancestor_score>().erase(modit);
                failedTx.insert(iter);
            }

            ++nConsecutiveFailed;

            if (nConsecutiveFailed > MAX_CONSECUTIVE_FAILURES && nBlockSize > nBlockMaxSize - 1000) {
                // Give up if we're close to full and haven't succeeded in a while
                break;
            }
            continue;
        }

        CTxMemPool::setEntries ancestors;
        uint64_t nNoLimit = std::numeric_limits<uint64_t>::max();
        std::string dummy;
        m_mempool.CalculateMemPoolAncestors(*iter, ancestors, nNoLimit, nNoLimit, nNoLimit, nNoLimit, dummy, false);

        onlyUnconfirmed(ancestors);
        ancestors.insert(iter);

        // Test if all tx's are Final and safe
        if (!TestPackageTransactions(ancestors)) {
            if (fUsingModified) {
                mapModifiedTx.get<ancestor_score>().erase(modit);
                failedTx.insert(iter);
            }
            continue;
        }

        // Package can be added. Sort the entries in a valid order.
        std::vector<CTxMemPool::txiter> sortedEntries;
        SortForBlock(ancestors, sortedEntries);

        auto packageSignals = signals;
        std::vector<CTransactionRef> creditPoolTransactions;
        bool validPackage{true};
        for (const auto& entry : sortedEntries) {
            const auto& tx = entry->GetTx();
            if (std::optional<uint8_t> signal = extractEHFSignal(tx); signal != std::nullopt) {
                if (!packageSignals.insert({*signal, 0}).second) {
                    LogPrintf("%s: package tx %s skipped due to duplicate EHF signal %d\n", __func__,
                              tx.GetHash().ToString(), *signal);
                    validPackage = false;
                    break;
                }
            }
            if (tx.IsSpecialTxVersion() && (tx.nType == TRANSACTION_ASSET_LOCK || tx.nType == TRANSACTION_ASSET_UNLOCK)) {
                creditPoolTransactions.emplace_back(entry->GetSharedTx());
            }
        }

        if (validPackage && creditPoolDiff != std::nullopt && !creditPoolTransactions.empty()) {
            TxValidationState state;
            if (!creditPoolDiff->ProcessLockUnlockTransactions(m_blockman, m_qman, creditPoolTransactions, state)) {
                LogPrintf("%s: package tx %s skipped due to credit pool state: %s\n", __func__,
                          iter->GetTx().GetHash().ToString(), state.ToString());
                validPackage = false;
            }
        }
        if (!validPackage) {
            if (fUsingModified) {
                mapModifiedTx.get<ancestor_score>().erase(modit);
                failedTx.insert(iter);
            }
            continue;
        }

        // This transaction will make it in; reset the failed counter.
        nConsecutiveFailed = 0;
        signals = std::move(packageSignals);

        for (size_t i = 0; i < sortedEntries.size(); ++i) {
            AddToBlock(sortedEntries[i]);
            // Erase from the modified set, if present
            mapModifiedTx.erase(sortedEntries[i]);
        }

        ++nPackagesSelected;

        // Update transactions that depend on each of these
        nDescendantsUpdated += UpdatePackagesForAdded(ancestors, mapModifiedTx);
    }
}

void IncrementExtraNonce(CBlock* pblock, const CBlockIndex* pindexPrev, unsigned int& nExtraNonce)
{
    // Update nExtraNonce
    static uint256 hashPrevBlock;
    if (hashPrevBlock != pblock->hashPrevBlock) {
        nExtraNonce = 0;
        hashPrevBlock = pblock->hashPrevBlock;
    }
    ++nExtraNonce;
    unsigned int nHeight = pindexPrev->nHeight + 1; // Height first in coinbase required for block.version=2
    CMutableTransaction txCoinbase(*pblock->vtx[0]);
    txCoinbase.vin[0].scriptSig = (CScript() << nHeight << CScriptNum(nExtraNonce));
    assert(txCoinbase.vin[0].scriptSig.size() <= 100);

    pblock->vtx[0] = MakeTransactionRef(std::move(txCoinbase));
    pblock->hashMerkleRoot = BlockMerkleRoot(*pblock);
}

bool SignBlockWithKey(CBlock& block, const CKey& key)
{
    std::vector<valtype> vSolutions;
    const CTxOut& txout = block.vtx[1]->vout[1];
    TxoutType whichType = Solver(txout.scriptPubKey, vSolutions);

    CKeyID keyID;
    if (whichType == TxoutType::PUBKEYHASH)
        keyID = CKeyID(uint160(vSolutions[0]));
    else if (whichType == TxoutType::PUBKEY)
        keyID = CPubKey(vSolutions[0]).GetID();
    else
        return false;

    if (!key.Sign(block.GetHash(), block.vchBlockSig))
        return false;

    return true;
}

bool CheckBlockSignature(const CBlock block)
{
    // The shape this reads is guaranteed by IsProofOfStake() at the only call
    // site today, but the function is declared in a header and the subscripts
    // below are unconditional, so say it here rather than rely on every future
    // caller having read that.
    if (block.vtx.size() < 2 || block.vtx[1]->vout.size() < 2) {
        return false;
    }

    std::vector<valtype> vSolutions;
    const CTxOut& txout = block.vtx[1]->vout[1];
    TxoutType whichType = Solver(txout.scriptPubKey, vSolutions);

    // Solver clears vSolutions and leaves it empty for OP_RETURN and for any
    // non-standard script, so this subscript has to wait until there is
    // something to read. It is reachable: CheckBlock runs the block signature
    // ahead of the merkle root and the transaction loop, and a proof-of-stake
    // block is never asked for proof of work, so one unsolicited block from any
    // peer reaches it for free. On a release build the reference binds without
    // dereferencing and both branches below fall through to false, but it is
    // undefined behaviour all the same, and it aborts under _GLIBCXX_ASSERTIONS
    // or _GLIBCXX_DEBUG -- which is what this project's own ubsan and fuzz CI
    // configurations build with.
    if (vSolutions.empty()) {
        return false;
    }
    valtype& vchPubKey = vSolutions[0];

    if (whichType == TxoutType::PUBKEY) {
        CPubKey key(vchPubKey);
        if (block.vchBlockSig.empty())
            return false;
        return key.Verify(block.GetHash(), block.vchBlockSig);
    } else if (whichType == TxoutType::PUBKEYHASH) {
        CKeyID keyID;
        keyID = CKeyID(uint160(vchPubKey));
        CPubKey pubkey(vchPubKey);
        if (!pubkey.IsValid())
            return false;
        if (block.vchBlockSig.empty())
            return false;
        return pubkey.Verify(block.GetHash(), block.vchBlockSig);
    }

    return false;
}
