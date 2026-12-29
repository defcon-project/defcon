// Copyright (c) 2011-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QT_OVERVIEWPAGE_H
#define BITCOIN_QT_OVERVIEWPAGE_H

#include <interfaces/wallet.h>
#include <qt/guiutil.h>

#include <QDateTime>
#include <QPointer>
#include <QWidget>
#include <QSizePolicy>
#include <map>
#include <memory>
#include <optional>
#include <vector>

class ClientModel;
class CoinJoinGoalBox;
class EmptyStateWidget;
class TransactionFilterProxy;
class TransactionTableModel;
class TxViewDelegate;
class WalletModel;

namespace Ui {
    class OverviewPage;
}

QT_BEGIN_NAMESPACE
class QBoxLayout;
class QEvent;
class QFrame;
class QLabel;
class QModelIndex;
class QPaintEvent;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QSpacerItem;
QT_END_NAMESPACE

/** Overview ("home") page widget */
class OverviewPage : public QWidget
{
    Q_OBJECT

public:
    explicit OverviewPage(QWidget* parent = nullptr);
    ~OverviewPage();

    void setClientModel(ClientModel *clientModel);
    void setWalletModel(WalletModel *walletModel);
    void showOutOfSyncWarning(bool fShow);

    //! What the Abyss network bar shows. updateNetworkState() gathers it from
    //! the client model; setNetworkStatus() only draws it, so a test can hand
    //! it any state the node would take a long while to reach.
    struct NetworkStatus {
        int height{0};
        qint64 block_age{0};            //!< seconds since the tip was made
        bool chain_synced{false};
        bool data_synced{false};        //!< the masternode data, after the chain
        double progress{0};             //!< of whichever of the two still runs
        bool chain_locked{false};       //!< the tip itself carries a ChainLock
        int peers{0};
        std::optional<int> masternodes; //!< valid ones; unknown until the chain is synced
        std::optional<long> mempool;    //!< transactions; unknown until first polled
    };
    void setNetworkStatus(const NetworkStatus& status);

    //! What the Abyss staking card shows. The window fills the node's part
    //! from the staking thread, the wallet view adds its wallet's part, and
    //! setStakingStatus() only draws it, so a test can hand it any state.
    struct StakingStatus {
        bool configured{true};   //!< the node was started with staking (-staking)
        bool minter{true};       //!< the staking thread is inside its loop right now
        bool syncing{false};     //!< the thread's own gates: the chain, the masternode data, the peers
        bool enabled{false};     //!< this wallet's own staking switch
        int wallet_state{0};     //!< the thread's last word on this wallet (CWallet::m_is_staking)
        bool searching{true};    //!< the thread's own flag (fIsStaking): its last pass reached the search, not a gate or a failed block template
        bool locked{false};      //!< encrypted and fully locked: the thread cannot sign
        bool keyless{false};     //!< holds no private keys, so it can never stake
    };
    //! The node's side of the staking thread's gates, as the window reads them.
    struct StakingGates {
        bool mainnet{false};
        bool masternodes_synced{false}; //!< as far as the thread waits for the masternode data (CMasternodeSync::AllowsStakingAt)
        bool initial_download{false};
        size_t peers{0};
        int height{0};
        int last_pow_block{0};
        int64_t tip_time{0};      //!< the active tip's block time
        int64_t adjusted_time{0}; //!< the node's network-adjusted clock
    };
    //! Whether the thread waits on one of them (pos/minter.cpp): below the last
    //! proof-of-work block, the masternode data not in, a tip stamped later
    //! than the node's clock, and on the main network only, fewer peers than
    //! it needs or the initial download.
    static bool stakingWaitsForSync(const StakingGates& gates);
    //! The one word the card says, in the order the checks are made.
    enum class StakingState { Unavailable, Disabled, Locked, Off, Syncing, Ready, Staking };
    void setStakingStatus(const StakingStatus& status);
    const StakingStatus& stakingStatus() const { return m_staking; }
    StakingState stakingState() const;
    //! Abyss: what the page needs with its columns side by side, while they
    //! stand one under the other (an invalid size otherwise): the two-column
    //! width, and the height there as the side-by-side page would have it. A
    //! window grown to show the page whole (WalletFrame::pageWhole) gives it
    //! this, as it did before the columns could stack.
    QSize sideBySideWhole();

    //! How many looks in a row, one each second, have to find nothing to mix before it is said that mixing is done for now: half an hour. The client can find
    //! nothing until a block has the coins of the last mix, and then go on with them.
    static constexpr int LOOKS_WITHOUT_WORK{30 * 60};

public Q_SLOTS:
    void coinJoinStatus(bool fForce = false);
    void setBalance(const interfaces::WalletBalances& balances);
    void setPrivacy(bool privacy);

Q_SIGNALS:
    void transactionClicked(const QModelIndex &index);
    void outOfSyncWarningClicked();
    //! For the user, whatever page is open. The window says in `told` whether it has told that: it does not in discreet mode.
    void mixingDone(const QString& title, const QString& message, bool& told);
    //! The empty transaction list's Receive button was clicked.
    void receiveClicked();
    //! The CoinJoin card's link to the page that pays from mixed coins only was clicked.
    void sendMixedClicked();
    //! The CoinJoin card's link to the list of the mixes was clicked.
    void mixesClicked();
    //! The staking card's button: put this wallet's staking switch into the
    //! position the button offered, whatever the switch is by now.
    void stakingToggleRequested(bool enable);
    //! The card's or the banner's button on a locked wallet: unlock it for
    //! staking, and turn staking on if it is off.
    void stakingUnlockRequested();

protected:
    void changeEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
private:
    QTimer *timer;
    Ui::OverviewPage *ui;
    ClientModel *clientModel;
    //! Replacing this context disconnects only the Abyss bar's old subscriptions,
    //! including queued deliveries, without affecting other model listeners.
    std::unique_ptr<QObject> m_network_model_context;
    WalletModel *walletModel;
    interfaces::WalletBalances m_balances;
    bool m_privacy{false};
    int nDisplayUnit{0}; //!< BitcoinUnits::DASH, until the wallet model says
    bool fShowAdvancedCJUI{false};
    bool m_shows_automatic_target{false}; //!< whether the line of the mixing target shows one that the wallet has chosen
    //! coinJoinStatus() state, per page: as function-local statics it was
    //! shared by every page, so a second one (another wallet, a recreated
    //! window) skipped its first update and kept the advanced CoinJoin widgets
    //! as the form left them.
    bool m_cj_widgets_initial{true};
    bool m_cj_widgets_last_visible{false};
    bool m_cj_widgets_last_show_advanced{false};
    int64_t m_cj_last_progress_time{0};
    //! What mixing does now, in a line of its own on Abyss's card, behind a dot in its colour as on the staking card, and its help under
    //! it. While it is off, it is empty, but for a while after a target was not set, when it says why. While it says something, the card's row of the status is
    //! left out, but for the advanced interface, and its tooltip is the line's.
    QLabel* m_cj_state{nullptr};
    struct CoinJoinState {
        QString text;
        QString help;
        GUIUtil::ThemedColor color{GUIUtil::ThemedColor::UNCONFIRMED};
    };
    CoinJoinState coinJoinState() const;
    //! Waits for no lock of the wallet or of its CoinJoin client, so it runs each second whatever they do
    Q_INVOKABLE void updateCoinJoinState();
    //! What a click on the card's button does now, whoever has started or stopped the mixing. As above, it waits for no lock
    Q_INVOKABLE void updateCoinJoinButton();
    int cachedNumISLocks;

    TxViewDelegate *txdelegate;
    std::unique_ptr<TransactionFilterProxy> filter;
    //! Abyss's message over the recent transactions while there are none.
    EmptyStateWidget* m_transactions_empty{nullptr};
    bool m_out_of_sync{true};
    QWidget* modernHeader{nullptr};
    QFrame* networkCard{nullptr};
    //! One entry of the network bar: a glyph, then its words. `value`, when
    //! the entry has one, is the bold number, before or after `text` as the
    //! entry reads.
    struct NetworkItem {
        QWidget* widget{nullptr};
        QLabel* icon{nullptr};
        QLabel* value{nullptr};
        QLabel* text{nullptr};
    };
    NetworkItem m_net_block, m_net_age, m_net_synced, m_net_chainlock, m_net_syncing,
        m_net_peers, m_net_masternodes, m_net_mempool;
    //! The line between the tip's age and the node's state, on one line only.
    QFrame* m_net_separator{nullptr};
    //! Abyss, stacked, where the page's room is less than the bar needs on
    //! one line: the bar stands in three lines (updateNetworkWrap).
    bool m_net_wrapped{false};
    //! While the bar stands in lines, the one with the peers and the words fitNetworkWords() picks.
    QBoxLayout* m_net_peers_line{nullptr};
    //! Give the bar the layout m_net_wrapped asks for: one line as it always had, or three.
    void buildNetworkLayout();
    //! What the bar needs on one line with its short words, whichever way it stands now.
    int networkOneLineWidth() const;
    //! That need when updateNetworkWrap() last looked.
    int m_net_one_line{0};
    //! Puts the bar on one line or in three, as the stacked page's room asks,
    //! and has the width pass measure again where its one-line need changed.
    void updateNetworkWrap();
    //! Under the total: a blank line, whose height the pages were fitted to.
    QLabel* m_blank_line{nullptr};
    void updateBlankLine();
    //! The staking card: a word for the state, a line about it, one button.
    QFrame* m_staking_card{nullptr};
    QLabel* m_staking_icon{nullptr};
    QLabel* m_staking_state{nullptr};
    QLabel* m_staking_detail{nullptr};
    QPushButton* m_staking_button{nullptr};
    //! Over the network bar while the wallet is locked: staking is paused, with the way out.
    QFrame* m_staking_banner{nullptr};
    QPushButton* m_staking_banner_button{nullptr};
    StakingStatus m_staking;
    //! The dot last drawn (its RGBA and pixel ratio): a tick that changes
    //! neither paints nothing.
    unsigned int m_staking_dot_rgba{0};
    qreal m_staking_dot_dpr{0};
    void updateStakingCard();
    //! The CoinJoin card is shown in Abyss only while it has something to say
    //! (mixing, or CoinJoin coins, mixed or not), or once this row's link has
    //! opened it, or when mixing has stopped by itself.
    QWidget* m_coinjoin_row{nullptr};
    //! Until coinJoinStatus() has looked, the card's visibility is not this
    //! page's to change: the classic themes leave it as the form and the
    //! status leave it.
    bool m_coinjoin_known{false};
    bool m_coinjoin_enabled{false};
    //! The card as the classic themes have it: hidden from the start, then
    //! shown whenever coinJoinStatus() finds CoinJoin on and hidden when off;
    //! disabled leaves it as the last of these left it. Kept apart from what
    //! Abyss shows, so a trip through Abyss does not change it.
    bool m_coinjoin_classic_card{false};
    //! coinJoinStatus() disabled it (a masternode, or automatic backups
    //! off or failed): the classic themes leave the card as it stands and it
    //! explains itself; Abyss keeps it behind the row's link.
    bool m_coinjoin_disabled{false};
    bool m_coinjoin_mixing{false};
    //! Mixing stopped without the card's button: Abyss keeps the card, which
    //! says why, until the button is used.
    bool m_coinjoin_stopped{false};
    //! Whether, since this mixing began, the progress was worked out and the
    //! submitted denominations were read. Until then Abyss leaves out their rows.
    bool m_progress_known{false};
    bool m_denoms_known{false};
    //! What the rows of the goal and of the progress say. The two presentations
    //! have their own: Abyss's are worked out before mixing is started and
    //! without the advanced interface, too, and masked only where they are
    //! shown. A classic theme's are written when they always were.
    struct CoinJoinRows {
        QString goal;
        QString goal_help;
        bool more{false}; //!< whether the line of the goal says more than the settings: what the wallet has chosen, or that it has less than the goal
        int of{-1};       //!< the goal as it was set when that was worked out
        int rounds{-1};   //!< as they were set then
        int unit{-1};     //!< the one that it is shown in
        int progress{0};
        QString progress_help;
    };
    CoinJoinRows m_classic_rows;
    CoinJoinRows m_abyss_rows; //!< without a goal until the wallet has looked at its coins
    std::optional<QString> m_submitted_denoms; //!< as they were read last
    QString maskedGoal() const;
    //! Whether Abyss's row of the goal was worked out for what is set by now: the options, a command or another unit can have changed that since then.
    bool goalIsCurrent() const;
    void workOutCoinJoinRows(bool classic);
    void showCoinJoinRows();
    //! Abyss's row of the goal. While nothing is mixed, the goal is a field to type in, with the rounds beside it, or with the line under it where that
    //! says more. While mixing is on, or in discreet mode, there is the line alone.
    QWidget* m_goal_field{nullptr};
    QWidget* m_goal_row{nullptr};
    CoinJoinGoalBox* m_goal_box{nullptr};
    QLabel* m_goal_rounds{nullptr};
    QString m_goal_help; //!< the field's hint
    void showCoinJoinGoal(const CoinJoinRows& rows);
    //! The rounds stand beside the field where there is room for them, and do not hold the card open.
    void placeCoinJoinRounds();
    //! How many coins that were never mixed the user chose to keep, to be asked again only if there are more
    size_t m_unmixed_kept{0};
    //! Sets and saves the target balance, as the options do. False where a wallet mixes: it stays as it is then, and the page says why if that is another wallet.
    bool setCoinJoinGoal(int goal);
    int64_t m_goal_refused{0}; //!< when another wallet kept the target from being set, until the user has gone on or has read it; 0 otherwise
    std::optional<int> m_goal_shown; //!< the target of the line; none in discreet mode, which hides it, nor in the classic themes
    bool m_coinjoin_card_pinned{false};
    void updateCoinJoinCard();
    //! Abyss has the card's rows in an order of its own, the balance in larger letters, and these two links.
    void arrangeCoinJoinCard(bool modern);
    QPushButton* m_coinjoin_help{nullptr};
    QPushButton* m_coinjoin_send{nullptr};
    int m_coinjoin_progress_width{0}; //!< the form's own maximum, for the classic themes
    //! When the wallet's last mix was made, 0 if there was none, and Abyss's row for it, which the classic themes do not have.
    qint64 m_last_mix{0};
    qint64 m_last_mix_shown{0};
    QPointer<TransactionTableModel> m_mixes_changed; //!< the list, if its rows or their status changed since it was last looked through
    QLabel* m_last_mix_text{nullptr};
    QWidget* m_last_mix_field{nullptr};
    QLabel* m_last_mix_age{nullptr};
    QPushButton* m_last_mix_show{nullptr};
    void updateLastMix();
    void updateLastMixAge();
    //! The help's link stands in the title's row, where there is room for it beside the note that the node is behind.
    void placeCoinJoinHelp();
    //! The mixed balance's letters, as large as the card's width lets them.
    void fitMixedFont();
    QProgressBar* m_net_progress{nullptr};
    int m_block_height{0};
    QDateTime m_block_time;
    double m_verification_progress{0};
    double m_data_progress{0};
    int m_chainlock_height{-1};
    int m_peer_count{0};
    std::optional<int> m_masternode_count;
    std::optional<long> m_mempool_count;
    //! Draw the bar's glyphs in the active theme's colors.
    void paintNetworkIcons();
    //! The masternode and mempool entries in words where the bar has the room,
    //! short where it has not. The page's minimum width stays that of the short forms.
    void fitNetworkWords();
    std::optional<int> m_shown_masternodes;
    int m_coinjoin_form_spacing{0};
    //! Keep form constraints separately from polished CSS floors. On leaving
    //! Abyss the current stylesheet must restore its own minimums, including
    //! for pages constructed while hidden or before any stylesheet was loaded.
    std::map<QWidget*, int> m_form_minimum_widths;
    std::map<QWidget*, int> m_inherited_minimum_widths;
    bool m_classic_widths_pending{false};
    //! The form's own stretch weights on the row of cards, kept for the same
    //! reason: only the modern theme redistributes them.
    std::map<int, int> m_inherited_stretch;
    std::map<QSpacerItem*, std::pair<QSize, QSizePolicy>> m_inherited_spacers;
    std::map<int, int> m_inherited_grid_stretch;
    //! The left column's cards in Abyss: none below its natural height (the
    //! window's minimum grows instead), and the last one shown stretches down
    //! to the right card's bottom, so that both columns end on one line.
    void updateColumnStretch();
    std::map<QWidget*, QSizePolicy> m_inherited_card_policies;
    //! Abyss, in the wallet's scroll area: where the page's room there is
    //! less than its columns need side by side, the Recent transactions card
    //! stands under the cards, so that a narrow window scrolls down only. The
    //! room is the viewport as it stands, its vertical bar included where
    //! the page on show scrolls down. The page's own width cannot tell: it
    //! never falls below the page's minimum.
    bool m_stacked{false};
    //! The page's minimum width with its columns side by side, from the last width pass.
    int m_two_column_width{0};
    QPointer<QScrollArea> m_area;
    //! Finds the scroll area the page stands in and follows its viewport.
    void watchScrollArea();
    //! Stacks the columns, or sets them side by side again, as the viewport's width asks.
    void updateColumns();
    //! The row of cards as the theme and m_stacked want it: direction, spacers, stretch.
    void applyColumnLayout();
    //! The balances card's minimum width side by side, from the last width pass.
    int m_balance_card_floor{0};
    //! Abyss: the balances card keeps that floor side by side, and has none of its own stacked.
    void applyBalanceCardFloor();
    //! The page's minimum width with the columns side by side (Abyss).
    int twoColumnWidth() const;
    //! The height the page needs at this width with its columns side by side,
    //! measured as the event loop would lay them out (the row side by side and
    //! laid out at the width, the total's font fitted to its card); the row,
    //! the children's places and the total's font are set back after.
    int sideBySideNeed(int width);
    QSizePolicy m_total_size_policy;
    int m_total_minimum_height{0};
    bool m_balance_update_pending{false};
    bool m_applying_balance_widths{false};
    bool m_modern_presentation{false};
    void scheduleBalanceWidths();
    void fitTotalFont();
    //! The recent transactions list's minimum height for so many rows, as the
    //! active theme has it; and the rows last asked for (0 before the first).
    int transactionListMinimum(int items) const;
    int m_transaction_list_items{0};

    void SetupTransactionList(int nNumItems);
    void DisableCoinJoinCompletely();
    void updateThemePresentation();
    void updateSyncStatusText();
    void updateEmptyState();
    void updateNetworkState();
    //! The amount as the active theme wants it drawn.
    QString formatBalance(int unit, const CAmount& amount) const;
    //! A balance label's text and tooltip for the active theme.
    void setBalanceText(QLabel* label, int unit, const CAmount& amount);
    //! The balance labels' tooltips from the form, kept for setBalanceText.
    std::map<QLabel*, QString> m_form_tooltips;
    //! Every label on the balances card that carries an amount.
    std::vector<QLabel*> balanceLabels() const;
    //! Let the amounts decide how narrow the balances card may become.
    void applyBalanceWidths();
    //! The time of the last mix, as the client gives it, when tellMixingDone has told of it or when mixing was started. None while it is off.
    std::optional<int64_t> m_told_mix;
    //! That time at its last look, and how many looks in a row since then have found nothing to mix
    int64_t m_seen_mix{0};
    int m_looks_without_work{0};

private Q_SLOTS:
    //! Each second: says once, after the wallet has mixed, that there is nothing to mix for now
    void tellMixingDone();
    void toggleCoinJoin();
    void updateDisplayUnit();
    void updateCoinJoinProgress();
    void updateAdvancedCJUI(bool fShowAdvancedCJUI);
    void handleTransactionClicked(const QModelIndex &index);
    void updateAlerts(const QString &warnings);
    void updateWatchOnlyLabels(bool showWatchOnly);
};

#endif // BITCOIN_QT_OVERVIEWPAGE_H
