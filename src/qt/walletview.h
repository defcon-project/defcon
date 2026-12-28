// Copyright (c) 2011-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QT_WALLETVIEW_H
#define BITCOIN_QT_WALLETVIEW_H

#include <consensus/amount.h>
#include <qt/governancelist.h>
#include <qt/masternodelist.h>
#include <qt/overviewpage.h>

#include <QMargins>
#include <QStackedWidget>

#include <utility>
#include <vector>

class ClientModel;
class MultisigPage;
class ReceiveCoinsDialog;
class SendCoinsDialog;
class SendCoinsRecipient;
class TransactionView;
class WalletModel;
class AddressBookPage;

QT_BEGIN_NAMESPACE
class QLabel;
class QModelIndex;
class QProgressDialog;
QT_END_NAMESPACE

/*
  WalletView class. This class represents the view to a single wallet.
  It was added to support multiple wallet functionality. Each wallet gets its own WalletView instance.
  It communicates with both the client and the wallet models to give the user an up-to-date view of the
  current core state.
*/
class WalletView : public QStackedWidget
{
    Q_OBJECT

public:
    explicit WalletView(QWidget* parent);
    ~WalletView();

    /** Set the client model.
        The client model represents the part of the core that communicates with the P2P network, and is wallet-agnostic.
    */
    void setClientModel(ClientModel *clientModel);
    WalletModel *getWalletModel() { return walletModel; }
    /** The sky level the Overview page asks for */
    int skyTier() const;
    /** In Abyss the view asks for what the page on show needs, not for the
     *  most any of its pages needs: the frame's scroll area then scrolls a
     *  page only when that page itself does not fit. Classic themes: as before. */
    QSize minimumSizeHint() const override;
    /** The same for the height a page with wrapped text asks for at a width
     *  (QStackedLayout answers for every page at once). */
    int heightForWidth(int width) const override;
    /** Set the wallet model.
        The wallet model represents a bitcoin wallet, and offers access to the list of transactions, address book and sending
        functionality.
    */
    void setWalletModel(WalletModel *walletModel);

    bool handlePaymentRequest(const SendCoinsRecipient& recipient);

    void showOutOfSyncWarning(bool fShow);

protected:
    void changeEvent(QEvent* event) override;

private:
    ClientModel *clientModel;
    WalletModel *walletModel;

    OverviewPage *overviewPage;
    QWidget *transactionsPage;
    ReceiveCoinsDialog *receiveCoinsPage;
    SendCoinsDialog *sendCoinsPage;
    SendCoinsDialog* coinJoinCoinsPage;
    AddressBookPage *usedSendingAddressesPage;
    AddressBookPage *usedReceivingAddressesPage;
    MasternodeList* masternodeListPage{nullptr};
    GovernanceList* governanceListPage{nullptr};
    MultisigPage* multisigPage{nullptr};
    //! The Abyss headers of the pages that have no Abyss layout of their own.
    //! Each header with the margins its page came with.
    std::vector<std::pair<QWidget*, QMargins>> m_page_headers;
    void addPageHeader(QWidget* page, const QString& title, const QString& subtitle);
    void updatePageHeaders();

    TransactionView *transactionView;

    QProgressDialog* progressDialog{nullptr};
    QLabel *transactionSum;

    //! The node's part of the staking state, as the window last gave it.
    OverviewPage::StakingStatus m_node_staking;
    //! Add this wallet's part to it and hand the whole to the Overview page.
    void refreshStakingStatus();
    //! The Overview's staking button: this wallet's switch into the position offered.
    void toggleStaking(bool enable);
    //! The Overview's unlock button: unlock for staking, then switch on if off.
    void unlockForStaking();

public Q_SLOTS:
    /** The node's staking state, from the window's timer */
    void setStakingStatus(const OverviewPage::StakingStatus& node_status);
    /** Switch to governance page */
    void gotoGovernancePage();
    /** Switch to overview (home) page */
    void gotoOverviewPage();
    /** Switch to history (transactions) page */
    void gotoHistoryPage();
    /** Switch to masternode page */
    void gotoMasternodePage();
    /** Switch to multisig page */
    void gotoMultisigPage();
    /** Switch to receive coins page */
    void gotoReceiveCoinsPage();
    /** Switch to send coins page */
    void gotoSendCoinsPage(QString addr = "");
    /** Switch to CoinJoin coins page */
    void gotoCoinJoinCoinsPage(QString addr = "");

    /** Show Sign/Verify Message dialog and switch to sign message tab */
    void gotoSignMessageTab(QString addr = "");
    /** Show Sign/Verify Message dialog and switch to verify message tab */
    void gotoVerifyMessageTab(QString addr = "");

    /** Show incoming transaction notification for new transactions.

        The new items are those between start and end inclusive, under the given parent item.
    */
    void processNewTransaction(const QModelIndex& parent, int start, int /*end*/);
    /** Encrypt the wallet */
    void encryptWallet();
    /** Backup the wallet */
    void backupWallet();
    /** Change encrypted wallet passphrase */
    void changePassphrase();
    /** Ask for passphrase to unlock wallet temporarily */
    void unlockWallet(bool fAnonymizeOnly=false);
    /** Lock wallet */
    void lockWallet();

    /** Show used sending addresses */
    void usedSendingAddresses();
    /** Show used receiving addresses */
    void usedReceivingAddresses();

    /** Show progress dialog e.g. for rescan */
    void showProgress(const QString &title, int nProgress);

    /** Update selected DASH amount from transactionview */
    void trxAmount(QString amount);
Q_SIGNALS:
    void setPrivacy(bool privacy);
    void transactionClicked();
    void coinsSent();
    /**  Fired when a message should be reported to the user */
    void message(const QString &title, const QString &message, unsigned int style);
    /** The Overview page's, see there */
    void mixingDone(const QString& title, const QString& message, bool& told);
    /** Encryption status of wallet changed */
    void encryptionStatusChanged();
    /** Notify that a new transaction appeared */
    void incomingTransaction(const QString& date, int unit, const CAmount& amount, const QString& type, const QString& address, const QString& label, const QString& walletName);
    /** Notify that the out of sync warning icon has been pressed */
    void outOfSyncWarningClicked();
    /** An empty transaction list's Receive button was clicked */
    void receiveClicked();
    /** The Overview page's link to the page that pays from mixed coins only was clicked */
    void sendMixedClicked();
    /** The Overview page's sky level changed */
    void skyTierChanged(int tier);
};

#endif // BITCOIN_QT_WALLETVIEW_H
