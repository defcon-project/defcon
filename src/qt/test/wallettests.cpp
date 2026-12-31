// Copyright (c) 2015-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/test/wallettests.h>
#include <qt/test/util.h>

#include <coinjoin/common.h>
#include <coinjoin/options.h>
#include <interfaces/chain.h>
#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <psbt.h>
#include <qt/bitcoinamountfield.h>
#include <qt/clientmodel.h>
#include <qt/coincontroldialog.h>
#include <qt/optionsmodel.h>
#include <qt/psbtoperationsdialog.h>
#include <qt/qvalidatedlineedit.h>
#include <qt/sendcoinsdialog.h>
#include <qt/sendcoinsentry.h>
#include <qt/transactiontablemodel.h>
#include <qt/transactionrecord.h>
#include <qt/transactiondesc.h>
#include <qt/bitcoinunits.h>
#include <interfaces/wallet.h>
#include <qt/transactionview.h>
#include <qt/walletmodel.h>
#include <key_io.h>
#include <node/interface_ui.h>
#include <script/interpreter.h>
#include <test/util/setup_common.h>
#include <validation.h>
#include <wallet/coincontrol.h>
#include <wallet/wallet.h>
#include <qt/overviewpage.h>
#include <qt/receivecoinsdialog.h>
#include <qt/recentrequeststablemodel.h>
#include <qt/receiverequestdialog.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTimer>
#include <QVariant>
#include <QVBoxLayout>
#include <QTextEdit>
#include <QListView>
#include <QDialogButtonBox>
#include <QScrollBar>
#include <QFile>

namespace
{
//! Press "Yes" or "Cancel" buttons in modal send confirmation dialog.
void ConfirmSend(QString* text = nullptr, bool cancel = false)
{
    QTimer::singleShot(0, [text, cancel]() {
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            if (widget->inherits("SendConfirmationDialog")) {
                SendConfirmationDialog* dialog = qobject_cast<SendConfirmationDialog*>(widget);
                if (text) *text = dialog->text();
                QAbstractButton* button = dialog->button(cancel ? QMessageBox::Cancel : QMessageBox::Yes);
                button->setEnabled(true);
                button->click();
            }
        }
    });
}

//! Send coins to address and return txid.
uint256 SendCoins(CWallet& wallet, SendCoinsDialog& sendCoinsDialog, const CTxDestination& address, CAmount amount)
{
    QVBoxLayout* entries = sendCoinsDialog.findChild<QVBoxLayout*>("entries");
    SendCoinsEntry* entry = qobject_cast<SendCoinsEntry*>(entries->itemAt(0)->widget());
    entry->findChild<QValidatedLineEdit*>("payTo")->setText(QString::fromStdString(EncodeDestination(address)));
    entry->findChild<BitcoinAmountField*>("payAmount")->setValue(amount);
    uint256 txid;
    boost::signals2::scoped_connection c(wallet.NotifyTransactionChanged.connect([&txid](const uint256& hash, ChangeType status) {
        if (status == CT_NEW) txid = hash;
    }));
    ConfirmSend();
    bool invoked = QMetaObject::invokeMethod(&sendCoinsDialog, "sendButtonClicked", Q_ARG(bool, false));
    assert(invoked);
    return txid;
}

//! Find index of txid in transaction list.
QModelIndex FindTx(const QAbstractItemModel& model, const uint256& txid)
{
    QString hash = QString::fromStdString(txid.ToString());
    int rows = model.rowCount({});
    for (int row = 0; row < rows; ++row) {
        QModelIndex index = model.index(row, 0, {});
        if (model.data(index, TransactionTableModel::TxHashRole) == hash) {
            return index;
        }
    }
    return {};
}

//! The classic theme's setting for a test's length, whatever the default is: the pages take their layout from it. The
//! application's stylesheet stays as it is. A change of it reaches the window that AppTests leaves, which asks the node,
//! and before and after the test the node has the context of a test that is gone.
struct ClassicTheme {
    const QVariant saved{QSettings().value("theme")};
    ClassicTheme() { QSettings().setValue("theme", "Light"); }
    ~ClassicTheme()
    {
        if (saved.isValid()) QSettings().setValue("theme", saved); else QSettings().remove("theme");
    }
};

//! Simple qt wallet tests, of the classic pages: Abyss writes the balance its own way and has no message field in a
//! payment request (AbyssTests).
//
// Test widgets can be debugged interactively calling show() on them and
// manually running the event loop, e.g.:
//
//     sendCoinsDialog.show();
//     QEventLoop().exec();
//
// This also requires overriding the default minimal Qt platform:
//
//     QT_QPA_PLATFORM=xcb     src/qt/test/test_dash-qt  # Linux
//     QT_QPA_PLATFORM=windows src/qt/test/test_dash-qt  # Windows
//     QT_QPA_PLATFORM=cocoa   src/qt/test/test_dash-qt  # macOS
void TestGUI(interfaces::Node& node)
{
    const ClassicTheme classic;
    // Set up wallet and chain with 105 blocks (5 mature blocks for spending).
    TestChain100Setup test;
    for (int i = 0; i < 5; ++i) {
        test.CreateAndProcessBlock({}, GetScriptForRawPubKey(test.coinbaseKey.GetPubKey()));
    }
    node.setContext(&test.m_node);
    std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(node.context()->chain.get(), node.context()->coinjoin_loader.get(), "", CreateMockWalletDatabase());
    AddWallet(wallet);
    // QCOMPARE/QVERIFY return early on failure. Unregister the wallet before
    // the test chain destroys the CoinJoin loader it refers to.
    auto wallet_cleanup = interfaces::MakeHandler([&wallet] { RemoveWallet(wallet, std::nullopt); });
    wallet->LoadWallet();
    {
        auto spk_man = wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(wallet->cs_wallet, spk_man->cs_KeyStore);
        wallet->SetAddressBook(PKHash(test.coinbaseKey.GetPubKey()), "", "receive");
        spk_man->AddKeyPubKey(test.coinbaseKey, test.coinbaseKey.GetPubKey());
        wallet->SetLastBlockProcessed(105, node.context()->chainman->ActiveChain().Tip()->GetBlockHash());
    }
    {
        WalletRescanReserver reserver(*wallet);
        reserver.reserve();
        CWallet::ScanResult result = wallet->ScanForWalletTransactions(Params().GetConsensus().hashGenesisBlock, 0 /* start_height */, {} /* max_height */, reserver, true /* fUpdate */);
        QCOMPARE(result.status, CWallet::ScanResult::SUCCESS);
        QCOMPARE(result.last_scanned_block, node.context()->chainman->ActiveChain().Tip()->GetBlockHash());
        QVERIFY(result.last_failed_block.IsNull());
    }
    wallet->SetBroadcastTransactions(true);

    // Create widgets for sending coins and listing transactions.
    SendCoinsDialog sendCoinsDialog;
    TransactionView transactionView;
    OptionsModel optionsModel;
    ClientModel clientModel(node, &optionsModel);
    WalletModel walletModel(interfaces::MakeWallet(wallet), clientModel);
    sendCoinsDialog.setModel(&walletModel);
    transactionView.setModel(&walletModel);

    {
        // Check balance in send dialog
        QLabel* balanceLabel = sendCoinsDialog.findChild<QLabel*>("labelBalance");
        QString balanceText = balanceLabel->text();
        int unit = walletModel.getOptionsModel()->getDisplayUnit();
        CAmount balance = walletModel.wallet().getBalance();
        QString balanceComparison = BitcoinUnits::formatWithUnit(unit, balance, false /*, BitcoinUnits::SeparatorStyle::ALWAYS*/);
        QCOMPARE(balanceText, balanceComparison);
    }

    // Send two transactions, and verify they are added to transaction list.
    TransactionTableModel* transactionTableModel = walletModel.getTransactionTableModel();
    QCOMPARE(transactionTableModel->rowCount({}), 105);
    uint256 txid1 = SendCoins(*wallet.get(), sendCoinsDialog, PKHash(), 5 * COIN);
    uint256 txid2 = SendCoins(*wallet.get(), sendCoinsDialog, PKHash(), 10 * COIN);
    QCOMPARE(transactionTableModel->rowCount({}), 107);
    QVERIFY(FindTx(*transactionTableModel, txid1).isValid());
    QVERIFY(FindTx(*transactionTableModel, txid2).isValid());

    // A message tells of a transaction that the wallet does not send again, here for its fee; there is none for one that it sends.
    {
        CTxMemPool& mempool{*node.context()->mempool};
        const auto known = [&] { return WITH_LOCK(mempool.cs, return mempool.exists(txid2)); };
        QVERIFY(known());
        {
            const CTransactionRef tx{WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.at(txid2).tx)};
            LOCK2(cs_main, mempool.cs);
            mempool.removeRecursive(*tx, MemPoolRemovalReason::EXPIRY);
        }
        const QVariant date{QSettings().value("transactionDate")};
        transactionView.chooseDate(TransactionView::All); // the blocks of the test are of 2020
        QSignalSpy messages(&transactionView, &TransactionView::message);
        const auto resend = [&] {
            transactionView.focusTransaction(txid2);
            return QMetaObject::invokeMethod(&transactionView, "resendTx", Qt::DirectConnection);
        };
        const CAmount limit{wallet->m_default_max_tx_fee};
        for (const bool too_much : {true, false}) {
            wallet->m_default_max_tx_fee = too_much ? 1 : limit;
            QVERIFY(resend());
            QCOMPARE(known(), !too_much);
            QCOMPARE(messages.count(), 1);
        }
        // Nor is there one where it cannot be sent again any more, as when a block has it by then; here the wallet sends nothing at all.
        wallet->SetBroadcastTransactions(false);
        QVERIFY(!walletModel.wallet().transactionCanBeResent(txid2) && resend());
        QCOMPARE(messages.count(), 1);
        wallet->SetBroadcastTransactions(true);
        if (date.isValid()) QSettings().setValue("transactionDate", date); else QSettings().remove("transactionDate");
        QCOMPARE(messages.at(0).at(2).toUInt(), static_cast<unsigned int>(CClientUIInterface::MSG_WARNING));
    }

    // Three coins are selected: one the wallet does not know (the first in the order of the outpoints), one that is
    // spent and one that is not. Only the spent one is unselected.
    {
        COutPoint spent, unspent;
        {
            LOCK(wallet->cs_wallet);
            spent = wallet->mapWallet.at(txid1).tx->vin.at(0).prevout;
            unspent = COutPoint(test.m_coinbase_txns.back()->GetHash(), 0);
            QVERIFY(wallet->IsSpent(spent.hash, spent.n));
            QVERIFY(!wallet->IsSpent(unspent.hash, unspent.n));
        }
        const COutPoint unknown{uint256{}, 0};
        CCoinControl coins;
        CoinControlDialog coins_dialog(coins, &walletModel);
        for (const COutPoint& coin : {unknown, spent, unspent}) coins.Select(coin);
        // The dialog says that it unselected a coin, in a message box
        QString message;
        ConfirmMessage(&message, 5ms);
        CoinControlDialog::updateLabels(coins, &walletModel, &coins_dialog);
        QCOMPARE(message, QString("Some coins were unselected because they were spent."));
        const bool only_the_spent_one_unselected{coins.IsSelected(unknown) && !coins.IsSelected(spent) && coins.IsSelected(unspent)};
        QVERIFY(only_the_spent_one_unselected);

        // What is typed for all recipients can be more than fits, with the fee or alone. The preview still says that the coin is too little.
        coins.m_feerate = CFeeRate{MAX_MONEY};
        auto* insufficient = sendCoinsDialog.findChild<QLabel*>("labelCoinControlInsuffFunds");
        const QList<CAmount> amounts{CoinControlDialog::payAmounts};
        std::vector<bool> hidden;
        for (const int recipients : {1, 184, 185, 400}) {
            CoinControlDialog::payAmounts.clear();
            for (int n{0}; n < recipients; ++n) CoinControlDialog::payAmounts.append(MAX_MONEY);
            CoinControlDialog::updateLabels(coins, &walletModel, &sendCoinsDialog);
            hidden.push_back(insufficient->isHidden());
        }
        CoinControlDialog::payAmounts = amounts;
        QCOMPARE(hidden, std::vector<bool>(4, false));
    }

    // The question of a payment that spends a fully mixed coin says so. That of another payment does not.
    {
        const CAmount amount{CoinJoin::GetStandardDenominations().front()};
        const CScript script{GetScriptForDestination(PKHash(test.coinbaseKey.GetPubKey()))};
        COutPoint mixed{InsecureRand256(), 0}; // not the wallet's; then one round more with each transaction, as the wallet counts them
        {
            LOCK(wallet->cs_wallet);
            const CWalletTx& coinbase{wallet->mapWallet.at(wallet->mapWallet.at(txid1).tx->vin.at(0).prevout.hash)};
            const CWalletTx::Confirmation confirmed{coinbase.m_confirm};
            for (int round{0}; round <= CCoinJoinClientOptions::GetRounds() + CCoinJoinClientOptions::GetRandomRounds(); ++round) {
                CMutableTransaction mtx;
                mtx.vin.emplace_back(mixed);
                mtx.vout.emplace_back(amount, script);
                const CTransactionRef tx{MakeTransactionRef(mtx)};
                QVERIFY(wallet->AddToWallet(tx, confirmed));
                mixed = COutPoint{tx->GetHash(), 0};
            }
            QVERIFY(wallet->IsFullyMixed(mixed));
            for (const auto& [_, coins] : wallet->ListCoins()) {
                for (const COutput& coin : coins) {
                    if (coin.tx->GetHash() != mixed.hash) wallet->LockCoin(COutPoint{coin.tx->GetHash(), uint32_t(coin.i)});
                }
            }
        }
        const auto question = [&sendCoinsDialog] {
            SendCoinsEntry* entry = qobject_cast<SendCoinsEntry*>(sendCoinsDialog.findChild<QVBoxLayout*>("entries")->itemAt(0)->widget());
            entry->findChild<QValidatedLineEdit*>("payTo")->setText(QString::fromStdString(EncodeDestination(PKHash())));
            entry->findChild<BitcoinAmountField*>("payAmount")->setValue(5 * COIN);
            QString text;
            ConfirmSend(&text, /*cancel=*/true);
            const bool invoked = QMetaObject::invokeMethod(&sendCoinsDialog, "sendButtonClicked", Q_ARG(bool, false));
            assert(invoked);
            return text;
        };
        const QString notice{"This payment spends 1 coin(s) that this wallet counts as fully mixed."};
        const QString of_the_mixed_coin{question()};
        QVERIFY2(of_the_mixed_coin.contains(notice), qPrintable(of_the_mixed_coin));
        {
            LOCK(wallet->cs_wallet);
            wallet->UnlockAllCoins();
            wallet->LockCoin(mixed);
        }
        const QString of_other_coins{question()};
        QVERIFY2(of_other_coins.contains("Are you sure you want to send?") && !of_other_coins.contains("fully mixed"), qPrintable(of_other_coins));
        WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
    }

    // Check current balance on OverviewPage
    OverviewPage overviewPage;
    overviewPage.setClientModel(&clientModel);
    overviewPage.setWalletModel(&walletModel);
    QLabel* balanceLabel = overviewPage.findChild<QLabel*>("labelBalance");
    QString balanceText = balanceLabel->text().trimmed();
    int unit = walletModel.getOptionsModel()->getDisplayUnit();
    CAmount balance = walletModel.wallet().getBalance();
    QString balanceComparison = BitcoinUnits::floorHtmlWithPrivacy(unit, balance, BitcoinUnits::SeparatorStyle::ALWAYS, false);
    QCOMPARE(balanceText, balanceComparison);

    // Check Request Payment button
    ReceiveCoinsDialog receiveCoinsDialog;
    receiveCoinsDialog.setModel(&walletModel);
    RecentRequestsTableModel* requestTableModel = walletModel.getRecentRequestsTableModel();

    // Label input
    QLineEdit* labelInput = receiveCoinsDialog.findChild<QLineEdit*>("reqLabel");
    labelInput->setText("TEST_LABEL_1");

    // Amount input
    BitcoinAmountField* amountInput = receiveCoinsDialog.findChild<BitcoinAmountField*>("reqAmount");
    amountInput->setValue(1);

    // Message input
    QLineEdit* messageInput = receiveCoinsDialog.findChild<QLineEdit*>("reqMessage");
    messageInput->setText("TEST_MESSAGE_1");
    int initialRowCount = requestTableModel->rowCount({});
    QPushButton* requestPaymentButton = receiveCoinsDialog.findChild<QPushButton*>("receiveButton");
    requestPaymentButton->click();
    QString address;
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        if (widget->inherits("ReceiveRequestDialog")) {
            ReceiveRequestDialog* receiveRequestDialog = qobject_cast<ReceiveRequestDialog*>(widget);
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("payment_header")->text(), QString("Payment information"));
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("uri_tag")->text(), QString("URI:"));
            QString uri = receiveRequestDialog->QObject::findChild<QLabel*>("uri_content")->text();
            QCOMPARE(uri.count("defcon:"), 2);
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("address_tag")->text(), QString("Address:"));
            QVERIFY(address.isEmpty());
            address = receiveRequestDialog->QObject::findChild<QLabel*>("address_content")->text();
            QVERIFY(!address.isEmpty());

            QCOMPARE(uri.count("amount=0.00000001"), 2);
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("amount_tag")->text(), QString("Amount:"));
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("amount_content")->text(), QString::fromStdString("0.00000001 ") + BitcoinUnits::name(unit));

            QCOMPARE(uri.count("label=TEST_LABEL_1"), 2);
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("label_tag")->text(), QString("Label:"));
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("label_content")->text(), QString("TEST_LABEL_1"));

            QCOMPARE(uri.count("message=TEST_MESSAGE_1"), 2);
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("message_tag")->text(), QString("Message:"));
            QCOMPARE(receiveRequestDialog->QObject::findChild<QLabel*>("message_content")->text(), QString("TEST_MESSAGE_1"));
        }
    }

    // Clear button
    QPushButton* clearButton = receiveCoinsDialog.findChild<QPushButton*>("clearButton");
    clearButton->click();
    QCOMPARE(labelInput->text(), QString(""));
    QCOMPARE(amountInput->value(), CAmount(0));
    QCOMPARE(messageInput->text(), QString(""));

    // Check addition to history
    int currentRowCount = requestTableModel->rowCount({});
    QCOMPARE(currentRowCount, initialRowCount+1);

    // Check addition to wallet
    std::vector<std::string> requests = walletModel.wallet().getAddressReceiveRequests();
    QCOMPARE(requests.size(), size_t{1});
    RecentRequestEntry entry;
    CDataStream{MakeUCharSpan(requests[0]), SER_DISK, CLIENT_VERSION} >> entry;
    QCOMPARE(entry.nVersion, int{1});
    QCOMPARE(entry.id, int64_t{1});
    QVERIFY(entry.date.isValid());
    QCOMPARE(entry.recipient.address, address);
    QCOMPARE(entry.recipient.label, QString{"TEST_LABEL_1"});
    QCOMPARE(entry.recipient.amount, CAmount{1});
    QCOMPARE(entry.recipient.message, QString{"TEST_MESSAGE_1"});
    QCOMPARE(entry.recipient.sPaymentRequest, std::string{});
    QCOMPARE(entry.recipient.authenticatedMerchant, QString{});

    // Check Remove button
    QTableView* table = receiveCoinsDialog.findChild<QTableView*>("recentRequestsView");
    table->selectRow(currentRowCount-1);
    QPushButton* removeRequestButton = receiveCoinsDialog.findChild<QPushButton*>("removeRequestButton");
    removeRequestButton->click();
    QCOMPARE(requestTableModel->rowCount({}), currentRowCount-1);
    wallet_cleanup.reset();

    // Check removal from wallet
    QCOMPARE(walletModel.wallet().getAddressReceiveRequests().size(), size_t{0});
}

} // namespace

void WalletTests::walletTests()
{
#ifdef Q_OS_MAC
    if (QApplication::platformName() == "minimal") {
        // Disable for mac on "minimal" platform to avoid crashes inside the Qt
        // framework when it tries to look up unimplemented cocoa functions,
        // and fails to handle returned nulls
        // (https://bugreports.qt.io/browse/QTBUG-49686).
        QWARN("Skipping WalletTests on mac build with 'minimal' platform set due to Qt bugs. To run AppTests, invoke "
              "with 'QT_QPA_PLATFORM=cocoa test_dash-qt' on mac, or else use a linux or windows build.");
        return;
    }
#endif
    TestGUI(m_node);
}

void WalletTests::stakingCombinationLabels()
{
    TestChain100Setup test;
    auto wallet = std::make_shared<CWallet>(test.m_node.chain.get(), test.m_node.coinjoin_loader.get(), "combine-gui", CreateMockWalletDatabase());
    wallet->LoadWallet();
    auto iface = interfaces::MakeWallet(wallet);
    const CTxDestination dest = PKHash(test.coinbaseKey.GetPubKey());
    const CScript script = GetScriptForDestination(dest);
    for (const std::string label : {std::string{}, std::string{"combined"}}) {
        {
            LOCK(wallet->cs_wallet);
            wallet->SetAddressBook(dest, label, "receive");
        }
        for (int inputs : {1, 3}) {
            CMutableTransaction tx;
            for (int i = 0; i < inputs; ++i) tx.vin.emplace_back(COutPoint(uint256S("01"), i));
            tx.vout.emplace_back(0, CScript{});
            tx.vout.emplace_back(1500 * COIN, script);
            interfaces::WalletTx wtx{};
            wtx.tx = MakeTransactionRef(tx);
            wtx.is_coinstake = true;
            wtx.debit = 1000 * COIN;
            wtx.txout_is_mine = {ISMINE_NO, ISMINE_SPENDABLE};
            wtx.txout_address_is_mine = {ISMINE_NO, ISMINE_SPENDABLE};
            wtx.txout_address = {CNoDestination{}, dest};
            const auto records = TransactionRecord::decomposeTransaction(*iface, wtx);
            QCOMPARE(records.size(), 1);
            QCOMPARE(records[0].type, TransactionRecord::Staked);
            QCOMPARE(records[0].stakeInputs, inputs);
            QCOMPARE(records[0].stakeOutputs, 1);
            QCOMPARE(records[0].label, QString::fromStdString(label));
            QCOMPARE(records[0].credit, 500 * COIN);
        }
    }
}

// A transaction of the wallet to itself that makes coins of a CoinJoin amount, a small or a larger one, is listed as such. Of
// the larger amounts, only the coins that can be mixed count.
void WalletTests::coinJoinAmountsInTheList()
{
    TestChain100Setup test;
    auto wallet = std::make_shared<CWallet>(test.m_node.chain.get(), test.m_node.coinjoin_loader.get(), "coinjoin-gui", CreateMockWalletDatabase());
    wallet->LoadWallet();
    auto iface = interfaces::MakeWallet(wallet);
    const CTxDestination p2pkh{PKHash(test.coinbaseKey.GetPubKey())};
    const CTxDestination p2sh{ScriptHash(GetScriptForDestination(p2pkh))};
    const CTxDestination other{PKHash(uint160(std::vector<unsigned char>(20, 1)))};
    // The outputs are the given ones and, after them, 3 DFCN at another address of the wallet
    const auto type_with = [&](const std::vector<CAmount>& amounts, const CTxDestination& dest, isminetype mine) {
        CMutableTransaction tx;
        tx.vin.emplace_back(COutPoint(uint256S("01"), 0));
        interfaces::WalletTx wtx{};
        for (const CAmount amount : amounts) {
            tx.vout.emplace_back(amount, GetScriptForDestination(dest));
            wtx.txout_address.push_back(dest);
            wtx.txout_is_mine.push_back(mine);
        }
        tx.vout.emplace_back(3 * COIN, GetScriptForDestination(other));
        wtx.txout_address.push_back(other);
        wtx.txout_is_mine.push_back(ISMINE_SPENDABLE);
        wtx.txout_address_is_mine = wtx.txout_is_mine;
        wtx.tx = MakeTransactionRef(tx);
        wtx.credit = CTransaction(tx).GetValueOut();
        wtx.debit = wtx.credit + 1000;
        wtx.txin_is_mine = {ISMINE_SPENDABLE};
        const auto records{TransactionRecord::decomposeTransaction(*iface, wtx)};
        return records.size() == 1 ? int(records[0].type) : -1;
    };
    const std::vector<CAmount> small{100001, 1000010, 10000100, 100001000, 1000010000};
    const std::vector<CAmount> larger{10000100000, 100001000000, 1000010000000};
    for (const CAmount amount : small) {
        QCOMPARE(type_with({amount, amount}, p2pkh, ISMINE_SPENDABLE), int(TransactionRecord::CoinJoinCreateDenominations));
        QCOMPARE(type_with({amount}, p2sh, ISMINE_SPENDABLE), int(TransactionRecord::CoinJoinCreateDenominations));
    }
    for (const CAmount amount : larger) {
        QCOMPARE(type_with({amount, amount}, p2pkh, ISMINE_SPENDABLE), int(TransactionRecord::CoinJoinCreateDenominations));
        // One coin of the amount is enough, also when it is the change of another payment or the result of combining coins
        QCOMPARE(type_with({amount}, p2pkh, ISMINE_SPENDABLE), int(TransactionRecord::CoinJoinCreateDenominations));
        // Coins that cannot be mixed: at a script address, or at an address that the wallet only watches
        QCOMPARE(type_with({amount}, p2sh, ISMINE_SPENDABLE), int(TransactionRecord::SendToSelf));
        QCOMPARE(type_with({amount}, p2pkh, ISMINE_WATCH_ONLY), int(TransactionRecord::SendToSelf));
    }
    QCOMPARE(type_with({100 * COIN}, p2pkh, ISMINE_SPENDABLE), int(TransactionRecord::SendToSelf));
    // A wallet without private keys mixes nothing, though a descriptor one takes such an output for one that it can spend
    wallet->SetWalletFlag(WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    for (const CAmount amount : larger) QCOMPARE(type_with({amount}, p2pkh, ISMINE_SPENDABLE), int(TransactionRecord::SendToSelf));
}

void WalletTests::stakingTransactionDetails()
{
    TestChain100Setup test;
    CKey other;
    other.MakeNewKey(true);
    const CScript first_script = GetScriptForRawPubKey(test.coinbaseKey.GetPubKey());
    const CScript other_script = GetScriptForDestination(PKHash(other.GetPubKey()));
    std::vector<CTxOut> previous{{10000 * COIN, first_script}, {20000 * COIN, other_script}, {30000 * COIN, other_script}};
    CMutableTransaction tx;
    for (int i = 0; i < 3; ++i) tx.vin.emplace_back(COutPoint(uint256S("1234"), i));
    tx.vout.emplace_back(0, CScript{});
    tx.vout.emplace_back(60500 * COIN, first_script);
    interfaces::WalletTx wtx{};
    wtx.tx = MakeTransactionRef(tx);
    wtx.is_coinstake = true;
    wtx.txin_is_mine = {ISMINE_SPENDABLE, ISMINE_SPENDABLE, ISMINE_SPENDABLE};
    wtx.txout_is_mine = {ISMINE_NO, ISMINE_SPENDABLE};
    interfaces::WalletTxStatus status{};
    status.is_in_main_chain = true;
    status.depth_in_main_chain = 30;
    const QStringList labels{"Main stake", "<b>untrusted label</b>", "Savings"};
    const QStringList outputs{"", "Main stake"};
    const int unit = BitcoinUnits::DASH;
    const QString html = TransactionDesc::FormatStakeDetails(wtx, status, previous, labels, outputs, unit);
    QVERIFY(html.contains("3 existing outputs were used and combined into 1 new output, reducing the UTXO count by 2."));
    QCOMPARE(html.count("Additional combined input"), 2);
    QVERIFY(html.contains("Winning stake input"));
    QVERIFY(html.contains("Inputs from 2 addresses"));
    QVERIFY(html.contains("&lt;b&gt;untrusted label&lt;/b&gt;"));
    QVERIFY(!html.contains("<b>untrusted label</b>"));
    QVERIFY(html.contains(BitcoinUnits::formatHtmlWithUnit(unit, 500 * COIN)));
    QVERIFY(html.contains(BitcoinUnits::formatHtmlWithUnit(unit, 60000 * COIN)));
    QVERIFY(html.contains(BitcoinUnits::formatHtmlWithUnit(unit, 60500 * COIN)));
    QVERIFY(html.contains("No separate consolidation fee"));
    QVERIFY(!html.contains("not currently confirmed"));
    QTextEdit preview;
    preview.setReadOnly(true);
    preview.setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    preview.setHtml(html);
    preview.resize(860, 620);
    preview.show();
    QApplication::processEvents();
    const QString screenshot = qEnvironmentVariable("STAKE_DETAILS_SCREENSHOT");
    if (!screenshot.isEmpty()) {
        QVERIFY(preview.grab().save(screenshot));
        preview.verticalScrollBar()->setValue(preview.verticalScrollBar()->maximum());
        QApplication::processEvents();
        QVERIFY(preview.grab().save(screenshot + ".outputs.png"));
        QFile document(screenshot + ".html");
        QVERIFY(document.open(QIODevice::WriteOnly));
        document.write(html.toUtf8());
    }

    previous[1].SetNull();
    const QString missing = TransactionDesc::FormatStakeDetails(wtx, status, previous, labels, outputs, unit);
    QVERIFY(missing.contains("Unknown: some previous outputs"));
    QVERIFY(missing.contains("Cannot be calculated"));
    QVERIFY(!missing.contains("No separate consolidation fee"));
    status.is_in_main_chain = false;
    status.depth_in_main_chain = -1;
    QVERIFY(TransactionDesc::FormatStakeDetails(wtx, status, previous, labels, outputs, unit).contains("not currently confirmed"));

    // Combining and splitting can coexist: never describe an increase as a
    // negative reduction or claim that this is the wallet's total count.
    tx.vin.resize(2);
    tx.vout.emplace_back(10000 * COIN, first_script);
    tx.vout.emplace_back(10000 * COIN, first_script);
    wtx.tx = MakeTransactionRef(tx);
    QVERIFY(TransactionDesc::FormatStakeDetails(wtx, status, previous, labels, outputs, unit).contains("increasing the UTXO count by 1"));
}

void WalletTests::psbtFeeRow()
{
    // The PSBT preview looks at whether the fee is known, not at whether it is
    // zero: a known fee of nothing is shown as such, with the total; a fee that
    // cannot be known (an input without its previous output) is said to be so.
    TestChain100Setup test;
    struct RestoreContext {
        interfaces::Node& node;
        NodeContext* previous;
        ~RestoreContext() { node.setContext(previous); }
    } restore{m_node, m_node.context()};
    m_node.setContext(&test.m_node);
    OptionsModel options;
    ClientModel client(m_node, &options);
    const CScript script = GetScriptForDestination(PKHash(test.coinbaseKey.GetPubKey()));
    CMutableTransaction previous;
    previous.vin.emplace_back(COutPoint(uint256S("01"), 0));
    previous.vout.emplace_back(25 * COIN, script);
    const CTransactionRef funding = MakeTransactionRef(previous);
    CMutableTransaction spend;
    spend.vin.emplace_back(COutPoint(funding->GetHash(), 0));
    spend.vout.emplace_back(25 * COIN, script);
    const auto preview = [&](const PartiallySignedTransaction& psbt) {
        PSBTOperationsDialog dialog(nullptr, nullptr, &client);
        dialog.openWithPSBT(psbt);
        auto* text = dialog.findChild<QTextEdit*>("transactionDescription");
        return text ? text->toPlainText() : QString("(no description)");
    };
    PartiallySignedTransaction known(spend);
    known.inputs[0].non_witness_utxo = funding;
    // The total is in the display unit, with its digit groups in a unit that
    // has them (25,000 mDFCN); the thin and non-breaking spaces the formatters
    // use are compared as plain ones on both sides.
    const auto plain = [](QString text) { return text.replace(QChar(0x2009), ' ').replace(QChar(0x00a0), ' '); };
    struct RestoreUnit {
        OptionsModel& options;
        const int unit;
        ~RestoreUnit() { options.setDisplayUnit(unit); }
    } restore_unit{options, options.getDisplayUnit()};
    for (const int unit : {int{BitcoinUnits::DASH}, int{BitcoinUnits::mDASH}}) {
        options.setDisplayUnit(unit);
        const QString zero = preview(known);
        QVERIFY2(zero.contains("Pays transaction fee: " + BitcoinUnits::formatWithUnit(BitcoinUnits::DASH, 0)), qPrintable(zero));
        QVERIFY2(plain(zero).contains("Total Amount: " + plain(BitcoinUnits::formatWithUnit(unit, 25 * COIN))), qPrintable(zero));
        QVERIFY2(!zero.contains("Unable to calculate"), qPrintable(zero));
    }
    const QString unknown = preview(PartiallySignedTransaction(spend));
    QVERIFY2(unknown.contains("Unable to calculate transaction fee or total transaction amount."), qPrintable(unknown));
    QVERIFY2(!unknown.contains("Pays transaction fee"), qPrintable(unknown));
}

void WalletTests::transactionSortKeys()
{
    // The views' proxy models sort the transactions by Qt::EditRole. Reading that role, or looking up an index, does
    // not change a key, whatever has happened to the transaction since: a key that changes while a sort runs makes
    // std::stable_sort write out of bounds. A row has its key by the time it is inserted.
    TestChain100Setup test;
    struct RestoreContext {
        interfaces::Node& node;
        NodeContext* previous;
        ~RestoreContext() { node.setContext(previous); }
    } restore{m_node, m_node.context()};
    m_node.setContext(&test.m_node);
    auto wallet = std::make_shared<CWallet>(test.m_node.chain.get(), test.m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    AddWallet(wallet);
    auto wallet_cleanup = interfaces::MakeHandler([&wallet] { RemoveWallet(wallet, std::nullopt); });
    wallet->LoadWallet();
    const CBlockIndex* tip{WITH_LOCK(cs_main, return test.m_node.chainman->ActiveChain().Tip())};
    {
        auto spk_man = wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(wallet->cs_wallet, spk_man->cs_KeyStore);
        spk_man->AddKeyPubKey(test.coinbaseKey, test.coinbaseKey.GetPubKey());
        wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    const auto receive = [&](int n) {
        CMutableTransaction tx;
        tx.vin.emplace_back(COutPoint(uint256S("01"), n));
        tx.vout.emplace_back(COIN, GetScriptForDestination(PKHash(test.coinbaseKey.GetPubKey())));
        return MakeTransactionRef(tx);
    };
    const CTransactionRef first{receive(0)};
    QVERIFY(wallet->AddToWallet(first, CWalletTx::Confirmation{}));

    OptionsModel options;
    ClientModel client(m_node, &options);
    WalletModel wallet_model(interfaces::MakeWallet(wallet), client);
    TransactionTableModel* model{wallet_model.getTransactionTableModel()};
    QCOMPARE(model->rowCount({}), 1);
    const auto key = [&](int row) { return model->data(model->index(row, TransactionTableModel::Status, {}), Qt::EditRole).toString(); };
    const QString unconfirmed{key(0)};
    QVERIFY(!unconfirmed.isEmpty());

    // The transaction is mined
    QVERIFY(wallet->AddToWallet(first, CWalletTx::Confirmation(CWalletTx::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 1)));
    model->updateTransaction(QString::fromStdString(first->GetHash().ToString()), CT_UPDATED, true);
    const bool key_kept_for_sorting{key(0) == unconfirmed && key(0) == unconfirmed};
    QVERIFY(key_kept_for_sorting);
    // Shown, it gets its new key
    model->data(model->index(0, TransactionTableModel::Status, {}), TransactionTableModel::StatusRole);
    QVERIFY(!key(0).isEmpty() && key(0) != unconfirmed);

    // Another one arrives
    const CTransactionRef second{receive(1)};
    QVERIFY(wallet->AddToWallet(second, CWalletTx::Confirmation{}));
    bool key_at_insertion{false};
    QObject::connect(model, &QAbstractItemModel::rowsInserted, model, [&](const QModelIndex&, int row, int) { key_at_insertion = !key(row).isEmpty(); });
    model->updateTransaction(QString::fromStdString(second->GetHash().ToString()), CT_NEW, true);
    QCOMPARE(model->rowCount({}), 2);
    QVERIFY(key_at_insertion);
}

// A payment of 50 takes the one coin of 100.001 that is enough, though it is fully mixed, and not the larger ordinary one. The question
// offers the other one, and asks again.
void WalletTests::paymentFromOtherCoins()
{
#ifdef Q_OS_MAC
    if (QApplication::platformName() == "minimal") QSKIP("As in walletTests()");
#endif
    const ClassicTheme classic;
    TestChain100Setup test;
    struct RestoreContext {
        interfaces::Node& node;
        NodeContext* previous;
        ~RestoreContext() { node.setContext(previous); }
    } restore{m_node, m_node.context()};
    m_node.setContext(&test.m_node);
    const auto wallet = std::make_shared<CWallet>(test.m_node.chain.get(), test.m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    AddWallet(wallet);
    const auto wallet_cleanup = interfaces::MakeHandler([&wallet] { RemoveWallet(wallet, std::nullopt); });
    wallet->LoadWallet();
    wallet->GetOrCreateLegacyScriptPubKeyMan();
    const CBlockIndex* const tip{WITH_LOCK(::cs_main, return test.m_node.chainman->ActiveChain().Tip())};
    const CBlockIndex* const block{tip->GetAncestor(tip->nHeight - 10)};
    WITH_LOCK(wallet->cs_wallet, wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash()));
    auto& coinjoin = m_node.coinJoinOptions();
    const auto coinjoin_cleanup = interfaces::MakeHandler([&coinjoin, enabled = coinjoin.isEnabled()] { coinjoin.setEnabled(enabled); });
    coinjoin.setEnabled(true);
    OptionsModel options;
    ClientModel client(m_node, &options);
    WalletModel model(interfaces::MakeWallet(wallet), client);

    const auto new_script = [&model] {
        CTxDestination address;
        const bool made{model.wallet().getNewDestination("", address)};
        assert(made);
        return GetScriptForDestination(address);
    };
    const auto add = [&](CMutableTransaction& mtx, const CScript& own) {
        const CTransactionRef tx{MakeTransactionRef(mtx)};
        const bool added{wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)) != nullptr};
        assert(added);
        return COutPoint(tx->GetHash(), tx->vout.at(0).scriptPubKey == own ? 0 : 1);
    };
    // One round more with each transaction, the own coin beside another's, as the wallet counts the rounds of a coin of this amount
    const CAmount amount{100 * COIN + 100000};
    COutPoint mixed;
    for (int round{-1}; round < 0 || (round < 20 && !model.isFullyMixed(mixed)); ++round) {
        const CScript own{new_script()};
        CMutableTransaction mtx;
        mtx.vin.emplace_back(COutPoint{InsecureRand256(), 0});
        mtx.vout.emplace_back(amount, own);
        if (round >= 0) {
            const std::vector<unsigned char> signature(71, uint8_t{SIGHASH_ALL | SIGHASH_ANYONECANPAY}), key(33, uint8_t{2});
            mtx.vin.emplace_back(mixed, CScript() << signature << key);
            mtx.vout.emplace_back(amount, GetScriptForDestination(PKHash(uint160(g_insecure_rand_ctx.randbytes(20)))));
            std::sort(mtx.vin.begin(), mtx.vin.end(), CompareInputBIP69());
            std::sort(mtx.vout.begin(), mtx.vout.end(), CompareOutputBIP69());
        }
        mixed = add(mtx, own);
    }
    QVERIFY(model.isFullyMixed(mixed));
    CMutableTransaction plain;
    const CScript own{new_script()};
    plain.vin.emplace_back(COutPoint{InsecureRand256(), 0});
    plain.vout.emplace_back(300 * COIN, own);
    const COutPoint ordinary{add(plain, own)};

    SendCoinsDialog page;
    page.setModel(&model);
    uint256 sent;
    QObject::connect(&page, &SendCoinsDialog::coinsSent, [&sent](const uint256& txid) { sent = txid; });
    // The questions before a payment of 50, each with the names of its buttons, when they are answered with the buttons of these names
    const auto ask = [&](const QStringList& answers) {
        auto* const entry = qobject_cast<SendCoinsEntry*>(page.findChild<QVBoxLayout*>("entries")->itemAt(0)->widget());
        entry->findChild<QValidatedLineEdit*>("payTo")->setText(QString::fromStdString(EncodeDestination(PKHash())));
        entry->findChild<BitcoinAmountField*>("payAmount")->setValue(50 * COIN);
        sent.SetNull();
        QStringList questions;
        const std::function<void(int)> answer = [&](int i) {
            QTimer::singleShot(0, &page, [&, i] {
                for (QWidget* widget : QApplication::topLevelWidgets()) {
                    auto* const dialog = qobject_cast<SendConfirmationDialog*>(widget);
                    if (dialog == nullptr || !dialog->isVisible()) continue;
                    QString question{dialog->text()};
                    QAbstractButton* chosen{dialog->button(QMessageBox::Cancel)};
                    for (QAbstractButton* button : dialog->buttons()) {
                        question += " [" + button->text() + "]";
                        if (button->text().startsWith(answers.at(i))) chosen = button;
                    }
                    questions << question;
                    if (i + 1 < answers.size()) answer(i + 1);
                    chosen->setEnabled(true);
                    chosen->click();
                    return;
                }
            });
        };
        answer(0);
        page.sendButtonClicked(false);
        QApplication::processEvents(); // an answer without a question finds nothing
        return questions;
    };
    const QString notice{"This payment spends 1 coin(s) that this wallet counts as fully mixed."}, offer{"[Use other coins]"};

    // Without others, and when the user picked the coin, it only says so
    WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(ordinary));
    QStringList questions{ask({"Cancel"})};
    QCOMPARE(questions.size(), 1);
    QVERIFY2(questions.at(0).contains(notice) && !questions.at(0).contains(offer), qPrintable(questions.at(0)));
    WITH_LOCK(wallet->cs_wallet, wallet->UnlockCoin(ordinary));
    page.m_coin_control->Select(mixed);
    questions = ask({"Cancel"});
    QCOMPARE(questions.size(), 1);
    QVERIFY2(questions.at(0).contains(notice) && !questions.at(0).contains(offer), qPrintable(questions.at(0)));
    page.m_coin_control->UnSelectAll();

    // The other coin pays when the user chooses it, and only after the second question. The next payment starts with all coins again.
    for (const QString last : {"Cancel", "Send"}) {
        questions = ask({"Use other coins", last});
        QCOMPARE(questions.size(), 2);
        QVERIFY2(questions.at(0).contains(notice) && questions.at(0).contains("any available funds") && questions.at(0).contains(offer), qPrintable(questions.at(0)));
        QVERIFY2(questions.at(1).contains("coins that are not mixed") && !questions.at(1).contains("fully mixed") && !questions.at(1).contains(offer), qPrintable(questions.at(1)));
        QCOMPARE(sent.IsNull(), last == "Cancel");
    }
    {
        LOCK(wallet->cs_wallet);
        const CTransactionRef payment{wallet->mapWallet.at(sent).tx};
        QCOMPARE(payment->vin.size(), size_t{1});
        QVERIFY(payment->vin.at(0).prevout == ordinary);
        wallet->UnlockAllCoins();
        for (uint32_t i{0}; i < payment->vout.size(); ++i) wallet->LockCoin(COutPoint{sent, i}); // its change
    }

    // As before when it is just sent
    questions = ask({"Send"});
    QCOMPARE(questions.size(), 1);
    QVERIFY(!sent.IsNull());
    LOCK(wallet->cs_wallet);
    QVERIFY(wallet->mapWallet.at(sent).tx->vin.at(0).prevout == mixed);
}

// Mixed coins of 100.001 cannot pay 50 without change: 50.001 would go to the fee. The CoinJoin page asks then whether to pay
// with change, from the fewest of them.
void WalletTests::mixedPaymentWithChange()
{
#ifdef Q_OS_MAC
    if (QApplication::platformName() == "minimal") QSKIP("As in walletTests()");
#endif
    const ClassicTheme classic;
    TestChain100Setup test;
    struct RestoreContext {
        interfaces::Node& node;
        NodeContext* previous;
        ~RestoreContext() { node.setContext(previous); }
    } restore{m_node, m_node.context()};
    m_node.setContext(&test.m_node);
    const auto wallet = std::make_shared<CWallet>(test.m_node.chain.get(), test.m_node.coinjoin_loader.get(), "", CreateMockWalletDatabase());
    AddWallet(wallet);
    const auto wallet_cleanup = interfaces::MakeHandler([&wallet] { RemoveWallet(wallet, std::nullopt); });
    wallet->LoadWallet();
    wallet->GetOrCreateLegacyScriptPubKeyMan();
    const CBlockIndex* const tip{WITH_LOCK(::cs_main, return test.m_node.chainman->ActiveChain().Tip())};
    const CBlockIndex* const block{tip->GetAncestor(tip->nHeight - 10)};
    WITH_LOCK(wallet->cs_wallet, wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash()));
    auto& coinjoin = m_node.coinJoinOptions();
    const auto coinjoin_cleanup = interfaces::MakeHandler([&coinjoin, enabled = coinjoin.isEnabled()] { coinjoin.setEnabled(enabled); });
    coinjoin.setEnabled(true);
    OptionsModel options;
    ClientModel client(m_node, &options);
    WalletModel model(interfaces::MakeWallet(wallet), client);

    const CAmount amount{100 * COIN + 100000};
    QVERIFY(coinjoin.isKnownDenomination(amount) && !coinjoin.isDenominated(amount)); // one of the three large amounts
    const auto new_address = [&model] {
        CTxDestination address;
        const bool made{model.wallet().getNewDestination("", address)};
        assert(made);
        return address;
    };
    // A coin of that amount, then one round more with each transaction, as the wallet counts the rounds of such a coin: its own one
    // beside another's
    const auto add_coin = [&](bool mixed, CAmount value, const CTxDestination* at = nullptr) { // `at`: the address of the last round, the tenth
        COutPoint coin;
        for (int round{-1}; round < 0 || (mixed && (at ? round <= 10 : round < 20 && !model.isFullyMixed(coin))); ++round) {
            const CScript own{GetScriptForDestination(at && round == 10 ? *at : new_address())};
            CMutableTransaction mtx;
            mtx.vin.emplace_back(COutPoint{InsecureRand256(), 0});
            mtx.vout.emplace_back(value, own);
            if (round >= 0) {
                const std::vector<unsigned char> signature(71, uint8_t{SIGHASH_ALL | SIGHASH_ANYONECANPAY}), key(33, uint8_t{2});
                mtx.vin.emplace_back(coin, CScript() << signature << key);
                mtx.vout.emplace_back(value, GetScriptForDestination(PKHash(uint160(g_insecure_rand_ctx.randbytes(20)))));
                std::sort(mtx.vin.begin(), mtx.vin.end(), CompareInputBIP69());
                std::sort(mtx.vout.begin(), mtx.vout.end(), CompareOutputBIP69());
            }
            const CTransactionRef tx{MakeTransactionRef(mtx)};
            const bool added{wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)) != nullptr};
            assert(added);
            coin = COutPoint(tx->GetHash(), tx->vout.at(0).scriptPubKey == own ? 0 : 1);
        }
        return coin;
    };
    // Not mixed, and the smallest that would do for a payment of 5
    const COutPoint unmixed{add_coin(/*mixed=*/false, 10 * COIN + 10000)};
    QVERIFY(!model.isFullyMixed(unmixed));
    std::vector<COutPoint> mixed;
    for (int i{0}; i < 5; ++i) {
        mixed.push_back(add_coin(/*mixed=*/true, amount));
        QVERIFY(model.isFullyMixed(mixed.back()));
    }

    SendCoinsDialog page(/*fCoinJoin=*/true);
    page.setModel(&model);
    QStringList messages;
    uint256 sent;
    const auto message = [&messages](const QString&, const QString& text, unsigned int) { messages << text; };
    QObject::connect(&page, &SendCoinsDialog::message, message);
    QObject::connect(&model, &WalletModel::message, message);
    QObject::connect(&page, &SendCoinsDialog::coinsSent, [&sent](const uint256& txid) { sent = txid; });
    // The page's question before it pays that much, empty if it does not ask, and then the answer to it
    const auto ask = [&](CAmount payment, bool yes, bool subtract_fee = false) {
        auto* const entry = qobject_cast<SendCoinsEntry*>(page.findChild<QVBoxLayout*>("entries")->itemAt(0)->widget());
        entry->findChild<QValidatedLineEdit*>("payTo")->setText(QString::fromStdString(EncodeDestination(PKHash())));
        entry->findChild<BitcoinAmountField*>("payAmount")->setValue(payment);
        entry->findChild<QCheckBox*>("checkboxSubtractFeeFromAmount")->setChecked(subtract_fee);
        messages.clear();
        sent.SetNull();
        QString question;
        ConfirmSend(&question, /*cancel=*/!yes);
        page.sendButtonClicked(false);
        QApplication::processEvents(); // without a question the answer is still to come, and finds nothing
        return question;
    };
    const auto shown = [&options](CAmount value) { return BitcoinUnits::formatWithUnit(options.getDisplayUnit(), value); };
    const QString no_change_note{"no change output being allowed"};

    // Before a payment is sent: shortly after an amount was typed, a line under it says what the coins can pay instead, and such an amount is typed by
    // its link. There is no line where they can pay it, for more than one recipient or for picked coins, and a hidden page waits with it.
    {
        page.setClientModel(&client);
        auto* const entry = qobject_cast<SendCoinsEntry*>(page.findChild<QVBoxLayout*>("entries")->itemAt(0)->widget());
        auto* const field = entry->findChild<BitcoinAmountField*>("payAmount");
        auto* const hint = entry->findChild<QLabel*>("amountHint");
        QVERIFY(hint && hint->isHidden());
        const auto link = [&options](CAmount value) { return QString("href=\"%1\">%2</a></span>").arg(value).arg(BitcoinUnits::formatWithUnit(options.getDisplayUnit(), value)); };
        const auto says = [&](std::vector<CAmount> amounts) {
            if (hint->isHidden()) return amounts.empty();
            for (const CAmount value : amounts) if (!hint->text().contains(link(value))) return false;
            return !amounts.empty() && hint->text().count("href") == int(amounts.size());
        };
        // still in its place, but with nothing in it
        const auto blank = [&] { return !hint->isHidden() && !hint->text().contains("href") && !hint->text().contains("mixed coins"); };
        entry->findChild<QCheckBox*>("checkboxSubtractFeeFromAmount")->setChecked(false); // whatever the settings say
        field->setValue(150 * COIN);
        QTest::qWait(800);
        QVERIFY(says({}));
        page.show();
        QTRY_VERIFY2(says({100 * COIN, 200 * COIN}), qPrintable(hint->text()));
        QVERIFY2(hint->text().contains(link(100 * COIN) + " or <span "), qPrintable(hint->text()));

        // A change takes it away at once, also if the label gets another style meanwhile, and it comes again only a while after the last one.
        field->setValue(151 * COIN);
        QVERIFY(blank());
        QEvent style_change(QEvent::StyleChange);
        QApplication::sendEvent(hint, &style_change);
        QVERIFY(blank());
        QElapsedTimer since;
        since.start();
        QTRY_VERIFY(says({100 * COIN, 200 * COIN}));
        QVERIFY(since.elapsed() >= 300);

        // So it does with every other change of the payment: of its address, of the unit, and of the fee, the user's as well as the recommended one.
        const auto changed = [&](const std::function<void()>& change, std::vector<CAmount> amounts) {
            change();
            const bool gone{blank()};
            return gone && QTest::qWaitFor([&] { return says(amounts); }, 10000);
        };
        const std::vector<CAmount> usual{100 * COIN, 200 * COIN}, dear{COIN * 9999 / 100, COIN * 19999 / 100};
        QVERIFY(changed([&] { entry->findChild<QValidatedLineEdit*>("payTo")->setText(QString::fromStdString(EncodeDestination(PKHash()))); }, usual));
        const int unit{options.getDisplayUnit()};
        QVERIFY(changed([&] { options.setDisplayUnit(int{BitcoinUnits::mDASH}); }, usual));
        QVERIFY(changed([&] { options.setDisplayUnit(unit); }, usual));
        auto* const custom_fee = page.findChild<BitcoinAmountField*>("customFee");
        const CAmount fee_before{custom_fee->value()};
        QVERIFY(changed([&] { page.findChild<QAbstractButton*>("radioCustomFee")->click(); }, usual));
        QVERIFY(changed([&] { custom_fee->setValue(COIN / 100); }, dear));
        QVERIFY(changed([&] { page.findChild<QAbstractButton*>("radioSmartFee")->click(); }, usual));
        QVERIFY(changed([&] { custom_fee->setValue(fee_before); }, usual));
        const auto recommend = [&](CAmount rate) { // as with the next block
            wallet->m_fallback_fee = CFeeRate(rate);
            page.updateSmartFeeLabel();
        };
        QVERIFY(changed([&] { recommend(COIN / 100); }, dear));
        QVERIFY(changed([&] { recommend(0); }, {})); // no estimate, and no payment without one
        recommend(DEFAULT_FALLBACK_FEE);
        QTRY_VERIFY(says(usual));

        // The page does not wait for a wallet that is busy: what is not known is not said, neither after a change of the payment nor where only the
        // coins have changed, without a word.
        for (const bool typed : {true, false}) {
            for (size_t i{1}; !typed && i < mixed.size(); ++i) WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(mixed.at(i)));
            std::promise<void> held, done;
            std::thread busy([&] {
                LOCK(wallet->cs_wallet);
                held.set_value();
                done.get_future().wait();
            });
            held.get_future().wait();
            if (typed) field->setValue(152 * COIN);
            bool nothing_said{QTest::qWaitFor(blank, 10000)};
            QTest::qWait(1000);
            nothing_said = nothing_said && blank();
            done.set_value();
            busy.join();
            QVERIFY(nothing_said);
            QTRY_VERIFY(says(typed ? usual : std::vector<CAmount>{100 * COIN}));
        }

        // What the coins can pay also changes without a word to the page: when they are locked or free again, and when CoinJoin is turned off.
        WITH_LOCK(wallet->cs_wallet, wallet->UnlockAllCoins());
        QTRY_VERIFY(says({100 * COIN, 200 * COIN}));
        coinjoin.setEnabled(false);
        QTRY_VERIFY(says({}));
        coinjoin.setEnabled(true);
        QTRY_VERIFY(says({100 * COIN, 200 * COIN}));
        // Another mixed balance takes it away at once.
        interfaces::WalletBalances balances{model.wallet().getBalances()};
        Q_EMIT model.balanceChanged(balances);
        QVERIFY(says({100 * COIN, 200 * COIN}));
        balances.dfcn_scale_anonymized_balance -= amount;
        Q_EMIT model.balanceChanged(balances);
        QVERIFY(blank());
        Q_EMIT model.balanceChanged(model.wallet().getBalances());
        QTRY_VERIFY(says({100 * COIN, 200 * COIN}));

        SendCoinsEntry* const second = page.addEntry();
        QTRY_VERIFY(says({}));
        page.removeEntry(second);
        QTRY_VERIFY(says({100 * COIN, 200 * COIN}));
        page.m_coin_control->Select(mixed.at(0));
        page.coinControlUpdateLabels();
        QTRY_VERIFY(says({}));
        page.m_coin_control->UnSelectAll();
        page.coinControlUpdateLabels();
        QTRY_VERIFY(says({100 * COIN, 200 * COIN}));

        // The mouse and the keyboard reach the links: Tab comes from the field to the line.
        for (int y{2}; y < hint->height() && field->value() == 152 * COIN; y += 4) {
            for (int x{2}; x < hint->width() && field->value() == 152 * COIN; x += 8) QTest::mouseClick(hint, Qt::LeftButton, Qt::NoModifier, {x, y});
        }
        QCOMPARE(field->value(), 100 * COIN);
        QTRY_VERIFY(says({}));
        field->setValue(150 * COIN);
        QTRY_VERIFY(says(usual));
        QWidget* next{field->nextInFocusChain()};
        while (field->isAncestorOf(next) || !next->isVisibleTo(entry) || !(next->focusPolicy() & Qt::TabFocus)) next = next->nextInFocusChain();
        QCOMPARE(next, static_cast<QWidget*>(hint));
        QTest::keyClick(hint, Qt::Key_Tab);
        QTest::keyClick(hint, Qt::Key_Return);
        QCOMPARE(field->value(), 100 * COIN);
        QTRY_VERIFY(says({}));
        field->setValue(150 * COIN);
        QTRY_VERIFY(says({100 * COIN, 200 * COIN}));
        Q_EMIT hint->linkActivated(QString::number(200 * COIN));
        QCOMPARE(field->value(), 200 * COIN);
        QTRY_VERIFY(says({}));

        // An amount is offered as it can be paid with the fee box as it is. The box that "Use available balance" checked for the rest beside another recipient goes off when that one is
        // removed: it is not all of the money any more. So the amount that is offered then can be paid with the fee added to it, here a high one.
        page.findChild<QAbstractButton*>("radioCustomFee")->click();
        custom_fee->setValue(COIN / 100);
        field->setValue(50 * COIN);
        SendCoinsEntry* const rest = page.addEntry();
        auto* const rest_field = rest->findChild<BitcoinAmountField*>("payAmount");
        auto* const rest_hint = rest->findChild<QLabel*>("amountHint");
        auto* const rest_box = rest->findChild<QCheckBox*>("checkboxSubtractFeeFromAmount");
        rest->findChild<QPushButton*>("useAvailableBalanceButton")->click();
        QVERIFY(rest_field->value() == 5 * amount - 50 * COIN && rest_box->isChecked());
        page.removeEntry(entry);
        QTRY_VERIFY(rest_hint->text().contains("href"));
        QVERIFY(rest_field->value() == 5 * amount - 50 * COIN && !rest_box->isChecked());
        const auto take_first_offer = [&] {
            const QString offered{rest_hint->text().section("href=", 1, 1).section('"', 1, 1)};
            Q_EMIT rest_hint->linkActivated(offered);
            return !offered.isEmpty() && rest_field->value() == offered.toLongLong();
        };
        QVERIFY(take_first_offer());
        QVERIFY(!rest_box->isChecked());
        QTRY_VERIFY2(rest_hint->isHidden(), qPrintable(rest_hint->text())); // nothing else is offered: it can be paid
        // For the only recipient it is all of the money, and the box stays. A link keeps it, too, as an amount is worked out with the box as it is. All of the coins can always be paid, so the
        // page offers nothing instead, and this link is made up.
        rest->findChild<QPushButton*>("useAvailableBalanceButton")->click();
        QVERIFY(rest_field->value() == 5 * amount && rest_box->isChecked());
        Q_EMIT rest_hint->linkActivated(QString::number(300 * COIN));
        QVERIFY(rest_field->value() == 300 * COIN && rest_box->isChecked());
        rest_field->setValue(200 * COIN); // as typed
        QVERIFY(!rest_box->isChecked());
        page.findChild<QAbstractButton*>("radioSmartFee")->click();
        custom_fee->setValue(fee_before);
        page.hide();
    }

    // It says why, and what comes back. Without a yes nothing is sent.
    const size_t known{WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.size())};
    const QString one_coin{ask(50 * COIN, /*yes=*/false)};
    QVERIFY2(one_coin.contains("If you send the amount you entered now, 1 mixed coin(s) are spent with change: "), qPrintable(one_coin));
    QVERIFY2(one_coin.contains("The wallet could not prepare this payment without change: Mixed coins are spent whole and without change."), qPrintable(one_coin));
    QVERIFY2(!one_coin.contains(no_change_note), qPrintable(one_coin));
    QVERIFY2(messages.isEmpty() && sent.IsNull(), qPrintable(messages.join(" | ")));
    QCOMPARE(WITH_LOCK(wallet->cs_wallet, return wallet->mapWallet.size()), known);
    const QString two_coins{ask(150 * COIN, /*yes=*/false)};
    QVERIFY2(two_coins.contains("2 mixed coin(s) are spent with change: "), qPrintable(two_coins));
    // The recipient pays the fee: all that the coin holds more comes back
    const QString fee_subtracted{ask(50 * COIN, /*yes=*/false, /*subtract_fee=*/true)};
    QVERIFY2(fee_subtracted.contains(shown(amount - 50 * COIN) + " comes back to a change address of this wallet"), qPrintable(fee_subtracted));
    const QString not_the_smallest{ask(5 * COIN, /*yes=*/false, /*subtract_fee=*/true)};
    QVERIFY2(not_the_smallest.contains(shown(amount - 5 * COIN) + " comes back to a change address of this wallet"), qPrintable(not_the_smallest));

    // Coins that the user picked are not replaced: the messages are as before
    page.m_coin_control->Select(mixed.at(0));
    QVERIFY(ask(50 * COIN, /*yes=*/true).isEmpty());
    QVERIFY(sent.IsNull());
    QCOMPARE(messages.size(), 2);
    QVERIFY2(messages.at(0).contains("Fee exceeds maximum configured by user"), qPrintable(messages.at(0)));
    QCOMPARE(messages.at(1), QString("Transaction creation failed!"));
    page.m_coin_control->UnSelectAll();
    // Nor are they picked one by one where the coins of an address have to go together
    page.m_coin_control->m_avoid_partial_spends = true;
    QVERIFY(ask(50 * COIN, /*yes=*/true).isEmpty());
    QVERIFY(sent.IsNull());
    QCOMPARE(messages.size(), 2);
    QVERIFY2(messages.at(0).startsWith("Mixed coins are spent whole and without change."), qPrintable(messages.at(0)));
    QCOMPARE(messages.at(1), QString("Transaction creation failed!"));
    page.m_coin_control->m_avoid_partial_spends = false;
    // Of two coins at one address none is offered: the wallet itself could want to spend them together. Nor is one that shares it with a locked one.
    {
        const CTxDestination shared{new_address()};
        const COutPoint one{add_coin(/*mixed=*/true, amount, &shared)}, other{add_coin(/*mixed=*/true, amount, &shared)};
        QVERIFY(model.isFullyMixed(one) && model.isFullyMixed(other));
        for (const COutPoint& coin : mixed) WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(coin));
        for (const bool locked : {false, true}) {
            if (locked) WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(other));
            QVERIFY(ask(50 * COIN, /*yes=*/true).isEmpty());
            QVERIFY(sent.IsNull());
            QCOMPARE(messages.size(), 2);
        }
        WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(one));
        // Nor one that shares it with a coin that cannot be spent at this height yet, but maybe by the time that the payment is made
        const CTxDestination quiet{new_address()};
        const COutPoint alone{add_coin(/*mixed=*/true, amount, &quiet)};
        QVERIFY(ask(50 * COIN, /*yes=*/false).contains("1 mixed coin(s) are spent with change: "));
        CMutableTransaction later;
        later.vin.emplace_back(COutPoint{InsecureRand256(), 0}, CScript(), /*nSequenceIn=*/0);
        later.vout.emplace_back(COIN, GetScriptForDestination(quiet));
        later.nLockTime = tip->nHeight + 1000;
        QVERIFY(wallet->AddToWallet(MakeTransactionRef(later), CWalletTx::Confirmation(CWalletTx::CONFIRMED, block->nHeight, block->GetBlockHash(), 1)));
        QVERIFY(ask(50 * COIN, /*yes=*/true).isEmpty());
        QVERIFY(sent.IsNull());
        QCOMPARE(messages.size(), 2);
        WITH_LOCK(wallet->cs_wallet, wallet->LockCoin(alone));
        for (const COutPoint& coin : mixed) WITH_LOCK(wallet->cs_wallet, wallet->UnlockCoin(coin));
    }

    // One for which they hold up to 1 DFCN more has no change, either: that is the fee. Where the wallet does not send it now, there is the question.
    const QString not_sent{ask(amount - COIN / 2, /*yes=*/false)};
    QVERIFY2(not_sent.contains("1 mixed coin(s) are spent with change: "), qPrintable(not_sent));
    wallet->SetBroadcastTransactions(true);
    const QString holds_more{ask(amount - COIN / 2, /*yes=*/false)};
    wallet->SetBroadcastTransactions(false);
    QVERIFY2(holds_more.contains(no_change_note) && !holds_more.contains("with change"), qPrintable(holds_more));
    QVERIFY2(holds_more.contains(BitcoinUnits::formatHtmlWithUnit(options.getDisplayUnit(), COIN / 2)), qPrintable(holds_more));
    QVERIFY(messages.isEmpty());
    // With a yes it is sent. The node does not accept it, for it does not know these coins, and the page says so. It stays, and the user can abandon it.
    std::set<uint256> before;
    WITH_LOCK(wallet->cs_wallet, for (const auto& [txid, wtx] : wallet->mapWallet) before.insert(txid));
    wallet->SetBroadcastTransactions(true);
    ask(amount - COIN / 2, /*yes=*/true);
    wallet->SetBroadcastTransactions(false);
    QVERIFY(sent.IsNull());
    QVERIFY2(messages.size() == 1 && messages.at(0).contains("missingorspent") && messages.at(0).contains("you can pay twice"), qPrintable(messages.join(" | ")));
    std::vector<uint256> added;
    WITH_LOCK(wallet->cs_wallet, for (const auto& [txid, wtx] : wallet->mapWallet) if (before.count(txid) == 0) added.push_back(txid));
    QCOMPARE(added.size(), size_t{1});
    QVERIFY(wallet->TransactionCanBeAbandoned(added.at(0)) && wallet->AbandonTransaction(added.at(0)));
    // A payment that the coins can make has no change, as before
    const QString fits{ask(100 * COIN, /*yes=*/true)};
    QVERIFY2(fits.contains(no_change_note) && !fits.contains("with change"), qPrintable(fits));
    {
        LOCK(wallet->cs_wallet);
        const CWalletTx& payment{wallet->mapWallet.at(sent)};
        QCOMPARE(payment.tx->vout.size(), size_t{1});
        QCOMPARE(payment.mapValue.count("DS"), size_t{1});
        mixed.erase(std::remove(mixed.begin(), mixed.end(), payment.tx->vin.at(0).prevout), mixed.end());
        QCOMPARE(mixed.size(), size_t{4});
        // All but the one that would be taken last, as the coins are of the same amount
        std::sort(mixed.begin(), mixed.end());
        for (size_t i{0}; i + 1 < mixed.size(); ++i) wallet->LockCoin(mixed.at(i));
    }

    // With a yes it spends the one mixed coin that is not locked. The change does not go to the address that the user keeps for it.
    const CTxDestination kept{new_address()};
    page.findChild<QValidatedLineEdit*>("lineEditCoinControlChange")->setText(QString::fromStdString(EncodeDestination(kept)));
    page.findChild<QCheckBox*>("checkBoxCoinControlChange")->setChecked(true);
    QVERIFY(page.m_coin_control->destChange == kept);
    const QString with_change{ask(50 * COIN, /*yes=*/true)};
    QVERIFY2(!sent.IsNull() && messages.isEmpty(), qPrintable(messages.join(" | ")));
    LOCK(wallet->cs_wallet);
    const CWalletTx& payment{wallet->mapWallet.at(sent)};
    QCOMPARE(payment.tx->vin.size(), size_t{1});
    QVERIFY(payment.tx->vin.at(0).prevout == mixed.back());
    QCOMPARE(payment.tx->vout.size(), size_t{2});
    const CTxOut& change{payment.tx->vout.at(payment.tx->vout.at(0).nValue == 50 * COIN ? 1 : 0)};
    QVERIFY(wallet->IsMine(change) == ISMINE_SPENDABLE && change.scriptPubKey != GetScriptForDestination(kept));
    QVERIFY2(with_change.contains(shown(change.nValue) + " comes back to a change address of this wallet"), qPrintable(with_change));
    QCOMPARE(payment.mapValue.count("DS"), size_t{0});
}

void WalletTests::changeGoesWhereThePageSays()
{
    // Real payments, and where their change went: to the address in the field while its box is ticked and the coin control is shown,
    // and to a new address of the wallet otherwise, whatever the option to keep the address says. Before, a kept address was used
    // with the box unticked, too, even with an empty field once the option was off, and after a start without the coin control;
    // and it was shown, but not used, after the coin control had been turned off and on again.
#ifdef Q_OS_MAC
    if (QApplication::platformName() == "minimal") QSKIP("As in walletTests()");
#endif
    TestChain100Setup test;
    for (int i{0}; i < 60; ++i) test.CreateAndProcessBlock({}, GetScriptForRawPubKey(test.coinbaseKey.GetPubKey()));
    struct RestoreContext {
        interfaces::Node& node;
        NodeContext* previous;
        ~RestoreContext() { node.setContext(previous); }
    } restore{m_node, m_node.context()};
    m_node.setContext(&test.m_node);
    const auto wallet = std::make_shared<CWallet>(test.m_node.chain.get(), test.m_node.coinjoin_loader.get(), "change", CreateMockWalletDatabase());
    AddWallet(wallet);
    const auto wallet_cleanup = interfaces::MakeHandler([&wallet] { RemoveWallet(wallet, std::nullopt); });
    wallet->LoadWallet();
    CKey own_key, foreign_key;
    own_key.MakeNewKey(true);
    foreign_key.MakeNewKey(true);
    const CBlockIndex* const tip{WITH_LOCK(::cs_main, return test.m_node.chainman->ActiveChain().Tip())};
    {
        auto spk_man = wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(wallet->cs_wallet, spk_man->cs_KeyStore);
        QVERIFY(spk_man->AddKeyPubKey(test.coinbaseKey, test.coinbaseKey.GetPubKey()));
        QVERIFY(spk_man->AddKeyPubKey(own_key, own_key.GetPubKey()));
        wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    {
        WalletRescanReserver reserver(*wallet);
        reserver.reserve();
        QCOMPARE(wallet->ScanForWalletTransactions(Params().GetConsensus().hashGenesisBlock, 0, {}, reserver, true).status, CWallet::ScanResult::SUCCESS);
    }
    wallet->SetBroadcastTransactions(true);
    const CTxDestination own{PKHash(own_key.GetPubKey())}, foreign{PKHash(foreign_key.GetPubKey())}, payee{PKHash()}, new_one{CNoDestination()};
    const auto text = [](const CTxDestination& destination) { return QString::fromStdString(EncodeDestination(destination)); };

    // The settings and the theme of the tests after this one
    const QString key{"sCustomChangeAddress_" + QString::fromLatin1(QByteArray("change").toHex())};
    std::vector<std::pair<QString, QVariant>> saved;
    for (const QString& name : {QString("theme"), QString("fCoinControlFeatures"), QString("fKeepChangeAddress"), QString("sCustomChangeAddress"), key, QString(key + "_used")}) {
        saved.emplace_back(name, QSettings().value(name));
    }
    const auto put_back = interfaces::MakeHandler([&saved] {
        for (const auto& [name, value] : saved) if (value.isValid()) QSettings().setValue(name, value); else QSettings().remove(name);
    });

    // Answers the question about an address that is not the wallet's, and counts it
    int questions{0};
    auto answer{QMessageBox::Yes};
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, [&] {
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            auto* box = qobject_cast<QMessageBox*>(widget);
            if (!box || !box->isVisible() || box->inherits("SendConfirmationDialog")) continue;
            ++questions;
            box->button(answer)->click();
        }
    });
    answers.start(5);

    for (const char* const theme : {"Light", "Abyss"}) {
        QSettings().setValue("theme", theme);
        OptionsModel options;
        ClientModel client(m_node, &options);
        WalletModel model(interfaces::MakeWallet(wallet), client);
        const auto set = [&](OptionsModel::OptionID option, bool on) { QVERIFY(options.setData(options.index(option, 0), on)); };
        const auto coin_control = [&](bool on) { set(OptionsModel::CoinControlFeatures, on); };
        const auto keep = [&](bool on) { set(OptionsModel::KeepChangeAddress, on); };
        std::unique_ptr<SendCoinsDialog> page;
        const auto start = [&] { // the page as after a start of the program
            page.reset();
            page = std::make_unique<SendCoinsDialog>();
            page->setModel(&model);
        };
        const auto fresh = [&](bool kept) {
            page.reset();
            for (const QString& name : {QString("sCustomChangeAddress"), key, QString(key + "_used")}) QSettings().remove(name);
            coin_control(true);
            keep(kept);
            start();
        };
        const auto box = [&] { return page->findChild<QCheckBox*>("checkBoxCoinControlChange"); };
        const auto field = [&] { return page->findChild<QLineEdit*>("lineEditCoinControlChange"); };
        const auto choose = [&](const CTxDestination& address) { // as the user does it
            box()->setChecked(true);
            field()->clear();
            QTest::keyClicks(field(), text(address));
        };
        // Makes a payment. Its change goes to `expected`, or to an address that the wallet makes for it (new_one).
        const auto pays = [&](const CTxDestination& expected) {
            const bool ready{page->m_coin_control->destChange == expected};
            const uint256 txid{SendCoins(*wallet, *page, payee, 3 * COIN)};
            if (!test.m_node.mempool->exists(txid)) return false;
            LOCK(wallet->cs_wallet);
            const auto payment = wallet->mapWallet.find(txid);
            if (payment == wallet->mapWallet.end() || payment->second.tx->vout.size() != 2) return false;
            for (const CTxOut& out : payment->second.tx->vout) {
                CTxDestination destination;
                if (!ExtractDestination(out.scriptPubKey, destination) || destination == payee) continue;
                if (!(expected == new_one)) return ready && destination == expected;
                return ready && !(destination == own) && !(destination == foreign) && wallet->IsMine(out) == ISMINE_SPENDABLE;
            }
            return false;
        };

        // The page for mixed coins sends no change to the kept address. It takes it in any case, as before: without one the wallet would take a key for each
        // payment. It asks nothing.
        const auto mixed_page_has = [&](const CTxDestination& address) {
            const int asked{questions};
            SendCoinsDialog mixed{/*_fCoinJoin=*/true};
            mixed.setModel(&model);
            return mixed.m_coin_control->destChange == address && mixed.findChild<QCheckBox*>("checkBoxCoinControlChange")->isChecked() && questions == asked;
        };

        // Not kept: for one payment, and only with the box ticked
        fresh(/*kept=*/false);
        QVERIFY(pays(new_one));
        choose(own);
        QVERIFY(pays(own));
        QVERIFY(!box()->isChecked() && field()->text().isEmpty());
        QVERIFY(pays(new_one));
        choose(own);
        box()->setChecked(false);
        QVERIFY(pays(new_one));

        // Kept: for each payment while the box is ticked. Unticked, it stays in the field for later and is not used.
        fresh(/*kept=*/true);
        choose(own);
        QVERIFY(pays(own));
        QVERIFY(pays(own));
        box()->setChecked(false);
        QVERIFY(pays(new_one));
        QVERIFY(!field()->isEnabled());
        QCOMPARE(field()->text(), text(own));
        start();
        QVERIFY(!box()->isChecked() && !field()->isEnabled());
        QCOMPARE(field()->text(), text(own));
        QVERIFY(pays(new_one));
        QVERIFY(mixed_page_has(own));
        box()->setChecked(true);
        QVERIFY(pays(own));
        start();
        QVERIFY(box()->isChecked());
        QVERIFY(pays(own));
        // Nor once it is no longer kept, when a payment empties the field
        box()->setChecked(false);
        keep(false);
        QVERIFY(pays(new_one));
        QVERIFY(field()->text().isEmpty());
        QVERIFY(pays(new_one));

        // Without the coin control nothing of it is on the page, and nothing is used, also after a start. With it the address is back.
        fresh(/*kept=*/true);
        choose(own);
        coin_control(false);
        QVERIFY(pays(new_one));
        start();
        QVERIFY(pays(new_one));
        QVERIFY(mixed_page_has(own));
        coin_control(true);
        QVERIFY(box()->isChecked());
        QCOMPARE(field()->text(), text(own));
        QVERIFY(pays(own));
        coin_control(true); // OK in the options says it again
        QVERIFY(pays(own));

        // Somebody else's address is asked about when it is chosen and at a start, not when it is given up, and not while the options are open
        fresh(/*kept=*/true);
        questions = 0;
        choose(foreign);
        QCOMPARE(questions, 1);
        QVERIFY(pays(foreign));
        box()->setChecked(false);
        QCOMPARE(questions, 1);
        QVERIFY(pays(new_one));
        box()->setChecked(true);
        QCOMPARE(questions, 2);
        coin_control(false);
        QVERIFY(pays(new_one));
        coin_control(true);
        QCOMPARE(questions, 2); // it was confirmed, and the box was ticked all the time
        QVERIFY(pays(foreign));
        start();
        QCOMPARE(questions, 3);
        QVERIFY(pays(foreign));
        QVERIFY(mixed_page_has(foreign));
        coin_control(false);
        start();
        QCOMPARE(questions, 3); // it is not used now
        QVERIFY(pays(new_one));
        QVERIFY(mixed_page_has(foreign));
        coin_control(true);
        QCOMPARE(questions, 3);
        QVERIFY(!box()->isChecked()); // not confirmed since the start: not used until the user ticks the box
        QCOMPARE(field()->text(), text(foreign));
        QVERIFY(pays(new_one));
        start(); // given up, it is asked about nowhere
        QVERIFY(!box()->isChecked());
        QCOMPARE(field()->text(), text(foreign));
        QVERIFY(mixed_page_has(foreign));
        QCOMPARE(questions, 3);
        answer = QMessageBox::Cancel;
        box()->setChecked(true);
        QCOMPARE(questions, 4);
        QVERIFY(field()->text().isEmpty());
        QVERIFY(pays(new_one));
        answer = QMessageBox::Yes;
        page.reset();
    }
}
