// Copyright (c) 2016-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/masternodelist.h>
#include <qt/forms/ui_masternodelist.h>

#include <evo/deterministicmns.h>
#include <qt/clientmodel.h>
#include <clientversion.h>
#include <coins.h>
#include <qt/guiutil.h>
#include <netbase.h>
#include <qt/walletmodel.h>

#include <univalue.h>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

#include <QMessageBox>
#include <QSettings>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QTableWidgetItem>
#include <QtGui/QClipboard>

template <typename T>
class CMasternodeListWidgetItem : public QTableWidgetItem
{
    T itemData;

public:
    explicit CMasternodeListWidgetItem(const QString& text, const T& data, int type = Type) :
        QTableWidgetItem(text, type),
        itemData(data) {}

    bool operator<(const QTableWidgetItem& other) const override
    {
        return itemData < ((CMasternodeListWidgetItem*)&other)->itemData;
    }
};

MasternodeList::MasternodeList(QWidget* parent) :
    QWidget(parent),
    ui(new Ui::MasternodeList)
{
    ui->setupUi(this);

    GUIUtil::setFont({ui->label_count_2,
                      ui->countLabelDIP3
                     }, GUIUtil::FontWeight::Bold, 14);
    GUIUtil::setFont({ui->label_filter_2}, GUIUtil::FontWeight::Normal, 15);

    int columnAddressWidth = 200;
    int columnTypeWidth = 160;
    int columnStatusWidth = 80;
    int columnPoSeScoreWidth = 80;
    int columnRegisteredWidth = 80;
    int columnLastPaidWidth = 80;
    int columnNextPaymentWidth = 100;
    int columnPayeeWidth = 130;
    int columnOperatorRewardWidth = 130;
    int columnCollateralWidth = 130;
    int columnOwnerWidth = 130;
    int columnVotingWidth = 130;

    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_SERVICE, columnAddressWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_TYPE, columnTypeWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_STATUS, columnStatusWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_POSE, columnPoSeScoreWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_REGISTERED, columnRegisteredWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_LAST_PAYMENT, columnLastPaidWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_NEXT_PAYMENT, columnNextPaymentWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_PAYOUT_ADDRESS, columnPayeeWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_OPERATOR_REWARD, columnOperatorRewardWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_COLLATERAL_ADDRESS, columnCollateralWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_OWNER_ADDRESS, columnOwnerWidth);
    ui->tableWidgetMasternodesDIP3->setColumnWidth(COLUMN_VOTING_ADDRESS, columnVotingWidth);

    // dummy column for proTxHash
    ui->tableWidgetMasternodesDIP3->insertColumn(COLUMN_PROTX_HASH);
    ui->tableWidgetMasternodesDIP3->setColumnHidden(COLUMN_PROTX_HASH, true);

    ui->tableWidgetMasternodesDIP3->setContextMenuPolicy(Qt::CustomContextMenu);
    ui->tableWidgetMasternodesDIP3->verticalHeader()->setVisible(false);

    ui->checkBoxMyMasternodesOnly->setEnabled(false);

    // Restore the column choice without letting the restore look like a click:
    // the slot is auto-connected by name and would write back the value it just
    // read and ask for a filter refresh before the list exists.
    {
        QSettings settings;
        const bool essentialOnly = settings.value("fMasternodeEssentialInfoOnly", false).toBool();
        const QSignalBlocker blocker(ui->checkBoxEssentialInfoOnly);
        ui->checkBoxEssentialInfoOnly->setChecked(essentialOnly);
    }

    // Column widths, order and the sort choice come back the way the peers
    // table's do. A restore that fails -- a layout saved with a different
    // column count -- leaves the defaults set above in place. The restore runs
    // before the visibility pass so the toggle, not an old session, decides
    // which columns show; and the dummy column stays hidden whatever was saved.
    {
        QSettings settings;
        QHeaderView* header = ui->tableWidgetMasternodesDIP3->horizontalHeader();
        header->restoreState(settings.value("MasternodeListHeaderState").toByteArray());
        ui->tableWidgetMasternodesDIP3->setColumnHidden(COLUMN_PROTX_HASH, true);
        // Connected only now, so the restore itself is not written back.
        connect(header, &QHeaderView::sectionResized, this, &MasternodeList::saveHeaderState);
        connect(header, &QHeaderView::sectionMoved, this, &MasternodeList::saveHeaderState);
        connect(header, &QHeaderView::sortIndicatorChanged, this, &MasternodeList::saveHeaderState);
    }
    applyColumnVisibility();

    contextMenuDIP3 = new QMenu(this);
    contextMenuDIP3->addAction(tr("Copy ProTx Hash"), this, &MasternodeList::copyProTxHash_clicked);
    contextMenuDIP3->addAction(tr("Copy Collateral Outpoint"), this, &MasternodeList::copyCollateralOutpoint_clicked);

    connect(ui->tableWidgetMasternodesDIP3, &QTableWidget::customContextMenuRequested, this, &MasternodeList::showContextMenuDIP3);
    connect(ui->tableWidgetMasternodesDIP3, &QTableWidget::doubleClicked, this, &MasternodeList::extraInfoDIP3_clicked);

    timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &MasternodeList::updateDIP3ListScheduled);
    timer->start(1000);

    GUIUtil::updateFonts();
}

MasternodeList::~MasternodeList()
{
    delete ui;
}

void MasternodeList::setClientModel(ClientModel* model)
{
    this->clientModel = model;
    if (model) {
        // try to update list when masternode count changes
        connect(clientModel, &ClientModel::masternodeListChanged, this, &MasternodeList::handleMasternodeListChanged);
    }
}

void MasternodeList::setWalletModel(WalletModel* model)
{
    this->walletModel = model;
    ui->checkBoxMyMasternodesOnly->setEnabled(model != nullptr);
    if (model == nullptr) return;

    // "My masternodes only" is remembered, but restored only once a wallet can
    // answer "mine": before that the box is disabled, and a tick restored into
    // it would promise a filter nothing applies. Restored silently, like the
    // column toggle above, then refreshed explicitly -- the slot would do both
    // and also write back the value it just read.
    QSettings settings;
    const bool mineOnly = settings.value("fMasternodeMyMasternodesOnly", false).toBool();
    if (ui->checkBoxMyMasternodesOnly->isChecked() != mineOnly) {
        const QSignalBlocker blocker(ui->checkBoxMyMasternodesOnly);
        ui->checkBoxMyMasternodesOnly->setChecked(mineOnly);
    }
    refreshFilterNow();
}

void MasternodeList::refreshFilterNow()
{
    nTimeFilterUpdatedDIP3 = GetTime() - MASTERNODELIST_FILTER_COOLDOWN_SECONDS;
    fFilterUpdatedDIP3 = true;
}

void MasternodeList::saveHeaderState()
{
    QSettings settings;
    settings.setValue("MasternodeListHeaderState", ui->tableWidgetMasternodesDIP3->horizontalHeader()->saveState());
}

void MasternodeList::showContextMenuDIP3(const QPoint& point)
{
    QTableWidgetItem* item = ui->tableWidgetMasternodesDIP3->itemAt(point);
    if (item) contextMenuDIP3->exec(QCursor::pos());
}

void MasternodeList::handleMasternodeListChanged()
{
    LOCK(cs_dip3list);
    mnListChanged = true;
}

void MasternodeList::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    LOCK(cs_dip3list);
    if (fFilterUpdatedDIP3 || mnListChanged) {
        // Apply deferred changes before the user sees an old filtered list.
        refreshFilterNow();
        updateDIP3ListScheduled();
    }
}

void MasternodeList::updateDIP3ListScheduled()
{
    TRY_LOCK(cs_dip3list, fLockAcquired);
    if (!fLockAcquired) return;

    // Keep the pending flags while this tab (or its parent) is hidden.
    // Showing it applies the latest list/filter once, without a cooldown.
    if (!isVisible()) return;

    if (!clientModel || clientModel->node().shutdownRequested()) {
        return;
    }

    // To prevent high cpu usage update only once in MASTERNODELIST_FILTER_COOLDOWN_SECONDS seconds
    // after filter was last changed unless we want to force the update.
    if (fFilterUpdatedDIP3) {
        int64_t nSecondsToWait = nTimeFilterUpdatedDIP3 - GetTime() + MASTERNODELIST_FILTER_COOLDOWN_SECONDS;
        ui->countLabelDIP3->setText(tr("Please wait…") + " " + QString::number(nSecondsToWait));

        if (nSecondsToWait <= 0 && updateDIP3List()) {
            fFilterUpdatedDIP3 = false;
            mnListChanged = false;
        }
    } else if (mnListChanged) {
        int64_t nMnListUpdateSecods = clientModel->masternodeSync().isBlockchainSynced() ? MASTERNODELIST_UPDATE_SECONDS : MASTERNODELIST_UPDATE_SECONDS * 10;
        int64_t nSecondsToWait = nTimeUpdatedDIP3 - GetTime() + nMnListUpdateSecods;

        if (nSecondsToWait <= 0 && updateDIP3List()) {
            mnListChanged = false;
        }
    }
}

bool MasternodeList::updateDIP3List()
{
    if (!clientModel || clientModel->node().shutdownRequested()) {
        return false;
    }

    auto [mnList, pindex] = clientModel->getMasternodeList();
    if (!pindex) return false;
    auto projectedPayees = mnList.GetProjectedMNPayees(pindex);

    if (projectedPayees.empty() && mnList.GetValidMNsCount() > 0) {
        // GetProjectedMNPayees failed to provide results for a list with valid mns.
        // Keep current list and let it try again later.
        return false;
    }

    // The node looks a collateral up under the chain lock, and the address of one never changes: each is asked for once, not at every
    // refresh, as long as its masternode is on the list. This is done before the update of the table below.
    std::map<COutPoint, CTxDestination> collateral_dests;
    mnList.ForEachMN(false, [&](auto& dmn) {
        if (auto known = m_collateral_dests.extract(dmn.collateralOutpoint)) {
            collateral_dests.insert(std::move(known));
            return;
        }
        CTxDestination dest;
        Coin coin;
        if (clientModel->node().getUnspentOutput(dmn.collateralOutpoint, coin) && ExtractDestination(coin.out.scriptPubKey, dest)) {
            collateral_dests.emplace(dmn.collateralOutpoint, dest);
        }
    });
    m_collateral_dests = std::move(collateral_dests);

    LOCK(cs_dip3list);

    QString strToFilter;
    ui->countLabelDIP3->setText(tr("Updating…"));
    ui->tableWidgetMasternodesDIP3->setSortingEnabled(false);
    ui->tableWidgetMasternodesDIP3->clearContents();
    ui->tableWidgetMasternodesDIP3->setRowCount(0);

    nTimeUpdatedDIP3 = GetTime();

    std::map<uint256, int> nextPayments;
    for (size_t i = 0; i < projectedPayees.size(); i++) {
        const auto& dmn = projectedPayees[i];
        nextPayments.emplace(dmn->proTxHash, mnList.GetHeight() + (int)i + 1);
    }

    std::set<COutPoint> setOutpts;
    if (walletModel && ui->checkBoxMyMasternodesOnly->isChecked()) {
        for (const auto& outpt : walletModel->wallet().listProTxCoins()) {
            setOutpts.emplace(outpt);
        }
    }

    using Row = std::array<std::unique_ptr<QTableWidgetItem>, COLUMN_PROTX_HASH + 1>;
    std::vector<Row> rows;
    mnList.ForEachMN(false, [&](auto& dmn) {
        if (walletModel && ui->checkBoxMyMasternodesOnly->isChecked()) {
            bool fMyMasternode = setOutpts.count(dmn.collateralOutpoint) ||
                walletModel->wallet().isSpendable(PKHash(dmn.pdmnState->keyIDOwner)) ||
                walletModel->wallet().isSpendable(PKHash(dmn.pdmnState->keyIDVoting)) ||
                walletModel->wallet().isSpendable(dmn.pdmnState->scriptPayout) ||
                walletModel->wallet().isSpendable(dmn.pdmnState->scriptOperatorPayout);
            if (!fMyMasternode) return;
        }
        // populate list
        // Address, Protocol, Status, Active Seconds, Last Seen, Pub Key
        auto addr_key = dmn.pdmnState->addr.GetKey();
        QByteArray addr_ba(reinterpret_cast<const char*>(addr_key.data()), addr_key.size());
        auto addressItem = std::make_unique<CMasternodeListWidgetItem<QByteArray>>(
            QString::fromStdString(dmn.pdmnState->addr.ToStringAddrPort()), addr_ba);
        auto typeItem = std::make_unique<QTableWidgetItem>(QString::fromStdString(std::string(GetMnType(dmn.nType).description)));
        auto statusItem = std::make_unique<QTableWidgetItem>(dmn.pdmnState->IsBanned() ? tr("POSE_BANNED") : tr("ENABLED"));
        auto PoSeScoreItem = std::make_unique<CMasternodeListWidgetItem<int>>(QString::number(dmn.pdmnState->nPoSePenalty), dmn.pdmnState->nPoSePenalty);
        auto registeredItem = std::make_unique<CMasternodeListWidgetItem<int>>(QString::number(dmn.pdmnState->nRegisteredHeight), dmn.pdmnState->nRegisteredHeight);
        auto lastPaidItem = std::make_unique<CMasternodeListWidgetItem<int>>(QString::number(dmn.pdmnState->nLastPaidHeight), dmn.pdmnState->nLastPaidHeight);

        QString strNextPayment = "UNKNOWN";
        int nNextPayment = 0;
        if (nextPayments.count(dmn.proTxHash)) {
            nNextPayment = nextPayments[dmn.proTxHash];
            strNextPayment = QString::number(nNextPayment);
        }
        auto nextPaymentItem = std::make_unique<CMasternodeListWidgetItem<int>>(strNextPayment, nNextPayment);

        CTxDestination payeeDest;
        QString payeeStr = tr("UNKNOWN");
        if (ExtractDestination(dmn.pdmnState->scriptPayout, payeeDest)) {
            payeeStr = QString::fromStdString(EncodeDestination(payeeDest));
        }
        auto payeeItem = std::make_unique<QTableWidgetItem>(payeeStr);

        QString operatorRewardStr = tr("NONE");
        if (dmn.nOperatorReward) {
            operatorRewardStr = QString::number(dmn.nOperatorReward / 100.0, 'f', 2) + "% ";

            if (dmn.pdmnState->scriptOperatorPayout != CScript()) {
                CTxDestination operatorDest;
                if (ExtractDestination(dmn.pdmnState->scriptOperatorPayout, operatorDest)) {
                    operatorRewardStr += tr("to %1").arg(QString::fromStdString(EncodeDestination(operatorDest)));
                } else {
                    operatorRewardStr += tr("to UNKNOWN");
                }
            } else {
                operatorRewardStr += tr("but not claimed");
            }
        }
        auto operatorRewardItem = std::make_unique<CMasternodeListWidgetItem<uint16_t>>(operatorRewardStr, dmn.nOperatorReward);

        QString collateralStr = tr("UNKNOWN");
        auto collateralDestIt = m_collateral_dests.find(dmn.collateralOutpoint);
        if (collateralDestIt != m_collateral_dests.end()) {
            collateralStr = QString::fromStdString(EncodeDestination(collateralDestIt->second));
        }
        auto collateralItem = std::make_unique<QTableWidgetItem>(collateralStr);

        QString ownerStr = QString::fromStdString(EncodeDestination(PKHash(dmn.pdmnState->keyIDOwner)));
        auto ownerItem = std::make_unique<QTableWidgetItem>(ownerStr);

        QString votingStr = QString::fromStdString(EncodeDestination(PKHash(dmn.pdmnState->keyIDVoting)));
        auto votingItem = std::make_unique<QTableWidgetItem>(votingStr);

        auto proTxHashItem = std::make_unique<QTableWidgetItem>(QString::fromStdString(dmn.proTxHash.ToString()));

        if (strCurrentFilterDIP3 != "") {
            strToFilter = addressItem->text() + " " +
                          typeItem->text() + " " +
                          statusItem->text() + " " +
                          PoSeScoreItem->text() + " " +
                          registeredItem->text() + " " +
                          lastPaidItem->text() + " " +
                          nextPaymentItem->text() + " " +
                          payeeItem->text() + " " +
                          operatorRewardItem->text() + " " +
                          collateralItem->text() + " " +
                          ownerItem->text() + " " +
                          votingItem->text() + " " +
                          proTxHashItem->text();
            if (!strToFilter.contains(strCurrentFilterDIP3)) return;
        }

        rows.emplace_back();
        auto& row = rows.back();
        row[COLUMN_SERVICE] = std::move(addressItem);
        row[COLUMN_TYPE] = std::move(typeItem);
        row[COLUMN_STATUS] = std::move(statusItem);
        row[COLUMN_POSE] = std::move(PoSeScoreItem);
        row[COLUMN_REGISTERED] = std::move(registeredItem);
        row[COLUMN_LAST_PAYMENT] = std::move(lastPaidItem);
        row[COLUMN_NEXT_PAYMENT] = std::move(nextPaymentItem);
        row[COLUMN_PAYOUT_ADDRESS] = std::move(payeeItem);
        row[COLUMN_OPERATOR_REWARD] = std::move(operatorRewardItem);
        row[COLUMN_COLLATERAL_ADDRESS] = std::move(collateralItem);
        row[COLUMN_OWNER_ADDRESS] = std::move(ownerItem);
        row[COLUMN_VOTING_ADDRESS] = std::move(votingItem);
        row[COLUMN_PROTX_HASH] = std::move(proTxHashItem);
    });

    // Allocate once, avoiding repeated shifts of all preceding rows. Fill in
    // reverse traversal order, as insertRow(0) did, to preserve sort ties.
    ui->tableWidgetMasternodesDIP3->setRowCount(static_cast<int>(rows.size()));
    int row_index = static_cast<int>(rows.size());
    for (auto& row : rows) {
        --row_index;
        for (int column = 0; column <= COLUMN_PROTX_HASH; ++column) {
            ui->tableWidgetMasternodesDIP3->setItem(row_index, column, row[column].release());
        }
    }

    ui->countLabelDIP3->setText(QString::number(ui->tableWidgetMasternodesDIP3->rowCount()));
    ui->tableWidgetMasternodesDIP3->setSortingEnabled(true);
    return true;
}

void MasternodeList::on_filterLineEditDIP3_textChanged(const QString& strFilterIn)
{
    strCurrentFilterDIP3 = strFilterIn;
    nTimeFilterUpdatedDIP3 = GetTime();
    fFilterUpdatedDIP3 = true;
    ui->countLabelDIP3->setText(tr("Please wait…") + " " + QString::number(MASTERNODELIST_FILTER_COOLDOWN_SECONDS));
}

void MasternodeList::applyColumnVisibility()
{
    const bool essentialOnly = ui->checkBoxEssentialInfoOnly->isChecked();
    // Everything the "essential" view leaves out. The collateral address is
    // not among them: it is what tells an owner's masternodes apart.
    // COLUMN_PROTX_HASH is absent on purpose: it is not a column anybody reads,
    // it carries the hash the context menu copies, and it stays hidden in both
    // modes -- putting it in this list would make the full view show it.
    static const std::vector<int> optional{
        COLUMN_TYPE,
        COLUMN_REGISTERED,
        COLUMN_PAYOUT_ADDRESS,
        COLUMN_OPERATOR_REWARD,
        COLUMN_OWNER_ADDRESS,
        COLUMN_VOTING_ADDRESS,
    };
    // Every column is set, not only the optional ones. A header state saved
    // by an earlier session remembers which sections were hidden, so a column
    // that has left the list above would otherwise stay hidden for good.
    for (int column = 0; column < COLUMN_PROTX_HASH; ++column) {
        const bool is_optional = std::find(optional.begin(), optional.end(), column) != optional.end();
        ui->tableWidgetMasternodesDIP3->setColumnHidden(column, essentialOnly && is_optional);
    }
}

void MasternodeList::on_checkBoxEssentialInfoOnly_stateChanged(int state)
{
    QSettings settings;
    settings.setValue("fMasternodeEssentialInfoOnly", ui->checkBoxEssentialInfoOnly->isChecked());
    applyColumnVisibility();
}

void MasternodeList::on_checkBoxMyMasternodesOnly_stateChanged(int state)
{
    QSettings settings;
    settings.setValue("fMasternodeMyMasternodesOnly", ui->checkBoxMyMasternodesOnly->isChecked());
    refreshFilterNow();
}

CDeterministicMNCPtr MasternodeList::GetSelectedDIP3MN()
{
    if (!clientModel) {
        return nullptr;
    }

    std::string strProTxHash;
    {
        LOCK(cs_dip3list);

        QItemSelectionModel* selectionModel = ui->tableWidgetMasternodesDIP3->selectionModel();
        QModelIndexList selected = selectionModel->selectedRows();

        if (selected.count() == 0) return nullptr;

        QModelIndex index = selected.at(0);
        int nSelectedRow = index.row();
        strProTxHash = ui->tableWidgetMasternodesDIP3->item(nSelectedRow, COLUMN_PROTX_HASH)->text().toStdString();
    }

    uint256 proTxHash;
    proTxHash.SetHex(strProTxHash);

    // Caller is responsible for nullptr checking return value
    return clientModel->getMasternodeList().first.GetMN(proTxHash);
}

void MasternodeList::extraInfoDIP3_clicked()
{
    auto dmn = GetSelectedDIP3MN();
    if (!dmn) {
        return;
    }

    UniValue json = dmn->ToJson();

    // Title of popup window
    QString strWindowtitle = tr("Additional information for DIP3 Masternode %1").arg(QString::fromStdString(dmn->proTxHash.ToString()));
    QString strText = QString::fromStdString(json.write(2));

    QMessageBox::information(this, strWindowtitle, strText);
}

void MasternodeList::copyProTxHash_clicked()
{
    auto dmn = GetSelectedDIP3MN();
    if (!dmn) {
        return;
    }

    QApplication::clipboard()->setText(QString::fromStdString(dmn->proTxHash.ToString()));
}

void MasternodeList::copyCollateralOutpoint_clicked()
{
    auto dmn = GetSelectedDIP3MN();
    if (!dmn) {
        return;
    }

    QApplication::clipboard()->setText(QString::fromStdString(dmn->collateralOutpoint.ToStringShort()));
}
