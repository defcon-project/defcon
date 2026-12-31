// Copyright (c) 2011-2020 The Bitcoin Core developers
// Copyright (c) 2014-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#if defined(HAVE_CONFIG_H)
#include <config/bitcoin-config.h>
#endif

#include <qt/sendcoinsdialog.h>
#include <qt/forms/ui_sendcoinsdialog.h>

#include <qt/abyssunits.h>
#include <qt/addresstablemodel.h>
#include <qt/bitcoinunits.h>
#include <qt/clientmodel.h>
#include <qt/coincontroldialog.h>
#include <qt/guiutil.h>
#include <qt/optionsmodel.h>
#include <qt/sendcoinsentry.h>
#include <qt/starfieldwidget.h>

#include <chainparams.h>
#include <interfaces/node.h>
#include <key_io.h>
#include <node/interface_ui.h>
#include <policy/fees.h>
#include <txmempool.h>
#include <validation.h>
#include <wallet/coincontrol.h>
#include <wallet/fees.h>
#include <wallet/wallet.h>
#include <chrono>

#include <algorithm>
#include <array>
#include <memory>
#include <set>
#include <string>
#include <utility>

#include <QElapsedTimer>
#include <QFile>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSettings>
#include <QStyle>
#include <QTextDocument>
#include <QTimer>

#define SEND_CONFIRM_DELAY   3

namespace {
//! How long after the last change the page looks what mixed coins can pay instead, in ms.
constexpr int MIXED_AMOUNT_DELAY{400};

//! Abyss: the summary column's width beside the recipients.
constexpr int ABYSS_SUMMARY_MAX_WIDTH{260};

//! Abyss: the recipients' scroll area. Beside the summary it scrolls the
//! fields on its own, as it always did. With the summary under it (a narrow
//! page, SendCoinsDialog::updateBody) it grows to the fields' whole height for
//! its width, so the wallet's page scroll area is the one that scrolls and the
//! page scrolls down only. It does not hand the fields' least width on to the
//! page: fields wider than the page (a long unbroken word in a label) scroll
//! sideways here, as they always did, and the page and the summary keep the
//! page's width.
class SendFieldsScroll : public QScrollArea
{
public:
    using QScrollArea::QScrollArea;
    void setGrow(bool grow)
    {
        if (grow == m_grow) return;
        m_grow = grow;
        // QWidget::hasHeightForWidth() reads this flag for a widget with no layout.
        QSizePolicy policy = sizePolicy();
        policy.setHeightForWidth(grow);
        setSizePolicy(policy);
        // Grown, the area is as tall as the fields for its whole width, so it
        // never scrolls down on its own: no vertical bar. One shown for a moment
        // (the area shorter than the fields while the page lays out) would stay,
        // since QScrollArea asks the fields' height for the width the bar leaves,
        // where wrapped text can take a line more. Beside the summary, as before.
        setVerticalScrollBarPolicy(grow ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
        updateGeometry();
    }
    int heightForWidth(int width) const override
    {
        if (!m_grow || widget() == nullptr) return QScrollArea::heightForWidth(width);
        const int frame = 2 * frameWidth();
        // Fields wider than this area are laid out at their least width, under
        // the bar they then scroll sideways with.
        const int least = widget()->minimumSizeHint().width();
        const int inner = std::max(width - frame, least);
        const int bar = width - frame < least ? horizontalScrollBar()->sizeHint().height() : 0;
        return frame + bar + (widget()->hasHeightForWidth() ? widget()->heightForWidth(inner) : widget()->sizeHint().height());
    }

protected:
    bool event(QEvent* event) override
    {
        // The fields' size changed (a recipient added, a card grown): hand it on.
        if (event->type() == QEvent::LayoutRequest && m_grow) updateGeometry();
        return QScrollArea::event(event);
    }

private:
    bool m_grow{false};
};
} // namespace

static constexpr std::array confTargets{2, 4, 6, 12, 24, 48, 144, 504, 1008};
int getConfTargetForIndex(int index) {
    if (index+1 > static_cast<int>(confTargets.size())) {
        return confTargets.back();
    }
    if (index < 0) {
        return confTargets[0];
    }
    return confTargets[index];
}
int getIndexForConfTarget(int target) {
    for (unsigned int i = 0; i < confTargets.size(); i++) {
        if (confTargets[i] >= target) {
            return i;
        }
    }
    return confTargets.size() - 1;
}

SendCoinsDialog::SendCoinsDialog(bool _fCoinJoin, QWidget* parent) :
    QDialog(parent, GUIUtil::dialog_flags),
    ui(new Ui::SendCoinsDialog),
    clientModel(nullptr),
    model(nullptr),
    m_coin_control(new CCoinControl),
    fNewRecipientAllowed(true),
    fFeeMinimized(true)
{
    ui->setupUi(this);
    m_coinjoin = _fCoinJoin;

    GUIUtil::setFont({ui->labelCoinControlFeatures,
                      ui->labelCoinControlInsuffFunds,
                      ui->labelCoinControlQuantityText,
                      ui->labelCoinControlBytesText,
                      ui->labelCoinControlAmountText,
                      ui->labelCoinControlLowOutputText,
                      ui->labelCoinControlFeeText,
                      ui->labelCoinControlAfterFeeText,
                      ui->labelCoinControlChangeText,
                      ui->labelFeeHeadline,
                      ui->fallbackFeeWarningLabel
                     }, GUIUtil::FontWeight::Bold);

    GUIUtil::setFont({ui->labelBalance,
                      ui->labelBalanceName,
                     }, GUIUtil::FontWeight::Bold, 14);

    GUIUtil::setFont({ui->labelCoinControlFeatures
                     }, GUIUtil::FontWeight::Bold, 16);

    ui->checkBoxCoinControlChange->setEnabled(!_fCoinJoin);
    GUIUtil::setupAddressWidget(ui->lineEditCoinControlChange, this);

    addEntry();

    GUIUtil::updateFonts();

    connect(ui->addButton, &QPushButton::clicked, this, &SendCoinsDialog::addEntry);
    connect(ui->clearButton, &QPushButton::clicked, this, &SendCoinsDialog::clear);
    connect(qApp, &QApplication::focusChanged, this, &SendCoinsDialog::followFocus);

    // Coin Control
    connect(ui->pushButtonCoinControl, &QPushButton::clicked, this, &SendCoinsDialog::coinControlButtonClicked);
    connect(ui->checkBoxCoinControlChange, &QCheckBox::stateChanged, this, &SendCoinsDialog::coinControlChangeChecked);
    connect(ui->lineEditCoinControlChange, &QValidatedLineEdit::textEdited, this, &SendCoinsDialog::coinControlChangeEdited);

    // Coin Control: clipboard actions
    QAction *clipboardQuantityAction = new QAction(tr("Copy quantity"), this);
    QAction *clipboardAmountAction = new QAction(tr("Copy amount"), this);
    QAction *clipboardFeeAction = new QAction(tr("Copy fee"), this);
    QAction *clipboardAfterFeeAction = new QAction(tr("Copy after fee"), this);
    QAction *clipboardBytesAction = new QAction(tr("Copy bytes"), this);
    QAction *clipboardLowOutputAction = new QAction(tr("Copy dust"), this);
    QAction *clipboardChangeAction = new QAction(tr("Copy change"), this);
    connect(clipboardQuantityAction, &QAction::triggered, this, &SendCoinsDialog::coinControlClipboardQuantity);
    connect(clipboardAmountAction, &QAction::triggered, this, &SendCoinsDialog::coinControlClipboardAmount);
    connect(clipboardFeeAction, &QAction::triggered, this, &SendCoinsDialog::coinControlClipboardFee);
    connect(clipboardAfterFeeAction, &QAction::triggered, this, &SendCoinsDialog::coinControlClipboardAfterFee);
    connect(clipboardBytesAction, &QAction::triggered, this, &SendCoinsDialog::coinControlClipboardBytes);
    connect(clipboardLowOutputAction, &QAction::triggered, this, &SendCoinsDialog::coinControlClipboardLowOutput);
    connect(clipboardChangeAction, &QAction::triggered, this, &SendCoinsDialog::coinControlClipboardChange);
    ui->labelCoinControlQuantity->addAction(clipboardQuantityAction);
    ui->labelCoinControlAmount->addAction(clipboardAmountAction);
    ui->labelCoinControlFee->addAction(clipboardFeeAction);
    ui->labelCoinControlAfterFee->addAction(clipboardAfterFeeAction);
    ui->labelCoinControlBytes->addAction(clipboardBytesAction);
    ui->labelCoinControlLowOutput->addAction(clipboardLowOutputAction);
    ui->labelCoinControlChange->addAction(clipboardChangeAction);

    // init transaction fee section
    QSettings settings;
    if (!settings.contains("fFeeSectionMinimized"))
        settings.setValue("fFeeSectionMinimized", true);
    if (!settings.contains("nFeeRadio") && settings.contains("nTransactionFee") && settings.value("nTransactionFee").toLongLong() > 0) // compatibility
        settings.setValue("nFeeRadio", 1); // custom
    if (!settings.contains("nFeeRadio"))
        settings.setValue("nFeeRadio", 0); // recommended
    if (!settings.contains("nSmartFeeSliderPosition"))
        settings.setValue("nSmartFeeSliderPosition", 0);
    if (!settings.contains("nTransactionFee"))
        settings.setValue("nTransactionFee", (qint64)DEFAULT_PAY_TX_FEE);
    ui->groupFee->setId(ui->radioSmartFee, 0);
    ui->groupFee->setId(ui->radioCustomFee, 1);
    ui->groupFee->button((int)std::max(0, std::min(1, settings.value("nFeeRadio").toInt())))->setChecked(true);
    ui->customFee->SetAllowEmpty(false);
    ui->customFee->setValue(settings.value("nTransactionFee").toLongLong());
    minimizeFeeSection(settings.value("fFeeSectionMinimized").toBool());

    if (_fCoinJoin) {
        ui->sendButton->setText(tr("S&end mixed funds"));
        ui->sendButton->setToolTip(tr("Confirm the %1 send action").arg(QString::fromStdString(gCoinJoinName)));
    } else {
        ui->sendButton->setText(tr("S&end"));
        ui->sendButton->setToolTip(tr("Confirm the send action"));
    }

    m_coin_control->UseCoinJoin(_fCoinJoin);
    if (_fCoinJoin) {
        m_mixed_amount_timer = new QTimer(this);
        m_mixed_amount_timer->setSingleShot(true);
        connect(m_mixed_amount_timer, &QTimer::timeout, this, &SendCoinsDialog::updateMixedAmountHint);
    }

    GUIUtil::ExceptionSafeConnect(ui->sendButton, &QPushButton::clicked, this, &SendCoinsDialog::sendButtonClicked);
    m_presentation_ready = true;
    updateThemePresentation();
}

void SendCoinsDialog::setClientModel(ClientModel *_clientModel)
{
    this->clientModel = _clientModel;

    if (_clientModel) {
        connect(_clientModel, &ClientModel::numBlocksChanged, this, &SendCoinsDialog::updateNumberOfBlocks);
    }
}

void SendCoinsDialog::setModel(WalletModel *_model)
{
    this->model = _model;

    if(_model && _model->getOptionsModel())
    {
        for(int i = 0; i < ui->entries->count(); ++i)
        {
            SendCoinsEntry *entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget());
            if(entry)
            {
                entry->setModel(_model);
            }
        }

        interfaces::WalletBalances balances = _model->wallet().getBalances();
        setBalance(balances);
        connect(_model, &WalletModel::balanceChanged, this, &SendCoinsDialog::setBalance);
        connect(_model->getOptionsModel(), &OptionsModel::displayUnitChanged, this, &SendCoinsDialog::updateDisplayUnit);
        updateDisplayUnit();

        // Coin Control
        connect(_model->getOptionsModel(), &OptionsModel::displayUnitChanged, this, &SendCoinsDialog::coinControlUpdateLabels);
        connect(_model->getOptionsModel(), &OptionsModel::coinControlFeaturesChanged, this, &SendCoinsDialog::coinControlFeatureChanged);
        m_coin_control_shown = _model->getOptionsModel()->getCoinControlFeatures();
        ui->frameCoinControl->setVisible(m_coin_control_shown);
        coinControlUpdateLabels();

        connect(_model->getOptionsModel(), &OptionsModel::keepChangeAddressChanged, this, &SendCoinsDialog::keepChangeAddressChanged);
        fKeepChangeAddress = _model->getOptionsModel()->getKeepChangeAddress();

        QSettings settings;
        // The name is encoded, as QSettings takes a '/' in it for a group. Older versions kept one address for all wallets.
        m_change_address_key = "sCustomChangeAddress_" + QString::fromLatin1(_model->getWalletName().toUtf8().toHex());
        const QVariant kept_address = settings.value(m_change_address_key, settings.value("sCustomChangeAddress"));
        if (fKeepChangeAddress && kept_address.isValid()) {
            ui->lineEditCoinControlChange->setText(kept_address.toString());
            ui->checkBoxCoinControlChange->setChecked(m_coin_control->IsUsingCoinJoin() || settings.value(m_change_address_key + "_used", true).toBool());
        }

        // fee section
        for (const int n : confTargets) {
            ui->confTargetSelector->addItem(tr("%1 (%2 blocks)").arg(GUIUtil::formatNiceTimeOffset(n*Params().GetConsensus().nPowTargetSpacing)).arg(n));
        }
        connect(ui->confTargetSelector, qOverload<int>(&QComboBox::currentIndexChanged), this, &SendCoinsDialog::updateSmartFeeLabel);
        connect(ui->confTargetSelector, qOverload<int>(&QComboBox::currentIndexChanged), this, &SendCoinsDialog::coinControlUpdateLabels);

        connect(ui->groupFee, &QButtonGroup::idClicked, this, &SendCoinsDialog::updateFeeSectionControls);
        connect(ui->groupFee, &QButtonGroup::idClicked, this, &SendCoinsDialog::coinControlUpdateLabels);

        connect(ui->customFee, &BitcoinAmountField::valueChanged, this, &SendCoinsDialog::coinControlUpdateLabels);
        connect(ui->groupFee, &QButtonGroup::idClicked, this, &SendCoinsDialog::updatePaymentSummary);
        connect(ui->customFee, &BitcoinAmountField::valueChanged, this, &SendCoinsDialog::updatePaymentSummary);
        CAmount requiredFee = model->wallet().getRequiredFee(1000);
        m_required_fee = requiredFee;
        ui->customFee->SetMinValue(requiredFee);
        if (ui->customFee->value() < requiredFee) {
            ui->customFee->setValue(requiredFee);
        }
        updateFeeSectionControls();
        updateSmartFeeLabel();

        if (model->wallet().privateKeysDisabled()) {
            ui->sendButton->setText(tr("Cr&eate Unsigned"));
            ui->sendButton->setToolTip(tr("Creates a Partially Signed Blockchain Transaction (PSBT) for use with e.g. an offline %1 wallet, or a PSBT-compatible hardware wallet.").arg(PACKAGE_NAME));
        }

        // set the smartfee-sliders default value (wallets default conf.target or last stored value)
        if (settings.value("nSmartFeeSliderPosition").toInt() != 0) {
            // migrate nSmartFeeSliderPosition to nConfTarget
            // nConfTarget is available since 0.15 (replaced nSmartFeeSliderPosition)
            int nConfirmTarget = 25 - settings.value("nSmartFeeSliderPosition").toInt(); // 25 == old slider range
            settings.setValue("nConfTarget", nConfirmTarget);
            settings.remove("nSmartFeeSliderPosition");
        }
        if (settings.value("nConfTarget").toInt() == 0)
            ui->confTargetSelector->setCurrentIndex(getIndexForConfTarget(model->wallet().getConfirmTarget()));
        else
            ui->confTargetSelector->setCurrentIndex(getIndexForConfTarget(settings.value("nConfTarget").toInt()));
    }
}

SendCoinsDialog::~SendCoinsDialog()
{
    QSettings settings;
    // The page for mixed coins, whose payments have no such change, was filled with the address that was kept at its start, and goes last: it would put that one back.
    if (fKeepChangeAddress && !m_change_address_key.isEmpty() && !m_coin_control->IsUsingCoinJoin()) {
        settings.setValue(m_change_address_key, ui->lineEditCoinControlChange->text());
        settings.setValue(m_change_address_key + "_used", ui->checkBoxCoinControlChange->isChecked());
    }
    settings.setValue("fFeeSectionMinimized", fFeeMinimized);
    settings.setValue("nFeeRadio", ui->groupFee->checkedId());
    settings.setValue("nConfTarget", getConfTargetForIndex(ui->confTargetSelector->currentIndex()));
    settings.setValue("nTransactionFee", (qint64)ui->customFee->value());

    // removeItem leaves the preserved classic action layout parentless in Abyss.
    // Deleting its layout items does not delete the original child widgets.
    if (!ui->horizontalLayout->parent()) delete ui->horizontalLayout;
    delete ui;
}

bool SendCoinsDialog::PrepareSendText(QString& question_string, QString& informative_text, QString& detailed_text)
{
    QList<SendCoinsRecipient> recipients;
    bool valid = true;

    for(int i = 0; i < ui->entries->count(); ++i)
    {
        SendCoinsEntry *entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget());
        if(entry)
        {
            if(entry->validate(model->node()))
            {
                recipients.append(entry->getValue());
            }
            else if (valid)
            {
                ensureRecipientVisible(entry, true);
                valid = false;
            }
        }
    }

    if(!valid || recipients.isEmpty())
    {
        return false;
    }

    fNewRecipientAllowed = false;
    // request unlock only if was locked or unlocked for mixing:
    // this way we let users unlock by walletpassphrase or by menu
    // and make many transactions while unlocking through this dialog
    // will call relock
    WalletModel::EncryptionStatus encStatus = model->getEncryptionStatus();
    if(encStatus == model->Locked || encStatus == model->UnlockedForMixingOnly)
    {
        WalletModel::UnlockContext ctx(model->requestUnlock());
        if(!ctx.isValid())
        {
            // Unlock wallet was cancelled
            fNewRecipientAllowed = true;
            return false;
        }
        return send(recipients, question_string, informative_text, detailed_text);
    } // WalletModel::UnlockContext

    // already unlocked or not encrypted at all
    return send(recipients, question_string, informative_text, detailed_text);
}

std::unique_ptr<WalletModelTransaction> SendCoinsDialog::prepareMixedWithChange(const QList<SendCoinsRecipient>& recipients)
{
    // Not for coins that the user picked, nor where all coins of an address have to go together (-avoidpartialspends)
    if (m_coin_control->HasSelected() || m_coin_control->m_avoid_partial_spends || model->wallet().privateKeysDisabled()) return nullptr;

    // An ordinary payment of a few mixed coins only, as if the user had picked them. Its change goes to a change address of the wallet,
    // as the question says, and not to the one that the user set for the change of ordinary payments.
    CCoinControl coin_control{*m_coin_control};
    coin_control.UseCoinJoin(false);
    coin_control.destChange = CNoDestination();
    coin_control.m_mixed_with_change = true;
    auto payment = std::make_unique<WalletModelTransaction>(recipients);
    QString reason; // not shown: the one that counts is why the payment without change could not be made
    if (model->prepareTransaction(*payment, coin_control, &reason).status != WalletModel::OK) return nullptr;
    // What the question says has to be true of this payment. The coins are fully mixed as the wallet counts them now, and there is a change that the
    // wallet can spend. There is none if the fee took it, and the wallet may not know one at an address that it made for a descriptor of public keys.
    const CTransactionRef& tx = payment->getWtx();
    if (model->wallet().countFullyMixed(tx->vin) != static_cast<int>(tx->vin.size())) return nullptr;
    std::set<CScript> paid;
    for (const SendCoinsRecipient& recipient : recipients) paid.insert(GetScriptForDestination(DecodeDestination(recipient.address.toStdString())));
    const auto change = std::find_if(tx->vout.begin(), tx->vout.end(), [&](const CTxOut& out) { return !paid.count(out.scriptPubKey); });
    if (change == tx->vout.end() || !(model->wallet().txoutIsMine(*change) & ISMINE_SPENDABLE)) return nullptr;
    return payment;
}

bool SendCoinsDialog::send(const QList<SendCoinsRecipient>& recipients, QString& question_string, QString& informative_text, QString& detailed_text)
{
    // prepare transaction for getting txFee earlier
    m_current_transaction = std::make_unique<WalletModelTransaction>(recipients);
    WalletModel::SendCoinsReturn prepareStatus;

    updateCoinControlState();
    m_others_enough = false;
    CCoinControl other_coins{*m_coin_control}; // without the amounts that CoinJoin makes, so without mixed coins
    other_coins.nCoinType = CoinType::ONLY_NONDENOMINATED;

    // Mixed coins are spent without change. If they cannot make the payment so, the question is whether to make it with
    // change, and it says why. Only without that question the reason is a message.
    QString reason;
    prepareStatus = model->prepareTransaction(*m_current_transaction, m_not_from_mixed ? other_coins : *m_coin_control, m_coin_control->IsUsingCoinJoin() ? &reason : nullptr);
    m_mixed_with_change = false;
    if (!reason.isEmpty()) {
        if (auto payment = prepareMixedWithChange(recipients)) {
            m_current_transaction = std::move(payment);
            m_mixed_with_change = true;
            prepareStatus = WalletModel::OK;
        } else {
            Q_EMIT message(tr("Send Coins"), reason, CClientUIInterface::MSG_ERROR);
        }
    }

    // process prepareStatus and on error generate message shown to user
    processSendCoinsReturn(prepareStatus,
        BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), m_current_transaction->getTransactionFee()));

    if(prepareStatus.status != WalletModel::OK) {
        fNewRecipientAllowed = true;
          return false;
    }

    // The question is rich text, the "Show Details" pane under it plain text.
    // A recipient's label and the wallet's name are the user's words (a
    // label can also arrive in a defcon: URI): in the question they are
    // escaped, so that they read as written and cannot add lines or styling
    // of their own to what the user is asked to confirm.
    QStringList formatted;
    QStringList formatted_plain;
    // Asked once: wallets are loaded and unloaded on other threads, and the
    // question and its details have to name the wallet alike.
    const bool multiwallet = model->isMultiwallet();
    const QString wallet_name = model->getWalletName();
    const QList<SendCoinsRecipient> paid = m_current_transaction->getRecipients();
    for (int i = 0; i < paid.size(); ++i)
    {
        const SendCoinsRecipient& rcp = paid.at(i);
        // The amount shown is the one the recipient gets: less than the one entered if the fee is taken out of it.
        const bool fee_subtracted = rcp.amount < recipients.at(i).amount;
        const auto element = [&](bool rich) -> QString {
            const auto users = [rich](const QString& text) { return rich ? GUIUtil::HtmlEscape(text) : text; };
            // generate amount string with wallet name in case of multiwallet
            QString amount = BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), rcp.amount);
            if (multiwallet) {
                amount.append(tr(" from wallet '%1'").arg(users(wallet_name)));
            }
            QString line;
            if (rcp.label.length() > 0) { // label with address
                line = tr("%1 to '%2'").arg(amount, users(rcp.label)) + QString(" (%1)").arg(rcp.address);
            } else {
                line = tr("%1 to %2").arg(amount, rcp.address); // just address
            }
            //: %1 is the amount and its recipient, as in "0.99 DFCN to 'Shop' (address)".
            return fee_subtracted ? tr("%1 (fee subtracted from amount)").arg(line) : line;
        };
        formatted.append(element(true));
        formatted_plain.append(element(false));
    }

    // Limit number of displayed entries
    QStringList formatted_short(formatted);
    if (formatted_short.size() > MAX_SEND_POPUP_ENTRIES) {
        formatted_short.erase(formatted_short.begin() + MAX_SEND_POPUP_ENTRIES, formatted_short.end());
    }

    if (model->wallet().privateKeysDisabled()) {
        question_string.append(tr("Do you want to draft this transaction?"));
    } else {
        question_string.append(tr("Are you sure you want to send?"));
    }
    if (model->wallet().privateKeysDisabled()) {
        question_string.append("<br /><span style='font-size:10pt;'>");
        question_string.append(tr("This will produce a Partially Signed Transaction (PSBT) which you can save or copy and then sign with e.g. an offline %1 wallet, or a PSBT-compatible hardware wallet.").arg(PACKAGE_NAME));
        question_string.append("</span>");
    }
    question_string.append("<br /><br />");
    question_string.append(formatted_short.join("<br />"));
    question_string.append("<br />");

    QString strCoinJoinName = QString::fromStdString(gCoinJoinName);

    if(m_coin_control->IsUsingCoinJoin()) {
        question_string.append(tr("using") + " <b>" + tr("%1 funds only").arg(strCoinJoinName) + "</b>");
        if (m_mixed_with_change) {
            const CTransactionRef& tx = m_current_transaction->getWtx();
            const CAmount change{tx->GetValueOut() - m_current_transaction->getTotalTransactionAmount()};
            question_string.append("<br /><br />" + tr("The wallet could not prepare this payment without change: %1").arg(GUIUtil::HtmlEscape(reason)) + "<br />");
            question_string.append("<span style='" + GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_WARNING) + "'>");
            question_string.append(tr("If you send the amount you entered now, %n mixed coin(s) are spent with change: %1 comes back to a change address of this wallet as unmixed money, and whoever you pay can see it.", "", tx->vin.size())
                .arg(BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), change)));
            question_string.append("</span>");
        }
    } else {
        question_string.append(tr("using") + " <b>" + (m_not_from_mixed ? tr("coins that are not mixed") : tr("any available funds")) + "</b>");
        // Mixed coins are among them, which the user may want to keep for payments of their own.
        const int mixed = model->wallet().countFullyMixed(m_current_transaction->getWtx()->vin);
        if (mixed > 0) {
            question_string.append("<br />");
            question_string.append("<span style='" + GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_WARNING) + "'>");
            question_string.append(tr("This payment spends %n coin(s) that this wallet counts as fully mixed.", "", mixed));
            question_string.append("</span>");
            // Not when the user picked the coins. By the fee of this payment, as the other one is not made yet: if it cannot be made, it says why.
            m_others_enough = !m_coin_control->HasSelected() &&
                              model->wallet().getAvailableBalance(other_coins) >= m_current_transaction->getTotalTransactionAmount() + m_current_transaction->getTransactionFee();
        }
    }

    int messageEntries = formatted.size();
    int displayedEntries = formatted_short.size();

    if (displayedEntries < messageEntries) {
        question_string.append("<br />");
        question_string.append("<span style='" + GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_WARNING) + "'>");
        question_string.append(tr("<b>(%1 of %2 entries displayed)</b>").arg(displayedEntries).arg(messageEntries));
        question_string.append("</span>");
    }

    CAmount txFee = m_current_transaction->getTransactionFee();

    if(txFee > 0)
    {
        // append fee string if a fee is required
        question_string.append("<hr /><b>");
        question_string.append(QString("<b>%1</b>: <span style='%2'>%3</span>").arg(tr("Transaction fee"))
            .arg(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_ERROR))
            .arg(BitcoinUnits::formatHtmlWithUnit(model->getOptionsModel()->getDisplayUnit(), txFee)));

        if (m_coin_control->IsUsingCoinJoin() && !m_mixed_with_change) {
            question_string.append(QString("<br /><span style='font-size:10pt; font-weight:normal;'>%1</span>")
                .arg(tr("(%1 transactions have higher fees usually due to no change output being allowed)").arg(strCoinJoinName)));
        }

        // Where the coins give no change, the fee of a small payment can be more than the payment.
        const CAmount paid{m_current_transaction->getTotalTransactionAmount()};
        if (paid > 0 && txFee > paid / 10) {
            question_string.append(QString("<br /><span style='font-weight:normal; %1'>%2</span>")
                .arg(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_WARNING))
                .arg(tr("The fee is %1% of the amount being sent.").arg(QString::number(100.0 * txFee / paid, 'f', 2)))); // as the multisig window says it
        }
    }

    // Show some additioinal information
    question_string.append("<hr />");
    // append transaction size
    question_string.append(tr("Transaction size: %1").arg(QString::number((double)m_current_transaction->getTransactionSize() / 1000)) + " kB");
    question_string.append("<br />");
    CFeeRate feeRate(txFee, m_current_transaction->getTransactionSize());
    question_string.append(tr("Fee rate: %1").arg(BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), feeRate.GetFeePerK())) + "/kB");

    if (m_coin_control->IsUsingCoinJoin()) {
        // append number of inputs
        question_string.append("<hr />");
        int nInputs = m_current_transaction->getWtx()->vin.size();
        question_string.append(tr("This transaction will consume %n input(s)", "", nInputs));

        // warn about potential privacy issues when spending too many inputs at once
        if (nInputs >= 10 && m_coin_control->IsUsingCoinJoin()) {
            question_string.append("<br />");
            question_string.append("<span style='" + GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_WARNING) + "'>");
            question_string.append(tr("Warning: Using %1 with %2 or more inputs can harm your privacy and is not recommended").arg(strCoinJoinName).arg(10));
            question_string.append("</span> ");
        }
    }

    // add total amount in all subdivision units
    question_string.append("<hr />");
    CAmount totalAmount = m_current_transaction->getTotalTransactionAmount() + txFee;
    QStringList alternativeUnits;
    for (const BitcoinUnits::Unit u : BitcoinUnits::availableUnits())
    {
        if(u != model->getOptionsModel()->getDisplayUnit())
            alternativeUnits.append(BitcoinUnits::formatHtmlWithUnit(u, totalAmount));
    }

    // Show total amount + all alternative units
    question_string.append(QString("<b>%1</b>: <b>%2</b>").arg(tr("Total Amount"))
        .arg(BitcoinUnits::formatHtmlWithUnit(model->getOptionsModel()->getDisplayUnit(), totalAmount)));
    question_string.append(QString("<br /><span style='font-size:10pt; font-weight:normal;'>(=%1)</span>")
        .arg(alternativeUnits.join(" " + tr("or") + " ")));

    if (formatted.size() > 1) {
        informative_text = tr("To review recipient list click \"Show Details…\"");
        detailed_text = formatted_plain.join("\n\n");
    }

    return true;
}

void SendCoinsDialog::sendButtonClicked([[maybe_unused]] bool checked)
{
    if(!model || !model->getOptionsModel())
        return;

    const QString confirmation = model->wallet().privateKeysDisabled() ? tr("Confirm transaction proposal") : tr("Confirm send coins");
    const QString confirmButtonText = model->wallet().privateKeysDisabled() ? tr("Create Unsigned") : tr("Send");
    QMessageBox::StandardButton retval{QMessageBox::NoButton};
    m_not_from_mixed = false;
    while (retval == QMessageBox::NoButton) {
        QString question_string, informative_text, detailed_text;
        if (!PrepareSendText(question_string, informative_text, detailed_text)) return;
        assert(m_current_transaction);
        SendConfirmationDialog confirmationDialog(confirmation, question_string, informative_text, detailed_text, SEND_CONFIRM_DELAY, confirmButtonText, this);
        const QAbstractButton* const others = m_others_enough ? confirmationDialog.addButton(tr("Use other coins"), QMessageBox::ActionRole) : nullptr;
        confirmationDialog.exec();
        if (others != nullptr && confirmationDialog.clickedButton() == others) {
            m_not_from_mixed = true; // made again, and asked again: the fee can be another one
        } else {
            retval = static_cast<QMessageBox::StandardButton>(confirmationDialog.result());
            if (retval == QMessageBox::NoButton) retval = QMessageBox::Cancel;
        }
    }

    if(retval != QMessageBox::Yes)
    {
        fNewRecipientAllowed = true;
        return;
    }

    bool send_failure = false;
    if (model->wallet().privateKeysDisabled()) {
        CMutableTransaction mtx = CMutableTransaction{*(m_current_transaction->getWtx())};
        PartiallySignedTransaction psbtx(mtx);
        bool complete = false;
        const TransactionError err = model->wallet().fillPSBT(SIGHASH_ALL, false /* sign */, true /* bip32derivs */, nullptr, psbtx, complete);
        assert(!complete);
        assert(err == TransactionError::OK);
        // Serialize the PSBT
        CDataStream ssTx(SER_NETWORK, PROTOCOL_VERSION);
        ssTx << psbtx;
        GUIUtil::setClipboard(EncodeBase64(ssTx.str()).c_str());
        QMessageBox msgBox;
        msgBox.setText(tr("Unsigned Transaction", "PSBT copied"));
        msgBox.setInformativeText(tr("The PSBT has been copied to the clipboard. You can also save it."));
        msgBox.setStandardButtons(QMessageBox::Save | QMessageBox::Discard);
        msgBox.setDefaultButton(QMessageBox::Discard);
        switch (msgBox.exec()) {
        case QMessageBox::Save: {
            QString selectedFilter;
            QString fileNameSuggestion = "";
            bool first = true;
            for (const SendCoinsRecipient &rcp : m_current_transaction->getRecipients()) {
                if (!first) {
                    fileNameSuggestion.append(" - ");
                }
                QString labelOrAddress = rcp.label.isEmpty() ? rcp.address : rcp.label;
                QString amount = BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), rcp.amount);
                fileNameSuggestion.append(labelOrAddress + "-" + amount);
                first = false;
            }
            fileNameSuggestion.append(".psbt");
            QString filename = GUIUtil::getSaveFileName(this,
                tr("Save Transaction Data"), fileNameSuggestion,
                //: Expanded name of the binary PSBT file format. See: BIP 174.
                tr("Partially Signed Transaction (Binary)") + QLatin1String(" (*.psbt)"), &selectedFilter);
            if (filename.isEmpty()) {
                return;
            }
            QFile file(filename);
            // The stream's own bytes: no copy of the PSBT lives on while the result is shown.
            concludeUnsigned(file, reinterpret_cast<const char*>(ssTx.data()), ssTx.size());
            return;
        }
        case QMessageBox::Discard:
            break;
        default:
            assert(false);
        }
    } else {
        // now send the prepared transaction
        WalletModel::SendCoinsReturn sendStatus = model->sendCoins(*m_current_transaction, m_coin_control->IsUsingCoinJoin() && !m_mixed_with_change);
        // process sendStatus and on error generate message shown to user
        processSendCoinsReturn(sendStatus);

        if (sendStatus.status == WalletModel::OK) {
            Q_EMIT coinsSent(m_current_transaction->getWtx()->GetHash());
        } else {
            send_failure = true;
        }
    }
    finishSend(send_failure);
}

void SendCoinsDialog::finishSend(bool failed)
{
    if (!failed) {
        accept();
        m_coin_control->UnSelectAll();
        coinControlUpdateLabels();
    }
    fNewRecipientAllowed = true;
    m_current_transaction.reset();
}

bool SendCoinsDialog::saveUnsignedTransaction(QFile& file, const char* data, size_t size)
{
    // Saved only when the whole file is written: the signer must not be
    // handed a part of the transaction under a message that it was saved.
    // The caller's own bytes are written, not a copy of them, in their own length.
    if (!GUIUtil::SaveFile(file, data, size)) {
        Q_EMIT message(tr("Save Transaction Data"), tr("Could not write file %1.").arg(file.fileName()), CClientUIInterface::MSG_ERROR);
        return false;
    }
    Q_EMIT message(tr("PSBT saved"), tr("PSBT saved to disk."), CClientUIInterface::MSG_INFORMATION);
    return true;
}

void SendCoinsDialog::concludeUnsigned(QFile& file, const char* data, size_t size)
{
    // Not saved: the form stays as it is, its recipients and its chosen
    // coins, so that the transaction can be made and saved again.
    finishSend(!saveUnsignedTransaction(file, data, size));
}

void SendCoinsDialog::clear()
{
    m_current_transaction.reset();

    // Clear coin control settings
    m_coin_control->UnSelectAll();
    if (!fKeepChangeAddress) {
        ui->checkBoxCoinControlChange->setChecked(false);
        ui->lineEditCoinControlChange->clear();
    }
    coinControlUpdateLabels();

    // Remove entries until only one left
    while(ui->entries->count())
    {
        ui->entries->takeAt(0)->widget()->deleteLater();
    }
    addEntry();

    updateTabsAndLabels();
}

void SendCoinsDialog::reject()
{
    clear();
}

void SendCoinsDialog::accept()
{
    clear();
}

SendCoinsEntry *SendCoinsDialog::addEntry()
{
    SendCoinsEntry* entry = new SendCoinsEntry(this);
    entry->setModel(model);
    ui->entries->addWidget(entry);
    connect(entry, &SendCoinsEntry::removeEntry, this, &SendCoinsDialog::removeEntry);
    connect(entry, &SendCoinsEntry::useAvailableBalance, this, &SendCoinsDialog::useAvailableBalance);
    connect(entry, &SendCoinsEntry::payAmountChanged, this, &SendCoinsDialog::updateOthersAmounts);
    connect(entry, &SendCoinsEntry::payAmountChanged, this, &SendCoinsDialog::coinControlUpdateLabels);
    connect(entry, &SendCoinsEntry::payAmountChanged, this, &SendCoinsDialog::updatePaymentSummary);
    connect(entry, &SendCoinsEntry::subtractFeeFromAmountChanged, this, &SendCoinsDialog::coinControlUpdateLabels);
    connect(entry, &SendCoinsEntry::addressChanged, this, &SendCoinsDialog::outdateMixedAmountHint);

    // Focus the field, so that entry can start immediately
    entry->clear();
    entry->setFocus();
    if (!m_modern_layout) {
        // Preserve the classic event/scroll order.
        ui->scrollAreaWidgetContents->resize(ui->scrollAreaWidgetContents->sizeHint());
        qApp->processEvents();
        if (QScrollBar* bar = ui->scrollArea->verticalScrollBar()) {
            bar->setSliderPosition(bar->maximum());
        }
    }
    entry->updateThemePresentation(GUIUtil::isModernTheme() && !m_coinjoin);
    updateTabsAndLabels();
    if (m_modern_layout) {
        qApp->processEvents();
        ensureRecipientVisible(entry, false);
    }
    updatePaymentSummary();
    return entry;
}

//! Let the form decide how small this page may become.
//!
//! The recipients live in a QScrollArea, whose whole purpose is to report
//! almost no minimum of its own: scroll rather than grow. That is the right
//! default, and it is why the Send page could be squeezed until the address
//! and amount fields were out of sight while the window happily got smaller.
//! In the modern theme the window is meant to be resized to the wallet rather
//! than the wallet scrolled inside a window too small for it, so the area is
//! asked to stand for what it holds.
//!
//! It has to be recomputed, not set once: a second recipient makes the form
//! taller, and so does switching Coin Control Features on. Nothing is clamped
//! here -- BitcoinGUI holds the window under the screen, and a scroll area
//! given less than it asked for degrades gracefully by doing its own job again.
void SendCoinsDialog::updateThemePresentation()
{
    if (!m_presentation_ready || m_updating_presentation) return;
    QScopedValueRollback<bool> guard(m_updating_presentation, true);
    QWidget* focus = QApplication::focusWidget();
    const bool active_focus = focus && isAncestorOf(focus);
    if (!active_focus) focus = QWidget::focusWidget();
    const bool restore_focus = focus && isAncestorOf(focus) && (active_focus || !focus->isHidden());
    const bool modern = GUIUtil::isModernTheme() && !m_coinjoin;
    setProperty("abyssPaymentPage", modern);
    if (modern != m_modern_layout) {
        if (!m_modern_header) {
            for (QLabel* label : {ui->fallbackFeeWarningLabel, ui->labelSmartFee2, ui->labelCustomFeeWarning}) {
                label->setProperty("abyssOriginalWordWrap", label->wordWrap());
            }
            m_original_margins = ui->verticalLayout->contentsMargins();
            m_original_fee_spacer = ui->verticalSpacerFee->sizeHint();
            m_original_fee_spacer_policy = ui->verticalSpacerFee->sizePolicy();
            m_original_control_spacer = ui->verticalSpacerCoinControl->sizeHint();
            m_original_control_spacer_policy = ui->verticalSpacerCoinControl->sizePolicy();
            m_original_spacing = ui->verticalLayout->spacing();
            m_original_recipient_scroll_policy = ui->scrollArea->verticalScrollBarPolicy();
            m_original_scroll_stretch = ui->verticalLayout->stretch(ui->verticalLayout->indexOf(ui->scrollArea));
            m_original_control_policy = ui->frameCoinControl->sizePolicy();
            // Empty while the figures sit in the form's row, and an empty layout
            // takes no room or spacing in the classic card.
            m_coin_figures = new QGridLayout;
            m_coin_figures->setContentsMargins(0, 0, 0, 10);
            m_coin_figures->setHorizontalSpacing(20);
            m_coin_figures->setVerticalSpacing(14);
            ui->horizontalLayoutCoinControl5->addLayout(m_coin_figures);
            ui->widgetCoinControl->installEventFilter(this);
            m_modern_header = GUIUtil::createPageHeader(this, tr("Send DeFCoN"), tr("Send to one or more recipients."));
            m_modern_body = new QWidget(this);
            auto* body = new QHBoxLayout(m_modern_body);
            body->setContentsMargins(0, 0, 0, 0);
            body->setSpacing(12);
            auto* fields = new QWidget(m_modern_body);
            fields->setObjectName("abyssSendFields");
            auto* left = new QVBoxLayout(fields);
            left->setContentsMargins(0, 0, 0, 0);
            left->setSpacing(12);
            auto* field_scroll = new SendFieldsScroll(m_modern_body);
            m_modern_scroll = field_scroll;
            field_scroll->setObjectName("abyssSendFieldsScroll");
            field_scroll->setFrameShape(QFrame::NoFrame);
            field_scroll->setWidgetResizable(true);
            field_scroll->setWidget(fields);
            field_scroll->viewport()->installEventFilter(this);
            // The fields' least width decides where the summary goes (updateBody).
            fields->installEventFilter(this);
            auto* summary = new QFrame(m_modern_body);
            m_modern_summary = summary;
            summary->setObjectName("abyssSendSummary");
            StarfieldWidget::addGlassCard(summary);
            StarfieldWidget::addGlassCard(ui->frameFee);
            summary->setMinimumWidth(200);
            summary->setMaximumWidth(ABYSS_SUMMARY_MAX_WIDTH);
            auto* right = new QVBoxLayout(summary);
            right->setContentsMargins(16, 16, 16, 16);
            right->setSpacing(12);
            auto* title = new QLabel(tr("Payment summary"), summary);
            title->setWordWrap(true);
            GUIUtil::setFont({title}, GUIUtil::FontWeight::Normal, 16);
            right->addWidget(title);
            m_summary_balance_name = new QLabel(summary);
            m_summary_balance = new QLabel(summary);
            m_summary_balance_name->setWordWrap(true);
            m_summary_balance->setWordWrap(true);
            m_summary_balance->setTextInteractionFlags(ui->labelBalance->textInteractionFlags());
            GUIUtil::setFont({m_summary_balance_name}, GUIUtil::FontWeight::Normal, 12);
            GUIUtil::setFont({m_summary_balance}, GUIUtil::FontWeight::Normal, 14);
            right->addWidget(m_summary_balance_name);
            right->addWidget(m_summary_balance);
            const auto addValue = [&](const QString& caption, const char* name) {
                auto* text = new QLabel(caption, summary);
                text->setWordWrap(true);
                text->setObjectName("abyssSummaryCaption");
                auto* value = new QLabel(summary);
                value->setObjectName(name);
                value->setWordWrap(true);
                GUIUtil::setFont({text}, GUIUtil::FontWeight::Normal, 12);
                GUIUtil::setFont({value}, GUIUtil::FontWeight::Normal, 13);
                right->addWidget(text);
                right->addWidget(value);
                return value;
            };
            m_summary_recipients = addValue(tr("Recipients"), "abyssRecipientCount");
            m_summary_amount = addValue(tr("Amount entered"), "abyssEnteredAmount");
            m_summary_fee = addValue(tr("Fee rate"), "abyssFeeRate");
            auto* note = new QLabel(tr("The final transaction fee is shown in the confirmation dialog."), summary);
            note->setObjectName("abyssSummaryNote");
            note->setWordWrap(true);
            GUIUtil::setFont({note}, GUIUtil::FontWeight::Normal, 12);
            right->addWidget(note);
            right->addWidget(ui->sendButton);
            body->addWidget(field_scroll, 1);
            body->addWidget(summary, 0, Qt::AlignTop);
        }
        auto* left = qobject_cast<QVBoxLayout*>(m_modern_body->findChild<QWidget*>("abyssSendFields")->layout());
        auto* right = qobject_cast<QVBoxLayout*>(m_modern_summary->layout());
        for (QLabel* label : {ui->fallbackFeeWarningLabel, ui->labelSmartFee2, ui->labelCustomFeeWarning}) {
            label->setWordWrap(modern || label->property("abyssOriginalWordWrap").toBool());
        }
        ui->verticalSpacerFee->changeSize(modern ? 0 : m_original_fee_spacer.width(),
            m_original_fee_spacer.height(), m_original_fee_spacer_policy.horizontalPolicy(),
            m_original_fee_spacer_policy.verticalPolicy());
        ui->frameFee->layout()->invalidate();
        ui->verticalSpacerCoinControl->changeSize(modern ? 0 : m_original_control_spacer.width(),
            m_original_control_spacer.height(), m_original_control_spacer_policy.horizontalPolicy(),
            m_original_control_spacer_policy.verticalPolicy());
        ui->frameCoinControl->layout()->invalidate();
        // Recommended/custom controls stack in the narrower Abyss column.
        for (QLayout* part : {static_cast<QLayout*>(ui->verticalLayoutFee4), static_cast<QLayout*>(ui->verticalLayoutFee3),
                 static_cast<QLayout*>(ui->verticalLayoutFee9), static_cast<QLayout*>(ui->verticalLayoutFee8)}) {
            ui->gridLayoutFee->removeItem(part);
            part->setParent(nullptr);
        }
        if (modern) {
            ui->gridLayoutFee->addLayout(ui->verticalLayoutFee4, 0, 0, 1, 2);
            ui->gridLayoutFee->addLayout(ui->verticalLayoutFee3, 1, 0, 1, 2);
            ui->gridLayoutFee->addLayout(ui->verticalLayoutFee9, 2, 0, 1, 2);
            ui->gridLayoutFee->addLayout(ui->verticalLayoutFee8, 3, 0, 1, 2);
        } else {
            ui->gridLayoutFee->addLayout(ui->verticalLayoutFee4, 0, 0);
            ui->gridLayoutFee->addLayout(ui->verticalLayoutFee3, 0, 1);
            ui->gridLayoutFee->addLayout(ui->verticalLayoutFee9, 1, 0);
            ui->gridLayoutFee->addLayout(ui->verticalLayoutFee8, 1, 1);
        }
        if (modern) {
            // Preserve the original action layout, including its spacer/stretch.
            ui->verticalLayout->removeItem(ui->horizontalLayout);
            // Detached while modern; the destructor also owns this case.
            ui->horizontalLayout->setParent(nullptr);
            ui->horizontalLayout->removeWidget(ui->sendButton);
            ui->horizontalLayout->removeWidget(ui->clearButton);
            ui->horizontalLayout->removeWidget(ui->addButton);
            qobject_cast<QHBoxLayout*>(m_modern_header->layout())->addWidget(ui->clearButton);
            // One outer viewport owns scrolling in Abyss. Keeping the original
            // inner viewport here clips growing recipient cards after font changes.
            ui->scrollArea->takeWidget();
            ui->verticalLayout->removeWidget(ui->scrollArea);
            ui->verticalLayout->removeWidget(ui->frameFee);
            ui->verticalLayout->removeWidget(ui->frameCoinControl);
            ui->scrollArea->hide();
            // Coin control first, as in the classic form: it is used often, and
            // under the recipients and the fee it was a scroll away. At its own
            // height -- the form lets it expand, which at the top would push the
            // recipient down by whatever room the column has to spare.
            left->addWidget(ui->frameCoinControl);
            QSizePolicy control_policy = m_original_control_policy;
            control_policy.setVerticalPolicy(QSizePolicy::Fixed);
            ui->frameCoinControl->setSizePolicy(control_policy);
            left->addWidget(ui->scrollAreaWidgetContents);
            ui->scrollAreaWidgetContents->show();
            left->addWidget(ui->addButton, 0, Qt::AlignLeft);
            left->addWidget(ui->frameFee);
            // Abyss pays the recommended fee (owner decision): no chooser.
            ui->frameFee->hide();
            ui->scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            if (ui->sendButton->parentWidget() != m_modern_summary) right->addWidget(ui->sendButton);
            // Mirror the formatted balance without moving the classic labels.
            ui->labelBalanceName->hide();
            ui->labelBalance->hide();
            ui->verticalLayout->insertWidget(0, m_modern_header);
            ui->verticalLayout->insertWidget(1, m_modern_body, 1);
            ui->horizontalLayoutSmartFee->setDirection(QBoxLayout::TopToBottom);
            ui->horizontalLayoutFee1->setDirection(QBoxLayout::TopToBottom);
            ui->horizontalLayoutFee9->setDirection(QBoxLayout::TopToBottom);
            ui->horizontalLayoutFee12->setDirection(QBoxLayout::TopToBottom);
            ui->horizontalLayoutFee13->setDirection(QBoxLayout::TopToBottom);
            ui->verticalLayout->setContentsMargins(16, 16, 16, 16);
            ui->verticalLayout->setSpacing(12);
            m_modern_header->show();
            m_modern_body->show();
        } else {
            // Move the same controls back; never substitute actions or values.
            ui->verticalLayout->removeWidget(m_modern_header);
            ui->verticalLayout->removeWidget(m_modern_body);
            m_modern_header->hide();
            m_modern_body->hide();
            left->removeWidget(ui->frameCoinControl);
            ui->frameCoinControl->setSizePolicy(m_original_control_policy);
            ui->verticalLayout->insertWidget(0, ui->frameCoinControl);
            ui->scrollArea->setVerticalScrollBarPolicy(m_original_recipient_scroll_policy);
            left->removeWidget(ui->scrollAreaWidgetContents);
            ui->scrollArea->setWidget(ui->scrollAreaWidgetContents);
            ui->scrollArea->show();
            left->removeWidget(ui->addButton);
            left->removeWidget(ui->frameFee);
            m_modern_header->layout()->removeWidget(ui->clearButton);
            right->removeWidget(ui->sendButton);
            ui->verticalLayout->insertWidget(1, ui->scrollArea, m_original_scroll_stretch);
            ui->verticalLayout->insertWidget(2, ui->frameFee);
            ui->frameFee->show();
            ui->horizontalLayout->insertWidget(0, ui->sendButton);
            ui->horizontalLayout->insertWidget(1, ui->clearButton);
            ui->horizontalLayout->insertWidget(2, ui->addButton);
            ui->labelBalanceName->show();
            ui->labelBalance->show();
            ui->horizontalLayout->setParent(nullptr);
            ui->verticalLayout->addLayout(ui->horizontalLayout);
            ui->horizontalLayoutSmartFee->setDirection(QBoxLayout::LeftToRight);
            ui->horizontalLayoutFee1->setDirection(QBoxLayout::LeftToRight);
            ui->horizontalLayoutFee9->setDirection(QBoxLayout::LeftToRight);
            ui->horizontalLayoutFee12->setDirection(QBoxLayout::LeftToRight);
            ui->horizontalLayoutFee13->setDirection(QBoxLayout::LeftToRight);
            ui->verticalLayout->setContentsMargins(m_original_margins);
            ui->verticalLayout->setSpacing(m_original_spacing);
        }
        m_modern_layout = modern;
        arrangeCoinControlFigures();
        updateBody();
    }
    for (int i = 0; i < ui->entries->count(); ++i) {
        if (auto* entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget())) {
            entry->updateThemePresentation(modern);
        }
    }
    if (modern) {
        // Dynamic selector properties change after the stylesheet's first polish.
        for (QWidget* part : {static_cast<QWidget*>(ui->frameFee), static_cast<QWidget*>(m_modern_scroll),
                 m_modern_scroll->viewport(), m_modern_scroll->widget(), ui->scrollAreaWidgetContents}) {
            part->style()->unpolish(part);
            part->style()->polish(part);
        }
    }
    setupTabChain(nullptr);
    applyScrollAreaMinimum();
    // The fee follows the theme (Abyss: the recommended fee at the wallet's
    // target), and so do the selected inputs' fee and change; the selection
    // itself stays as it is.
    if (model && model->getOptionsModel()) {
        updateSmartFeeLabel();
        updateCoinControlLabels(/*keep_selection=*/true);
    }
    updatePaymentSummary();
    if (restore_focus && !(modern && (focus == ui->labelBalance || focus == ui->labelBalanceName))
        && focus->parentWidget()->isVisibleTo(this)) {
        // A hidden page also remembers its last input. Resolve only that
        // input's queued reparent-show; intentionally hidden containers stay so.
        if (!active_focus) focus->show();
        focus->setFocus(Qt::OtherFocusReason);
    }
}

//! The coin control figures: the classic form shows its four groups in one
//! row. Abyss's column is narrower, and the groups used to stand one under the
//! other there, seven rows -- which, with the card now above the recipient,
//! would push the recipient down whenever coins are chosen. So two columns
//! where the column has the width for them, one where it has not; the groups
//! keep their order either way. The custom change address follows: its box
//! beside the check box in a wide column, under it in a narrow one. Decided on
//! the width the scroll area shows, which does not depend on the arrangement,
//! so it cannot flip back and forth.
void SendCoinsDialog::arrangeCoinControlFigures()
{
    if (!m_coin_figures || m_arranging_figures) return;
    QScopedValueRollback<bool> guard(m_arranging_figures, true);
    const std::array<QFormLayout*, 4> groups{ui->formLayoutCoinControl1, ui->formLayoutCoinControl2,
                                             ui->formLayoutCoinControl3, ui->formLayoutCoinControl4};
    int columns{0};
    if (m_modern_layout && m_modern_scroll) {
        const auto wider = [](QLayout* a, QLayout* b) { return std::max(a->sizeHint().width(), b->sizeHint().width()); };
        int two = wider(groups[0], groups[2]) + m_coin_figures->horizontalSpacing() + wider(groups[1], groups[3]);
        // The custom change address in one row: the check box, the address box
        // and its note, at the least the layout would give each.
        QBoxLayout* change = ui->horizontalLayoutCoinControl4;
        int change_row = change->contentsMargins().left() + change->contentsMargins().right();
        int shown{0};
        for (QWidget* part : {static_cast<QWidget*>(ui->checkBoxCoinControlChange), static_cast<QWidget*>(ui->lineEditCoinControlChange),
                              static_cast<QWidget*>(ui->labelCoinControlChangeLabel)}) {
            if (part->isHidden()) continue;
            change_row += (shown++ ? change->spacing() : 0) + QWidgetItem(part).minimumSize().width();
        }
        two = std::max(two, change_row);
        const QMargins around = ui->verticalLayoutCoinControl2->contentsMargins() + ui->verticalLayoutCoinControl->contentsMargins() +
                                ui->horizontalLayoutCoinControl5->contentsMargins();
        const int frame = ui->frameCoinControl->width() - ui->frameCoinControl->contentsRect().width();
        const int room = m_modern_scroll->viewport()->width() - frame - around.left() - around.right();
        columns = two <= room ? 2 : 1;
    }
    if (columns == m_coin_figure_columns) return;
    m_coin_figure_columns = columns;
    ui->horizontalLayoutCoinControl4->setDirection(columns == 1 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    for (QFormLayout* group : groups) {
        if (group->parent() == ui->horizontalLayoutCoinControl3) {
            ui->horizontalLayoutCoinControl3->removeItem(group);
        } else {
            m_coin_figures->removeItem(group);
        }
        group->setParent(nullptr);
    }
    for (int i = 0; i < int(groups.size()); ++i) {
        if (columns == 0) {
            // As the form has it: the last group takes the row's spare width.
            ui->horizontalLayoutCoinControl3->addLayout(groups[i], i == 3 ? 1 : 0);
        } else {
            m_coin_figures->addLayout(groups[i], columns == 2 ? i / 2 : i, columns == 2 ? i % 2 : 0);
        }
    }
}

bool SendCoinsDialog::eventFilter(QObject* watched, QEvent* event)
{
    if ((m_modern_scroll && watched == m_modern_scroll->viewport() && event->type() == QEvent::Resize) ||
        (watched == ui->widgetCoinControl && event->type() == QEvent::LayoutRequest)) {
        arrangeCoinControlFigures();
    }
    // The page's room in the wallet's scroll area, or the fields' least width, changed.
    if ((m_page_area && watched == m_page_area->viewport() && event->type() == QEvent::Resize && isVisible()) ||
        (m_modern_scroll && watched == m_modern_scroll->widget() && event->type() == QEvent::LayoutRequest)) {
        updateBody();
    }
    // Stacked, the fields' height is the page's: when they grow or shrink (a
    // card's message replaced), the wallet's scroll area takes the page's new
    // height.
    if (m_modern_scroll && watched == m_modern_scroll->widget() && event->type() == QEvent::LayoutRequest &&
        m_body_stacked && m_page_area && isVisible()) {
        updatePageHeight();
    }
    return QDialog::eventFilter(watched, event);
}

void SendCoinsDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    // A hidden page does not follow the room; it catches up when shown.
    watchPageArea();
    updateBody();
    outdateMixedAmountHint();
    // A recipient added while the page was hidden (a payment request taken on
    // another page) is brought into the page's view now that it has its room.
    if (QWidget* target = m_show_target.data()) {
        m_show_target.clear();
        if (m_body_stacked && m_page_area) ensureVisibleOnPage(target);
    }
}

void SendCoinsDialog::watchPageArea()
{
    QScrollArea* area = nullptr;
    for (QWidget* parent = parentWidget(); parent != nullptr && area == nullptr; parent = parent->parentWidget()) {
        area = qobject_cast<QScrollArea*>(parent);
    }
    if (area == m_page_area) return;
    if (m_page_area) m_page_area->viewport()->removeEventFilter(this);
    m_page_area = area;
    if (m_page_area) m_page_area->viewport()->installEventFilter(this);
}

int SendCoinsDialog::bodyBreakpoint() const
{
    if (!m_modern_scroll || !m_modern_summary || !m_page_area) return 0;
    // The two columns side by side need the page's margins, the fields' least
    // width, the gap and the summary's width beside them -- its most: the
    // fields' scroll area hides their least width from the row, which gives the
    // summary its own width first -- and room for a vertical bar in the fields'
    // scroll area and in the page's: with one on show, the fields still need
    // not scroll sideways.
    const QMargins margins = ui->verticalLayout->contentsMargins();
    const int gap = m_modern_body->layout()->spacing();
    return margins.left() + margins.right() + m_modern_scroll->widget()->minimumSizeHint().width() + gap +
           ABYSS_SUMMARY_MAX_WIDTH + m_modern_scroll->verticalScrollBar()->sizeHint().width() +
           m_page_area->verticalScrollBar()->sizeHint().width();
}

void SendCoinsDialog::updateBody()
{
    if (!m_modern_body || !m_modern_scroll || !m_modern_summary) return;
    // Stacked where the page's room in the wallet's scroll area with no bar is
    // less than the two columns need (that room does not depend on the page's
    // own bar, so the decision cannot feed back); above that, as before.
    const bool stacked = m_modern_layout && m_page_area && m_page_area->maximumViewportSize().width() < bodyBreakpoint();
    if (stacked == m_body_stacked) return;
    m_body_stacked = stacked;
    auto* body = qobject_cast<QBoxLayout*>(m_modern_body->layout());
    body->setDirection(stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    // Stacked, the fields take their height and the summary stands right under
    // them, as wide as the page; the room to spare stays below it.
    body->setStretchFactor(m_modern_scroll, stacked ? 0 : 1);
    body->setStretchFactor(m_modern_summary, stacked ? 1 : 0);
    m_modern_summary->setMaximumWidth(stacked ? QWIDGETSIZE_MAX : ABYSS_SUMMARY_MAX_WIDTH);
    static_cast<SendFieldsScroll*>(m_modern_scroll)->setGrow(stacked);
    body->invalidate();
}

void SendCoinsDialog::updatePaymentSummary()
{
    if (!m_modern_layout || !m_summary_amount) return;
    m_summary_balance_name->setText(ui->labelBalanceName->text());
    m_summary_balance->setText(ui->labelBalance->text());
    CAmount amount{0};
    bool valid{true};
    int count{0};
    for (int i = 0; i < ui->entries->count(); ++i) {
        if (auto* entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget())) {
            if (entry->isHidden()) continue; // Removed entries await deferred deletion.
            ++count;
            const CAmount value = entry->amount();
            if (!MoneyRange(value) || value > MAX_MONEY - amount) valid = false;
            else if (valid) amount += value;
        }
    }
    const int unit = model && model->getOptionsModel() ? model->getOptionsModel()->getDisplayUnit() : BitcoinUnits::DASH;
    m_summary_recipients->setText(QString::number(count));
    m_summary_amount->setText(valid ? BitcoinUnits::formatWithUnit(unit, amount) : QString(QChar(0x2013)));
    // Abyss pays the recommended fee, whatever the hidden chooser holds.
    m_summary_fee->setText(ui->labelSmartFee->text());
}

void SendCoinsDialog::applyScrollAreaMinimum()
{
    if (ui->scrollArea == nullptr || ui->scrollAreaWidgetContents == nullptr) {
        return;
    }
    if (!m_inherited_scroll_minimum.isValid()) {
        m_inherited_scroll_minimum = ui->scrollArea->minimumSize();
    }
    if (m_modern_layout) {
        // The original contents now live directly in the outer viewport.
        // Their layout supplies its scrollable size, including font growth.
        return;
    }
    if (!GUIUtil::isModernTheme()) {
        ui->scrollArea->setMinimumSize(m_inherited_scroll_minimum);
        return;
    }
    if (QLayout* held = ui->scrollAreaWidgetContents->layout()) {
        held->invalidate();
    }
    QSize wanted = ui->scrollAreaWidgetContents->minimumSizeHint().expandedTo(m_inherited_scroll_minimum);
    // The line under an amount can wrap, and the size hint counts one row of it.
    if (QLayout* held = ui->scrollAreaWidgetContents->layout(); held && held->hasHeightForWidth()) {
        wanted.setHeight(std::max(wanted.height(), held->totalHeightForWidth(ui->scrollArea->viewport()->width())));
    }
    // The right-hand actions stay visible while recipients scroll vertically.
    if (ui->scrollArea->minimumSize() != wanted) {
        ui->scrollArea->setMinimumSize(wanted);
    }
}

QScrollArea* SendCoinsDialog::recipientScrollArea() const
{
    return m_modern_layout ? m_modern_scroll : ui->scrollArea;
}

void SendCoinsDialog::ensureRecipientVisible(SendCoinsEntry* entry, bool validation)
{
    if (m_modern_layout) {
        // Refresh the outer viewport's range after a card changes size, before
        // ensureWidgetVisible reads its scrollbar bounds and input geometry.
        ui->entries->invalidate();
        ui->scrollAreaWidgetContents->updateGeometry();
        m_modern_scroll->widget()->layout()->invalidate();
        // The summary's place for the fields as they are now: a payment
        // request's message may have just widened them (pasteEntry).
        updateBody();
        QEvent request(QEvent::LayoutRequest);
        QApplication::sendEvent(m_modern_scroll, &request);
        QWidget* target = validation ? entry->validationTarget() : entry->addressField();
        recipientScrollArea()->ensureWidgetVisible(target);
        // Then the page's scroll area, as followFocus does: stacked, the
        // fields do not scroll on their own and the page does; side by side,
        // in a short window the recipients' own view may stand partly out of
        // the page's. A hidden page has no room in the wallet's scroll area
        // yet (that is another page's): stacked, it does so when shown
        // (showEvent).
        if (!isVisible()) {
            m_show_target = target;
        } else if (m_page_area) {
            ensureVisibleOnPage(target);
        }
    } else {
        recipientScrollArea()->ensureWidgetVisible(entry);
    }
}

void SendCoinsDialog::followFocus(QWidget* old, QWidget* now)
{
    // Abyss: a scroll area brings a field into view on Tab only when the focus
    // moves inside it (QScrollArea::focusNextPrevChild). Focus coming into the
    // recipients from outside them (Tab from the header's Clear button to Add
    // Recipient, Shift+Tab from the summary), or into the Send page from
    // outside the wallet's page scroll area (Tab from the window's controls),
    // is brought into that area's view here: the recipients' first, then the
    // page's, so the page's sees the field where it ends up. This runs as the
    // focus moves, before a scroll area's own Tab step.
    if (!m_modern_layout || !m_modern_scroll || now == nullptr || !isAncestorOf(now)) return;
    // A click gives the focus where the pointer is: nothing moves under it
    // before the button is released.
    if (QGuiApplication::mouseButtons() != Qt::NoButton) return;
    QWidget* recipients = m_modern_scroll->widget();
    if (recipients != nullptr && recipients->isAncestorOf(now) && !(old != nullptr && recipients->isAncestorOf(old))) {
        m_modern_scroll->ensureWidgetVisible(now);
    }
    if (m_page_area != nullptr && !(old != nullptr && m_page_area->isAncestorOf(old))) {
        m_page_area->ensureWidgetVisible(now);
    }
}

void SendCoinsDialog::ensureVisibleOnPage(QWidget* target)
{
    updatePageHeight();
    m_page_area->ensureWidgetVisible(target);
}

void SendCoinsDialog::updatePageHeight()
{
    // The page's scroll area takes the page's new height for its width: each
    // level's cached height for width up to it is refreshed (the layouts'
    // items keep it until their widget's updateGeometry).
    for (QWidget* up = m_modern_scroll; up != nullptr && up != m_page_area->viewport(); up = up->parentWidget()) {
        up->updateGeometry();
        if (up->layout()) up->layout()->invalidate();
    }
    QEvent page_request(QEvent::LayoutRequest);
    QApplication::sendEvent(m_page_area, &page_request);
}

void SendCoinsDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::StyleChange) {
        updateThemePresentation();
        applyScrollAreaMinimum();
    }
}

void SendCoinsDialog::updateTabsAndLabels()
{
    updatePaymentSummary();
    setupTabChain(nullptr);
    coinControlUpdateLabels();
    // A recipient was added or removed: the form is a different height now.
    applyScrollAreaMinimum();
}

void SendCoinsDialog::removeEntry(SendCoinsEntry* entry)
{
    entry->hide();

    // If the last entry is about to be removed add an empty one
    if (ui->entries->count() == 1)
        addEntry();

    entry->deleteLater();

    updateOthersAmounts();
    updateTabsAndLabels();
}

CAmount SendCoinsDialog::othersAmount(const SendCoinsEntry* entry) const
{
    CAmount sum{0};
    for (int i = 0; i < ui->entries->count(); ++i) {
        const auto* other = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget());
        // More than MAX_MONEY there is not, and the sum of many such amounts would not fit.
        if (other && !other->isHidden() && other != entry) sum = std::min(sum + other->amount(), MAX_MONEY);
    }
    return sum;
}

void SendCoinsDialog::updateOthersAmounts()
{
    for (int i = 0; i < ui->entries->count(); ++i) {
        auto* entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget());
        if (entry && !entry->isHidden() && entry->hasWholeBalance()) entry->setOthersAmount(othersAmount(entry));
    }
}

QWidget *SendCoinsDialog::setupTabChain(QWidget *prev)
{
    for(int i = 0; i < ui->entries->count(); ++i)
    {
        SendCoinsEntry *entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget());
        if(entry)
        {
            prev = entry->setupTabChain(prev);
        }
    }
    QWidget::setTabOrder(prev, ui->sendButton);
    QWidget::setTabOrder(ui->sendButton, ui->clearButton);
    QWidget::setTabOrder(ui->clearButton, ui->addButton);
    return ui->addButton;
}

void SendCoinsDialog::setAddress(const QString &address)
{
    SendCoinsEntry *entry = nullptr;
    // Replace the first entry if it is still unused
    if(ui->entries->count() == 1)
    {
        SendCoinsEntry *first = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(0)->widget());
        if(first->isClear())
        {
            entry = first;
        }
    }
    if(!entry)
    {
        entry = addEntry();
    }

    entry->setAddress(address);
}

void SendCoinsDialog::pasteEntry(const SendCoinsRecipient &rv)
{
    if(!fNewRecipientAllowed)
        return;

    SendCoinsEntry *entry = nullptr;
    // Replace the first entry if it is still unused
    if(ui->entries->count() == 1)
    {
        SendCoinsEntry *first = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(0)->widget());
        if(first->isClear())
        {
            entry = first;
        }
    }
    if(!entry)
    {
        entry = addEntry();
    }

    entry->setValue(rv);
    updateTabsAndLabels();
    // Abyss: in view with the request's content (its message may have moved
    // the summary under the fields since addEntry brought the card into view).
    if (m_modern_layout) ensureRecipientVisible(entry, false);
}

bool SendCoinsDialog::handlePaymentRequest(const SendCoinsRecipient &rv)
{
    // Just paste the entry, all pre-checks
    // are done in paymentserver.cpp.
    pasteEntry(rv);
    return true;
}

void SendCoinsDialog::setBalance(const interfaces::WalletBalances& balances)
{
    const CAmount mixed_before = m_balances.anonymized_balance + m_balances.dfcn_scale_anonymized_balance;
    m_balances = balances;
    if (balances.anonymized_balance + balances.dfcn_scale_anonymized_balance != mixed_before) outdateMixedAmountHint();
    if(model && model->getOptionsModel())
    {
        CAmount balance = 0;
        // A descriptor wallet without private keys reports what it watches as its own balance.
        if (model->wallet().privateKeysDisabled() && !model->wallet().isDescriptorWallet()) {
            balance = balances.watch_only_balance;
            ui->labelBalanceName->setText(tr("Watch-only balance:"));
        } else if (m_coin_control->IsUsingCoinJoin()) {
            // The fully mixed coins of all eight amounts (CJ4), as getAvailableBalance spends them.
            balance = balances.anonymized_balance + balances.dfcn_scale_anonymized_balance;
        } else {
            balance = balances.balance;
        }

        ui->labelBalance->setText(BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), balance));
        updatePaymentSummary();
    }
}

void SendCoinsDialog::outdateMixedAmountHint()
{
    if (!m_mixed_amount_timer) return;
    for (int i = 0; i < ui->entries->count(); ++i) {
        if (auto* entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget())) entry->outdateAmountHint();
    }
    m_mixed_amount_timer->start(MIXED_AMOUNT_DELAY);
}

void SendCoinsDialog::updateMixedAmountHint()
{
    // At shutdown the client model is unset, and the wallet model is deleted, before a timer that was already running ends.
    // A hidden page catches up when it is shown.
    if (!clientModel || !model || !model->getOptionsModel() || !isVisible()) return;

    QList<SendCoinsEntry*> entries;
    for (int i = 0; i < ui->entries->count(); ++i) {
        SendCoinsEntry* entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget());
        if (entry && !entry->isHidden()) entries << entry;
    }
    // The fee that the page shows: this asks the node nothing. A field that is just being edited can hold less than what is required. The other one is 0
    // where the wallet has no estimate and makes no payment without one.
    const CAmount fee{ui->radioCustomFee->isChecked() ? std::max(ui->customFee->value(), m_required_fee) : m_recommended_fee};
    // The amounts are those of a payment to one recipient, as in the wallet's message. Picked coins have their own figures above.
    QString hint;
    if (entries.size() == 1 && entries.at(0)->amount() > 0 && fee > 0 && !m_coin_control->HasSelected() && !m_coin_control->m_avoid_partial_spends) {
        const SendCoinsRecipient payment = entries.at(0)->getValue();
        CTxDestination destination{DecodeDestination(payment.address.toStdString())};
        if (!IsValidDestination(destination)) destination = PKHash{}; // none was entered yet
        QElapsedTimer timer;
        timer.start();
        CAmount below{0}, above{0};
        if (!model->wallet().tryGetMixedAmountsInstead({GetScriptForDestination(destination), payment.amount, payment.fSubtractFeeFromAmount}, CFeeRate(fee), below, above)) {
            // Another thread has the wallet, mostly for a moment only. The line stays for that, but not for longer: it may no longer be so.
            if (++m_mixed_amount_misses < 5) {
                m_mixed_amount_timer->start(100);
            } else {
                outdateMixedAmountHint();
            }
            return;
        }
        m_mixed_amount_misses = 0;
        // Coins are also locked and confirmed without a word to this page. So as long as there is an amount it looks again each second, or less often
        // where there are so many coins that this would take more than a fiftieth of the time.
        m_mixed_amount_timer->start(std::max<int>(1000, 50 * timer.elapsed()));

        const auto unit = model->getOptionsModel()->getDisplayUnit();
        QStringList links;
        for (const CAmount amount : {below, above}) {
            if (amount == 0) continue;
            links << QString("<span style='white-space: nowrap;'><a style=\"%1\" href=\"%2\">%3</a></span>").arg(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_COMMAND))
                .arg(amount).arg(GUIUtil::isModernTheme() ? AbyssUnits::format(unit, amount) : BitcoinUnits::formatWithUnit(unit, amount));
        }
        if (!links.isEmpty()) hint = tr("Your mixed coins cannot pay this amount without change. They can make up %1.").arg(links.join(" " + tr("or") + " "));
    }
    for (SendCoinsEntry* entry : entries) entry->setAmountHint(hint);
    // The recipient can be higher or lower now, also because the line has another width.
    ui->entries->invalidate();
    applyScrollAreaMinimum();
}

void SendCoinsDialog::updateDisplayUnit()
{
    // The balance last shown, as on the Overview: the wallet's own could be newer than what the other pages show
    setBalance(m_balances);
    coinControlUpdateLabels();
    ui->customFee->setDisplayUnit(model->getOptionsModel()->getDisplayUnit());
    updateSmartFeeLabel();
    updatePaymentSummary();
}

void SendCoinsDialog::processSendCoinsReturn(const WalletModel::SendCoinsReturn &sendCoinsReturn, const QString &msgArg)
{
    QPair<QString, CClientUIInterface::MessageBoxFlags> msgParams;
    // Default to a warning message, override if error message is needed
    msgParams.second = CClientUIInterface::MSG_WARNING;

    // This comment is specific to SendCoinsDialog usage of WalletModel::SendCoinsReturn.
    // All status values are used only in WalletModel::prepareTransaction()
    switch(sendCoinsReturn.status)
    {
    case WalletModel::InvalidAddress:
        msgParams.first = tr("The recipient address is not valid. Please recheck.");
        break;
    case WalletModel::InvalidAmount:
        msgParams.first = tr("The amount to pay must be larger than 0.");
        break;
    case WalletModel::AmountExceedsBalance:
        msgParams.first = tr("The amount exceeds your balance.");
        break;
    case WalletModel::AmountWithFeeExceedsBalance:
        msgParams.first = tr("The total exceeds your balance when the %1 transaction fee is included.").arg(msgArg);
        break;
    case WalletModel::DuplicateAddress:
        msgParams.first = tr("Duplicate address found: addresses should only be used once each.");
        break;
    case WalletModel::TransactionCreationFailed:
        msgParams.first = tr("Transaction creation failed!");
        msgParams.second = CClientUIInterface::MSG_ERROR;
        break;
    case WalletModel::AbsurdFee:
        msgParams.first = tr("A fee higher than %1 is considered an absurdly high fee.").arg(BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), model->wallet().getMaxTxFee(m_coin_control->IsUsingCoinJoin())));
        break;
    // included to prevent a compiler warning.
    case WalletModel::OK:
    case WalletModel::NotSent:
    default:
        return;
    }

    Q_EMIT message(tr("Send Coins"), msgParams.first, msgParams.second);
}

void SendCoinsDialog::minimizeFeeSection(bool fMinimize)
{
    ui->labelFeeMinimized->setVisible(fMinimize);
    ui->buttonChooseFee  ->setVisible(fMinimize);
    ui->buttonMinimizeFee->setVisible(!fMinimize);
    ui->frameFeeSelection->setVisible(!fMinimize);
    ui->horizontalLayoutSmartFee->setContentsMargins(0, (fMinimize ? 0 : 6), 0, 0);
    fFeeMinimized = fMinimize;
}

void SendCoinsDialog::on_buttonChooseFee_clicked()
{
    minimizeFeeSection(false);
}

void SendCoinsDialog::on_buttonMinimizeFee_clicked()
{
    updateFeeMinimizedLabel();
    minimizeFeeSection(true);
}

void SendCoinsDialog::useAvailableBalance(SendCoinsEntry* entry)
{
    // Include watch-only for wallets without private key
    m_coin_control->fAllowWatchOnly = model->wallet().privateKeysDisabled();

    // Calculate available amount to send.
    const CAmount others = othersAmount(entry);
    const CAmount amount = model->wallet().getAvailableBalance(*m_coin_control) - others;

    if (amount > 0) {
      entry->setWholeBalance(amount, others);
    } else {
      entry->setAmount(0);
    }
}

void SendCoinsDialog::updateFeeSectionControls()
{
    ui->confTargetSelector      ->setEnabled(ui->radioSmartFee->isChecked());
    ui->labelSmartFee           ->setEnabled(ui->radioSmartFee->isChecked());
    ui->labelSmartFee2          ->setEnabled(ui->radioSmartFee->isChecked());
    ui->labelSmartFee3          ->setEnabled(ui->radioSmartFee->isChecked());
    ui->labelFeeEstimation      ->setEnabled(ui->radioSmartFee->isChecked());
    ui->labelCustomFeeWarning   ->setEnabled(ui->radioCustomFee->isChecked());
    ui->labelCustomPerKilobyte  ->setEnabled(ui->radioCustomFee->isChecked());
    ui->customFee               ->setEnabled(ui->radioCustomFee->isChecked());
}

void SendCoinsDialog::updateFeeMinimizedLabel()
{
    if(!model || !model->getOptionsModel())
        return;

    if (ui->radioSmartFee->isChecked() || m_modern_layout)
        ui->labelFeeMinimized->setText(ui->labelSmartFee->text());
    else {
        ui->labelFeeMinimized->setText(BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), ui->customFee->value()) + "/kB");
    }
    updatePaymentSummary();
}

void SendCoinsDialog::updateCoinControlState()
{
    // Abyss shows no fee chooser and pays the recommended fee at the
    // wallet's confirmation target (owner decision); the chooser's saved
    // settings stay as they are, for a classic theme.
    if (ui->radioCustomFee->isChecked() && !m_modern_layout) {
        m_coin_control->m_feerate = CFeeRate(ui->customFee->value());
    } else {
        m_coin_control->m_feerate.reset();
    }
    // Avoid using global defaults when sending money from the GUI
    // Either custom fee will be used or if not selected, the confirmation target from dropdown box
    m_coin_control->m_confirm_target = m_modern_layout ? model->wallet().getConfirmTarget()
                                                       : getConfTargetForIndex(ui->confTargetSelector->currentIndex());
    // Include watch-only for wallets without private key
    m_coin_control->fAllowWatchOnly = model->wallet().privateKeysDisabled();
}

void SendCoinsDialog::updateNumberOfBlocks(int count, const QDateTime& blockDate, const QString& blockHash, double nVerificationProgress, SyncType synctype, SynchronizationState sync_state) {
    // At shutdown the client model is unset, and the wallet model is deleted, before a notification that was already
    // queued gets here.
    if (!clientModel) return;
    if (sync_state == SynchronizationState::POST_INIT) {
        updateSmartFeeLabel();
    }
}

void SendCoinsDialog::updateSmartFeeLabel()
{
    if(!model || !model->getOptionsModel())
        return;
    updateCoinControlState();
    // Explicitly use only fee estimation rate for smart fee labels, on a copy:
    // the page's coin control keeps the rate the Inputs dialog estimates with.
    CCoinControl estimate = *m_coin_control;
    estimate.m_feerate.reset();
    int returned_target;
    FeeReason reason;
    CFeeRate feeRate = CFeeRate(model->wallet().getMinimumFee(1000, estimate, &returned_target, &reason));
    if (std::exchange(m_recommended_fee, feeRate.GetFeePerK()) != feeRate.GetFeePerK() && !ui->radioCustomFee->isChecked()) outdateMixedAmountHint();

    ui->labelSmartFee->setText(BitcoinUnits::formatWithUnit(model->getOptionsModel()->getDisplayUnit(), feeRate.GetFeePerK()) + "/kB");

    if (reason == FeeReason::FALLBACK) {
        ui->labelSmartFee2->show(); // (Smart fee not initialized yet. This usually takes a few blocks...)
        ui->labelFeeEstimation->setText("");
        ui->fallbackFeeWarningLabel->setVisible(true);
    }
    else
    {
        ui->labelSmartFee2->hide();
        ui->labelFeeEstimation->setText(tr("Estimated to begin confirmation within %n block(s).", "", returned_target));
        ui->fallbackFeeWarningLabel->setVisible(false);
    }

    updateFeeMinimizedLabel();
}

// Coin Control: copy label "Quantity" to clipboard
void SendCoinsDialog::coinControlClipboardQuantity()
{
    GUIUtil::setClipboard(ui->labelCoinControlQuantity->text());
}

// Coin Control: copy label "Amount" to clipboard
void SendCoinsDialog::coinControlClipboardAmount()
{
    GUIUtil::setClipboard(ui->labelCoinControlAmount->text().left(ui->labelCoinControlAmount->text().indexOf(" ")));
}

// Coin Control: copy label "Fee" to clipboard
void SendCoinsDialog::coinControlClipboardFee()
{
    GUIUtil::setClipboard(ui->labelCoinControlFee->text().left(ui->labelCoinControlFee->text().indexOf(" ")).replace(ASYMP_UTF8, ""));
}

// Coin Control: copy label "After fee" to clipboard
void SendCoinsDialog::coinControlClipboardAfterFee()
{
    GUIUtil::setClipboard(ui->labelCoinControlAfterFee->text().left(ui->labelCoinControlAfterFee->text().indexOf(" ")).replace(ASYMP_UTF8, ""));
}

// Coin Control: copy label "Bytes" to clipboard
void SendCoinsDialog::coinControlClipboardBytes()
{
    GUIUtil::setClipboard(ui->labelCoinControlBytes->text().replace(ASYMP_UTF8, ""));
}

// Coin Control: copy label "Dust" to clipboard
void SendCoinsDialog::coinControlClipboardLowOutput()
{
    GUIUtil::setClipboard(ui->labelCoinControlLowOutput->text());
}

// Coin Control: copy label "Change" to clipboard
void SendCoinsDialog::coinControlClipboardChange()
{
    GUIUtil::setClipboard(ui->labelCoinControlChange->text().left(ui->labelCoinControlChange->text().indexOf(" ")).replace(ASYMP_UTF8, ""));
}

// Coin Control: settings menu - coin control enabled/disabled by user
void SendCoinsDialog::coinControlFeatureChanged(bool checked)
{
    ui->frameCoinControl->setVisible(checked);
    m_coin_control_shown = checked;

    if (!checked && model) { // coin control features disabled
        m_coin_control = std::make_unique<CCoinControl>(m_coin_control->nCoinType);
    }

    // No question here: the options dialog is still open.
    updateChangeAddress(/*ask=*/false);
    coinControlUpdateLabels();
}

// Coin Control: button inputs -> show actual coin control dialog
void SendCoinsDialog::coinControlButtonClicked()
{
    // The dialog counts with this page's recipients: another page's refresh
    // (the CoinJoin page's, on a theme or unit switch) may have set them last.
    setCoinControlPayAmounts();
    CoinControlDialog dlg(*m_coin_control, model, this);
    dlg.exec();
    coinControlUpdateLabels();
}

// Coin Control: checkbox custom change address
void SendCoinsDialog::coinControlChangeChecked(int state)
{
    if (state == Qt::Unchecked) m_foreign_change = CNoDestination();
    updateChangeAddress(/*ask=*/true);
}

// Coin Control: custom change address changed
void SendCoinsDialog::coinControlChangeEdited(const QString&)
{
    updateChangeAddress(/*ask=*/true);
}

void SendCoinsDialog::updateChangeAddress(bool ask)
{
    const bool chosen{ui->checkBoxCoinControlChange->isChecked()};
    ui->lineEditCoinControlChange->setEnabled(chosen);
    // Default to no change address until verified
    m_coin_control->destChange = CNoDestination();
    if (!chosen || !(m_coin_control_shown || m_coin_control->IsUsingCoinJoin())) {
        // An address in the field is there for later. That it is kept (the option) does not mean that it is used.
        ui->labelCoinControlChangeLabel->clear();
        return;
    }
    if (model && model->getAddressTableModel())
    {
        ui->labelCoinControlChangeLabel->setStyleSheet(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_ERROR));

        const QString text{ui->lineEditCoinControlChange->text()};
        const CTxDestination dest = DecodeDestination(text.toStdString());

        if (text.isEmpty()) // Nothing entered
        {
            ui->labelCoinControlChangeLabel->setText("");
        }
        else if (!IsValidDestination(dest)) // Invalid address
        {
            ui->labelCoinControlChangeLabel->setText(tr("Warning: Invalid DeFCoN address"));
        }
        else // Valid address
        {
            if (!model->wallet().isSpendable(dest)) {
                ui->labelCoinControlChangeLabel->setText(tr("Warning: Unknown change address"));

                if (dest == m_foreign_change || m_coin_control->IsUsingCoinJoin()) { // confirmed already, or no change goes there
                    m_coin_control->destChange = dest;
                    return;
                }
                if (!ask) {
                    ui->checkBoxCoinControlChange->setChecked(false);
                    return;
                }

                // confirmation dialog
                QMessageBox::StandardButton btnRetVal = QMessageBox::question(this, tr("Confirm custom change address"), tr("The address you selected for change is not part of this wallet. Any or all funds in your wallet may be sent to this address. Are you sure?"),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);

                if(btnRetVal == QMessageBox::Yes)
                    m_coin_control->destChange = m_foreign_change = dest;
                else
                {
                    ui->lineEditCoinControlChange->setText("");
                    ui->labelCoinControlChangeLabel->setStyleSheet(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_PRIMARY));
                    ui->labelCoinControlChangeLabel->setText("");
                }
            }
            else // Known change address
            {
                ui->labelCoinControlChangeLabel->setStyleSheet(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_PRIMARY));

                // Query label
                QString associatedLabel = model->getAddressTableModel()->labelForAddress(text);
                if (!associatedLabel.isEmpty())
                    ui->labelCoinControlChangeLabel->setText(associatedLabel);
                else
                    ui->labelCoinControlChangeLabel->setText(tr("(no label)"));

                m_coin_control->destChange = dest;
            }
        }
    }
}

// Coin Control: update labels
void SendCoinsDialog::coinControlUpdateLabels()
{
    updateCoinControlLabels(/*keep_selection=*/false);
}

void SendCoinsDialog::updateCoinControlLabels(bool keep_selection)
{
    if (!model || !model->getOptionsModel())
        return;

    updateCoinControlState();

    // A refresh that only shows (a theme switch) puts the shared pay amounts
    // back afterwards: another page's open Inputs dialog counts with them.
    const QList<CAmount> shared_amounts = CoinControlDialog::payAmounts;
    const bool shared_subtract = CoinControlDialog::fSubtractFeeFromAmount;
    setCoinControlPayAmounts();

    if (m_coin_control->HasSelected())
    {
        // actual coin control calculation; a theme switch only shows: inputs
        // spent meanwhile are unselected (with a warning) by the user's own
        // changes only
        CoinControlDialog::updateLabels(*m_coin_control, model, this, /*unselect_spent=*/!keep_selection);

        // show coin control stats
        ui->labelCoinControlAutomaticallySelected->hide();
        ui->widgetCoinControl->show();
    }
    else
    {
        // hide coin control stats
        ui->labelCoinControlAutomaticallySelected->show();
        ui->widgetCoinControl->hide();
        ui->labelCoinControlInsuffFunds->hide();
    }

    if (keep_selection) {
        CoinControlDialog::payAmounts = shared_amounts;
        CoinControlDialog::fSubtractFeeFromAmount = shared_subtract;
    }
    outdateMixedAmountHint();
}

// Coin Control: the pay amounts the Inputs dialog counts with
void SendCoinsDialog::setCoinControlPayAmounts()
{
    // set pay amounts
    CoinControlDialog::payAmounts.clear();
    CoinControlDialog::fSubtractFeeFromAmount = false;

    for(int i = 0; i < ui->entries->count(); ++i)
    {
        SendCoinsEntry *entry = qobject_cast<SendCoinsEntry*>(ui->entries->itemAt(i)->widget());
        if(entry && !entry->isHidden())
        {
            SendCoinsRecipient rcp = entry->getValue();
            CoinControlDialog::payAmounts.append(rcp.amount);
            if (rcp.fSubtractFeeFromAmount)
                CoinControlDialog::fSubtractFeeFromAmount = true;
        }
    }
}

// Settings menu - keep change address enabled/disabled by user
void SendCoinsDialog::keepChangeAddressChanged(bool checked)
{
    fKeepChangeAddress = checked;
}

SendConfirmationDialog::SendConfirmationDialog(const QString& title, const QString& text, const QString& informative_text, const QString& detailed_text, int _secDelay, const QString& _confirmButtonText, QWidget* parent)
    : QMessageBox(parent), secDelay(_secDelay), confirmButtonText(_confirmButtonText)
{
    GUIUtil::updateFonts();
    setIcon(QMessageBox::Question);
    setWindowTitle(title); // On macOS, the window title is ignored (as required by the macOS Guidelines).
    setText(text);
    setInformativeText(informative_text);
    setDetailedText(detailed_text);
    setStandardButtons(QMessageBox::Yes | QMessageBox::Cancel);
    setDefaultButton(QMessageBox::Cancel);
    yesButton = button(QMessageBox::Yes);
    if (confirmButtonText.isEmpty()) {
        confirmButtonText = yesButton->text();
    }
    updateYesButton();
    connect(&countDownTimer, &QTimer::timeout, this, &SendConfirmationDialog::countDown);
}

int SendConfirmationDialog::exec()
{
    updateYesButton();
    countDownTimer.start(1s);
    return QMessageBox::exec();
}

void SendConfirmationDialog::countDown()
{
    secDelay--;
    updateYesButton();

    if(secDelay <= 0)
    {
        countDownTimer.stop();
    }
}

void SendConfirmationDialog::updateYesButton()
{
    if(secDelay > 0)
    {
        yesButton->setEnabled(false);
        yesButton->setText(confirmButtonText + " (" + QString::number(secDelay) + ")");
    }
    else
    {
        yesButton->setEnabled(true);
        yesButton->setText(confirmButtonText);
    }
}
