// Copyright (c) 2011-2015 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <llmq/context.h>
#include <policy/policy.h>
#include <policy/settings.h>
#include <txmempool.h>
#include <util/system.h>
#include <util/time.h>

#include <test/util/setup_common.h>

#include <boost/test/unit_test.hpp>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

BOOST_FIXTURE_TEST_SUITE(mempool_tests, TestingSetup)

static constexpr auto REMOVAL_REASON_DUMMY = MemPoolRemovalReason::MANUAL;

BOOST_AUTO_TEST_CASE(MempoolRemoveTest)
{
    // Test CTxMemPool::remove functionality

    TestMemPoolEntryHelper entry;
    // Parent transaction with three children,
    // and three grand-children:
    CMutableTransaction txParent;
    txParent.vin.resize(1);
    txParent.vin[0].scriptSig = CScript() << OP_11;
    txParent.vout.resize(3);
    for (int i = 0; i < 3; i++)
    {
        txParent.vout[i].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
        txParent.vout[i].nValue = 33000LL;
    }
    CMutableTransaction txChild[3];
    for (int i = 0; i < 3; i++)
    {
        txChild[i].vin.resize(1);
        txChild[i].vin[0].scriptSig = CScript() << OP_11;
        txChild[i].vin[0].prevout.hash = txParent.GetHash();
        txChild[i].vin[0].prevout.n = i;
        txChild[i].vout.resize(1);
        txChild[i].vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
        txChild[i].vout[0].nValue = 11000LL;
    }
    CMutableTransaction txGrandChild[3];
    for (int i = 0; i < 3; i++)
    {
        txGrandChild[i].vin.resize(1);
        txGrandChild[i].vin[0].scriptSig = CScript() << OP_11;
        txGrandChild[i].vin[0].prevout.hash = txChild[i].GetHash();
        txGrandChild[i].vin[0].prevout.n = 0;
        txGrandChild[i].vout.resize(1);
        txGrandChild[i].vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
        txGrandChild[i].vout[0].nValue = 11000LL;
    }


    CTxMemPool testPool;
    LOCK2(cs_main, testPool.cs);

    // Nothing in pool, remove should do nothing:
    unsigned int poolSize = testPool.size();
    testPool.removeRecursive(CTransaction(txParent), REMOVAL_REASON_DUMMY);
    BOOST_CHECK_EQUAL(testPool.size(), poolSize);

    // Just the parent:
    testPool.addUnchecked(entry.FromTx(txParent));
    poolSize = testPool.size();
    testPool.removeRecursive(CTransaction(txParent), REMOVAL_REASON_DUMMY);
    BOOST_CHECK_EQUAL(testPool.size(), poolSize - 1);

    // Parent, children, grandchildren:
    testPool.addUnchecked(entry.FromTx(txParent));
    for (int i = 0; i < 3; i++)
    {
        testPool.addUnchecked(entry.FromTx(txChild[i]));
        testPool.addUnchecked(entry.FromTx(txGrandChild[i]));
    }
    // Remove Child[0], GrandChild[0] should be removed:
    poolSize = testPool.size();
    testPool.removeRecursive(CTransaction(txChild[0]), REMOVAL_REASON_DUMMY);
    BOOST_CHECK_EQUAL(testPool.size(), poolSize - 2);
    // ... make sure grandchild and child are gone:
    poolSize = testPool.size();
    testPool.removeRecursive(CTransaction(txGrandChild[0]), REMOVAL_REASON_DUMMY);
    BOOST_CHECK_EQUAL(testPool.size(), poolSize);
    poolSize = testPool.size();
    testPool.removeRecursive(CTransaction(txChild[0]), REMOVAL_REASON_DUMMY);
    BOOST_CHECK_EQUAL(testPool.size(), poolSize);
    // Remove parent, all children/grandchildren should go:
    poolSize = testPool.size();
    testPool.removeRecursive(CTransaction(txParent), REMOVAL_REASON_DUMMY);
    BOOST_CHECK_EQUAL(testPool.size(), poolSize - 5);
    BOOST_CHECK_EQUAL(testPool.size(), 0U);

    // Add children and grandchildren, but NOT the parent (simulate the parent being in a block)
    for (int i = 0; i < 3; i++)
    {
        testPool.addUnchecked(entry.FromTx(txChild[i]));
        testPool.addUnchecked(entry.FromTx(txGrandChild[i]));
    }
    // Now remove the parent, as might happen if a block-re-org occurs but the parent cannot be
    // put into the mempool (maybe because it is non-standard):
    poolSize = testPool.size();
    testPool.removeRecursive(CTransaction(txParent), REMOVAL_REASON_DUMMY);
    BOOST_CHECK_EQUAL(testPool.size(), poolSize - 6);
    BOOST_CHECK_EQUAL(testPool.size(), 0U);
}

template<typename name>
static void CheckSort(CTxMemPool &pool, std::vector<std::string> &sortedOrder) EXCLUSIVE_LOCKS_REQUIRED(pool.cs)
{
    BOOST_CHECK_EQUAL(pool.size(), sortedOrder.size());
    typename CTxMemPool::indexed_transaction_set::index<name>::type::iterator it = pool.mapTx.get<name>().begin();
    int count=0;
    for (; it != pool.mapTx.get<name>().end(); ++it, ++count) {
        BOOST_CHECK_EQUAL(it->GetTx().GetHash().ToString(), sortedOrder[count]);
    }
}

BOOST_AUTO_TEST_CASE(MempoolIndexingTest)
{
    CTxMemPool pool;
    LOCK2(cs_main, pool.cs);
    TestMemPoolEntryHelper entry;

    /* 3rd highest fee */
    CMutableTransaction tx1 = CMutableTransaction();
    tx1.vout.resize(1);
    tx1.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx1.vout[0].nValue = 10 * COIN;
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx1));

    /* highest fee */
    CMutableTransaction tx2 = CMutableTransaction();
    tx2.vout.resize(1);
    tx2.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx2.vout[0].nValue = 2 * COIN;
    pool.addUnchecked(entry.Fee(20000LL).FromTx(tx2));

    /* lowest fee */
    CMutableTransaction tx3 = CMutableTransaction();
    tx3.vout.resize(1);
    tx3.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx3.vout[0].nValue = 5 * COIN;
    pool.addUnchecked(entry.Fee(0LL).FromTx(tx3));

    /* 2nd highest fee */
    CMutableTransaction tx4 = CMutableTransaction();
    tx4.vout.resize(1);
    tx4.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx4.vout[0].nValue = 6 * COIN;
    pool.addUnchecked(entry.Fee(15000LL).FromTx(tx4));

    /* equal fee rate to tx1, but newer */
    CMutableTransaction tx5 = CMutableTransaction();
    tx5.vout.resize(1);
    tx5.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx5.vout[0].nValue = 11 * COIN;
    entry.nTime = 1;
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx5));
    BOOST_CHECK_EQUAL(pool.size(), 5U);

    std::vector<std::string> sortedOrder;
    sortedOrder.resize(5);
    sortedOrder[0] = tx3.GetHash().ToString(); // 0
    sortedOrder[1] = tx5.GetHash().ToString(); // 10000
    sortedOrder[2] = tx1.GetHash().ToString(); // 10000
    sortedOrder[3] = tx4.GetHash().ToString(); // 15000
    sortedOrder[4] = tx2.GetHash().ToString(); // 20000
    CheckSort<descendant_score>(pool, sortedOrder);

    /* low fee but with high fee child */
    /* tx6 -> tx7 -> tx8, tx9 -> tx10 */
    CMutableTransaction tx6 = CMutableTransaction();
    tx6.vout.resize(1);
    tx6.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx6.vout[0].nValue = 20 * COIN;
    pool.addUnchecked(entry.Fee(0LL).FromTx(tx6));
    BOOST_CHECK_EQUAL(pool.size(), 6U);
    // Check that at this point, tx6 is sorted low
    sortedOrder.insert(sortedOrder.begin(), tx6.GetHash().ToString());
    CheckSort<descendant_score>(pool, sortedOrder);

    CTxMemPool::setEntries setAncestors;
    setAncestors.insert(pool.mapTx.find(tx6.GetHash()));
    CMutableTransaction tx7 = CMutableTransaction();
    tx7.vin.resize(1);
    tx7.vin[0].prevout = COutPoint(tx6.GetHash(), 0);
    tx7.vin[0].scriptSig = CScript() << OP_11;
    tx7.vout.resize(2);
    tx7.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx7.vout[0].nValue = 10 * COIN;
    tx7.vout[1].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx7.vout[1].nValue = 1 * COIN;

    CTxMemPool::setEntries setAncestorsCalculated;
    std::string dummy;
    BOOST_CHECK_EQUAL(pool.CalculateMemPoolAncestors(entry.Fee(2000000LL).FromTx(tx7), setAncestorsCalculated, 100, 1000000, 1000, 1000000, dummy), true);
    BOOST_CHECK(setAncestorsCalculated == setAncestors);

    pool.addUnchecked(entry.FromTx(tx7), setAncestors);
    BOOST_CHECK_EQUAL(pool.size(), 7U);

    // Now tx6 should be sorted higher (high fee child): tx7, tx6, tx2, ...
    sortedOrder.erase(sortedOrder.begin());
    sortedOrder.push_back(tx6.GetHash().ToString());
    sortedOrder.push_back(tx7.GetHash().ToString());
    CheckSort<descendant_score>(pool, sortedOrder);

    /* low fee child of tx7 */
    CMutableTransaction tx8 = CMutableTransaction();
    tx8.vin.resize(1);
    tx8.vin[0].prevout = COutPoint(tx7.GetHash(), 0);
    tx8.vin[0].scriptSig = CScript() << OP_11;
    tx8.vout.resize(1);
    tx8.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx8.vout[0].nValue = 10 * COIN;
    setAncestors.insert(pool.mapTx.find(tx7.GetHash()));
    pool.addUnchecked(entry.Fee(0LL).Time(2).FromTx(tx8), setAncestors);

    // Now tx8 should be sorted low, but tx6/tx both high
    sortedOrder.insert(sortedOrder.begin(), tx8.GetHash().ToString());
    CheckSort<descendant_score>(pool, sortedOrder);

    /* low fee child of tx7 */
    CMutableTransaction tx9 = CMutableTransaction();
    tx9.vin.resize(1);
    tx9.vin[0].prevout = COutPoint(tx7.GetHash(), 1);
    tx9.vin[0].scriptSig = CScript() << OP_11;
    tx9.vout.resize(1);
    tx9.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx9.vout[0].nValue = 1 * COIN;
    pool.addUnchecked(entry.Fee(0LL).Time(3).FromTx(tx9), setAncestors);

    // tx9 should be sorted low
    BOOST_CHECK_EQUAL(pool.size(), 9U);
    sortedOrder.insert(sortedOrder.begin(), tx9.GetHash().ToString());
    CheckSort<descendant_score>(pool, sortedOrder);

    std::vector<std::string> snapshotOrder = sortedOrder;

    setAncestors.insert(pool.mapTx.find(tx8.GetHash()));
    setAncestors.insert(pool.mapTx.find(tx9.GetHash()));
    /* tx10 depends on tx8 and tx9 and has a high fee*/
    CMutableTransaction tx10 = CMutableTransaction();
    tx10.vin.resize(2);
    tx10.vin[0].prevout = COutPoint(tx8.GetHash(), 0);
    tx10.vin[0].scriptSig = CScript() << OP_11;
    tx10.vin[1].prevout = COutPoint(tx9.GetHash(), 0);
    tx10.vin[1].scriptSig = CScript() << OP_11;
    tx10.vout.resize(1);
    tx10.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx10.vout[0].nValue = 10 * COIN;

    setAncestorsCalculated.clear();
    BOOST_CHECK_EQUAL(pool.CalculateMemPoolAncestors(entry.Fee(200000LL).Time(4).FromTx(tx10), setAncestorsCalculated, 100, 1000000, 1000, 1000000, dummy), true);
    BOOST_CHECK(setAncestorsCalculated == setAncestors);

    pool.addUnchecked(entry.FromTx(tx10), setAncestors);

    /**
     *  tx8 and tx9 should both now be sorted higher
     *  Final order after tx10 is added:
     *
     *  tx3 = 0 (1)
     *  tx5 = 10000 (1)
     *  tx1 = 10000 (1)
     *  tx4 = 15000 (1)
     *  tx2 = 20000 (1)
     *  tx9 = 200k (2 txs)
     *  tx8 = 200k (2 txs)
     *  tx10 = 200k (1 tx)
     *  tx6 = 2.2M (5 txs)
     *  tx7 = 2.2M (4 txs)
     */
    sortedOrder.erase(sortedOrder.begin(), sortedOrder.begin()+2); // take out tx9, tx8 from the beginning
    sortedOrder.insert(sortedOrder.begin()+5, tx9.GetHash().ToString());
    sortedOrder.insert(sortedOrder.begin()+6, tx8.GetHash().ToString());
    sortedOrder.insert(sortedOrder.begin()+7, tx10.GetHash().ToString()); // tx10 is just before tx6
    CheckSort<descendant_score>(pool, sortedOrder);

    // there should be 10 transactions in the mempool
    BOOST_CHECK_EQUAL(pool.size(), 10U);

    // Now try removing tx10 and verify the sort order returns to normal
    pool.removeRecursive(pool.mapTx.find(tx10.GetHash())->GetTx(), REMOVAL_REASON_DUMMY);
    CheckSort<descendant_score>(pool, snapshotOrder);

    pool.removeRecursive(pool.mapTx.find(tx9.GetHash())->GetTx(), REMOVAL_REASON_DUMMY);
    pool.removeRecursive(pool.mapTx.find(tx8.GetHash())->GetTx(), REMOVAL_REASON_DUMMY);
}

BOOST_AUTO_TEST_CASE(MempoolAncestorIndexingTest)
{
    CTxMemPool pool;
    LOCK2(cs_main, pool.cs);
    TestMemPoolEntryHelper entry;

    /* 3rd highest fee */
    CMutableTransaction tx1 = CMutableTransaction();
    tx1.vout.resize(1);
    tx1.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx1.vout[0].nValue = 10 * COIN;
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx1));

    /* highest fee */
    CMutableTransaction tx2 = CMutableTransaction();
    tx2.vout.resize(1);
    tx2.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx2.vout[0].nValue = 2 * COIN;
    pool.addUnchecked(entry.Fee(20000LL).FromTx(tx2));
    uint64_t tx2Size = GetVirtualTransactionSize(CTransaction(tx2));

    /* lowest fee */
    CMutableTransaction tx3 = CMutableTransaction();
    tx3.vout.resize(1);
    tx3.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx3.vout[0].nValue = 5 * COIN;
    pool.addUnchecked(entry.Fee(0LL).FromTx(tx3));

    /* 2nd highest fee */
    CMutableTransaction tx4 = CMutableTransaction();
    tx4.vout.resize(1);
    tx4.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx4.vout[0].nValue = 6 * COIN;
    pool.addUnchecked(entry.Fee(15000LL).FromTx(tx4));

    /* equal fee rate to tx1, but newer */
    CMutableTransaction tx5 = CMutableTransaction();
    tx5.vout.resize(1);
    tx5.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx5.vout[0].nValue = 11 * COIN;
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx5));
    BOOST_CHECK_EQUAL(pool.size(), 5U);

    std::vector<std::string> sortedOrder;
    sortedOrder.resize(5);
    sortedOrder[0] = tx2.GetHash().ToString(); // 20000
    sortedOrder[1] = tx4.GetHash().ToString(); // 15000
    // tx1 and tx5 are both 10000
    // Ties are broken by hash, not timestamp, so determine which
    // hash comes first.
    if (tx1.GetHash() < tx5.GetHash()) {
        sortedOrder[2] = tx1.GetHash().ToString();
        sortedOrder[3] = tx5.GetHash().ToString();
    } else {
        sortedOrder[2] = tx5.GetHash().ToString();
        sortedOrder[3] = tx1.GetHash().ToString();
    }
    sortedOrder[4] = tx3.GetHash().ToString(); // 0

    CheckSort<ancestor_score>(pool, sortedOrder);

    /* low fee parent with high fee child */
    /* tx6 (0) -> tx7 (high) */
    CMutableTransaction tx6 = CMutableTransaction();
    tx6.vout.resize(1);
    tx6.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx6.vout[0].nValue = 20 * COIN;
    uint64_t tx6Size = GetVirtualTransactionSize(CTransaction(tx6));

    pool.addUnchecked(entry.Fee(0LL).FromTx(tx6));
    BOOST_CHECK_EQUAL(pool.size(), 6U);
    // Ties are broken by hash
    if (tx3.GetHash() < tx6.GetHash())
        sortedOrder.push_back(tx6.GetHash().ToString());
    else
        sortedOrder.insert(sortedOrder.end()-1,tx6.GetHash().ToString());

    CheckSort<ancestor_score>(pool, sortedOrder);

    CMutableTransaction tx7 = CMutableTransaction();
    tx7.vin.resize(1);
    tx7.vin[0].prevout = COutPoint(tx6.GetHash(), 0);
    tx7.vin[0].scriptSig = CScript() << OP_11;
    tx7.vout.resize(1);
    tx7.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx7.vout[0].nValue = 10 * COIN;
    uint64_t tx7Size = GetVirtualTransactionSize(CTransaction(tx7));

    /* set the fee to just below tx2's feerate when including ancestor */
    CAmount fee = (20000/tx2Size)*(tx7Size + tx6Size) - 1;

    pool.addUnchecked(entry.Fee(fee).FromTx(tx7));
    BOOST_CHECK_EQUAL(pool.size(), 7U);
    sortedOrder.insert(sortedOrder.begin()+1, tx7.GetHash().ToString());
    CheckSort<ancestor_score>(pool, sortedOrder);

    /* after tx6 is mined, tx7 should move up in the sort */
    std::vector<CTransactionRef> vtx;
    vtx.push_back(MakeTransactionRef(tx6));
    pool.removeForBlock(vtx, 1);

    sortedOrder.erase(sortedOrder.begin()+1);
    // Ties are broken by hash
    if (tx3.GetHash() < tx6.GetHash())
        sortedOrder.pop_back();
    else
        sortedOrder.erase(sortedOrder.end()-2);
    sortedOrder.insert(sortedOrder.begin(), tx7.GetHash().ToString());
    CheckSort<ancestor_score>(pool, sortedOrder);

    // High-fee parent, low-fee child
    // tx7 -> tx8
    CMutableTransaction tx8 = CMutableTransaction();
    tx8.vin.resize(1);
    tx8.vin[0].prevout  = COutPoint(tx7.GetHash(), 0);
    tx8.vin[0].scriptSig = CScript() << OP_11;
    tx8.vout.resize(1);
    tx8.vout[0].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
    tx8.vout[0].nValue = 10*COIN;

    // Check that we sort by min(feerate, ancestor_feerate):
    // set the fee so that the ancestor feerate is above tx1/5,
    // but the transaction's own feerate is lower
    pool.addUnchecked(entry.Fee(5000LL).FromTx(tx8));
    sortedOrder.insert(sortedOrder.end()-1, tx8.GetHash().ToString());
    CheckSort<ancestor_score>(pool, sortedOrder);
}


BOOST_AUTO_TEST_CASE(MempoolSizeLimitTest)
{
    CTxMemPool pool;
    LOCK2(cs_main, pool.cs);
    TestMemPoolEntryHelper entry;

    CMutableTransaction tx1 = CMutableTransaction();
    tx1.vin.resize(1);
    tx1.vin[0].scriptSig = CScript() << OP_1;
    tx1.vout.resize(1);
    tx1.vout[0].scriptPubKey = CScript() << OP_1 << OP_EQUAL;
    tx1.vout[0].nValue = 10 * COIN;
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx1));

    CMutableTransaction tx2 = CMutableTransaction();
    tx2.vin.resize(1);
    tx2.vin[0].scriptSig = CScript() << OP_2;
    tx2.vout.resize(1);
    tx2.vout[0].scriptPubKey = CScript() << OP_2 << OP_EQUAL;
    tx2.vout[0].nValue = 10 * COIN;
    pool.addUnchecked(entry.Fee(5000LL).FromTx(tx2));

    pool.TrimToSize(pool.DynamicMemoryUsage()); // should do nothing
    BOOST_CHECK(pool.exists(tx1.GetHash()));
    BOOST_CHECK(pool.exists(tx2.GetHash()));

    pool.TrimToSize(pool.DynamicMemoryUsage() * 3 / 4); // should remove the lower-feerate transaction
    BOOST_CHECK(pool.exists(tx1.GetHash()));
    BOOST_CHECK(!pool.exists(tx2.GetHash()));

    pool.addUnchecked(entry.FromTx(tx2));
    CMutableTransaction tx3 = CMutableTransaction();
    tx3.vin.resize(1);
    tx3.vin[0].prevout = COutPoint(tx2.GetHash(), 0);
    tx3.vin[0].scriptSig = CScript() << OP_2;
    tx3.vout.resize(1);
    tx3.vout[0].scriptPubKey = CScript() << OP_3 << OP_EQUAL;
    tx3.vout[0].nValue = 10 * COIN;
    pool.addUnchecked(entry.Fee(20000LL).FromTx(tx3));

    pool.TrimToSize(pool.DynamicMemoryUsage() * 3 / 4); // tx3 should pay for tx2 (CPFP)
    BOOST_CHECK(!pool.exists(tx1.GetHash()));
    BOOST_CHECK(pool.exists(tx2.GetHash()));
    BOOST_CHECK(pool.exists(tx3.GetHash()));

    pool.TrimToSize(GetVirtualTransactionSize(CTransaction(tx1))); // mempool is limited to tx1's size in memory usage, so nothing fits
    BOOST_CHECK(!pool.exists(tx1.GetHash()));
    BOOST_CHECK(!pool.exists(tx2.GetHash()));
    BOOST_CHECK(!pool.exists(tx3.GetHash()));

    CFeeRate maxFeeRateRemoved(25000, GetVirtualTransactionSize(CTransaction(tx3)) + GetVirtualTransactionSize(CTransaction(tx2)));
    BOOST_CHECK_EQUAL(pool.GetMinFee(1).GetFeePerK(), maxFeeRateRemoved.GetFeePerK() + 1000);

    CMutableTransaction tx4 = CMutableTransaction();
    tx4.vin.resize(2);
    tx4.vin[0].prevout.SetNull();
    tx4.vin[0].scriptSig = CScript() << OP_4;
    tx4.vin[1].prevout.SetNull();
    tx4.vin[1].scriptSig = CScript() << OP_4;
    tx4.vout.resize(2);
    tx4.vout[0].scriptPubKey = CScript() << OP_4 << OP_EQUAL;
    tx4.vout[0].nValue = 10 * COIN;
    tx4.vout[1].scriptPubKey = CScript() << OP_4 << OP_EQUAL;
    tx4.vout[1].nValue = 10 * COIN;

    CMutableTransaction tx5 = CMutableTransaction();
    tx5.vin.resize(2);
    tx5.vin[0].prevout = COutPoint(tx4.GetHash(), 0);
    tx5.vin[0].scriptSig = CScript() << OP_4;
    tx5.vin[1].prevout.SetNull();
    tx5.vin[1].scriptSig = CScript() << OP_5;
    tx5.vout.resize(2);
    tx5.vout[0].scriptPubKey = CScript() << OP_5 << OP_EQUAL;
    tx5.vout[0].nValue = 10 * COIN;
    tx5.vout[1].scriptPubKey = CScript() << OP_5 << OP_EQUAL;
    tx5.vout[1].nValue = 10 * COIN;

    CMutableTransaction tx6 = CMutableTransaction();
    tx6.vin.resize(2);
    tx6.vin[0].prevout = COutPoint(tx4.GetHash(), 1);
    tx6.vin[0].scriptSig = CScript() << OP_4;
    tx6.vin[1].prevout.SetNull();
    tx6.vin[1].scriptSig = CScript() << OP_6;
    tx6.vout.resize(2);
    tx6.vout[0].scriptPubKey = CScript() << OP_6 << OP_EQUAL;
    tx6.vout[0].nValue = 10 * COIN;
    tx6.vout[1].scriptPubKey = CScript() << OP_6 << OP_EQUAL;
    tx6.vout[1].nValue = 10 * COIN;

    CMutableTransaction tx7 = CMutableTransaction();
    tx7.vin.resize(2);
    tx7.vin[0].prevout = COutPoint(tx5.GetHash(), 0);
    tx7.vin[0].scriptSig = CScript() << OP_5;
    tx7.vin[1].prevout = COutPoint(tx6.GetHash(), 0);
    tx7.vin[1].scriptSig = CScript() << OP_6;
    tx7.vout.resize(2);
    tx7.vout[0].scriptPubKey = CScript() << OP_7 << OP_EQUAL;
    tx7.vout[0].nValue = 10 * COIN;
    tx7.vout[1].scriptPubKey = CScript() << OP_7 << OP_EQUAL;
    tx7.vout[1].nValue = 10 * COIN;

    pool.addUnchecked(entry.Fee(7000LL).FromTx(tx4));
    pool.addUnchecked(entry.Fee(1000LL).FromTx(tx5));
    pool.addUnchecked(entry.Fee(1100LL).FromTx(tx6));
    pool.addUnchecked(entry.Fee(9000LL).FromTx(tx7));

    // we only require this to remove, at max, 2 txn, because it's not clear what we're really optimizing for aside from that
    pool.TrimToSize(pool.DynamicMemoryUsage() - 1);
    BOOST_CHECK(pool.exists(tx4.GetHash()));
    BOOST_CHECK(pool.exists(tx6.GetHash()));
    BOOST_CHECK(!pool.exists(tx7.GetHash()));

    if (!pool.exists(tx5.GetHash()))
        pool.addUnchecked(entry.Fee(1000LL).FromTx(tx5));
    pool.addUnchecked(entry.Fee(9000LL).FromTx(tx7));

    pool.TrimToSize(pool.DynamicMemoryUsage() / 2); // should maximize mempool size by only removing 5/7
    BOOST_CHECK(pool.exists(tx4.GetHash()));
    BOOST_CHECK(!pool.exists(tx5.GetHash()));
    BOOST_CHECK(pool.exists(tx6.GetHash()));
    BOOST_CHECK(!pool.exists(tx7.GetHash()));

    pool.addUnchecked(entry.Fee(1000LL).FromTx(tx5));
    pool.addUnchecked(entry.Fee(9000LL).FromTx(tx7));

    std::vector<CTransactionRef> vtx;
    SetMockTime(42);
    SetMockTime(42 + CTxMemPool::ROLLING_FEE_HALFLIFE);
    BOOST_CHECK_EQUAL(pool.GetMinFee(1).GetFeePerK(), maxFeeRateRemoved.GetFeePerK() + 1000);
    // ... we should keep the same min fee until we get a block
    pool.removeForBlock(vtx, 1);
    SetMockTime(42 + 2*CTxMemPool::ROLLING_FEE_HALFLIFE);
    BOOST_CHECK_EQUAL(pool.GetMinFee(1).GetFeePerK(), llround((maxFeeRateRemoved.GetFeePerK() + 1000)/2.0));
    // ... then feerate should drop 1/2 each halflife

    SetMockTime(42 + 2*CTxMemPool::ROLLING_FEE_HALFLIFE + CTxMemPool::ROLLING_FEE_HALFLIFE/2);
    BOOST_CHECK_EQUAL(pool.GetMinFee(pool.DynamicMemoryUsage() * 5 / 2).GetFeePerK(), llround((maxFeeRateRemoved.GetFeePerK() + 1000)/4.0));
    // ... with a 1/2 halflife when mempool is < 1/2 its target size

    SetMockTime(42 + 2*CTxMemPool::ROLLING_FEE_HALFLIFE + CTxMemPool::ROLLING_FEE_HALFLIFE/2 + CTxMemPool::ROLLING_FEE_HALFLIFE/4);
    BOOST_CHECK_EQUAL(pool.GetMinFee(pool.DynamicMemoryUsage() * 9 / 2).GetFeePerK(), llround((maxFeeRateRemoved.GetFeePerK() + 1000)/8.0));
    // ... with a 1/4 halflife when mempool is < 1/4 its target size

    SetMockTime(42 + 7*CTxMemPool::ROLLING_FEE_HALFLIFE + CTxMemPool::ROLLING_FEE_HALFLIFE/2 + CTxMemPool::ROLLING_FEE_HALFLIFE/4);
    BOOST_CHECK_EQUAL(pool.GetMinFee(1).GetFeePerK(), 1000);
    // ... but feerate should never drop below 1000

    SetMockTime(42 + 8*CTxMemPool::ROLLING_FEE_HALFLIFE + CTxMemPool::ROLLING_FEE_HALFLIFE/2 + CTxMemPool::ROLLING_FEE_HALFLIFE/4);
    BOOST_CHECK_EQUAL(pool.GetMinFee(1).GetFeePerK(), 0);
    // ... unless it has gone all the way to 0 (after getting past 1000/2)
}

inline CTransactionRef make_tx(std::vector<CAmount>&& output_values, std::vector<CTransactionRef>&& inputs=std::vector<CTransactionRef>(), std::vector<uint32_t>&& input_indices=std::vector<uint32_t>())
{
    CMutableTransaction tx = CMutableTransaction();
    tx.vin.resize(inputs.size());
    tx.vout.resize(output_values.size());
    for (size_t i = 0; i < inputs.size(); ++i) {
        tx.vin[i].prevout.hash = inputs[i]->GetHash();
        tx.vin[i].prevout.n = input_indices.size() > i ? input_indices[i] : 0;
    }
    for (size_t i = 0; i < output_values.size(); ++i) {
        tx.vout[i].scriptPubKey = CScript() << OP_11 << OP_EQUAL;
        tx.vout[i].nValue = output_values[i];
    }
    return MakeTransactionRef(tx);
}

BOOST_AUTO_TEST_CASE(LockFeeMultiplierTest)
{
    // The feerate asked for a lock doubles once instantsendusage reaches 24 MB, and every 24 MB after that,
    // up to 1024 times the minimum relay fee
    const std::vector<std::pair<uint64_t, uint64_t>> pinned_multiplier{
        {0, 1},
        {23'999'999, 1},
        {24'000'000, 2},
        {24'000'001, 2},
        {47'999'999, 2},
        {48'000'000, 4},
        {48'000'001, 4},
        {71'999'999, 4},
        {72'000'000, 8},
        {72'000'001, 8},
        {95'999'999, 8},
        {96'000'000, 16},
        {96'000'001, 16},
        {119'999'999, 16},
        {120'000'000, 32},
        {120'000'001, 32},
        {143'999'999, 32},
        {144'000'000, 64},
        {144'000'001, 64},
        {167'999'999, 64},
        {168'000'000, 128},
        {168'000'001, 128},
        {191'999'999, 128},
        {192'000'000, 256},
        {192'000'001, 256},
        {215'999'999, 256},
        {216'000'000, 512},
        {216'000'001, 512},
        {239'999'999, 512},
        {240'000'000, 1024},
        {240'000'001, 1024},
        {500'000'000, 1024},
        {std::numeric_limits<uint64_t>::max(), 1024},
    };
    for (const auto& [pinned, multiplier] : pinned_multiplier) {
        BOOST_TEST_CONTEXT("pinned usage " << pinned)
        {
            BOOST_CHECK_EQUAL(GetLockFeeMultiplier(pinned, MEMPOOL_LOCK_FEE_START_BYTES, MEMPOOL_LOCK_FEE_STEP_BYTES), multiplier);
        }
    }
    BOOST_CHECK_EQUAL(GetLockFeeMultiplier(std::numeric_limits<uint64_t>::max(), 0, 1), 1024);
    // A step of zero asks the highest feerate from the start
    BOOST_CHECK_EQUAL(GetLockFeeMultiplier(0, 0, 0), 1024);
}

BOOST_AUTO_TEST_CASE(LockFeeValueTest)
{
    // The feerate asked for a lock is the minimum relay feerate times the multiplier...
    BOOST_CHECK_EQUAL(GetLockFeePerK(1000, 1), 1000);
    BOOST_CHECK_EQUAL(GetLockFeePerK(1000, 64), 64000);
    BOOST_CHECK_EQUAL(GetLockFeePerK(1000, 1024), 1024000);
    BOOST_CHECK_EQUAL(GetLockFeePerK(0, 1024), 0);
    // ... and never more than MAX_MONEY, whatever the minimum relay feerate is set to
    BOOST_CHECK_EQUAL(GetLockFeePerK(MAX_MONEY / 128, 128), MAX_MONEY / 128 * 128);
    BOOST_CHECK_EQUAL(GetLockFeePerK(MAX_MONEY / 128 + 1, 128), MAX_MONEY);
    BOOST_CHECK_EQUAL(GetLockFeePerK(MAX_MONEY, 1), MAX_MONEY);
    BOOST_CHECK_EQUAL(GetLockFeePerK(MAX_MONEY, 2), MAX_MONEY);
    BOOST_CHECK_EQUAL(GetLockFeePerK(MAX_MONEY, 256), MAX_MONEY);
    BOOST_CHECK_EQUAL(GetLockFeePerK(MAX_MONEY, 1024), MAX_MONEY);
    BOOST_CHECK_EQUAL(GetLockFeePerK(std::numeric_limits<CAmount>::max(), 1024), MAX_MONEY);

    // A fee meets a feerate when fee * 1000 >= feerate * size, as with two CFeeRate values...
    BOOST_CHECK(PaysFeePerK(226, 226, 1000));
    BOOST_CHECK(!PaysFeePerK(225, 226, 1000));
    BOOST_CHECK(PaysFeePerK(1, 1, 1));
    BOOST_CHECK(!PaysFeePerK(0, 1, 1));
    BOOST_CHECK(PaysFeePerK(2, 1001, 1));
    BOOST_CHECK(!PaysFeePerK(1, 1001, 1));
    BOOST_CHECK(PaysFeePerK(1999, 1000, 1999));
    BOOST_CHECK(!PaysFeePerK(1998, 1000, 1999));
    for (const CAmount fee : {CAmount{0}, CAmount{1}, CAmount{999}, CAmount{1000}, CAmount{123456}}) {
        for (const int64_t size : {int64_t{83}, int64_t{226}, int64_t{1000}, int64_t{99999}}) {
            for (const CAmount rate : {CAmount{1}, CAmount{999}, CAmount{1000}, CAmount{1001}, CAmount{64000}}) {
                BOOST_CHECK_EQUAL(PaysFeePerK(fee, size, rate), CFeeRate(fee, static_cast<uint32_t>(size)) >= CFeeRate(rate));
            }
        }
    }
    // ... without overflowing where the products would not fit
    const CAmount max{std::numeric_limits<CAmount>::max()};
    // MAX_MONEY per kB for 185 bytes: the product that CFeeRate::GetFee would form does not fit
    BOOST_CHECK(PaysFeePerK(MAX_MONEY / 1000 * 185, 185, MAX_MONEY));
    BOOST_CHECK(!PaysFeePerK(MAX_MONEY / 1000 * 185 - 1, 185, MAX_MONEY));
    BOOST_CHECK(!PaysFeePerK(max, 2000000, MAX_MONEY));
    BOOST_CHECK(PaysFeePerK(max, 1, max));
    BOOST_CHECK(!PaysFeePerK(max, 1001, max));
    BOOST_CHECK(PaysFeePerK(max, 1000, max));
    BOOST_CHECK(!PaysFeePerK(max - 1, 1000, max));
    BOOST_CHECK(PaysFeePerK(MAX_MONEY, 100000, MAX_MONEY / 100));
    BOOST_CHECK(!PaysFeePerK(MAX_MONEY - 1, 100000, MAX_MONEY / 100));
    // A fee below zero, as a negative delta can make it, meets no feerate; no size does either
    BOOST_CHECK(!PaysFeePerK(-1, 226, 1000));
    BOOST_CHECK(!PaysFeePerK(-1, 226, 0));
    BOOST_CHECK(PaysFeePerK(0, 226, 0));
    BOOST_CHECK(!PaysFeePerK(1000, 0, 1000));
}

BOOST_AUTO_TEST_CASE(FeeNoOverflowTest)
{
    // The same fee as CFeeRate::GetFee() where that can form its product...
    for (const CAmount rate : {CAmount{0}, CAmount{1}, CAmount{999}, CAmount{1000}, CAmount{1001}, CAmount{64000}, MAX_MONEY / 1000000}) {
        for (const int64_t size : {int64_t{0}, int64_t{1}, int64_t{83}, int64_t{226}, int64_t{999}, int64_t{1000}, int64_t{100000}}) {
            BOOST_TEST_CONTEXT("rate " << rate << " size " << size)
            {
                const auto fee{GetFeeNoOverflow(rate, size)};
                BOOST_REQUIRE(fee);
                BOOST_CHECK_EQUAL(*fee, CFeeRate(rate).GetFee(static_cast<uint32_t>(size)));
            }
        }
    }
    // ... and the fee itself where the product does not fit: MAX_MONEY per kB for 185 bytes
    const auto high{GetFeeNoOverflow(MAX_MONEY, 185)};
    BOOST_REQUIRE(high);
    BOOST_CHECK_EQUAL(*high, MAX_MONEY / 1000 * 185);
    BOOST_CHECK(MoneyRange(*high));
    // No value when the fee does not fit either
    BOOST_CHECK(!GetFeeNoOverflow(std::numeric_limits<CAmount>::max(), 1001));
    BOOST_CHECK(GetFeeNoOverflow(std::numeric_limits<CAmount>::max(), 1000));
}

BOOST_AUTO_TEST_CASE(LockSigningPauseTest)
{
    // Signing pauses once instantsendusage is more than half of the mempool limit: at exactly
    // half it still goes on
    BOOST_CHECK(!IsLockSigningPaused(0, 300));
    BOOST_CHECK(!IsLockSigningPaused(149'999'999, 300));
    BOOST_CHECK(!IsLockSigningPaused(150'000'000, 300));
    BOOST_CHECK(IsLockSigningPaused(150'000'001, 300));
    // A smaller limit lowers the threshold...
    BOOST_CHECK(!IsLockSigningPaused(2'500'000, 5));
    BOOST_CHECK(IsLockSigningPaused(2'500'001, 5));
    // ... a larger one than the default does not raise it
    BOOST_CHECK(!IsLockSigningPaused(150'000'000, 1000));
    BOOST_CHECK(IsLockSigningPaused(150'000'001, 1000));
    // A limit that makes no sense counts as none
    BOOST_CHECK(IsLockSigningPaused(1, 0));
    BOOST_CHECK(IsLockSigningPaused(1, -5));
    BOOST_CHECK(!IsLockSigningPaused(0, -5));
}

//! The minimum relay feerate for as long as it lives, and back to what it was however the case ends.
struct RelayFeeFor {
    const CFeeRate before{::minRelayTxFee};
    explicit RelayFeeFor(CAmount fee_per_k) { ::minRelayTxFee = CFeeRate{fee_per_k}; }
    ~RelayFeeFor() { ::minRelayTxFee = before; }
    RelayFeeFor(const RelayFeeFor&) = delete;
    RelayFeeFor& operator=(const RelayFeeFor&) = delete;
};

//! A transaction of the same size as every other one made here, told apart by the output it spends.
static CMutableTransaction LeftOutTx(uint32_t n)
{
    CMutableTransaction tx;
    tx.vin.resize(1);
    tx.vin[0].prevout = COutPoint{uint256::ONE, n};
    tx.vin[0].scriptSig = CScript() << OP_1;
    tx.vout.resize(1);
    tx.vout[0].scriptPubKey = CScript() << OP_1 << OP_EQUAL;
    tx.vout[0].nValue = COIN;
    return tx;
}

//! The level the mempool keeps for a marked transaction, -1 for one that is not marked.
static int LeftOutLevel(const CTxMemPool& pool, const uint256& txid) EXCLUSIVE_LOCKS_REQUIRED(pool.cs)
{
    const auto it{pool.mapTx.find(txid)};
    BOOST_REQUIRE(it != pool.mapTx.end());
    return it->GetLockLeftOutLevel();
}

//! The smallest fee of a transaction of `size` that pays `fee_per_k`, checked against PaysFeePerK.
static CAmount LeastFee(CAmount fee_per_k, int64_t size)
{
    const CAmount fee{(fee_per_k * size + 999) / 1000};
    BOOST_REQUIRE(PaysFeePerK(fee, size, fee_per_k));
    BOOST_REQUIRE(fee == 0 || !PaysFeePerK(fee - 1, size, fee_per_k));
    return fee;
}

//! What is marked: taken out with the lowest feerate asked, then marked again as it was.
static std::set<uint256> MarkedTxs(CTxMemPool& pool) EXCLUSIVE_LOCKS_REQUIRED(pool.cs)
{
    std::set<uint256> marked;
    for (const auto& tx : pool.TakeLockLeftOut(GetLockFeePerK(::minRelayTxFee.GetFeePerK(), 1), 1000)) marked.insert(tx->GetHash());
    for (const auto& txid : marked) pool.MarkLockLeftOut(txid);
    return marked;
}

// The level of a marked transaction is how many of the feerates asked for a lock it pays: the minimum relay feerate
// times 1, 2, 4 ... 1024, with its fee delta. It follows the delta both ways, and only a transaction in the mempool is
// marked. A minimum of zero asks nothing of a fee that is not negative, and several levels the same where the feerate
// stops at MAX_MONEY.
BOOST_AUTO_TEST_CASE(LockLeftOutLevelTest)
{
    const RelayFeeFor relay_fee{1000};
    CTxMemPool pool;
    LOCK2(cs_main, pool.cs);
    TestMemPoolEntryHelper entry;
    const int64_t size{static_cast<int64_t>(CTransaction{LeftOutTx(0)}.GetTotalSize())};
    uint32_t n{0};
    const auto add = [&](CAmount fee) {
        const CMutableTransaction tx{LeftOutTx(n++)};
        pool.addUnchecked(entry.Fee(fee).FromTx(tx));
        BOOST_REQUIRE_EQUAL(pool.mapTx.find(tx.GetHash())->GetTxSize(), size);
        return tx.GetHash();
    };

    BOOST_CHECK(!pool.HasLockLeftOut());
    for (int k = 0; k <= 10; ++k) {
        BOOST_TEST_CONTEXT("level " << k)
        {
            const CAmount fee{LeastFee(GetLockFeePerK(1000, uint64_t{1} << k), size)};
            const auto exact{add(fee)};
            const auto below{add(fee - 1)};
            pool.MarkLockLeftOut(exact);
            pool.MarkLockLeftOut(below);
            BOOST_CHECK_EQUAL(LeftOutLevel(pool, exact), k + 1);
            BOOST_CHECK_EQUAL(LeftOutLevel(pool, below), k);
        }
    }
    BOOST_CHECK(pool.HasLockLeftOut());
    const auto none{add(0)};
    pool.MarkLockLeftOut(none);
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, none), 0);

    // The delta counts, up and down; a transaction that is not marked stays so
    const auto prioritised{add(0)};
    const auto unmarked{add(0)};
    pool.MarkLockLeftOut(prioritised);
    const CAmount level3{LeastFee(GetLockFeePerK(1000, 8), size)};
    pool.PrioritiseTransaction(prioritised, level3);
    pool.PrioritiseTransaction(unmarked, level3);
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, prioritised), 4);
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, unmarked), -1);
    pool.PrioritiseTransaction(prioritised, -1);
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, prioritised), 3);
    pool.PrioritiseTransaction(prioritised, -level3);
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, prioritised), 0);

    // Marked again, then unmarked
    pool.MarkLockLeftOut(prioritised);
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, prioritised), 0);
    pool.UnmarkLockLeftOut(prioritised);
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, prioritised), -1);
    pool.UnmarkLockLeftOut(prioritised);
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, prioritised), -1);

    // A transaction that is not in the mempool is not marked
    const CMutableTransaction absent{LeftOutTx(100000)};
    pool.MarkLockLeftOut(absent.GetHash());
    BOOST_CHECK(!pool.exists(absent.GetHash()));
    BOOST_CHECK(MarkedTxs(pool).count(absent.GetHash()) == 0);

    {
        // A minimum of zero: every level asks nothing, and a fee below zero pays none of them
        const RelayFeeFor zero{0};
        const auto free{add(0)};
        pool.MarkLockLeftOut(free);
        BOOST_CHECK_EQUAL(LeftOutLevel(pool, free), 11);
        pool.PrioritiseTransaction(free, -1);
        BOOST_CHECK_EQUAL(LeftOutLevel(pool, free), 0);
        pool.PrioritiseTransaction(free, 1);
        BOOST_CHECK_EQUAL(LeftOutLevel(pool, free), 11);
    }
    {
        // From the eighth level on the feerate asked stops at MAX_MONEY: those levels are the same
        const CAmount high{MAX_MONEY / 128 + 1};
        const RelayFeeFor saturated{high};
        BOOST_REQUIRE_EQUAL(GetLockFeePerK(high, 128), MAX_MONEY);
        BOOST_REQUIRE_LT(GetLockFeePerK(high, 64), MAX_MONEY);
        const auto top{add(LeastFee(MAX_MONEY, size))};
        const auto seventh{add(LeastFee(MAX_MONEY, size) - 1)};
        pool.MarkLockLeftOut(top);
        pool.MarkLockLeftOut(seventh);
        BOOST_CHECK_EQUAL(LeftOutLevel(pool, top), 11);
        BOOST_CHECK_EQUAL(LeftOutLevel(pool, seventh), 7);
    }
}

// A mark goes with its transaction, on every path a transaction leaves the mempool by: removed with its descendants,
// mined, a conflict of a block, evicted to make room, expired, or the whole mempool cleared. A transaction that comes
// back is not marked.
BOOST_AUTO_TEST_CASE(LockLeftOutRemovalTest)
{
    const RelayFeeFor relay_fee{1000};
    CTxMemPool pool;
    // Expire asks the lock manager whether a transaction is kept for its lock
    BOOST_REQUIRE(m_node.dmnman);
    pool.ConnectManagers(m_node.dmnman.get(), m_node.llmq_ctx->isman.get());
    LOCK2(cs_main, pool.cs);
    TestMemPoolEntryHelper entry;
    std::vector<CMutableTransaction> txs;
    for (uint32_t i = 0; i < 6; ++i) {
        txs.push_back(LeftOutTx(i));
        // The fourth pays the least: the one evicted to make room
        pool.addUnchecked(entry.Fee(i == 3 ? 200 : 10000).Time(i == 4 ? 1 : 100000).FromTx(txs.back()));
        pool.MarkLockLeftOut(txs.back().GetHash());
    }
    const auto marked = [&] { return MarkedTxs(pool); };
    BOOST_REQUIRE_EQUAL(marked().size(), 6U);

    pool.removeRecursive(CTransaction{txs[0]}, REMOVAL_REASON_DUMMY);
    BOOST_CHECK(marked().count(txs[0].GetHash()) == 0);

    // A block mines the second and spends what the third spends
    CMutableTransaction conflict{txs[2]};
    conflict.vout[0].nValue -= 1;
    BOOST_REQUIRE(conflict.GetHash() != txs[2].GetHash());
    pool.removeForBlock({MakeTransactionRef(txs[1]), MakeTransactionRef(conflict)}, 1);
    BOOST_CHECK(!pool.exists(txs[1].GetHash()));
    BOOST_CHECK(!pool.exists(txs[2].GetHash()));
    BOOST_CHECK(marked() == (std::set<uint256>{txs[3].GetHash(), txs[4].GetHash(), txs[5].GetHash()}));

    pool.TrimToSize(pool.DynamicMemoryUsage() - 1);
    BOOST_CHECK(!pool.exists(txs[3].GetHash()));
    BOOST_CHECK(marked() == (std::set<uint256>{txs[4].GetHash(), txs[5].GetHash()}));

    BOOST_CHECK_EQUAL(pool.Expire(std::chrono::seconds{2}), 1);
    BOOST_CHECK(!pool.exists(txs[4].GetHash()));
    BOOST_CHECK(marked() == std::set<uint256>{txs[5].GetHash()});

    pool.removeRecursive(CTransaction{txs[5]}, REMOVAL_REASON_DUMMY);
    BOOST_CHECK(!pool.HasLockLeftOut());

    // Back in the mempool: not marked
    pool.addUnchecked(entry.Fee(10000).FromTx(txs[0]));
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, txs[0].GetHash()), -1);
    BOOST_CHECK(!pool.HasLockLeftOut());

    pool.MarkLockLeftOut(txs[0].GetHash());
    BOOST_CHECK(pool.HasLockLeftOut());
    pool.clear();
    BOOST_CHECK(!pool.HasLockLeftOut());
    pool.addUnchecked(entry.Fee(10000).FromTx(txs[0]));
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, txs[0].GetHash()), -1);
    // Nothing of the old mark is left to hand back
    BOOST_CHECK(pool.TakeLockLeftOut(GetLockFeePerK(1000, 1), 10).empty());
}

// TakeLockLeftOut hands back exactly the marked transactions that pay the feerate asked, those that pay the most levels
// first, no more than it is asked for, and unmarks them; the others stay marked. Where several levels are the same
// (MAX_MONEY) the amounts decide. A transaction that pays no level is not handed back, also for a feerate of zero.
BOOST_AUTO_TEST_CASE(LockLeftOutTakeTest)
{
    const RelayFeeFor relay_fee{1000};
    CTxMemPool pool;
    LOCK2(cs_main, pool.cs);
    TestMemPoolEntryHelper entry;
    const int64_t size{static_cast<int64_t>(CTransaction{LeftOutTx(0)}.GetTotalSize())};
    uint32_t n{0};
    std::map<uint256, int> level_of;
    const auto add = [&](int level) {
        const CMutableTransaction tx{LeftOutTx(n++)};
        const CAmount fee{level == 0 ? 0 : LeastFee(GetLockFeePerK(::minRelayTxFee.GetFeePerK(), uint64_t{1} << (level - 1)), size)};
        pool.addUnchecked(entry.Fee(fee).FromTx(tx));
        pool.MarkLockLeftOut(tx.GetHash());
        BOOST_REQUIRE_EQUAL(LeftOutLevel(pool, tx.GetHash()), level);
        level_of[tx.GetHash()] = level;
        return tx.GetHash();
    };
    const auto levels = [&](const std::vector<CTransactionRef>& txs) {
        std::vector<int> out;
        for (const auto& tx : txs) out.push_back(level_of.at(tx->GetHash()));
        return out;
    };

    const auto one{add(1)};
    add(3);
    add(3);
    add(5);
    add(11);
    const auto zero{add(0)};
    // Asked four times the minimum (the third level): the levels from three on, the highest first
    const auto taken{pool.TakeLockLeftOut(GetLockFeePerK(1000, 4), 10)};
    BOOST_CHECK(levels(taken) == (std::vector<int>{11, 5, 3, 3}));
    for (const auto& tx : taken) BOOST_CHECK_EQUAL(LeftOutLevel(pool, tx->GetHash()), -1);
    BOOST_CHECK(pool.HasLockLeftOut());
    // Asked the minimum: the first level; the one that pays nothing stays
    const auto rest{pool.TakeLockLeftOut(GetLockFeePerK(1000, 1), 10)};
    BOOST_REQUIRE_EQUAL(rest.size(), 1U);
    BOOST_CHECK(rest[0]->GetHash() == one);
    BOOST_CHECK(pool.HasLockLeftOut());
    BOOST_CHECK_EQUAL(LeftOutLevel(pool, zero), 0);
    pool.UnmarkLockLeftOut(zero);
    BOOST_CHECK(!pool.HasLockLeftOut());
    BOOST_CHECK(pool.TakeLockLeftOut(GetLockFeePerK(1000, 1), 10).empty());

    // No more than asked for
    for (int i = 0; i < 5; ++i) add(2);
    BOOST_CHECK_EQUAL(pool.TakeLockLeftOut(GetLockFeePerK(1000, 2), 2).size(), 2U);
    BOOST_CHECK(pool.HasLockLeftOut());
    BOOST_CHECK_EQUAL(pool.TakeLockLeftOut(GetLockFeePerK(1000, 2), 10).size(), 3U);
    BOOST_CHECK(!pool.HasLockLeftOut());

    {
        // A minimum of zero: a fee below zero pays no level, and is not handed back
        const RelayFeeFor zero_fee{0};
        const CMutableTransaction tx{LeftOutTx(n++)};
        pool.addUnchecked(entry.Fee(0).FromTx(tx));
        pool.PrioritiseTransaction(tx.GetHash(), -1);
        pool.MarkLockLeftOut(tx.GetHash());
        BOOST_CHECK_EQUAL(LeftOutLevel(pool, tx.GetHash()), 0);
        BOOST_CHECK(pool.TakeLockLeftOut(0, 10).empty());
        BOOST_CHECK(pool.HasLockLeftOut());
        pool.PrioritiseTransaction(tx.GetHash(), 1);
        BOOST_CHECK_EQUAL(pool.TakeLockLeftOut(0, 10).size(), 1U);
        BOOST_CHECK(!pool.HasLockLeftOut());
    }
    {
        // The levels from the eighth on ask MAX_MONEY: one that pays the seventh only is not handed back for them
        const CAmount high{MAX_MONEY / 128 + 1};
        const RelayFeeFor saturated{high};
        const auto top{add(11)};
        const auto seventh{add(7)};
        const auto at_max{pool.TakeLockLeftOut(MAX_MONEY, 10)};
        BOOST_REQUIRE_EQUAL(at_max.size(), 1U);
        BOOST_CHECK(at_max[0]->GetHash() == top);
        const auto at_64{pool.TakeLockLeftOut(GetLockFeePerK(high, 64), 10)};
        BOOST_REQUIRE_EQUAL(at_64.size(), 1U);
        BOOST_CHECK(at_64[0]->GetHash() == seventh);
    }
}

// The marks count in the mempool's memory usage: a mark made after the mempool was cut to its limit (the lock manager
// decides after the arrival's TrimToSize) is cut at the next one.
BOOST_AUTO_TEST_CASE(LockLeftOutMemoryTest)
{
    const RelayFeeFor relay_fee{1000};
    CTxMemPool pool;
    LOCK2(cs_main, pool.cs);
    TestMemPoolEntryHelper entry;
    std::vector<uint256> txids;
    for (uint32_t i = 0; i < 50; ++i) {
        const CMutableTransaction tx{LeftOutTx(i)};
        pool.addUnchecked(entry.Fee(10000 + i).FromTx(tx));
        txids.push_back(tx.GetHash());
    }
    const size_t before{pool.DynamicMemoryUsage()};
    for (const auto& txid : txids) pool.MarkLockLeftOut(txid);
    const size_t marked{pool.DynamicMemoryUsage()};
    BOOST_CHECK_GT(marked, before);
    // Marked again, at the same level: no more memory
    pool.MarkLockLeftOut(txids[0]);
    BOOST_CHECK_EQUAL(pool.DynamicMemoryUsage(), marked);
    BOOST_CHECK_EQUAL(pool.TakeLockLeftOut(GetLockFeePerK(1000, 1), 100).size(), txids.size());
    BOOST_CHECK_EQUAL(pool.DynamicMemoryUsage(), before);

    // At its limit, then marked: over it, and the next cut brings it back under
    for (const auto& txid : txids) pool.MarkLockLeftOut(txid);
    BOOST_REQUIRE_GT(pool.DynamicMemoryUsage(), before);
    pool.TrimToSize(before);
    BOOST_CHECK_LE(pool.DynamicMemoryUsage(), before);
    BOOST_CHECK_LT(pool.size(), txids.size());
}

BOOST_AUTO_TEST_CASE(MempoolAncestryTests)
{
    size_t ancestors, descendants;

    CTxMemPool pool;
    LOCK2(cs_main, pool.cs);
    TestMemPoolEntryHelper entry;

    /* Base transaction */
    //
    // [tx1]
    //
    CTransactionRef tx1 = make_tx(/* output_values */ {10 * COIN});
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx1));

    // Ancestors / descendants should be 1 / 1 (itself / itself)
    pool.GetTransactionAncestry(tx1->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 1ULL);
    BOOST_CHECK_EQUAL(descendants, 1ULL);

    /* Child transaction */
    //
    // [tx1].0 <- [tx2]
    //
    CTransactionRef tx2 = make_tx(/* output_values */ {495 * CENT, 5 * COIN}, /* inputs */ {tx1});
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx2));

    // Ancestors / descendants should be:
    // transaction  ancestors   descendants
    // ============ =========== ===========
    // tx1          1 (tx1)     2 (tx1,2)
    // tx2          2 (tx1,2)   2 (tx1,2)
    pool.GetTransactionAncestry(tx1->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 1ULL);
    BOOST_CHECK_EQUAL(descendants, 2ULL);
    pool.GetTransactionAncestry(tx2->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 2ULL);
    BOOST_CHECK_EQUAL(descendants, 2ULL);

    /* Grand-child 1 */
    //
    // [tx1].0 <- [tx2].0 <- [tx3]
    //
    CTransactionRef tx3 = make_tx(/* output_values */ {290 * CENT, 200 * CENT}, /* inputs */ {tx2});
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx3));

    // Ancestors / descendants should be:
    // transaction  ancestors   descendants
    // ============ =========== ===========
    // tx1          1 (tx1)     3 (tx1,2,3)
    // tx2          2 (tx1,2)   3 (tx1,2,3)
    // tx3          3 (tx1,2,3) 3 (tx1,2,3)
    pool.GetTransactionAncestry(tx1->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 1ULL);
    BOOST_CHECK_EQUAL(descendants, 3ULL);
    pool.GetTransactionAncestry(tx2->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 2ULL);
    BOOST_CHECK_EQUAL(descendants, 3ULL);
    pool.GetTransactionAncestry(tx3->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 3ULL);
    BOOST_CHECK_EQUAL(descendants, 3ULL);

    /* Grand-child 2 */
    //
    // [tx1].0 <- [tx2].0 <- [tx3]
    //              |
    //              \---1 <- [tx4]
    //
    CTransactionRef tx4 = make_tx(/* output_values */ {290 * CENT, 250 * CENT}, /* inputs */ {tx2}, /* input_indices */ {1});
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tx4));

    // Ancestors / descendants should be:
    // transaction  ancestors   descendants
    // ============ =========== ===========
    // tx1          1 (tx1)     4 (tx1,2,3,4)
    // tx2          2 (tx1,2)   4 (tx1,2,3,4)
    // tx3          3 (tx1,2,3) 4 (tx1,2,3,4)
    // tx4          3 (tx1,2,4) 4 (tx1,2,3,4)
    pool.GetTransactionAncestry(tx1->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 1ULL);
    BOOST_CHECK_EQUAL(descendants, 4ULL);
    pool.GetTransactionAncestry(tx2->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 2ULL);
    BOOST_CHECK_EQUAL(descendants, 4ULL);
    pool.GetTransactionAncestry(tx3->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 3ULL);
    BOOST_CHECK_EQUAL(descendants, 4ULL);
    pool.GetTransactionAncestry(tx4->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 3ULL);
    BOOST_CHECK_EQUAL(descendants, 4ULL);

    /* Make an alternate branch that is longer and connect it to tx3 */
    //
    // [ty1].0 <- [ty2].0 <- [ty3].0 <- [ty4].0 <- [ty5].0
    //                                              |
    // [tx1].0 <- [tx2].0 <- [tx3].0 <- [ty6] --->--/
    //              |
    //              \---1 <- [tx4]
    //
    CTransactionRef ty1, ty2, ty3, ty4, ty5;
    CTransactionRef* ty[5] = {&ty1, &ty2, &ty3, &ty4, &ty5};
    CAmount v = 5 * COIN;
    for (uint64_t i = 0; i < 5; i++) {
        CTransactionRef& tyi = *ty[i];
        tyi = make_tx(/* output_values */ {v}, /* inputs */ i > 0 ? std::vector<CTransactionRef>{*ty[i - 1]} : std::vector<CTransactionRef>{});
        v -= 50 * CENT;
        pool.addUnchecked(entry.Fee(10000LL).FromTx(tyi));
        pool.GetTransactionAncestry(tyi->GetHash(), ancestors, descendants);
        BOOST_CHECK_EQUAL(ancestors, i+1);
        BOOST_CHECK_EQUAL(descendants, i+1);
    }
    CTransactionRef ty6 = make_tx(/* output_values */ {5 * COIN}, /* inputs */ {tx3, ty5});
    pool.addUnchecked(entry.Fee(10000LL).FromTx(ty6));

    // Ancestors / descendants should be:
    // transaction  ancestors           descendants
    // ============ =================== ===========
    // tx1          1 (tx1)             5 (tx1,2,3,4, ty6)
    // tx2          2 (tx1,2)           5 (tx1,2,3,4, ty6)
    // tx3          3 (tx1,2,3)         5 (tx1,2,3,4, ty6)
    // tx4          3 (tx1,2,4)         5 (tx1,2,3,4, ty6)
    // ty1          1 (ty1)             6 (ty1,2,3,4,5,6)
    // ty2          2 (ty1,2)           6 (ty1,2,3,4,5,6)
    // ty3          3 (ty1,2,3)         6 (ty1,2,3,4,5,6)
    // ty4          4 (y1234)           6 (ty1,2,3,4,5,6)
    // ty5          5 (y12345)          6 (ty1,2,3,4,5,6)
    // ty6          9 (tx123, ty123456) 6 (ty1,2,3,4,5,6)
    pool.GetTransactionAncestry(tx1->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 1ULL);
    BOOST_CHECK_EQUAL(descendants, 5ULL);
    pool.GetTransactionAncestry(tx2->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 2ULL);
    BOOST_CHECK_EQUAL(descendants, 5ULL);
    pool.GetTransactionAncestry(tx3->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 3ULL);
    BOOST_CHECK_EQUAL(descendants, 5ULL);
    pool.GetTransactionAncestry(tx4->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 3ULL);
    BOOST_CHECK_EQUAL(descendants, 5ULL);
    pool.GetTransactionAncestry(ty1->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 1ULL);
    BOOST_CHECK_EQUAL(descendants, 6ULL);
    pool.GetTransactionAncestry(ty2->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 2ULL);
    BOOST_CHECK_EQUAL(descendants, 6ULL);
    pool.GetTransactionAncestry(ty3->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 3ULL);
    BOOST_CHECK_EQUAL(descendants, 6ULL);
    pool.GetTransactionAncestry(ty4->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 4ULL);
    BOOST_CHECK_EQUAL(descendants, 6ULL);
    pool.GetTransactionAncestry(ty5->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 5ULL);
    BOOST_CHECK_EQUAL(descendants, 6ULL);
    pool.GetTransactionAncestry(ty6->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 9ULL);
    BOOST_CHECK_EQUAL(descendants, 6ULL);

    /* Ancestors represented more than once ("diamond") */
    //
    // [ta].0 <- [tb].0 -----<------- [td].0
    //            |                    |
    //            \---1 <- [tc].0 --<--/
    //
    CTransactionRef ta, tb, tc, td;
    ta = make_tx(/* output_values */ {10 * COIN});
    tb = make_tx(/* output_values */ {5 * COIN, 3 * COIN}, /* inputs */  {ta});
    tc = make_tx(/* output_values */ {2 * COIN}, /* inputs */ {tb}, /* input_indices */ {1});
    td = make_tx(/* output_values */ {6 * COIN}, /* inputs */ {tb, tc}, /* input_indices */ {0, 0});
    pool.clear();
    pool.addUnchecked(entry.Fee(10000LL).FromTx(ta));
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tb));
    pool.addUnchecked(entry.Fee(10000LL).FromTx(tc));
    pool.addUnchecked(entry.Fee(10000LL).FromTx(td));

    // Ancestors / descendants should be:
    // transaction  ancestors           descendants
    // ============ =================== ===========
    // ta           1 (ta               4 (ta,tb,tc,td)
    // tb           2 (ta,tb)           4 (ta,tb,tc,td)
    // tc           3 (ta,tb,tc)        4 (ta,tb,tc,td)
    // td           4 (ta,tb,tc,td)     4 (ta,tb,tc,td)
    pool.GetTransactionAncestry(ta->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 1ULL);
    BOOST_CHECK_EQUAL(descendants, 4ULL);
    pool.GetTransactionAncestry(tb->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 2ULL);
    BOOST_CHECK_EQUAL(descendants, 4ULL);
    pool.GetTransactionAncestry(tc->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 3ULL);
    BOOST_CHECK_EQUAL(descendants, 4ULL);
    pool.GetTransactionAncestry(td->GetHash(), ancestors, descendants);
    BOOST_CHECK_EQUAL(ancestors, 4ULL);
    BOOST_CHECK_EQUAL(descendants, 4ULL);
}

BOOST_AUTO_TEST_SUITE_END()
