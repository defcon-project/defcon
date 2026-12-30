// Copyright (c) 2011-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QT_SENDCOINSDIALOG_H
#define BITCOIN_QT_SENDCOINSDIALOG_H

#include <qt/clientmodel.h>
#include <qt/walletmodel.h>

#include <QDialog>
#include <QMessageBox>
#include <QMargins>
#include <QPointer>
#include <QShowEvent>
#include <QString>
#include <QTimer>

static const int MAX_SEND_POPUP_ENTRIES = 10;

class CCoinControl;
class SendCoinsEntry;
class SendCoinsRecipient;
enum class SynchronizationState;

namespace Ui {
    class SendCoinsDialog;
}

QT_BEGIN_NAMESPACE
class QUrl;
class QGridLayout;
class QLabel;
class QFile;
class QScrollArea;
class QTimer;
QT_END_NAMESPACE

/** Dialog for sending bitcoins */
class SendCoinsDialog : public QDialog
{
    Q_OBJECT
    friend class AbyssTests; // Presentation-state regression tests, no runtime test hooks.
    friend class WalletTests; // The same for a payment's inputs.

public:
    explicit SendCoinsDialog(bool fCoinJoin = false, QWidget* parent = nullptr);
    ~SendCoinsDialog();

    void setClientModel(ClientModel *clientModel);
    void setModel(WalletModel *model);

    /** Set up the tab chain manually, as Qt messes up the tab chain by default in some cases (issue https://bugreports.qt-project.org/browse/QTBUG-10907).
     */
    QWidget *setupTabChain(QWidget *prev);

    void setAddress(const QString &address);
    void pasteEntry(const SendCoinsRecipient &rv);
    bool handlePaymentRequest(const SendCoinsRecipient &recipient);

public Q_SLOTS:
    void clear();
    void reject() override;
    void accept() override;
    SendCoinsEntry *addEntry();
    void updateTabsAndLabels();
    void setBalance(const interfaces::WalletBalances& balances);

Q_SIGNALS:
    void coinsSent(const uint256& txid);

protected:
    //! Only to catch the theme change: the scroll area's minimum belongs to
    //! the modern theme and has to be handed back when another one takes over.
    void changeEvent(QEvent* event) override;
    //! The column's width and the figures' own size decide how the coin
    //! control figures are arranged in Abyss (arrangeCoinControlFigures).
    bool eventFilter(QObject* watched, QEvent* event) override;
    //! Finds the wallet's page scroll area and places the summary for its room (updateBody).
    void showEvent(QShowEvent* event) override;

private:
    Ui::SendCoinsDialog *ui;
    ClientModel *clientModel;
    WalletModel *model;
    std::unique_ptr<CCoinControl> m_coin_control;
    //! What setBalance() was last given.
    interfaces::WalletBalances m_balances;
    std::unique_ptr<WalletModelTransaction> m_current_transaction;
    bool fNewRecipientAllowed;
    bool send(const QList<SendCoinsRecipient>& recipients, QString& question_string, QString& informative_text, QString& detailed_text);
    //! A payment that the wallet could not prepare without change, made from the fewest mixed coins that cover it and the highest fee, with
    //! change. None if they are not enough, if the user picked the coins, or if the wallet cannot make this one either.
    std::unique_ptr<WalletModelTransaction> prepareMixedWithChange(const QList<SendCoinsRecipient>& recipients);
    //! Whether m_current_transaction is such a payment
    bool m_mixed_with_change{false};
    //! CoinJoin page: says under the amount that mixed coins cannot pay it without change, and what they can make up instead.
    void updateMixedAmountHint();
    //! The payment or the coins have changed: what the line says is taken away at once, and looked up anew shortly after the last change.
    void outdateMixedAmountHint();
    //! When that is looked up next, null on the other page, and how often in a row another thread had the wallet then
    QTimer* m_mixed_amount_timer{nullptr};
    int m_mixed_amount_misses{0};
    //! For a kB: the fee that the page recommends, and the least that the user can set
    CAmount m_recommended_fee{0};
    CAmount m_required_fee{0};
    //! Whether m_current_transaction spends fully mixed coins though others would be enough: the question offers those then
    bool m_others_enough{false};
    //! Whether the user has chosen those at the question
    bool m_not_from_mixed{false};
    bool fFeeMinimized;
    bool fKeepChangeAddress{false};
    //! The setting that keeps the change address of this page's wallet, and with "_used" behind it whether its box was ticked. Empty as
    //! long as the page has no wallet.
    QString m_change_address_key;
    //! Whether the coin control, and with it the change address, is on the page
    bool m_coin_control_shown{false};
    //! The address of somebody else that the user has confirmed for the change, as long as the box stays ticked
    CTxDestination m_foreign_change;
    //! Makes the change of the next payment go where the page says: to the address in the field while its box is ticked and the coin
    //! control is shown, and to a new address of the wallet otherwise. An address of somebody else has to be confirmed; without
    //! `ask` the box is unticked instead of the question. No payment of the page for mixed coins sends its change there: on that page
    //! an address only saves the key that the wallet would take for change, so it counts without the coin control and without a question.
    void updateChangeAddress(bool ask);

    // Process WalletModel::SendCoinsReturn and generate a pair consisting
    // of a message and message flags for use in Q_EMIT message().
    // Additional parameter msgArg can be used via .arg(msgArg).
    void processSendCoinsReturn(const WalletModel::SendCoinsReturn &sendCoinsReturn, const QString &msgArg = QString());
    void minimizeFeeSection(bool fMinimize);
    // Format confirmation message
    bool PrepareSendText(QString& question_string, QString& informative_text, QString& detailed_text);
    //! Writes an unsigned transaction's PSBT to the file and reports whether the whole of it is there.
    bool saveUnsignedTransaction(QFile& file, const char* data, size_t size);
    //! Saves an unsigned transaction's PSBT and ends the send: the form is cleared only if it was saved.
    void concludeUnsigned(QFile& file, const char* data, size_t size);
    //! Ends a send: clears the form unless the send failed, and takes new recipients again.
    void finishSend(bool failed);
    void updateFeeMinimizedLabel();
    void updateCoinControlState();
    //! The Inputs dialog's pay amounts, shared by every Send page (the CoinJoin page too): this page's recipients.
    void setCoinControlPayAmounts();
    //! The selected inputs' figures; with keep_selection (a theme switch only shows) the selection and the shared pay
    //! amounts are left as they were.
    void updateCoinControlLabels(bool keep_selection);
    //! Let the form decide how small this page may become.
    void applyScrollAreaMinimum();
    //! The scroll area's minimum as the form set it, kept for the other themes.
    QSize m_inherited_scroll_minimum{-1, -1};
    void updateThemePresentation();
    void updatePaymentSummary();
    //! What the recipients other than this one get.
    CAmount othersAmount(const SendCoinsEntry* entry) const;
    //! Tells what the others get to each recipient whose fee box was checked for all that they left.
    void updateOthersAmounts();
    QScrollArea* recipientScrollArea() const;
    void ensureRecipientVisible(SendCoinsEntry* entry, bool validation);
    QWidget* m_modern_header{nullptr};
    QWidget* m_modern_body{nullptr};
    QWidget* m_modern_summary{nullptr};
    QScrollArea* m_modern_scroll{nullptr};
    QLabel* m_summary_amount{nullptr};
    QLabel* m_summary_recipients{nullptr};
    QLabel* m_summary_fee{nullptr};
    QLabel* m_summary_balance_name{nullptr};
    QLabel* m_summary_balance{nullptr};
    QMargins m_original_margins;
    int m_original_spacing{0};
    int m_original_scroll_stretch{0};
    bool m_modern_layout{false};
    bool m_presentation_ready{false};
    bool m_updating_presentation{false};
    bool m_coinjoin{false};
    QSize m_original_fee_spacer;
    QSizePolicy m_original_fee_spacer_policy;
    QSize m_original_control_spacer;
    QSizePolicy m_original_control_spacer_policy;
    Qt::ScrollBarPolicy m_original_recipient_scroll_policy{Qt::ScrollBarAsNeeded};
    QSizePolicy m_original_control_policy;
    //! Abyss: the coin control figures in two columns, or one in a narrow column.
    void arrangeCoinControlFigures();
    QGridLayout* m_coin_figures{nullptr};
    //! 0 while the figures are in the form's own row (the classic themes).
    int m_coin_figure_columns{0};
    bool m_arranging_figures{false};
    //! Abyss: below the width the two columns need (bodyBreakpoint) the summary
    //! stands under the recipients, so a narrow window scrolls down only.
    void watchPageArea();
    int bodyBreakpoint() const;
    void updateBody();
    //! Stacked: scrolls the page's scroll area to a recipient's field.
    void ensureVisibleOnPage(QWidget* target);
    //! Stacked: the page's scroll area takes the page's new height.
    void updatePageHeight();
    //! Abyss: a field the keyboard focus comes to from outside the recipients,
    //! or from outside the page's scroll area, is brought into that area's view.
    void followFocus(QWidget* old, QWidget* now);
    //! The wallet's page scroll area (Abyss), whose room decides it.
    QScrollArea* m_page_area{nullptr};
    bool m_body_stacked{false};
    //! A recipient's field added while the page was hidden, for showEvent.
    QPointer<QWidget> m_show_target;

private Q_SLOTS:
    void sendButtonClicked(bool checked);
    void on_buttonChooseFee_clicked();
    void on_buttonMinimizeFee_clicked();
    void removeEntry(SendCoinsEntry* entry);
    void useAvailableBalance(SendCoinsEntry* entry);
    void updateDisplayUnit();
    void coinControlFeatureChanged(bool);
    void coinControlButtonClicked();
    void coinControlChangeChecked(int);
    void coinControlChangeEdited(const QString &);
    void coinControlUpdateLabels();
    void coinControlClipboardQuantity();
    void coinControlClipboardAmount();
    void coinControlClipboardFee();
    void coinControlClipboardAfterFee();
    void coinControlClipboardBytes();
    void coinControlClipboardLowOutput();
    void coinControlClipboardChange();
    void updateFeeSectionControls();
    void updateNumberOfBlocks(int count, const QDateTime& blockDate, const QString& blockHash, double nVerificationProgress, SyncType synctype, SynchronizationState sync_state);
    void updateSmartFeeLabel();
    void keepChangeAddressChanged(bool);

Q_SIGNALS:
    // Fired when a message should be reported to the user
    void message(const QString &title, const QString &message, unsigned int style);
};



class SendConfirmationDialog : public QMessageBox
{
    Q_OBJECT

public:
    SendConfirmationDialog(const QString &title, const QString &text, int secDelay = 0, QWidget *parent = nullptr);
    SendConfirmationDialog(const QString& title, const QString& text, const QString& informative_text = "", const QString& detailed_text = "", int secDelay = 0, const QString& confirmText = "", QWidget* parent = nullptr);
    int exec() override;

private Q_SLOTS:
    void countDown();
    void updateYesButton();

private:
    QAbstractButton *yesButton;
    QTimer countDownTimer;
    int secDelay;
    QString confirmButtonText;
};

#endif // BITCOIN_QT_SENDCOINSDIALOG_H
