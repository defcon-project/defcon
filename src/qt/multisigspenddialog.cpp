// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/multisigspenddialog.h>

#include <core_io.h>
#include <interfaces/node.h>
#include <key_io.h>
#include <node/psbt.h>
#include <node/transaction.h>
#include <pubkey.h>
#include <qt/bitcoinamountfield.h>
#include <qt/bitcoinunits.h>
#include <qt/clientmodel.h>
#include <qt/guiutil.h>
#include <qt/optionsmodel.h>
#include <qt/sendcoinsdialog.h>
#include <qt/walletmodel.h>
#include <rpc/util.h>
#include <script/script.h>
#include <script/standard.h>
#include <streams.h>
#include <util/error.h>
#include <util/strencodings.h>
#include <util/system.h>
#include <util/translation.h>
#include <univalue.h>
#include <version.h>

#include <QApplication>
#include <QAbstractButton>
#include <QCheckBox>
#include <QClipboard>
#include <QFile>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
constexpr int MULTISIG_BROADCAST_CONFIRM_DELAY{3};
constexpr CAmount MULTISIG_FEE_WARNING_ABSOLUTE{COIN / 100}; // 0.01 DFCN
constexpr CAmount MULTISIG_FEE_HARD_LIMIT_ABSOLUTE{COIN};    // 1 DFCN
constexpr int MULTISIG_FEE_WARNING_RATIO{100};               // 1%
constexpr int MULTISIG_FEE_HARD_LIMIT_RATIO{4};              // 25%

//! Multisig signature state of one PSBT input.
struct InputSigStatus {
    bool known{false};     //!< redeem script found and is a standard multisig
    bool finalized{false}; //!< input already carries a final scriptSig
    int required{0};
    std::vector<std::pair<CPubKey, bool>> keys; //!< pubkey, has partial signature
    int have{0};
};

InputSigStatus StatusForInput(const PSBTInput& input, const CScript& fallback_redeem_script)
{
    InputSigStatus status;
    if (!input.final_script_sig.empty()) {
        status.finalized = true;
        status.known = true;
        return status;
    }

    const CScript& redeem_script = !input.redeem_script.empty() ? input.redeem_script : fallback_redeem_script;
    std::vector<std::vector<unsigned char>> solutions;
    if (redeem_script.empty() || Solver(redeem_script, solutions) != TxoutType::MULTISIG) {
        return status;
    }

    status.known = true;
    status.required = solutions.front()[0];
    for (size_t i = 1; i + 1 < solutions.size(); ++i) {
        CPubKey pubkey(solutions[i]);
        const bool have_sig = input.partial_sigs.count(pubkey.GetID()) > 0;
        status.keys.emplace_back(pubkey, have_sig);
        if (have_sig) ++status.have;
    }
    return status;
}

} // namespace

MultisigSpendDialog::MultisigSpendDialog(QWidget* parent, WalletModel* wallet_model, ClientModel* client_model, const MultisigUtil::Entry& entry)
    : QDialog(parent, GUIUtil::dialog_flags),
      m_wallet_model(wallet_model),
      m_client_model(client_model),
      m_entry(entry)
{
    setupUi(/*with_build_stage=*/true);
    refreshAvailableBalance();
}

MultisigSpendDialog::MultisigSpendDialog(QWidget* parent, WalletModel* wallet_model, ClientModel* client_model, const PartiallySignedTransaction& psbtx)
    : QDialog(parent, GUIUtil::dialog_flags),
      m_wallet_model(wallet_model),
      m_client_model(client_model)
{
    setupUi(/*with_build_stage=*/false);
    setPsbt(psbtx);
}

void MultisigSpendDialog::setupUi(bool with_build_stage)
{
    setWindowTitle(with_build_stage ? tr("Spend from Multisig") : tr("Multisig Transaction"));
    resize(920, with_build_stage ? 860 : 700);

    auto* root = new QVBoxLayout(this);

    // Step indicator: the user should always know where they are in the
    // Create -> Collect -> Finalize flow.
    {
        auto* steps_row = new QHBoxLayout();
        const QString step_names[3] = {tr("1. Create"), tr("2. Collect signatures"), tr("3. Finalize & broadcast")};
        for (int i = 0; i < 3; ++i) {
            if (i > 0) steps_row->addWidget(new QLabel(QStringLiteral("→"), this));
            m_step_labels[i] = new QLabel(step_names[i], this);
            steps_row->addWidget(m_step_labels[i]);
        }
        steps_row->addStretch(1);
        root->addLayout(steps_row);
    }

    if (with_build_stage) {
        m_build_group = new QGroupBox(tr("Transaction"), this);
        auto* form = new QFormLayout(m_build_group);

        auto* from_edit = new QLineEdit(m_entry.address, m_build_group);
        from_edit->setReadOnly(true);
        form->addRow(tr("From"), from_edit);

        m_balance_label = new QLabel(m_build_group);
        form->addRow(tr("Available"), m_balance_label);

        m_destination_edit = new QLineEdit(m_build_group);
        m_destination_edit->setPlaceholderText(tr("Destination address"));
        form->addRow(tr("Pay to"), m_destination_edit);

        auto* amount_row = new QHBoxLayout();
        m_amount_field = new BitcoinAmountField(m_build_group);
        if (m_wallet_model && m_wallet_model->getOptionsModel()) {
            m_amount_field->setDisplayUnit(m_wallet_model->getOptionsModel()->getDisplayUnit());
        }
        auto* use_available_button = new QPushButton(tr("Use available balance"), m_build_group);
        amount_row->addWidget(m_amount_field);
        amount_row->addWidget(use_available_button);
        amount_row->addStretch(1);
        form->addRow(tr("Amount"), amount_row);

        m_subtract_fee_checkbox = new QCheckBox(tr("Subtract fee from amount"), m_build_group);
        form->addRow(QString(), m_subtract_fee_checkbox);

        // Pre-flight checks for the selected profile, so problems surface
        // before a transaction is built.
        auto* validation_group = new QGroupBox(tr("Checks"), m_build_group);
        m_validation_layout = new QVBoxLayout(validation_group);
        form->addRow(validation_group);

        m_build_button = new QPushButton(tr("Build transaction"), m_build_group);
        form->addRow(QString(), m_build_button);

        root->addWidget(m_build_group);

        connect(use_available_button, &QPushButton::clicked, this, &MultisigSpendDialog::useAvailableBalance);
        connect(m_build_button, &QPushButton::clicked, this, &MultisigSpendDialog::buildTransaction);
    }

    m_preview_group = new QGroupBox(tr("Transaction preview"), this);
    auto* preview_layout = new QVBoxLayout(m_preview_group);
    m_preview_label = new QLabel(m_preview_group);
    m_preview_label->setWordWrap(true);
    m_preview_label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    preview_layout->addWidget(m_preview_label);
    root->addWidget(m_preview_group);

    m_manage_group = new QGroupBox(tr("Collect signatures"), this);
    auto* manage_layout = new QVBoxLayout(m_manage_group);

    m_progress_label = new QLabel(m_manage_group);
    m_progress_label->setTextFormat(Qt::PlainText); // names cosigners, as a setup file gave them
    m_progress_label->setWordWrap(true);
    manage_layout->addWidget(m_progress_label);

    m_signers_table = new QTableWidget(m_manage_group);
    m_signers_table->setColumnCount(3);
    m_signers_table->setHorizontalHeaderLabels({tr("Cosigner"), tr("Public key"), tr("Signature")});
    m_signers_table->setSelectionMode(QAbstractItemView::NoSelection);
    m_signers_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_signers_table->verticalHeader()->setVisible(false);
    m_signers_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_signers_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_signers_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_signers_table->setMinimumHeight(140);
    manage_layout->addWidget(m_signers_table);

    auto* manage_buttons = new QHBoxLayout();
    m_sign_button = new QPushButton(tr("Sign with this wallet"), m_manage_group);
    m_copy_button = new QPushButton(tr("Copy PSBT"), m_manage_group);
    m_save_button = new QPushButton(tr("Save PSBT…"), m_manage_group);
    m_qr_button = new QPushButton(tr("Show QR…"), m_manage_group);
    m_qr_button->setToolTip(tr("Show the PSBT as a QR code for transfer to another device. Only smaller transactions fit into a QR code."));
    m_merge_button = new QPushButton(tr("Merge signatures"), m_manage_group);
    m_merge_button->setToolTip(tr("Combine a partially signed copy of this transaction received from a cosigner"));
    auto* merge_menu = new QMenu(m_merge_button);
    merge_menu->addAction(tr("From clipboard"), [this] { mergePsbt(/*from_clipboard=*/true); });
    merge_menu->addAction(tr("From file…"), [this] { mergePsbt(/*from_clipboard=*/false); });
    // TODO: enable once a camera/QR-scanner backend exists in the project;
    // adding one is a heavy new dependency, so PSBTs come in via
    // clipboard/file for now (QR is export-only).
    auto* scan_action = merge_menu->addAction(tr("From QR code…"));
    scan_action->setEnabled(false);
    m_merge_button->setMenu(merge_menu);
    manage_buttons->addWidget(m_sign_button);
    manage_buttons->addWidget(m_merge_button);
    manage_buttons->addWidget(m_copy_button);
    manage_buttons->addWidget(m_save_button);
    manage_buttons->addWidget(m_qr_button);
    manage_buttons->addStretch(1);
    manage_layout->addLayout(manage_buttons);

    root->addWidget(m_manage_group, 1);

    m_finalize_group = new QGroupBox(tr("Finalize && broadcast"), this);
    auto* finalize_layout = new QVBoxLayout(m_finalize_group);
    auto* finalize_row = new QHBoxLayout();
    m_broadcast_button = new QPushButton(tr("Finalize and broadcast"), m_finalize_group);
    m_broadcast_button->setToolTip(tr("Combine the collected signatures into a final transaction and send it to the network"));
    finalize_row->addWidget(m_broadcast_button);
    finalize_row->addStretch(1);
    finalize_layout->addLayout(finalize_row);
    auto* txid_row = new QHBoxLayout();
    txid_row->addWidget(new QLabel(tr("Transaction ID"), m_finalize_group));
    m_txid_out = new QLineEdit(m_finalize_group);
    m_txid_out->setReadOnly(true);
    m_txid_out->setPlaceholderText(tr("appears after broadcasting"));
    m_copy_txid_button = new QPushButton(tr("Copy"), m_finalize_group);
    m_copy_txid_button->setEnabled(false);
    txid_row->addWidget(m_txid_out, 1);
    txid_row->addWidget(m_copy_txid_button);
    finalize_layout->addLayout(txid_row);
    root->addWidget(m_finalize_group);

    m_status_label = new QLabel(this);
    // As it is: a file's name in a message is not markup.
    m_status_label->setTextFormat(Qt::PlainText);
    m_status_label->setWordWrap(true);
    m_status_label->setVisible(false);
    root->addWidget(m_status_label);

    auto* bottom = new QHBoxLayout();
    auto* close_button = new QPushButton(tr("Close"), this);
    bottom->addStretch(1);
    bottom->addWidget(close_button);
    root->addLayout(bottom);

    connect(m_sign_button, &QPushButton::clicked, this, &MultisigSpendDialog::signTransaction);
    connect(m_copy_button, &QPushButton::clicked, this, &MultisigSpendDialog::copyPsbt);
    connect(m_save_button, &QPushButton::clicked, this, &MultisigSpendDialog::savePsbt);
    connect(m_qr_button, &QPushButton::clicked, this, &MultisigSpendDialog::showPsbtQr);
    connect(m_broadcast_button, &QPushButton::clicked, this, &MultisigSpendDialog::broadcastTransaction);
    connect(m_copy_txid_button, &QPushButton::clicked, this, &MultisigSpendDialog::copyTxid);
    connect(close_button, &QPushButton::clicked, this, &QDialog::close);

    m_manage_group->setEnabled(false);
    populateValidationPanel();
    updateManageUi();
}

void MultisigSpendDialog::setStatus(const QString& message, bool is_error)
{
    m_status_label->setText(message);
    m_status_label->setStyleSheet(GUIUtil::getThemedStyleQString(is_error ? GUIUtil::ThemedStyle::TS_ERROR : GUIUtil::ThemedStyle::TS_PRIMARY));
    m_status_label->setVisible(true);
}

void MultisigSpendDialog::refreshAvailableBalance()
{
    if (!m_wallet_model || !m_entry.isValid()) return;

    QString spend_error;
    if (!MultisigUtil::IsProfileSpendable(m_entry, spend_error)) {
        if (m_build_button) m_build_button->setEnabled(false);
        setStatus(tr("Cannot spend from this profile: %1").arg(spend_error), true);
        return;
    }

    m_available = 0;
    int utxo_count = 0;
    try {
        UniValue addresses(UniValue::VARR);
        addresses.push_back(m_entry.address.toStdString());
        UniValue params(UniValue::VARR);
        params.push_back(UniValue(MultisigUtil::MIN_SPEND_CONFIRMATIONS));
        params.push_back(UniValue(9999999));
        params.push_back(addresses);
        const UniValue result = m_wallet_model->node().executeRpc("listunspent", params, MultisigUtil::WalletRpcUri(*m_wallet_model));
        for (size_t i = 0; i < result.size(); ++i) {
            m_available += AmountFromValue(find_value(result[i], "amount"));
            ++utxo_count;
        }
    } catch (const std::exception& e) {
        setStatus(tr("Could not query UTXOs: %1").arg(QString::fromStdString(e.what())), true);
        return;
    } catch (const UniValue& obj_error) {
        setStatus(tr("Could not query UTXOs: %1").arg(QString::fromStdString(obj_error.write())), true);
        return;
    }

    const int display_unit = (m_wallet_model && m_wallet_model->getOptionsModel())
        ? m_wallet_model->getOptionsModel()->getDisplayUnit()
        : BitcoinUnits::DASH;
    m_balance_label->setText(tr("%1 in %2 confirmed UTXOs")
        .arg(BitcoinUnits::formatWithUnit(display_unit, m_available))
        .arg(utxo_count));
    if (m_build_button) m_build_button->setEnabled(m_available > 0);
    if (m_available == 0) setStatus(tr("This multisig address has no spendable UTXOs known to the wallet."), true);
}

void MultisigSpendDialog::useAvailableBalance()
{
    m_amount_field->setValue(m_available);
    m_subtract_fee_checkbox->setChecked(true);
}

void MultisigSpendDialog::buildTransaction()
{
    if (!m_wallet_model) return;

    QString spend_error;
    if (!MultisigUtil::IsProfileSpendable(m_entry, spend_error)) {
        setStatus(tr("Cannot spend from this profile: %1").arg(spend_error), true);
        return;
    }

    const QString destination = m_destination_edit->text().trimmed();
    if (!m_wallet_model->validateAddress(destination)) {
        setStatus(tr("The destination address is not valid."), true);
        return;
    }
    if (DecodeDestination(destination.toStdString()) == DecodeDestination(m_entry.address.toStdString())) {
        setStatus(tr("The destination must be different from the source multisig address. Wallet-generated change will still return to the multisig address."), true);
        return;
    }

    bool amount_valid = false;
    const CAmount amount = m_amount_field->value(&amount_valid);
    if (!amount_valid || amount <= 0) {
        setStatus(tr("The amount to pay must be larger than 0."), true);
        return;
    }
    if (amount > m_available) {
        setStatus(tr("The amount exceeds the available balance."), true);
        return;
    }

    try {
        // Spend all UTXOs of the multisig address; change returns to the same
        // address, so cosigners only ever need to verify a single address.
        UniValue inputs(UniValue::VARR);
        {
            UniValue addresses(UniValue::VARR);
            addresses.push_back(m_entry.address.toStdString());
            UniValue params(UniValue::VARR);
            params.push_back(UniValue(MultisigUtil::MIN_SPEND_CONFIRMATIONS));
            params.push_back(UniValue(9999999));
            params.push_back(addresses);
            const UniValue unspent = m_wallet_model->node().executeRpc("listunspent", params, MultisigUtil::WalletRpcUri(*m_wallet_model));
            for (size_t i = 0; i < unspent.size(); ++i) {
                UniValue input(UniValue::VOBJ);
                input.pushKV("txid", find_value(unspent[i], "txid").get_str());
                input.pushKV("vout", find_value(unspent[i], "vout").get_int());
                inputs.push_back(input);
            }
        }
        if (inputs.empty()) {
            setStatus(tr("This multisig address has no spendable UTXOs known to the wallet."), true);
            return;
        }

        UniValue output(UniValue::VOBJ);
        output.pushKV(destination.toStdString(), ValueFromAmount(amount));
        UniValue outputs(UniValue::VARR);
        outputs.push_back(output);

        UniValue options(UniValue::VOBJ);
        options.pushKV("includeWatching", true);
        options.pushKV("changeAddress", m_entry.address.toStdString());
        if (m_subtract_fee_checkbox->isChecked()) {
            UniValue subtract(UniValue::VARR);
            subtract.push_back(UniValue(0));
            options.pushKV("subtractFeeFromOutputs", subtract);
        }

        UniValue params(UniValue::VARR);
        params.push_back(inputs);
        params.push_back(outputs);
        params.push_back(UniValue(0)); // locktime
        params.push_back(options);

        const UniValue result = m_wallet_model->node().executeRpc("walletcreatefundedpsbt", params, MultisigUtil::WalletRpcUri(*m_wallet_model));
        const std::string psbt_base64 = find_value(result, "psbt").get_str();

        PartiallySignedTransaction psbtx;
        std::string decode_error;
        if (!DecodeBase64PSBT(psbtx, psbt_base64, decode_error)) {
            setStatus(tr("Could not decode the created PSBT: %1").arg(QString::fromStdString(decode_error)), true);
            return;
        }

        m_build_group->setEnabled(false);
        setPsbt(psbtx);
        setStatus(tr("Transaction built. Sign it with this wallet, then pass the PSBT to your cosigners until enough signatures are collected."), false);
    } catch (const UniValue& obj_error) {
        QString message = QString::fromStdString(find_value(obj_error, "message").isStr() ? find_value(obj_error, "message").get_str() : obj_error.write());
        if (message.contains(QLatin1String("solving"), Qt::CaseInsensitive)) {
            message += QLatin1Char(' ') + tr("Hint: import the multisig setup (with redeem script) into this wallet so it can estimate the transaction size.");
        }
        setStatus(message, true);
    } catch (const std::exception& e) {
        setStatus(QString::fromStdString(e.what()), true);
    }
}

void MultisigSpendDialog::setPsbt(const PartiallySignedTransaction& psbtx)
{
    m_psbt = psbtx;

    // Let the wallet attach missing UTXO/script metadata so signature progress
    // and fee analysis have full information.
    if (m_wallet_model) {
        bool complete = false;
        m_wallet_model->wallet().fillPSBT(SIGHASH_ALL, false /* sign */, true /* bip32derivs */, nullptr, *m_psbt, complete);
    }

    m_manage_group->setEnabled(true);
    updateManageUi();
}

bool MultisigSpendDialog::transactionComplete() const
{
    if (!m_psbt) return false;
    PartiallySignedTransaction copy = *m_psbt;
    return FinalizePSBT(copy);
}

void MultisigSpendDialog::updateManageUi()
{
    if (!m_psbt) {
        updateStepIndicator(1);
        m_preview_group->setVisible(false);
        m_finalize_group->setVisible(false);
        m_progress_label->setText(tr("No transaction loaded yet."));
        m_signers_table->setRowCount(0);
        m_sign_button->setEnabled(false);
        m_copy_button->setEnabled(false);
        m_save_button->setEnabled(false);
        m_qr_button->setEnabled(false);
        m_merge_button->setEnabled(false);
        m_broadcast_button->setEnabled(false);
        return;
    }

    const int display_unit = (m_wallet_model && m_wallet_model->getOptionsModel())
        ? m_wallet_model->getOptionsModel()->getDisplayUnit()
        : BitcoinUnits::DASH;

    // Signature progress across inputs
    CScript fallback_redeem_script;
    if (m_entry.isValid() && !m_entry.redeem_script_hex.isEmpty() && IsHex(m_entry.redeem_script_hex.toStdString())) {
        const std::vector<unsigned char> script_data = ParseHex(m_entry.redeem_script_hex.toStdString());
        fallback_redeem_script = CScript(script_data.begin(), script_data.end());
    }

    int min_have = -1;
    int required = 0;
    int finalized_inputs = 0;
    int unknown_inputs = 0;
    const InputSigStatus* table_source = nullptr;
    std::vector<InputSigStatus> statuses;
    statuses.reserve(m_psbt->inputs.size());
    for (const PSBTInput& input : m_psbt->inputs) {
        statuses.push_back(StatusForInput(input, fallback_redeem_script));
    }
    for (const InputSigStatus& status : statuses) {
        if (!status.known) { ++unknown_inputs; continue; }
        if (status.finalized) { ++finalized_inputs; continue; }
        required = std::max(required, status.required);
        if (min_have < 0 || status.have < min_have) min_have = status.have;
        if (!table_source) table_source = &status;
    }

    const bool complete = transactionComplete();

    // Human-readable preview: destination / fee / change / required
    // signatures, with "unknown" whenever the PSBT does not carry enough
    // information to tell (never guess).
    {
        QStringList preview_lines;
        const bool change_known = m_entry.isValid();
        CAmount change_total = 0;
        bool has_change_output = false;
        for (const CTxOut& out : m_psbt->tx->vout) {
            CTxDestination dest;
            const bool extracted = ExtractDestination(out.scriptPubKey, dest);
            const QString address = extracted ? QString::fromStdString(EncodeDestination(dest)) : QString();
            if (change_known && address == m_entry.address) {
                change_total += out.nValue;
                has_change_output = true;
                continue;
            }
            preview_lines << tr("Send %1 to %2")
                .arg(BitcoinUnits::formatWithUnit(display_unit, out.nValue))
                .arg(address.isEmpty() ? tr("unknown destination") : address);
        }
        if (change_known) {
            if (has_change_output) {
                preview_lines << tr("Change: %1 (back to the multisig address)")
                    .arg(BitcoinUnits::formatWithUnit(display_unit, change_total));
            }
        } else {
            // Without the profile we cannot tell which output is change.
            preview_lines << tr("Change: unknown (transaction loaded without its multisig profile)");
        }
        const PSBTAnalysis analysis = AnalyzePSBT(*m_psbt);
        preview_lines << (analysis.fee
            ? tr("Fee: %1").arg(BitcoinUnits::formatWithUnit(display_unit, *analysis.fee))
            : tr("Fee: unknown"));
        preview_lines << (required > 0
            ? tr("Required signatures: %1 of %2 cosigners").arg(required).arg(table_source ? int(table_source->keys.size()) : 0)
            : tr("Required signatures: unknown"));
        m_preview_label->setText(preview_lines.join(QLatin1Char('\n')));
        m_preview_group->setVisible(true);
    }

    if (complete) {
        m_progress_label->setText(tr("All required signatures collected — ready to finalize."));
    } else if (table_source) {
        QString text = tr("Signatures: %1 of %2 collected.").arg(min_have < 0 ? 0 : min_have).arg(required);
        if (finalized_inputs > 0) text += QLatin1Char(' ') + tr("(%1 of %2 inputs already finalized)").arg(finalized_inputs).arg(m_psbt->inputs.size());
        // Who is still missing: match the pending input's pubkeys against the
        // profile's cosigner labels. The PSBT reliably tells which *key* has
        // signed (partial_sigs is keyed by pubkey); mapping a key to a person
        // relies on the locally stored labels, so this is best-effort display
        // information, not an authenticated identity.
        QStringList missing;
        for (const auto& [pubkey, have_sig] : table_source->keys) {
            if (!have_sig) {
                const QString hex = QString::fromStdString(HexStr(pubkey));
                missing << (m_entry.isValid() ? MultisigUtil::CosignerDisplayName(m_entry, hex)
                                              : MultisigUtil::ShortenKey(hex));
            }
        }
        if (!missing.isEmpty()) text += QLatin1Char('\n') + tr("Missing: %1").arg(missing.join(QLatin1String(", ")));
        m_progress_label->setText(text);
    } else if (unknown_inputs > 0) {
        m_progress_label->setText(tr("Signature progress is unknown: the transaction inputs are missing multisig redeem script information."));
    } else {
        m_progress_label->setText(tr("Nothing left to sign."));
    }
    m_progress_label->setStyleSheet(GUIUtil::getThemedStyleQString(complete ? GUIUtil::ThemedStyle::TS_SUCCESS : GUIUtil::ThemedStyle::TS_PRIMARY));

    // Per-cosigner table (from the first pending multisig input; all inputs of
    // a single-address spend share the same key set)
    if (table_source) {
        m_signers_table->setRowCount(table_source->keys.size());
        for (size_t row = 0; row < table_source->keys.size(); ++row) {
            const auto& [pubkey, have_sig] = table_source->keys.at(row);
            const QString hex = QString::fromStdString(HexStr(pubkey));
            // Cosigner name comes from the locally stored profile labels; when
            // the profile is unknown only the key itself can be shown.
            const QString cosigner = m_entry.isValid() ? MultisigUtil::CosignerDisplayName(m_entry, hex)
                                                       : QStringLiteral("—");
            m_signers_table->setItem(int(row), 0, new QTableWidgetItem(cosigner));
            m_signers_table->setItem(int(row), 1, new QTableWidgetItem(MultisigUtil::ShortenKey(hex)));
            m_signers_table->setItem(int(row), 2, new QTableWidgetItem(have_sig ? tr("Signed") : tr("Missing")));
        }
        m_signers_table->setVisible(true);
    } else {
        m_signers_table->setRowCount(0);
        m_signers_table->setVisible(!complete);
    }

    const bool can_sign = m_wallet_model && !m_wallet_model->wallet().privateKeysDisabled();
    m_sign_button->setEnabled(!complete && can_sign);
    m_copy_button->setEnabled(true);
    m_save_button->setEnabled(true);
    m_qr_button->setEnabled(true);
    m_merge_button->setEnabled(!complete);
    m_broadcast_button->setEnabled(complete && m_client_model != nullptr);

    m_finalize_group->setVisible(true);
    updateStepIndicator(complete ? 3 : 2);
}

void MultisigSpendDialog::updateStepIndicator(int current_step)
{
    for (int i = 0; i < 3; ++i) {
        QLabel* label = m_step_labels[i];
        if (label == nullptr) continue;
        const int step = i + 1;
        GUIUtil::setFont({label}, step == current_step ? GUIUtil::FontWeight::Bold : GUIUtil::FontWeight::Normal);
        if (step < current_step) {
            label->setStyleSheet(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_SUCCESS));
        } else if (step == current_step) {
            label->setStyleSheet(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_PRIMARY));
        } else {
            label->setStyleSheet(QString());
        }
    }
}

void MultisigSpendDialog::populateValidationPanel()
{
    if (m_validation_layout == nullptr || !m_entry.isValid()) return;

    while (QLayoutItem* item = m_validation_layout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (const MultisigUtil::ValidationCheck& check : MultisigUtil::BuildValidationReport(m_wallet_model, m_entry)) {
        QString icon = QStringLiteral("•");
        GUIUtil::ThemedStyle style = GUIUtil::ThemedStyle::TS_PRIMARY;
        switch (check.state) {
        case MultisigUtil::ValidationCheck::State::OK:
            icon = QStringLiteral("✓");
            style = GUIUtil::ThemedStyle::TS_SUCCESS;
            break;
        case MultisigUtil::ValidationCheck::State::WARN:
            icon = QStringLiteral("!");
            style = GUIUtil::ThemedStyle::TS_WARNING;
            break;
        case MultisigUtil::ValidationCheck::State::FAIL:
            icon = QStringLiteral("✗");
            style = GUIUtil::ThemedStyle::TS_ERROR;
            break;
        case MultisigUtil::ValidationCheck::State::UNKNOWN:
            break;
        }
        QString text = icon + QLatin1Char(' ') + check.text;
        if (!check.detail.isEmpty()) text += QStringLiteral(" — ") + check.detail;
        auto* row = new QLabel(m_validation_layout->parentWidget());
        row->setTextFormat(Qt::PlainText); // can name cosigners
        row->setText(text);
        row->setWordWrap(true);
        row->setStyleSheet(GUIUtil::getThemedStyleQString(style));
        m_validation_layout->addWidget(row);
    }
}

void MultisigSpendDialog::signTransaction()
{
    if (!m_psbt || !m_wallet_model) return;

    WalletModel::UnlockContext ctx(m_wallet_model->requestUnlock());

    bool complete = false;
    int signed_inputs = 0;
    const TransactionError err = MultisigUtil::SignPSBT(*m_wallet_model, *m_psbt, complete, signed_inputs);
    updateManageUi();

    if (err != TransactionError::OK) {
        setStatus(tr("Failed to sign transaction: %1").arg(QString::fromStdString(TransactionErrorString(err).translated)), true);
        return;
    }
    if (complete) {
        setStatus(tr("All required signatures collected. You can broadcast the transaction now."), false);
    } else if (!ctx.isValid()) {
        setStatus(tr("Cannot sign inputs while the wallet is locked."), true);
    } else if (signed_inputs > 0) {
        setStatus(tr("Signed with this wallet's key. Copy or save the PSBT and pass it to the next cosigner."), false);
    } else if (m_wallet_model->wallet().isLocked(/*fForMixing=*/false)) { // locked again meanwhile
        setStatus(tr("Cannot sign inputs while the wallet is locked."), true);
    } else {
        setStatus(tr("This wallet holds none of the missing keys — pass the PSBT to a cosigner instead."), true);
    }
}

void MultisigSpendDialog::copyPsbt()
{
    if (!m_psbt) return;
    CDataStream ssTx(SER_NETWORK, PROTOCOL_VERSION);
    ssTx << *m_psbt;
    GUIUtil::setClipboard(EncodeBase64(ssTx.str()).c_str());
    setStatus(tr("PSBT copied to clipboard. Send it to your cosigner."), false);
}

void MultisigSpendDialog::savePsbt()
{
    if (!m_psbt) return;

    const QString suggested = (m_entry.isValid() && !m_entry.label.isEmpty() ? m_entry.label : tr("multisig")) + QLatin1String(".psbt");
    const QString filename = GUIUtil::getSaveFileName(this,
        tr("Save Transaction Data"), suggested,
        //: Expanded name of the binary PSBT file format. See: BIP 174.
        tr("Partially Signed Transaction (Binary)") + QLatin1String(" (*.psbt)"), nullptr);
    if (filename.isEmpty()) return;

    QFile file(filename);
    savePsbtTo(file);
}

void MultisigSpendDialog::savePsbtTo(QFile& file)
{
    if (!m_psbt) return;
    CDataStream ssTx(SER_NETWORK, PROTOCOL_VERSION);
    ssTx << *m_psbt;
    // Saved only when the whole file is written: the cosigner must not be
    // handed a part of the transaction under a message that it was saved.
    // The stream's own bytes are written, not a copy of them, in their own length.
    if (!GUIUtil::SaveFile(file, reinterpret_cast<const char*>(ssTx.data()), ssTx.size())) {
        setStatus(tr("Could not write file %1.").arg(file.fileName()), true);
        return;
    }
    setStatus(tr("PSBT saved to %1.").arg(file.fileName()), false);
}

void MultisigSpendDialog::showPsbtQr()
{
    if (!m_psbt) return;
    CDataStream ssTx(SER_NETWORK, PROTOCOL_VERSION);
    ssTx << *m_psbt;
    MultisigUtil::ShowQrDialog(this, tr("PSBT as QR code"),
        QString::fromStdString(EncodeBase64(ssTx.str())),
        tr("Scan this with the cosigner's device to transfer the partially signed transaction."));
}

void MultisigSpendDialog::copyTxid()
{
    if (m_txid_out->text().isEmpty()) return;
    GUIUtil::setClipboard(m_txid_out->text());
    setStatus(tr("Transaction ID copied to clipboard."), false);
}

void MultisigSpendDialog::mergePsbt(bool from_clipboard)
{
    if (!m_psbt) return;

    PartiallySignedTransaction incoming;
    std::string decode_error;
    if (from_clipboard) {
        const std::string raw = QApplication::clipboard()->text().toStdString();
        if (!DecodeBase64PSBT(incoming, raw, decode_error)) {
            setStatus(tr("Unable to decode PSBT from clipboard: %1").arg(QString::fromStdString(decode_error)), true);
            return;
        }
    } else {
        const QString filename = GUIUtil::getOpenFileName(this,
            tr("Load Transaction Data"), QString(),
            tr("Partially Signed Transaction (*.psbt)"), nullptr);
        if (filename.isEmpty()) return;
        if (GetFileSize(filename.toLocal8Bit().data(), MAX_FILE_SIZE_PSBT) == MAX_FILE_SIZE_PSBT) {
            setStatus(tr("PSBT file must be smaller than 100 MiB."), true);
            return;
        }
        std::ifstream in{filename.toLocal8Bit().data(), std::ios::binary};
        const std::vector<unsigned char> data{std::istreambuf_iterator<char>{in}, {}};
        if (!DecodeRawPSBT(incoming, MakeByteSpan(data), decode_error)) {
            setStatus(tr("Unable to decode PSBT: %1").arg(QString::fromStdString(decode_error)), true);
            return;
        }
    }

    PartiallySignedTransaction merged;
    const TransactionError err = CombinePSBTs(merged, {*m_psbt, incoming});
    if (err != TransactionError::OK) {
        setStatus(tr("Could not merge: %1 Make sure the cosigner signed the same transaction.").arg(QString::fromStdString(TransactionErrorString(err).translated)), true);
        return;
    }

    setPsbt(merged);
    setStatus(tr("Signatures merged."), false);
}

void MultisigSpendDialog::broadcastTransaction()
{
    if (!m_psbt || !m_client_model) return;

    const PSBTAnalysis analysis = AnalyzePSBT(*m_psbt);
    if (!analysis.error.empty()) {
        setStatus(tr("The transaction could not be analyzed: %1").arg(QString::fromStdString(analysis.error)), true);
        return;
    }
    if (!analysis.fee) {
        setStatus(tr("Broadcast blocked: the exact transaction fee is unknown. Load a PSBT containing complete UTXO information."), true);
        return;
    }
    const CAmount fee = *analysis.fee;
    if (!MoneyRange(fee)) {
        setStatus(tr("Broadcast blocked: the transaction fee is invalid."), true);
        return;
    }

    PartiallySignedTransaction copy = *m_psbt;
    CMutableTransaction mtx;
    if (!FinalizeAndExtractPSBT(copy, mtx)) {
        setStatus(tr("The transaction could not be finalized — signatures are missing or invalid."), true);
        return;
    }

    const CTransactionRef tx = MakeTransactionRef(mtx);
    const int display_unit = (m_wallet_model && m_wallet_model->getOptionsModel())
        ? m_wallet_model->getOptionsModel()->getDisplayUnit()
        : BitcoinUnits::DASH;

    const bool change_known = m_entry.isValid();
    CAmount change_total{0};
    CAmount send_total{0};
    QStringList output_lines;
    for (size_t i = 0; i < tx->vout.size(); ++i) {
        const CTxOut& out = tx->vout.at(i);
        CTxDestination destination;
        const bool extracted = ExtractDestination(out.scriptPubKey, destination);
        const QString address = extracted ? QString::fromStdString(EncodeDestination(destination)) : tr("unknown destination");
        const bool is_change = change_known && extracted && address == m_entry.address;
        if (is_change) {
            change_total += out.nValue;
        } else if (change_known) {
            send_total += out.nValue;
        }
        output_lines << tr("Output %1: %2 to %3%4")
            .arg(i + 1)
            .arg(BitcoinUnits::formatWithUnit(display_unit, out.nValue))
            .arg(address)
            .arg(is_change ? tr(" (change)") : QString());
    }

    const bool hard_absolute_fee = fee > MULTISIG_FEE_HARD_LIMIT_ABSOLUTE;
    const bool hard_ratio_fee = change_known && send_total > 0 && fee > send_total / MULTISIG_FEE_HARD_LIMIT_RATIO;
    if (hard_absolute_fee || hard_ratio_fee) {
        setStatus(tr("Broadcast blocked: fee %1 exceeds the multisig safety limit. Review the selected inputs and outputs, then rebuild the transaction.")
            .arg(BitcoinUnits::formatWithUnit(display_unit, fee)), true);
        return;
    }

    const bool warning_absolute_fee = fee > MULTISIG_FEE_WARNING_ABSOLUTE;
    const bool warning_ratio_fee = change_known && send_total > 0 && fee > send_total / MULTISIG_FEE_WARNING_RATIO;
    if (warning_absolute_fee || warning_ratio_fee) {
        QString warning_text = tr("This transaction pays an unusually high fee of %1.")
            .arg(BitcoinUnits::formatWithUnit(display_unit, fee));
        if (change_known && send_total > 0) {
            const double fee_percent = 100.0 * static_cast<double>(fee) / static_cast<double>(send_total);
            warning_text += QLatin1Char('\n') + tr("The fee is %1% of the amount being sent.").arg(QString::number(fee_percent, 'f', 2));
        }
        warning_text += QLatin1String("\n\n") + tr("Continue only after checking every input and output.");

        QMessageBox warning(QMessageBox::Warning, tr("High multisig transaction fee"), warning_text,
            QMessageBox::Yes | QMessageBox::Cancel, this);
        warning.setDefaultButton(QMessageBox::Cancel);
        warning.button(QMessageBox::Yes)->setText(tr("I understand"));
        if (warning.exec() != QMessageBox::Yes) return;
    }

    if (!change_known) {
        QMessageBox warning(QMessageBox::Warning, tr("Change output cannot be identified"),
            tr("This PSBT was loaded without its multisig profile. The wallet cannot identify which output is change. Review every output in the final confirmation before broadcasting."),
            QMessageBox::Yes | QMessageBox::Cancel, this);
        warning.setDefaultButton(QMessageBox::Cancel);
        warning.button(QMessageBox::Yes)->setText(tr("Review outputs"));
        if (warning.exec() != QMessageBox::Yes) return;
    }

    QStringList summary_lines;
    if (change_known) {
        summary_lines << tr("Send amount: %1").arg(BitcoinUnits::formatWithUnit(display_unit, send_total));
        summary_lines << (change_total > 0
            ? tr("Change: %1 to %2").arg(BitcoinUnits::formatWithUnit(display_unit, change_total), m_entry.address)
            : tr("Change: none"));
    } else {
        summary_lines << tr("Send amount: review individual outputs below");
        summary_lines << tr("Change: unknown");
    }
    summary_lines << tr("Fee: %1").arg(BitcoinUnits::formatWithUnit(display_unit, fee));

    CScript fallback_redeem_script;
    if (m_entry.isValid() && !m_entry.redeem_script_hex.isEmpty() && IsHex(m_entry.redeem_script_hex.toStdString())) {
        const std::vector<unsigned char> script_data = ParseHex(m_entry.redeem_script_hex.toStdString());
        fallback_redeem_script = CScript(script_data.begin(), script_data.end());
    }
    int required_signatures{0};
    int collected_signatures{0};
    for (const PSBTInput& input : m_psbt->inputs) {
        const InputSigStatus status = StatusForInput(input, fallback_redeem_script);
        required_signatures = std::max(required_signatures, status.required);
        collected_signatures = std::max(collected_signatures, status.have);
    }
    if (required_signatures == 0 && m_entry.isValid()) {
        required_signatures = m_entry.required_sigs;
        collected_signatures = m_entry.required_sigs;
    }
    summary_lines << (required_signatures > 0
        ? tr("Signatures: %1 of %2 collected").arg(collected_signatures).arg(required_signatures)
        : tr("Signatures: transaction is complete"));
    summary_lines << tr("Transaction ID: %1").arg(QString::fromStdString(tx->GetHash().GetHex()));
    summary_lines << QString();
    summary_lines << output_lines;

    SendConfirmationDialog confirmation(
        tr("Confirm multisig broadcast"),
        tr("Verify the transaction before broadcasting."),
        summary_lines.join(QLatin1Char('\n')),
        QString(),
        MULTISIG_BROADCAST_CONFIRM_DELAY,
        tr("Broadcast"),
        this);
    if (confirmation.exec() != QMessageBox::Yes) return;

    bilingual_str err_string;
    const TransactionError error = m_client_model->node().broadcastTransaction(tx, DEFAULT_MAX_RAW_TX_FEE_RATE.GetFeePerK(), err_string);
    if (error == TransactionError::OK) {
        m_broadcast_button->setEnabled(false);
        m_sign_button->setEnabled(false);
        m_merge_button->setEnabled(false);
        m_txid_out->setText(QString::fromStdString(tx->GetHash().GetHex()));
        m_copy_txid_button->setEnabled(true);
        updateStepIndicator(3);
        setStatus(tr("Transaction broadcast successfully! Transaction ID: %1").arg(QString::fromStdString(tx->GetHash().GetHex())), false);
    } else {
        setStatus(tr("Transaction broadcast failed: %1").arg(QString::fromStdString(TransactionErrorString(error).translated)), true);
    }
}
