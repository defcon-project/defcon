// Copyright (c) 2011-2019 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QT_SENDCOINSENTRY_H
#define BITCOIN_QT_SENDCOINSENTRY_H

#include <qt/sendcoinsrecipient.h>

#include <optional>

#include <QStackedWidget>

class AmountRowLayout;
class WalletModel;

namespace interfaces {
class Node;
} // namespace interfaces

namespace Ui {
    class SendCoinsEntry;
}

/**
 * A single entry in the dialog for sending bitcoins.
 * Stacked widget, with different UIs for payment requests
 * with a strong payee identity.
 */
class SendCoinsEntry : public QStackedWidget
{
    Q_OBJECT

public:
    explicit SendCoinsEntry(QWidget* parent = nullptr);
    ~SendCoinsEntry();

    void setModel(WalletModel *model);
    bool validate(interfaces::Node& node);
    SendCoinsRecipient getValue();
    /** Read the displayed amount without updating the recipient state. */
    CAmount amount() const;
    /** Presentation targets for scrolling to a new or rejected recipient. */
    QWidget* addressField() const;
    QWidget* validationTarget() const;

    /** Return whether the entry is still empty and unedited */
    bool isClear();

    void setValue(const SendCoinsRecipient &value);
    void setAddress(const QString &address);
    void setAmount(const CAmount &amount);
    /** Send all that the other recipients leave: the fee comes out of the amount then, until this amount or what the others get is changed. */
    void setWholeBalance(const CAmount& amount, const CAmount& others = 0);
    /** Whether that is so now. */
    bool hasWholeBalance() const { return m_fee_box_for.has_value(); }
    /** What the other recipients get now. */
    void setOthersAmount(const CAmount& others);
    /** Say something about the amount under it, or nothing. A link in it whose address is a number of duffs types that amount. */
    void setAmountHint(const QString& html);
    /** What is said may no longer be so: take it away, but keep its room until setAmountHint is called again. */
    void outdateAmountHint();

    /** Reflow the existing controls; never replace their wallet connections. */
    void updateThemePresentation(bool modern);

    /** Set up the tab chain manually, as Qt messes up the tab chain by default in some cases
     *  (issue https://bugreports.qt-project.org/browse/QTBUG-10907).
     */
    QWidget *setupTabChain(QWidget *prev);

    void setFocus();

public Q_SLOTS:
    void clear();

Q_SIGNALS:
    void removeEntry(SendCoinsEntry *entry);
    void useAvailableBalance(SendCoinsEntry* entry);
    void payAmountChanged();
    void subtractFeeFromAmountChanged();
    void addressChanged();

private Q_SLOTS:
    void deleteClicked();
    void useAvailableBalanceClicked();
    void on_payTo_textChanged(const QString &address);
    void on_addressBookButton_clicked();
    void on_pasteButton_clicked();
    void updateDisplayUnit();

protected:
    void changeEvent(QEvent* e) override;

private:
    SendCoinsRecipient recipient;
    Ui::SendCoinsEntry *ui;
    WalletModel *model;
    QWidget* m_modern_content{nullptr};
    //! Abyss: the amount field with the "Use available balance" button.
    AmountRowLayout* m_amount_row{nullptr};
    bool m_modern_layout{false};
    int m_original_subtract_stretch{0};
    //! The amount for which the fee box was checked without the user: the whole balance, or one that was offered instead.
    std::optional<CAmount> m_fee_box_for;
    //! What the other recipients got when that was set.
    CAmount m_fee_box_others{0};
    QString m_amount_hint;

    /** Set required icons for buttons inside the dialog */
    void setButtonIcons();
    bool updateLabel(const QString &address);
};

#endif // BITCOIN_QT_SENDCOINSENTRY_H
