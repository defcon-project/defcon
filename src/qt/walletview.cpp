// Copyright (c) 2011-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/walletview.h>

#include <node/psbt.h>
#include <node/transaction.h>
#include <policy/policy.h>
#include <qt/addressbookpage.h>
#include <qt/askpassphrasedialog.h>
#include <qt/clientmodel.h>
#include <qt/guiutil.h>
#include <qt/multisigpage.h>
#include <qt/optionsmodel.h>
#include <qt/overviewpage.h>
#include <qt/receivecoinsdialog.h>
#include <qt/sendcoinsdialog.h>
#include <qt/signverifymessagedialog.h>
#include <qt/transactionrecord.h>
#include <qt/transactiontablemodel.h>
#include <qt/transactionview.h>
#include <qt/walletmodel.h>

#include <interfaces/node.h>
#include <node/interface_ui.h>
#include <pos/multiwallet.h>
#include <util/strencodings.h>
#include <wallet/wallet.h>

#include <algorithm>

#include <QAction>
#include <QActionGroup>
#include <QEvent>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

WalletView::WalletView(QWidget* parent) :
    QStackedWidget(parent),
    clientModel(nullptr),
    walletModel(nullptr)
{
    // Create tabs
    overviewPage = new OverviewPage();

    transactionsPage = new QWidget(this);
    QVBoxLayout *vbox = new QVBoxLayout();
    QHBoxLayout *hbox_buttons = new QHBoxLayout();
    transactionView = new TransactionView(this);
    vbox->addWidget(transactionView);
    QPushButton *exportButton = new QPushButton(tr("&Export"), this);
    exportButton->setObjectName("exportButton");
    exportButton->setToolTip(tr("Export the data in the current tab to a file"));
    hbox_buttons->addStretch();

    // Sum of selected transactions
    QLabel *transactionSumLabel = new QLabel(); // Label
    transactionSumLabel->setObjectName("transactionSumLabel"); // Label ID as CSS-reference
    transactionSumLabel->setText(tr("Selected amount:"));
    hbox_buttons->addWidget(transactionSumLabel);

    transactionSum = new QLabel(); // Amount
    transactionSum->setObjectName("transactionSum"); // Label ID as CSS-reference
    transactionSum->setMinimumSize(200, 8);
    transactionSum->setTextInteractionFlags(Qt::TextSelectableByMouse);

    GUIUtil::setFont({transactionSumLabel,
                      transactionSum,
                     }, GUIUtil::FontWeight::Bold, 14);
    GUIUtil::updateFonts();

    hbox_buttons->addWidget(transactionSum);

    hbox_buttons->addWidget(exportButton);
    vbox->addLayout(hbox_buttons);
    transactionsPage->setLayout(vbox);

    receiveCoinsPage = new ReceiveCoinsDialog();
    sendCoinsPage = new SendCoinsDialog();
    coinJoinCoinsPage = new SendCoinsDialog(true);

    usedSendingAddressesPage = new AddressBookPage(AddressBookPage::ForEditing, AddressBookPage::SendingTab, this);
    usedReceivingAddressesPage = new AddressBookPage(AddressBookPage::ForEditing, AddressBookPage::ReceivingTab, this);

    QSettings settings;
    if (settings.value("fShowMultisigTab", false).toBool()) {
        multisigPage = new MultisigPage();
    }

    addWidget(overviewPage);
    addWidget(transactionsPage);
    addWidget(receiveCoinsPage);
    addWidget(sendCoinsPage);
    addWidget(coinJoinCoinsPage);
    if (multisigPage != nullptr) {
        addWidget(multisigPage);
    }
    if (settings.value("fShowMasternodesTab").toBool()) {
        masternodeListPage = new MasternodeList();
        addWidget(masternodeListPage);
    }
    if (settings.value("fShowGovernanceTab").toBool()) {
        governanceListPage = new GovernanceList();
        addWidget(governanceListPage);
    }

    // What the view asks for follows the page on show (minimumSizeHint).
    connect(this, &QStackedWidget::currentChanged, this, [this] { updateGeometry(); });

    connect(overviewPage, &OverviewPage::transactionClicked, this, &WalletView::transactionClicked);
    // Clicking on a transaction on the overview pre-selects the transaction on the transaction history page
    connect(overviewPage, &OverviewPage::transactionClicked, transactionView, qOverload<const QModelIndex&>(&TransactionView::focusTransaction));
    connect(overviewPage, &OverviewPage::outOfSyncWarningClicked, this, &WalletView::outOfSyncWarningClicked);
    connect(overviewPage, &OverviewPage::receiveClicked, this, &WalletView::receiveClicked);
    connect(overviewPage, &OverviewPage::sendMixedClicked, this, &WalletView::sendMixedClicked);
    connect(overviewPage, &OverviewPage::mixesClicked, this, [this] {
        transactionView->showMixes();
        Q_EMIT transactionClicked(); // the window goes to the list
    });
    connect(overviewPage, &OverviewPage::stakingToggleRequested, this, &WalletView::toggleStaking);
    connect(overviewPage, &OverviewPage::stakingUnlockRequested, this, &WalletView::unlockForStaking);
    connect(transactionView, &TransactionView::receiveClicked, this, &WalletView::receiveClicked);

    connect(sendCoinsPage, &SendCoinsDialog::coinsSent, this, &WalletView::coinsSent);
    connect(coinJoinCoinsPage, &SendCoinsDialog::coinsSent, this, &WalletView::coinsSent);
    // Highlight transaction after send
    connect(sendCoinsPage, &SendCoinsDialog::coinsSent, transactionView, qOverload<const uint256&>(&TransactionView::focusTransaction));
    connect(coinJoinCoinsPage, &SendCoinsDialog::coinsSent, transactionView, qOverload<const uint256&>(&TransactionView::focusTransaction));

    // Update wallet with sum of selected transactions
    connect(transactionView, &TransactionView::trxAmount, this, &WalletView::trxAmount);

    // Clicking on "Export" allows to export the transaction list
    connect(exportButton, &QPushButton::clicked, transactionView, &TransactionView::exportClicked);

    // Pass through messages from SendCoinsDialog
    connect(sendCoinsPage, &SendCoinsDialog::message, this, &WalletView::message);
    connect(coinJoinCoinsPage, &SendCoinsDialog::message, this, &WalletView::message);

    // Pass through messages from transactionView
    connect(transactionView, &TransactionView::message, this, &WalletView::message);
    connect(overviewPage, &OverviewPage::mixingDone, this, &WalletView::mixingDone);

    connect(this, &WalletView::setPrivacy, overviewPage, &OverviewPage::setPrivacy);

    // Abyss opens every page with its name and what it is for. Overview, Send
    // and Receive build theirs together with their Abyss layouts.
    addPageHeader(transactionsPage, tr("Transactions"), tr("Your incoming and outgoing payments."));
    addPageHeader(coinJoinCoinsPage, tr("CoinJoin"), tr("Send coins that have been mixed, for more privacy."));
    if (multisigPage != nullptr) {
        addPageHeader(multisigPage, tr("Multisig"), tr("Addresses that need several signatures to spend."));
    }
    if (masternodeListPage != nullptr) {
        addPageHeader(masternodeListPage, tr("Masternodes"), tr("The masternodes of the network, and your own."));
    }
    if (governanceListPage != nullptr) {
        addPageHeader(governanceListPage, tr("Governance"), tr("Proposals on the network and how the votes stand."));
    }
    GUIUtil::updateFonts();
    updatePageHeaders();

    GUIUtil::disableMacFocusRect(this);
}

WalletView::~WalletView()
{
}

void WalletView::addPageHeader(QWidget* page, const QString& title, const QString& subtitle)
{
    auto* layout = qobject_cast<QBoxLayout*>(page->layout());
    assert(layout);
    QWidget* header = GUIUtil::createPageHeader(page, title, subtitle);
    layout->insertWidget(0, header);
    m_page_headers.emplace_back(header, layout->contentsMargins());
}

void WalletView::updatePageHeaders()
{
    const bool modern = GUIUtil::isModernTheme();
    for (const auto& [header, margins] : m_page_headers) {
        // A page set further in than the corner comes out to it, or the title
        // would jump as the pages change.
        QMargins page = margins;
        if (modern) {
            page.setLeft(std::min(page.left(), GUIUtil::PAGE_HEADER_INSET));
            page.setRight(std::min(page.right(), GUIUtil::PAGE_HEADER_INSET));
        }
        QLayout* layout = header->parentWidget()->layout();
        if (layout->contentsMargins() != page) layout->setContentsMargins(page);
        GUIUtil::alignPageHeader(header, 8);
        header->setVisible(modern);
    }
}

void WalletView::changeEvent(QEvent* event)
{
    QStackedWidget::changeEvent(event);
    if (event->type() == QEvent::StyleChange) updatePageHeaders();
}

void WalletView::setClientModel(ClientModel *_clientModel)
{
    this->clientModel = _clientModel;

    if (overviewPage != nullptr) {
        overviewPage->setClientModel(_clientModel);
    }
    if (sendCoinsPage != nullptr) {
        sendCoinsPage->setClientModel(_clientModel);
    }
    if (coinJoinCoinsPage != nullptr) {
        coinJoinCoinsPage->setClientModel(_clientModel);
    }
    QSettings settings;
    if (settings.value("fShowMasternodesTab").toBool() && masternodeListPage != nullptr) {
        masternodeListPage->setClientModel(_clientModel);
    }
    if (settings.value("fShowGovernanceTab").toBool() && governanceListPage != nullptr) {
        governanceListPage->setClientModel(_clientModel);
    }
    if (multisigPage != nullptr) {
        multisigPage->setClientModel(_clientModel);
    }
    if (walletModel) walletModel->setClientModel(_clientModel);
}

void WalletView::setWalletModel(WalletModel *_walletModel)
{
    this->walletModel = _walletModel;

    // Put transaction list in tabs
    transactionView->setModel(_walletModel);
    overviewPage->setWalletModel(_walletModel);
    QSettings settings;
    if (settings.value("fShowMasternodesTab").toBool()) {
        masternodeListPage->setWalletModel(_walletModel);
    }
    receiveCoinsPage->setModel(_walletModel);
    sendCoinsPage->setModel(_walletModel);
    coinJoinCoinsPage->setModel(_walletModel);
    if (multisigPage != nullptr) {
        multisigPage->setWalletModel(_walletModel);
    }
    usedReceivingAddressesPage->setModel(_walletModel ? _walletModel->getAddressTableModel() : nullptr);
    usedSendingAddressesPage->setModel(_walletModel ? _walletModel->getAddressTableModel() : nullptr);

    if (_walletModel)
    {
        // Receive and pass through messages from wallet model
        connect(_walletModel, &WalletModel::message, this, &WalletView::message);

        // Handle changes in encryption status
        connect(_walletModel, &WalletModel::encryptionStatusChanged, this, &WalletView::encryptionStatusChanged);
        // A lock or unlock changes what the staking card says at once, not at
        // the window's next tick.
        connect(_walletModel, &WalletModel::encryptionStatusChanged, this, &WalletView::refreshStakingStatus);

        // Balloon pop-up for new transaction
        connect(_walletModel->getTransactionTableModel(), &TransactionTableModel::rowsInserted, this, &WalletView::processNewTransaction);

        // Ask for passphrase if needed
        connect(_walletModel, &WalletModel::requireUnlock, this, &WalletView::unlockWallet);

        // Show progress dialog
        connect(_walletModel, &WalletModel::showProgress, this, &WalletView::showProgress);
    }
}

void WalletView::setStakingStatus(const OverviewPage::StakingStatus& node_status)
{
    m_node_staking = node_status;
    refreshStakingStatus();
}

void WalletView::refreshStakingStatus()
{
    OverviewPage::StakingStatus status = m_node_staking;
    if (walletModel != nullptr) {
        const std::string name = walletModel->wallet().getWalletName();
        status.enabled = IsWalletStaking(name);
        status.keyless = walletModel->wallet().privateKeysDisabled();
        // Unlocked for mixing only is enough to stake (the thread signs with
        // the keys it then has); only the full lock pauses it.
        status.locked = walletModel->getEncryptionStatus() == WalletModel::Locked;
        // The thread's last word on this wallet, an atomic it writes on each
        // pass: which of several wallets is really staking, and why one is not.
        // Not looked up among all wallets: the thread that loads another one
        // has the lock of them all and waits for this one.
        if (const CWallet* wallet = walletModel->wallet().wallet()) status.wallet_state = wallet->m_is_staking.load();
    }
    overviewPage->setStakingStatus(status);
}

void WalletView::toggleStaking(bool enable)
{
    if (walletModel == nullptr) return;
    // The warning below runs a modal loop, and BitcoinApplication turns a quit
    // request into the shutdown inside any loop: the shutdown deletes the
    // wallet model, so nothing of it is touched after the loop unless it is
    // still there.
    const QPointer<WalletModel> model{walletModel};
    const std::string name = model->wallet().getWalletName();
    // The position the button offered, set under the registry's lock: the
    // card is up to a tick old, and the menu or the RPC may have moved the
    // switch meanwhile, so "Start" must never pause and "Pause" never start.
    // Enabling goes through the one path the menu and the RPC share; it
    // refuses a wallet that cannot sign, and says why in the log. It also
    // refuses a wallet loaded a moment ago, until the staking thread's next
    // pass lists it: so the message offers another try first, and names the
    // log last.
    const bool now_on = SetWalletStaking(name, enable);
    if (enable && !now_on) {
        Q_EMIT message(tr("Staking"), tr("Staking could not be started for this wallet. Please try again in a minute. If it still does not start, the debug log file has the reason."),
                       CClientUIInterface::MSG_WARNING);
        if (model.isNull()) return;
    }
    refreshStakingStatus();
}

void WalletView::unlockForStaking()
{
    if (walletModel == nullptr) return;
    // The dialog runs a modal loop. A quit request handled there starts the
    // shutdown, which deletes the wallet model under the dialog: the dialog
    // closes with its model, and nothing here touches the model afterwards.
    const QPointer<WalletModel> model{walletModel};
    if (model->getEncryptionStatus() == WalletModel::Locked) {
        AskPassphraseDialog dlg(AskPassphraseDialog::UnlockStaking, this);
        dlg.setModel(model.data());
        connect(model.data(), &QObject::destroyed, &dlg, &QDialog::reject);
        dlg.exec();
        if (model.isNull()) return;
    }
    // Cancelled, or the wrong passphrase: still locked, nothing to switch on.
    if (model->getEncryptionStatus() == WalletModel::Locked) {
        refreshStakingStatus();
        return;
    }
    // On, if it is not already: one call under the registry's lock.
    toggleStaking(true);
}

void WalletView::processNewTransaction(const QModelIndex& parent, int start, int /*end*/)
{
    // Prevent balloon-spam when initial block download is in progress. Once it is over it stays over, and nothing here waits for the
    // chain lock. Until then the kept answer may be old, and a notice that is left out for it does not come again: the node is asked.
    if (!walletModel || !clientModel || (clientModel->isInitialBlockDownload() && clientModel->node().isInitialBlockDownload()))
        return;

    TransactionTableModel *ttm = walletModel->getTransactionTableModel();
    if (!ttm || ttm->processingQueuedTransactions())
        return;

    QModelIndex index = ttm->index(start, 0, parent);
    QSettings settings;
    if (!settings.value("fShowCoinJoinPopups").toBool()) {
        QVariant nType = ttm->data(index, TransactionTableModel::TypeRole);
        if (nType == TransactionRecord::CoinJoinMixing ||
            nType == TransactionRecord::CoinJoinCollateralPayment ||
            nType == TransactionRecord::CoinJoinMakeCollaterals ||
            nType == TransactionRecord::CoinJoinCreateDenominations) return;
    }

    QString date = ttm->index(start, TransactionTableModel::Date, parent).data().toString();
    qint64 amount = ttm->index(start, TransactionTableModel::Amount, parent).data(Qt::EditRole).toULongLong();
    QString type = ttm->index(start, TransactionTableModel::Type, parent).data().toString();
    QString address = ttm->data(index, TransactionTableModel::AddressRole).toString();
    QString label = GUIUtil::HtmlEscape(ttm->data(index, TransactionTableModel::LabelRole).toString());

    Q_EMIT incomingTransaction(date, walletModel->getOptionsModel()->getDisplayUnit(), amount, type, address, label, GUIUtil::HtmlEscape(walletModel->getWalletName()));
}

void WalletView::gotoGovernancePage()
{
    QSettings settings;
    if (settings.value("fShowGovernanceTab").toBool()) {
        setCurrentWidget(governanceListPage);
    }
}

void WalletView::gotoOverviewPage()
{
    setCurrentWidget(overviewPage);
}

void WalletView::gotoHistoryPage()
{
    setCurrentWidget(transactionsPage);
}

void WalletView::gotoMasternodePage()
{
    QSettings settings;
    if (settings.value("fShowMasternodesTab").toBool()) {
        setCurrentWidget(masternodeListPage);
    }
}

void WalletView::gotoMultisigPage()
{
    if (multisigPage != nullptr) {
        setCurrentWidget(multisigPage);
    }
}

void WalletView::gotoReceiveCoinsPage()
{
    setCurrentWidget(receiveCoinsPage);
}

void WalletView::gotoSendCoinsPage(QString addr)
{
    setCurrentWidget(sendCoinsPage);

    if (!addr.isEmpty()) {
        sendCoinsPage->setAddress(addr);
    }
}

void WalletView::gotoCoinJoinCoinsPage(QString addr)
{
    setCurrentWidget(coinJoinCoinsPage);

    if (!addr.isEmpty())
        coinJoinCoinsPage->setAddress(addr);
}

void WalletView::gotoSignMessageTab(QString addr)
{
    // calls show() in showTab_SM()
    SignVerifyMessageDialog* signVerifyMessageDialog = new SignVerifyMessageDialog(this);
    signVerifyMessageDialog->setAttribute(Qt::WA_DeleteOnClose);
    signVerifyMessageDialog->setModel(walletModel);
    signVerifyMessageDialog->showTab_SM(true);

    if (!addr.isEmpty())
        signVerifyMessageDialog->setAddress_SM(addr);
}

void WalletView::gotoVerifyMessageTab(QString addr)
{
    // calls show() in showTab_VM()
    SignVerifyMessageDialog* signVerifyMessageDialog = new SignVerifyMessageDialog(this);
    signVerifyMessageDialog->setAttribute(Qt::WA_DeleteOnClose);
    signVerifyMessageDialog->setModel(walletModel);
    signVerifyMessageDialog->showTab_VM(true);

    if (!addr.isEmpty())
        signVerifyMessageDialog->setAddress_VM(addr);
}

bool WalletView::handlePaymentRequest(const SendCoinsRecipient& recipient)
{
    return sendCoinsPage->handlePaymentRequest(recipient);
}

void WalletView::showOutOfSyncWarning(bool fShow)
{
    overviewPage->showOutOfSyncWarning(fShow);
    transactionView->setOutOfSync(fShow);
}

void WalletView::encryptWallet()
{
    if(!walletModel)
        return;
    AskPassphraseDialog dlg(AskPassphraseDialog::Encrypt, this);
    dlg.setModel(walletModel);
    dlg.exec();

    Q_EMIT encryptionStatusChanged();
}

void WalletView::backupWallet()
{
    QString filename = GUIUtil::getSaveFileName(this,
        tr("Backup Wallet"), QString(),
        //: Name of the wallet data file format.
        tr("Wallet Data") + QLatin1String(" (*.dat)"), nullptr);

    if (filename.isEmpty())
        return;

#ifdef WIN32
    const std::string path{filename.toStdString()}; // the wallet reads paths as UTF-8 there (fs::PathFromString), whatever the code page is
#else
    const std::string path{filename.toLocal8Bit().toStdString()};
#endif
    if (!walletModel->wallet().backupWallet(path)) {
        Q_EMIT message(tr("Backup Failed"), tr("There was an error trying to save the wallet data to %1.").arg(filename),
            CClientUIInterface::MSG_ERROR);
        }
    else {
        Q_EMIT message(tr("Backup Successful"), tr("The wallet data was successfully saved to %1.").arg(filename),
            CClientUIInterface::MSG_INFORMATION);
    }
}

void WalletView::changePassphrase()
{
    AskPassphraseDialog dlg(AskPassphraseDialog::ChangePass, this);
    dlg.setModel(walletModel);
    dlg.exec();
}

void WalletView::unlockWallet(bool fForMixingOnly)
{
    if(!walletModel)
        return;
    // Unlock wallet when requested by wallet model

    if (walletModel->getEncryptionStatus() == WalletModel::Locked || walletModel->getEncryptionStatus() == WalletModel::UnlockedForMixingOnly)
    {
        AskPassphraseDialog dlg(fForMixingOnly ? AskPassphraseDialog::UnlockMixing : AskPassphraseDialog::Unlock, this);
        dlg.setModel(walletModel);
        dlg.exec();
    }
}

void WalletView::lockWallet()
{
    if(!walletModel)
        return;

    walletModel->setWalletLocked(true);
}

void WalletView::usedSendingAddresses()
{
    if(!walletModel)
        return;

    GUIUtil::bringToFront(usedSendingAddressesPage);
}

void WalletView::usedReceivingAddresses()
{
    if(!walletModel)
        return;

    GUIUtil::bringToFront(usedReceivingAddressesPage);
}

void WalletView::showProgress(const QString &title, int nProgress)
{
    if (nProgress == 0) {
        progressDialog = new QProgressDialog(title, tr("Cancel"), 0, 100, this);
        GUIUtil::PolishProgressDialog(progressDialog);
        progressDialog->setWindowModality(Qt::ApplicationModal);
        progressDialog->setAutoClose(false);
        progressDialog->setValue(0);
    } else if (nProgress == 100) {
        if (progressDialog) {
            progressDialog->close();
            progressDialog->deleteLater();
            progressDialog = nullptr;
        }
    } else if (progressDialog) {
        if (progressDialog->wasCanceled()) {
            getWalletModel()->wallet().abortRescan();
        } else {
            progressDialog->setValue(nProgress);
        }
    }
}

/** Update wallet with the sum of the selected transactions */
void WalletView::trxAmount(QString amount)
{
    transactionSum->setText(amount);
}

QSize WalletView::minimumSizeHint() const
{
    const QWidget* page = currentWidget();
    if (!GUIUtil::isModernTheme() || page == nullptr) return QStackedWidget::minimumSizeHint();
    return page->minimumSizeHint().expandedTo(page->minimumSize());
}

int WalletView::heightForWidth(int width) const
{
    const QWidget* page = currentWidget();
    if (!GUIUtil::isModernTheme() || page == nullptr) return QStackedWidget::heightForWidth(width);
    return std::max(page->heightForWidth(width), minimumSizeHint().height());
}
