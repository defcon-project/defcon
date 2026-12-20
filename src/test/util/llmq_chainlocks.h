// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_TEST_UTIL_LLMQ_CHAINLOCKS_H
#define BITCOIN_TEST_UTIL_LLMQ_CHAINLOCKS_H

#include <chain.h>
#include <llmq/chainlocks.h>
#include <scheduler.h>
#include <sync.h>
#include <uint256.h>

#include <chrono>
#include <cstddef>
#include <utility>

namespace llmq {
// The handler has no public mutation API for its validated best ChainLock.
// Keep the production interface closed: this test-only friend seeds and reads
// state so the handler's public duplicate-admission path can be exercised.
struct ChainLocksTestAccess {
    static void SetBest(CChainLocksHandler& handler, const CChainLockSig& clsig, const uint256& hash)
    {
        LOCK(handler.cs);
        handler.bestChainLockHash = hash;
        handler.bestChainLock = clsig;
    }

    //! A validated ChainLock on `pindex`, enabled: what HasConflictingChainLock() reads
    static void LockAt(CChainLocksHandler& handler, const CBlockIndex* pindex)
    {
        const CChainLockSig clsig{pindex->nHeight, pindex->GetBlockHash(), CBLSSignature{}};
        LOCK(handler.cs);
        handler.isEnabled = true;
        handler.bestChainLock = clsig;
        handler.bestChainLockWithKnownBlock = clsig;
        handler.bestChainLockBlockIndex = pindex;
    }

    //! ChainLocks on or off, as the spork would turn them, without touching the best lock
    static void SetEnabled(CChainLocksHandler& handler, bool enabled) { handler.isEnabled = enabled; }

    static size_t SeenCacheSize(const CChainLocksHandler& handler)
    {
        LOCK(handler.cs);
        return handler.seenChainLocks.size();
    }

    static size_t SeenCacheMaxSize(const CChainLocksHandler& handler)
    {
        LOCK(handler.cs);
        return handler.seenChainLocks.max_size();
    }

    static void ForgetSeen(CChainLocksHandler& handler, const uint256& hash)
    {
        LOCK(handler.cs);
        handler.seenChainLocks.erase(hash);
    }

    static void RunOnWorker(CChainLocksHandler& handler, CScheduler::Function f)
    {
        handler.scheduler->scheduleFromNow(std::move(f), std::chrono::seconds{0});
    }

    static bool IsWorkerRunning(const CChainLocksHandler& handler)
    {
        return handler.scheduler->AreThreadsServicingQueue();
    }
};
} // namespace llmq

#endif // BITCOIN_TEST_UTIL_LLMQ_CHAINLOCKS_H
