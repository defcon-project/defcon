// Copyright (c) 2011-2020 The Bitcoin Core developers
// Copyright (c) 2014-2025 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/bitcoingui.h>

#include <qt/abyssmenus.h>
#include <qt/bitcoinunits.h>
#include <qt/clientmodel.h>
#include <qt/createwalletdialog.h>
#include <qt/guiconstants.h>
#include <qt/guiutil.h>
#include <qt/modaloverlay.h>
#include <qt/networkstyle.h>
#include <qt/notificator.h>
#include <qt/openuridialog.h>
#include <qt/optionsdialog.h>
#include <qt/optionsmodel.h>
#include <qt/rpcconsole.h>
#include <qt/starfieldwidget.h>
#include <QDialog>
#include <qt/utilitydialog.h>

#ifdef ENABLE_WALLET
#include <qt/walletcontroller.h>
#include <qt/walletframe.h>
#include <qt/walletmodel.h>
#include <qt/walletview.h>
#endif // ENABLE_WALLET

#ifdef Q_OS_MAC
#include <qt/macdockiconhandler.h>
#endif

#include <functional>
#include <optional>
#include <chain.h>
#include <chainparams.h>
#include <interfaces/coinjoin.h>
#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <node/interface_ui.h>
#include <pos/minter.h>
#include <pos/multiwallet.h>
#include <qt/governancelist.h>
#include <qt/masternodelist.h>
#include <timedata.h>
#include <util/system.h>
#include <util/translation.h>
#include <validation.h>

#include <QAction>
#include <QApplication>
#include <QBoxLayout>
#include <QButtonGroup>
#include <QComboBox>
#include <QCursor>
#include <QDateTime>
#include <QDragEnterEvent>
#include <QKeySequence>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressDialog>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QPainter>
#include <QPointer>
#include <QToolBar>
#include <QToolButton>
#include <QUrlQuery>
#include <QFrame>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QWindow>

bool uiReadyForStaking = false;

const std::string BitcoinGUI::DEFAULT_UIPLATFORM =
#if defined(Q_OS_MAC)
        "macosx"
#elif defined(Q_OS_WIN)
        "windows"
#else
        "other"
#endif
        ;

BitcoinGUI::BitcoinGUI(interfaces::Node& node, const NetworkStyle* networkStyle, QWidget* parent) :
    QMainWindow(parent),
    m_node(node),
    trayIconMenu{new QMenu()},
    m_network_style(*networkStyle)
{
    GUIUtil::loadTheme(true);

    QSettings settings;
    m_window_geometry_restored = restoreGeometry(settings.value("MainWindowGeometry").toByteArray());
    m_page_fit_pending = !m_window_geometry_restored;
    m_page_fit_centre = m_page_fit_pending;
    if (!m_window_geometry_restored && !GUIUtil::isModernTheme()) {
        // Keep the classic startup placement unchanged.
        move(QGuiApplication::primaryScreen()->availableGeometry().center() - frameGeometry().center());
    }

    setContextMenuPolicy(Qt::PreventContextMenu);

#ifdef ENABLE_WALLET
    enableWallet = WalletModel::isWalletEnabled();
#endif // ENABLE_WALLET
    QApplication::setWindowIcon(m_network_style.getTrayAndWindowIcon());
    setWindowIcon(m_network_style.getTrayAndWindowIcon());
    updateWindowTitle();

    rpcConsole = new RPCConsole(node, this, enableWallet ? Qt::Window : Qt::Widget);
    helpMessageDialog = new HelpMessageDialog(this, HelpMessageDialog::cmdline);
#ifdef ENABLE_WALLET
    if(enableWallet)
    {
        /** Create wallet frame*/
        walletFrame = new WalletFrame(this);
        connect(walletFrame, &WalletFrame::createWalletButtonClicked, [this] {
            auto activity = new CreateWalletActivity(getWalletController(), this);
            connect(activity, &CreateWalletActivity::finished, activity, &QObject::deleteLater);
            activity->create();
        });
        connect(walletFrame, &WalletFrame::message, [this](const QString& title, const QString& message, unsigned int style) {
            this->message(title, message, style);
        });
        connect(walletFrame, &WalletFrame::currentWalletSet, [this] { updateWalletStatus(); });
    } else
#endif // ENABLE_WALLET
    {
        /* When compiled without wallet or -disablewallet is provided,
         * the central widget is the rpc console.
         */
        setCentralWidget(rpcConsole);
        Q_EMIT consoleShown(rpcConsole);
    }

    // Accept D&D of URIs
    setAcceptDrops(true);

    // Create actions for the toolbar, menu bar and tray/dock icon
    // Needs walletFrame to be initialized
    createActions();

    // Create application menu bar
    createMenuBar();

    // Create the toolbars
    createToolBars();

    // Create system tray icon and notification
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        createTrayIcon();
    }
    notificator = new Notificator(QApplication::applicationName(), trayIcon, this);

    // Create status bar
    statusBar();

    // Disable size grip because it looks ugly and nobody needs it
    statusBar()->setSizeGripEnabled(false);

    // Status bar notification icons
    QFrame *frameBlocks = new QFrame();
    frameBlocks->setContentsMargins(0,0,0,0);
    frameBlocks->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    QHBoxLayout *frameBlocksLayout = new QHBoxLayout(frameBlocks);
    frameBlocksLayout->setContentsMargins(3,0,3,0);
    frameBlocksLayout->setSpacing(3);
    unitDisplayControl = new UnitDisplayStatusBarControl();
    labelStakingIcon = new QLabel();
    labelStakingIcon->setObjectName("labelStakingIcon");
    labelWalletEncryptionIcon = new QLabel();
    labelWalletEncryptionIcon->setObjectName("labelWalletEncryptionIcon");
    labelWalletHDStatusIcon = new QLabel();
    labelWalletHDStatusIcon->setObjectName("labelWalletHDStatusIcon");
    labelConnectionsIcon = new GUIUtil::ClickableLabel();
    labelConnectionsIcon->setObjectName("labelConnectionsIcon");
    labelProxyIcon = new GUIUtil::ClickableLabel();
    labelProxyIcon->setObjectName("labelProxyIcon");
    labelBlocksIcon = new GUIUtil::ClickableLabel();
    if(enableWallet)
    {
        frameBlocksLayout->addStretch();
        frameBlocksLayout->addWidget(unitDisplayControl);
        frameBlocksLayout->addStretch();
        frameBlocksLayout->addWidget(labelWalletHDStatusIcon);
        frameBlocksLayout->addWidget(labelWalletEncryptionIcon);
    }
    frameBlocksLayout->addWidget(labelProxyIcon);
    frameBlocksLayout->addStretch();
    frameBlocksLayout->addWidget(labelConnectionsIcon);
    frameBlocksLayout->addStretch();
    frameBlocksLayout->addWidget(labelBlocksIcon);
    frameBlocksLayout->addWidget(labelStakingIcon);
    frameBlocksLayout->addStretch();

    // Hide the spinner/synced icon by default to avoid
    // that the spinner starts before we have any connections
    labelBlocksIcon->hide();

    // Progress bar and label for blocks download
    progressBarLabel = new QLabel();
    progressBarLabel->setVisible(true);
    progressBarLabel->setObjectName("lblStatusBarProgress");
    progressBar = new GUIUtil::ProgressBar();
    progressBar->setAlignment(Qt::AlignCenter);
    progressBar->setVisible(true);

    // Override style sheet for progress bar for styles that have a segmented progress bar,
    // as they make the text unreadable (workaround for issue #1071)
    // See https://doc.qt.io/qt-5/gallery.html
    QString curStyle = QApplication::style()->metaObject()->className();
    if(curStyle == "QWindowsStyle" || curStyle == "QWindowsXPStyle")
    {
        progressBar->setStyleSheet("QProgressBar { background-color: #F8F8F8; border: 1px solid grey; border-radius: 7px; padding: 1px; text-align: center; } QProgressBar::chunk { background: QLinearGradient(x1: 0, y1: 0, x2: 1, y2: 0, stop: 0 #00CCFF, stop: 1 #33CCFF); border-radius: 7px; margin: 0px; }");
    }

    statusBar()->addWidget(progressBarLabel);
    statusBar()->addWidget(progressBar);
    statusBar()->addPermanentWidget(frameBlocks);

    // Install event filter to be able to catch status tip events (QEvent::StatusTip)
    this->installEventFilter(this);

    // Initially wallet actions should be disabled
    setWalletActionsEnabled(false);

    // Subscribe to notifications from core
    subscribeToCoreSignals();

    connect(labelProxyIcon, &GUIUtil::ClickableLabel::clicked, [this] {
        openOptionsDialogWithTab(OptionsDialog::TAB_NETWORK);
    });

    modalOverlay = new ModalOverlay(enableWallet, this->centralWidget());
    connect(labelBlocksIcon, &GUIUtil::ClickableLabel::clicked, this, &BitcoinGUI::showModalOverlay);
    connect(progressBar, &GUIUtil::ClickableProgressBar::clicked, this, &BitcoinGUI::showModalOverlay);

#ifdef Q_OS_MAC
    m_app_nap_inhibitor = new CAppNapInhibitor;
#endif

#ifdef ENABLE_WALLET
    QTimer* timerStakingIcon = new QTimer(labelStakingIcon);
    connect(timerStakingIcon, SIGNAL(timeout()), this, SLOT(setStakingStatus()));
    timerStakingIcon->start(1500);
    setStakingStatus();
#endif

    incomingTransactionsTimer = new QTimer(this);
    incomingTransactionsTimer->setSingleShot(true);
#ifdef ENABLE_WALLET
    connect(incomingTransactionsTimer, &QTimer::timeout, this, &BitcoinGUI::showIncomingTransactions);
#endif

    bool fDebugCustomStyleSheets = gArgs.GetBoolArg("-debug-ui", false) && GUIUtil::isStyleSheetDirectoryCustom();
    if (fDebugCustomStyleSheets) {
        timerCustomCss = new QTimer(this);
        QObject::connect(timerCustomCss, &QTimer::timeout, [=]() {
            if (!m_node.shutdownRequested()) {
                GUIUtil::loadStyleSheet();
            }
        });
        timerCustomCss->start(200);
    }

    GUIUtil::handleCloseWindowShortcut(this);
}

BitcoinGUI::~BitcoinGUI()
{
    // Unsubscribe from notifications from core
    unsubscribeFromCoreSignals();

    QSettings settings;
    settings.setValue("MainWindowGeometry", saveGeometry());
    if(trayIcon) // Hide tray icon, as deleting will let it linger until quit (on Ubuntu)
        trayIcon->hide();
#ifdef Q_OS_MAC
    delete m_app_nap_inhibitor;
    delete appMenuBar;
    MacDockIconHandler::cleanup();
#endif

    delete rpcConsole;
    delete tabGroup;
}

void BitcoinGUI::startSpinner()
{
    if (labelBlocksIcon == nullptr || labelBlocksIcon->isHidden() || timerSpinner != nullptr) {
        return;
    }
    auto getNextFrame = []() {
        static std::vector<std::unique_ptr<QPixmap>> vecFrames;
        static std::vector<std::unique_ptr<QPixmap>>::iterator itFrame;
        while (vecFrames.size() < SPINNER_FRAMES) {
            QString&& strFrame = QString("spinner-%1").arg(vecFrames.size(), 3, 10, QChar('0'));
            QPixmap&& frame = getIcon(strFrame, GUIUtil::ThemedColor::ORANGE, ":animation/").pixmap(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE);
            itFrame = vecFrames.insert(vecFrames.end(), std::make_unique<QPixmap>(frame));
        }
        assert(vecFrames.size() == SPINNER_FRAMES);
        if (itFrame == vecFrames.end()) {
            itFrame = vecFrames.begin();
        }
        return *itFrame++->get();
    };

    timerSpinner = new QTimer(this);
    QObject::connect(timerSpinner, &QTimer::timeout, [=]() {
        if (timerSpinner == nullptr) {
            return;
        }
        labelBlocksIcon->setPixmap(getNextFrame());
    });
    timerSpinner->start(40);
}

void BitcoinGUI::stopSpinner()
{
    if (timerSpinner == nullptr) {
        return;
    }
    timerSpinner->deleteLater();
    timerSpinner = nullptr;
}

void BitcoinGUI::startConnectingAnimation()
{
    static int nStep{-1};
    const int nAnimationSteps = 10;

    if (timerConnecting != nullptr) {
        return;
    }

    timerConnecting = new QTimer(this);
    QObject::connect(timerConnecting, &QTimer::timeout, [=]() {

        if (timerConnecting == nullptr) {
            return;
        }

        QString strImage;
        GUIUtil::ThemedColor color;

        nStep = (nStep + 1) % (nAnimationSteps + 1);
        if (nStep == 0) {
            strImage = "connect_4";
            color = GUIUtil::ThemedColor::ICON_ALTERNATIVE_COLOR;
        } else if (nStep == nAnimationSteps / 2) {
            strImage = "connect_1";
            color = GUIUtil::ThemedColor::ORANGE;
        } else {
            return;
        }
        GUIUtil::setThemedPixmap(labelConnectionsIcon, strImage, strImage == "connect_4" ? "antenna-bars-1" : "antenna-bars-2", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), color);
    });
    timerConnecting->start(100);
}

void BitcoinGUI::stopConnectingAnimation()
{
    if (timerConnecting == nullptr) {
        return;
    }
    timerConnecting->deleteLater();
    timerConnecting = nullptr;
}

void BitcoinGUI::createActions()
{
    sendCoinsMenuAction = new QAction(tr("&Send"), this);
    sendCoinsMenuAction->setStatusTip(tr("Send coins to a DeFCoN address"));
    sendCoinsMenuAction->setToolTip(sendCoinsMenuAction->statusTip());

    QString strCoinJoinName = QString::fromStdString(gCoinJoinName);
    coinJoinCoinsMenuAction = new QAction(QString("&%1").arg(strCoinJoinName), this);
    coinJoinCoinsMenuAction->setStatusTip(tr("Send %1 funds to a DeFCoN address").arg(strCoinJoinName));
    coinJoinCoinsMenuAction->setToolTip(coinJoinCoinsMenuAction->statusTip());

    receiveCoinsMenuAction = new QAction(tr("&Receive"), this);
    receiveCoinsMenuAction->setStatusTip(tr("Request payments (generates QR codes and defcon: URIs)"));
    receiveCoinsMenuAction->setToolTip(receiveCoinsMenuAction->statusTip());

#ifdef ENABLE_WALLET
    // These showNormalIfMinimized are needed because Send Coins and Receive Coins
    // can be triggered from the tray menu, and need to show the GUI to be useful.
    connect(sendCoinsMenuAction, &QAction::triggered, [this]{ showNormalIfMinimized(); });
    connect(coinJoinCoinsMenuAction, &QAction::triggered, [this]{ showNormalIfMinimized(); });
    connect(receiveCoinsMenuAction, &QAction::triggered, [this]{ showNormalIfMinimized(); });
    connect(sendCoinsMenuAction, &QAction::triggered, [this]{ gotoSendCoinsPage(); });
    connect(coinJoinCoinsMenuAction, &QAction::triggered, [this]{ gotoCoinJoinCoinsPage(); });
    connect(receiveCoinsMenuAction, &QAction::triggered, this, &BitcoinGUI::gotoReceiveCoinsPage);
#endif

    quitAction = new QAction(tr("E&xit"), this);
    quitAction->setStatusTip(tr("Quit application"));
    quitAction->setShortcut(QKeySequence(tr("Ctrl+Q")));
    quitAction->setMenuRole(QAction::QuitRole);
    aboutAction = new QAction(tr("&About %1").arg(PACKAGE_NAME), this);
    aboutAction->setStatusTip(tr("Show information about %1").arg(PACKAGE_NAME));
    aboutAction->setMenuRole(QAction::AboutRole);
    aboutAction->setEnabled(false);
    aboutQtAction = new QAction(tr("About &Qt"), this);
    aboutQtAction->setStatusTip(tr("Show information about Qt"));
    aboutQtAction->setMenuRole(QAction::AboutQtRole);
    optionsAction = new QAction(tr("&Options…"), this);
    optionsAction->setObjectName("optionsAction");
    optionsAction->setStatusTip(tr("Modify configuration options for %1").arg(PACKAGE_NAME));
    optionsAction->setMenuRole(QAction::PreferencesRole);
    optionsAction->setEnabled(false);
    toggleHideAction = new QAction(tr("&Show / Hide"), this);
    toggleHideAction->setStatusTip(tr("Show or hide the main Window"));

    toggleStakingAction = new QAction(tr("Toggle staking..."), this);
    toggleStakingAction->setStatusTip(tr("Toggle staking status on a given wallet"));
    toggleStakingMenu = new QMenu(this);

    encryptWalletAction = new QAction(tr("&Encrypt Wallet…"), this);
    encryptWalletAction->setObjectName("encryptWalletAction");
    encryptWalletAction->setStatusTip(tr("Encrypt the private keys that belong to your wallet"));
    backupWalletAction = new QAction(tr("&Backup Wallet…"), this);
    backupWalletAction->setStatusTip(tr("Backup wallet to another location"));
    changePassphraseAction = new QAction(tr("&Change Passphrase…"), this);
    changePassphraseAction->setStatusTip(tr("Change the passphrase used for wallet encryption"));
    unlockWalletAction = new QAction(tr("&Unlock Wallet…"), this);
    unlockWalletAction->setObjectName("unlockWalletAction");
    unlockWalletAction->setToolTip(tr("Unlock wallet"));
    lockWalletAction = new QAction(tr("&Lock Wallet"), this);
    lockWalletAction->setObjectName("lockWalletAction");
    multisigAction = new QAction(tr("&Multisig"), this);
    multisigAction->setStatusTip(tr("Manage multisignature addresses and partially signed transactions"));
    signMessageAction = new QAction(tr("Sign &message…"), this);
    signMessageAction->setStatusTip(tr("Sign messages with your DeFCoN addresses to prove you own them"));
    verifyMessageAction = new QAction(tr("&Verify message…"), this);
    verifyMessageAction->setStatusTip(tr("Verify messages to ensure they were signed with specified DeFCoN addresses"));
    m_load_psbt_action = new QAction(tr("&Load PSBT from file…"), this);
    m_load_psbt_action->setStatusTip(tr("Load Partially Signed Blockchain Transaction"));
    m_load_psbt_clipboard_action = new QAction(tr("Load PSBT from clipboard…"), this);
    m_load_psbt_clipboard_action->setStatusTip(tr("Load Partially Signed Blockchain Transaction from clipboard"));

    openInfoAction = new QAction(tr("&Information"), this);
    openInfoAction->setStatusTip(tr("Show diagnostic information"));
    openRPCConsoleAction = new QAction(tr("&Debug console"), this);
    openRPCConsoleAction->setStatusTip(tr("Open debugging and diagnostic console"));
    openGraphAction = new QAction(tr("&Network Monitor"), this);
    openGraphAction->setStatusTip(tr("Show network monitor"));
    openPeersAction = new QAction(tr("&Peers list"), this);
    openPeersAction->setStatusTip(tr("Show peers info"));
    openRepairAction = new QAction(tr("Wallet &Repair"), this);
    openRepairAction->setStatusTip(tr("Show wallet repair options"));
    openConfEditorAction = new QAction(tr("Open Wallet &Configuration File"), this);
    openConfEditorAction->setStatusTip(tr("Open configuration file"));
    // override TextHeuristicRole set by default which confuses this action with application settings
    openConfEditorAction->setMenuRole(QAction::NoRole);
    showBackupsAction = new QAction(tr("Show Automatic &Backups"), this);
    showBackupsAction->setStatusTip(tr("Show automatically created wallet backups"));
    // initially disable the debug window menu items
    openInfoAction->setEnabled(false);
    openRPCConsoleAction->setEnabled(false);
    openRPCConsoleAction->setObjectName("openRPCConsoleAction");
    openGraphAction->setEnabled(false);
    openPeersAction->setEnabled(false);
    openRepairAction->setEnabled(false);

    usedSendingAddressesAction = new QAction(tr("&Sending addresses"), this);
    usedSendingAddressesAction->setStatusTip(tr("Show the list of used sending addresses and labels"));
    usedReceivingAddressesAction = new QAction(tr("&Receiving addresses"), this);
    usedReceivingAddressesAction->setStatusTip(tr("Show the list of used receiving addresses and labels"));

    openAction = new QAction(tr("Open &URI…"), this);
    openAction->setStatusTip(tr("Open a defcon: URI"));

    m_open_wallet_action = new QAction(tr("Open Wallet"), this);
    m_open_wallet_action->setEnabled(false);
    m_open_wallet_action->setStatusTip(tr("Open a wallet"));
    m_open_wallet_menu = new QMenu(this);

    m_close_wallet_action = new QAction(tr("Close Wallet…"), this);
    m_close_wallet_action->setStatusTip(tr("Close wallet"));

    m_create_wallet_action = new QAction(tr("Create Wallet…"), this);
    m_create_wallet_action->setEnabled(false);
    m_create_wallet_action->setStatusTip(tr("Create a new wallet"));

    m_close_all_wallets_action = new QAction(tr("Close All Wallets…"), this);
    m_close_all_wallets_action->setStatusTip(tr("Close all wallets"));

    showHelpMessageAction = new QAction(tr("&Command-line options"), this);
    showHelpMessageAction->setMenuRole(QAction::NoRole);
    showHelpMessageAction->setStatusTip(tr("Show the %1 help message to get a list with possible DeFCoN command-line options").arg(PACKAGE_NAME));

    showCoinJoinHelpAction = new QAction(tr("%1 &information").arg(strCoinJoinName), this);
    showCoinJoinHelpAction->setMenuRole(QAction::NoRole);
    showCoinJoinHelpAction->setStatusTip(tr("Show the %1 basic information").arg(strCoinJoinName));

    m_mask_values_action = new QAction(tr("&Discreet mode"), this);
    m_mask_values_action->setObjectName("m_mask_values_action");
    m_mask_values_action->setShortcut(QKeySequence(tr("Ctrl+Shift+D")));
    m_mask_values_action->setStatusTip(tr("Mask the values in the Overview tab"));
    m_mask_values_action->setCheckable(true);

    connect(quitAction, &QAction::triggered, qApp, QApplication::quit);
    connect(aboutAction, &QAction::triggered, this, &BitcoinGUI::aboutClicked);
    connect(aboutQtAction, &QAction::triggered, qApp, QApplication::aboutQt);
    connect(optionsAction, &QAction::triggered, this, &BitcoinGUI::optionsClicked);
    connect(toggleHideAction, &QAction::triggered, this, &BitcoinGUI::toggleHidden);
    connect(showHelpMessageAction, &QAction::triggered, this, &BitcoinGUI::showHelpMessageClicked);
    connect(showCoinJoinHelpAction, &QAction::triggered, this, &BitcoinGUI::showCoinJoinHelpClicked);

    // Jump directly to tabs in RPC-console
    connect(openInfoAction, &QAction::triggered, this, &BitcoinGUI::showInfo);
    connect(openRPCConsoleAction, &QAction::triggered, this, &BitcoinGUI::showConsole);
    connect(openGraphAction, &QAction::triggered, this, &BitcoinGUI::showGraph);
    connect(openPeersAction, &QAction::triggered, this, &BitcoinGUI::showPeers);
    connect(openRepairAction, &QAction::triggered, this, &BitcoinGUI::showRepair);

    // Open configs and backup folder from menu
    connect(openConfEditorAction, &QAction::triggered, this, &BitcoinGUI::showConfEditor);
    connect(showBackupsAction, &QAction::triggered, this, &BitcoinGUI::showBackups);

    // Get restart command-line parameters and handle restart
    connect(rpcConsole, &RPCConsole::handleRestart, this, &BitcoinGUI::handleRestart);

    // prevents an open debug window from becoming stuck/unusable on client shutdown
    connect(quitAction, &QAction::triggered, rpcConsole, &QWidget::hide);

#ifdef ENABLE_WALLET
    if(walletFrame)
    {
        connect(toggleStakingMenu, &QMenu::aboutToShow, [this] {
            toggleStakingMenu->clear();
            for (const std::pair<const std::string, bool>& i : m_wallet_controller->listWalletDir()) {
                const std::string& path = i.first;

                QString name;
                if (IsWalletStaking(path)) {
                    name = path.empty() ? QString("["+tr("default wallet")+"]") : QString::fromStdString(path + std::string(" (Y)"));
                } else {
                    name = path.empty() ? QString("["+tr("default wallet")+"]") : QString::fromStdString(path);
                }

                if (i.second) {
                    QAction* action = toggleStakingMenu->addAction(name);
                    connect(action, &QAction::triggered, [this, path] {
                        ToggleWalletStaking(path);
                    });
                    if (!uiReadyForStaking) {
                        action->setEnabled(false);
                    }
                }
            }

            if (toggleStakingMenu->isEmpty()) {
                QAction* action = toggleStakingMenu->addAction(tr("No wallets available"));
                action->setEnabled(false);
            }
        });
        connect(encryptWalletAction, &QAction::triggered, walletFrame, &WalletFrame::encryptWallet);
        connect(backupWalletAction, &QAction::triggered, walletFrame, &WalletFrame::backupWallet);
        connect(changePassphraseAction, &QAction::triggered, walletFrame, &WalletFrame::changePassphrase);
        connect(unlockWalletAction, &QAction::triggered, walletFrame, &WalletFrame::unlockWallet);
        connect(lockWalletAction, &QAction::triggered, walletFrame, &WalletFrame::lockWallet);
        connect(signMessageAction, &QAction::triggered, [this]{ showNormalIfMinimized(); });
        connect(signMessageAction, &QAction::triggered, [this]{ gotoSignMessageTab(); });
        connect(multisigAction, &QAction::triggered, [this]{ showNormalIfMinimized(); });
        connect(multisigAction, &QAction::triggered, this, &BitcoinGUI::gotoMultisigPage);
        connect(m_load_psbt_action, &QAction::triggered, [this]{ gotoLoadPSBT(); });
        connect(m_load_psbt_clipboard_action, &QAction::triggered, [this]{ gotoLoadPSBT(true); });
        connect(verifyMessageAction, &QAction::triggered, [this]{ showNormalIfMinimized(); });
        connect(verifyMessageAction, &QAction::triggered, [this]{ gotoVerifyMessageTab(); });
        connect(usedSendingAddressesAction, &QAction::triggered, walletFrame, &WalletFrame::usedSendingAddresses);
        connect(usedReceivingAddressesAction, &QAction::triggered, walletFrame, &WalletFrame::usedReceivingAddresses);
        connect(openAction, &QAction::triggered, this, &BitcoinGUI::openClicked);
        connect(m_open_wallet_menu, &QMenu::aboutToShow, [this] { fillOpenWalletMenu(m_open_wallet_menu); });
        connect(m_close_wallet_action, &QAction::triggered, [this] {
            m_wallet_controller->closeWallet(walletFrame->currentWalletModel(), this);
        });
        connect(m_create_wallet_action, &QAction::triggered, [this] {
            auto activity = new CreateWalletActivity(m_wallet_controller, this);
            connect(activity, &CreateWalletActivity::created, this, &BitcoinGUI::setCurrentWallet);
            connect(activity, &CreateWalletActivity::finished, activity, &QObject::deleteLater);
            activity->create();
        });
        connect(m_close_all_wallets_action, &QAction::triggered, [this] {
            m_wallet_controller->closeAllWallets(this);
        });

        connect(m_mask_values_action, &QAction::toggled, this, &BitcoinGUI::setPrivacy);
    }
#endif // ENABLE_WALLET
}

#ifdef ENABLE_WALLET
void BitcoinGUI::fillOpenWalletMenu(QMenu* menu)
{
    menu->clear();
    for (const std::pair<const std::string, bool>& i : m_wallet_controller->listWalletDir()) {
        const std::string& path = i.first;
        QString name = path.empty() ? QString("["+tr("default wallet")+"]") : QString::fromStdString(path);
        // An single ampersand in the menu item's text sets a shortcut for this item.
        // Single & are shown when && is in the string. So replace & with &&.
        name.replace(QChar('&'), QString("&&"));
        QAction* action = menu->addAction(name);

        if (i.second) {
            // This wallet is already loaded
            action->setEnabled(false);
            continue;
        }

        connect(action, &QAction::triggered, [this, path] {
            auto activity = new OpenWalletActivity(m_wallet_controller, this);
            connect(activity, &OpenWalletActivity::opened, this, &BitcoinGUI::setCurrentWallet);
            connect(activity, &OpenWalletActivity::finished, activity, &QObject::deleteLater);
            activity->open(path);
        });
    }
    if (menu->isEmpty()) {
        QAction* action = menu->addAction(tr("No wallets available"));
        action->setEnabled(false);
    }
}
#endif // ENABLE_WALLET

namespace {
/** A console glyph the icon set does not carry: a prompt chevron and the dot
 *  that follows it.
 *
 *  Drawn at the size it is displayed at, multiplied by the screen's pixel
 *  ratio, rather than on a large pixmap left for Qt to scale down. The first
 *  version did the latter and was nearly invisible: a stroke a quarter of its
 *  source width survives resampling as a grey smear, whatever colour it
 *  started as. The colour is the theme's blue, the tint every other icon in
 *  the window carries, so the console reads as one of them rather than as a
 *  stray piece of text. */
QIcon makeConsoleIcon(const QWidget* target)
{
    // The glyph is laid out on a 16-unit grid and scaled to the size the
    // button shows, so a size change here never touches the geometry below.
    constexpr int kSize = 22;
    constexpr qreal kScale = kSize / 16.0;
    const qreal dpr = GUIUtil::isModernTheme() ? target->devicePixelRatioF() : qApp->devicePixelRatio();

    QPixmap pm(qRound(kSize * dpr), qRound(kSize * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);

    QPainter painter(&pm);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.scale(kScale, kScale);
    const QColor color = GUIUtil::getThemedQColor(GUIUtil::ThemedColor::BLUE);

    // The prompt: >
    QPen pen(color);
    pen.setWidthF(1.7);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.drawLine(QPointF(3.5, 4.0), QPointF(7.75, 8.0));
    painter.drawLine(QPointF(7.75, 8.0), QPointF(3.5, 12.0));

    // The cursor waiting after it.
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(QPointF(11.25, 11.0), 1.5, 1.5);

    return QIcon(pm);
}
} // namespace

void BitcoinGUI::createMenuBar()
{
#ifdef Q_OS_MAC
    // Create a decoupled menu bar on Mac which stays even if the window is closed
    appMenuBar = new QMenuBar();
#else
    // Get the main window's menu bar on other platforms
    appMenuBar = menuBar();
#endif

    // Configure the menus
    QMenu *file = appMenuBar->addMenu(tr("&File"));
    if(walletFrame)
    {
        file->addAction(m_create_wallet_action);
        file->addAction(m_open_wallet_action);
        file->addAction(m_close_wallet_action);
        file->addAction(m_close_all_wallets_action);
        file->addSeparator();
        file->addAction(openAction);
        file->addAction(backupWalletAction);
        file->addAction(signMessageAction);
        file->addAction(verifyMessageAction);
        QSettings settings;
        if (settings.value("fShowMultisigTab", false).toBool()) {
            file->addAction(multisigAction);
        }
        file->addAction(m_load_psbt_action);
        file->addAction(m_load_psbt_clipboard_action);
        file->addSeparator();
    }
    file->addAction(openConfEditorAction);
    if(walletFrame) {
        file->addAction(showBackupsAction);
    }
    file->addSeparator();
    file->addAction(quitAction);

    QMenu *settings = appMenuBar->addMenu(tr("&Settings"));
    if(walletFrame)
    {
        settings->addAction(encryptWalletAction);
        settings->addAction(toggleStakingAction);
        settings->addAction(changePassphraseAction);
        settings->addAction(unlockWalletAction);
        settings->addAction(lockWalletAction);
        settings->addSeparator();
        settings->addAction(m_mask_values_action);
        settings->addSeparator();
    }
    settings->addAction(optionsAction);

    QMenu* window_menu = appMenuBar->addMenu(tr("&Window"));

    QAction* minimize_action = window_menu->addAction(tr("Minimize"));
    minimize_action->setShortcut(QKeySequence(tr("Ctrl+M")));
    connect(minimize_action, &QAction::triggered, [] {
        QApplication::activeWindow()->showMinimized();
    });
    connect(qApp, &QApplication::focusWindowChanged, this, [minimize_action] (QWindow* window) {
        minimize_action->setEnabled(window != nullptr && (window->flags() & Qt::Dialog) != Qt::Dialog && window->windowState() != Qt::WindowMinimized);
    });

#ifdef Q_OS_MAC
    QAction* zoom_action = window_menu->addAction(tr("Zoom"));
    connect(zoom_action, &QAction::triggered, [] {
        QWindow* window = qApp->focusWindow();
        if (window->windowState() != Qt::WindowMaximized) {
            window->showMaximized();
        } else {
            window->showNormal();
        }
    });

    connect(qApp, &QApplication::focusWindowChanged, this, [zoom_action] (QWindow* window) {
        zoom_action->setEnabled(window != nullptr);
    });
#endif

    if (walletFrame) {
#ifdef Q_OS_MAC
        window_menu->addSeparator();
        QAction* main_window_action = window_menu->addAction(tr("Main Window"));
        connect(main_window_action, &QAction::triggered, [this] {
            GUIUtil::bringToFront(this);
        });
#endif
        window_menu->addSeparator();
        window_menu->addAction(usedSendingAddressesAction);
        window_menu->addAction(usedReceivingAddressesAction);
    }

    window_menu->addSeparator();
    for (RPCConsole::TabTypes tab_type : rpcConsole->tabs()) {
        QAction* tab_action = window_menu->addAction(rpcConsole->tabTitle(tab_type));
        tab_action->setShortcut(rpcConsole->tabShortcut(tab_type));
        connect(tab_action, &QAction::triggered, [this, tab_type] {
            rpcConsole->setTabFocus(tab_type);
            showDebugWindow();
        });
    }

#ifndef Q_OS_MAC
    // The console, one click away, in the corner of the same bar as the menus.
    // Not on macOS: the menu bar there belongs to the system and shows no
    // corner widget.
    //
    // Deliberately NOT setDefaultAction. A tool button with a default action
    // re-reads that action's icon on every ActionChanged, and this action
    // carries none -- so enabling it once the node is ready silently replaced
    // the painted glyph with an empty icon. The button stayed clickable and
    // showed nothing, which is a hard symptom to read backwards. Triggering
    // the action and mirroring its enabled state keeps the two in step
    // without letting it own what the button looks like.
    consoleButton = new QToolButton(this);
    consoleButton->setObjectName("consoleButton");
    consoleButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
    consoleButton->setAutoRaise(true);
    consoleButton->setFocusPolicy(Qt::NoFocus);
    consoleButton->setCursor(Qt::PointingHandCursor);
    consoleButton->setIconSize(QSize(22, 22));
    consoleButton->setToolTip(openRPCConsoleAction->statusTip());
    consoleButton->setIcon(makeConsoleIcon(consoleButton));
    consoleButton->setEnabled(openRPCConsoleAction->isEnabled());
    connect(consoleButton, &QToolButton::clicked, openRPCConsoleAction, &QAction::trigger);
    connect(openRPCConsoleAction, &QAction::changed, consoleButton, [this] {
        consoleButton->setEnabled(openRPCConsoleAction->isEnabled());
    });
    appMenuBar->setCornerWidget(consoleButton, Qt::TopRightCorner);
#endif // Q_OS_MAC

    QMenu *help = appMenuBar->addMenu(tr("&Help"));
    help->addAction(showHelpMessageAction);
    help->addAction(showCoinJoinHelpAction);
    help->addSeparator();
    help->addAction(aboutAction);
    help->addAction(aboutQtAction);

    // Keep the original menus and QActions intact for classic themes. The
    // Abyss menus share those actions, including their shortcuts and state.
    classicMenus = {file, settings, window_menu, help};
    if (walletFrame) {
        // In-window menus put related pairs side by side, each in a cell of its
        // own (AbyssMenus::addPair); native menus cannot show such rows.
        const bool pairs = !nativeMenuBar();
        abyssWalletMenu = new QMenu(tr("&Wallet"), this);
        abyssWalletMenu->setObjectName("abyssWalletMenu");
        if (pairs) {
            abyssOpenWalletMenu = new QMenu(this);
            abyssOpenWalletMenu->setObjectName("abyssOpenWalletMenu");
#ifdef ENABLE_WALLET
            connect(abyssOpenWalletMenu, &QMenu::aboutToShow, this, [this] { fillOpenWalletMenu(abyssOpenWalletMenu); });
#endif
            AbyssMenus::addPair(abyssWalletMenu, m_create_wallet_action, m_open_wallet_action, abyssOpenWalletMenu);
            AbyssMenus::addPair(abyssWalletMenu, m_close_wallet_action, m_close_all_wallets_action);
        } else {
            for (QAction* action : {m_create_wallet_action, m_open_wallet_action,
                    m_close_wallet_action, m_close_all_wallets_action}) {
                abyssWalletMenu->addAction(action);
            }
        }
        abyssWalletMenu->addSeparator();
        if (pairs) {
            AbyssMenus::addPair(abyssWalletMenu, backupWalletAction, showBackupsAction);
        } else {
            abyssWalletMenu->addAction(backupWalletAction);
            abyssWalletMenu->addAction(showBackupsAction);
        }
        // Open URI, Security and Staking are not in the Abyss Wallet menu
        // (frontend roadmap U3-E): the padlock beside the wallet selector
        // encrypts, unlocks and locks, the Overview's staking card starts and
        // stops staking, and a payment link clicked in a browser reaches the
        // wallet through the system's link handler. Change Passphrase… has no
        // other way in, so it stays, on a row of its own. The classic menus
        // keep all of them.
        abyssWalletMenu->addAction(changePassphraseAction);
        abyssWalletMenu->addSeparator();
        abyssWalletMenu->addAction(quitAction);

        abyssToolsMenu = new QMenu(tr("&Tools"), this);
        abyssToolsMenu->setObjectName("abyssToolsMenu");
        const bool multisig = file->actions().contains(multisigAction);
        if (pairs) {
            AbyssMenus::addPair(abyssToolsMenu, usedSendingAddressesAction, usedReceivingAddressesAction);
            AbyssMenus::addPair(abyssToolsMenu, signMessageAction, verifyMessageAction);
            // Short texts in these cells (U3-E), so that the rows keep the
            // menu as wide as its longest single entry. The actions keep their
            // texts: the classic menus show them, and here they are the cells'
            // accessible names and tooltips.
            AbyssMenus::addPair(abyssToolsMenu, m_load_psbt_action, m_load_psbt_clipboard_action, nullptr,
                                tr("&Load PSBT…"), tr("P&aste PSBT…"));
            if (multisig) {
                AbyssMenus::addPair(abyssToolsMenu, multisigAction, openConfEditorAction, nullptr,
                                    QString(), tr("Wallet &config file"));
            } else {
                abyssToolsMenu->addAction(openConfEditorAction);
            }
        } else {
            for (QAction* action : {usedSendingAddressesAction, usedReceivingAddressesAction,
                    signMessageAction, verifyMessageAction}) abyssToolsMenu->addAction(action);
            if (multisig) abyssToolsMenu->addAction(multisigAction);
            abyssToolsMenu->addAction(m_load_psbt_action);
            abyssToolsMenu->addAction(m_load_psbt_clipboard_action);
            abyssToolsMenu->addAction(openConfEditorAction);
        }
        abyssToolsMenu->addSeparator();
        // Includes platform-specific Zoom/Main Window and every diagnostic tab.
        for (QAction* action : window_menu->actions()) {
            if (action != usedSendingAddressesAction && action != usedReceivingAddressesAction)
                abyssToolsMenu->addAction(action);
        }
        appMenuBar->insertMenu(help->menuAction(), abyssWalletMenu);
        appMenuBar->insertMenu(help->menuAction(), abyssToolsMenu);
        abyssWalletMenu->menuAction()->setVisible(false);
        abyssToolsMenu->menuAction()->setVisible(false);

        // A native menu bar uses its platform's menu rendering. In-window bars
        // use text-beside-icon buttons so QMenuBar cannot replace a label with
        // an icon. QToolButton supplies its native popup arrow and key handling.
        abyssMenuControls = new QWidget(this);
        abyssMenuControls->setObjectName("abyssMenuControls");
        auto* layout = new QHBoxLayout(abyssMenuControls);
        layout->setContentsMargins(4, 2, 4, 2);
        layout->setSpacing(4);
        const auto addMenuButton = [&](QMenu* menu, const char* name, const char* glyph) {
            auto* button = new QToolButton(abyssMenuControls);
            button->setObjectName(name);
            button->setText(menu->title());
            button->setAccessibleName(menu->title().remove('&'));
            button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            button->setPopupMode(QToolButton::InstantPopup);
            button->setAutoRaise(true);
            // Reached with Tab; a click leaves no focus behind, whose ring would
            // stay on the button while another one's menu is open.
            button->setFocusPolicy(Qt::TabFocus);
            button->setIconSize(QSize(22, 22));
            button->setMenu(menu);
            button->setProperty("abyssMenuGlyph", glyph);
            layout->addWidget(button);
        };
        addMenuButton(abyssWalletMenu, "abyssWalletMenuButton", "wallet");
        addMenuButton(abyssToolsMenu, "abyssToolsMenuButton", "tools");
        addMenuButton(help, "abyssHelpMenuButton", "help");
        abyssMenuControls->hide();
        // Only these three: the quick buttons on the right act on a click.
        abyssMenuHover = new AbyssMenus::HoverMenus(abyssMenuControls->findChildren<QToolButton*>(), this);
    }
}

bool BitcoinGUI::nativeMenuBar() const
{
#ifdef Q_OS_MAC
    return true;
#else
    return appMenuBar->isNativeMenuBar();
#endif
}

void BitcoinGUI::updateAbyssMenus()
{
    if (!abyssMenuControls) return;
    const bool modern = GUIUtil::isModernTheme();
    const bool native = nativeMenuBar();
    // Close popups before switching their owners' presentation.
    for (QMenu* menu : classicMenus) {
        menu->close();
        menu->menuAction()->setVisible(!modern || (native && menu == classicMenus.last()));
    }
    for (QMenu* menu : {abyssWalletMenu, abyssToolsMenu}) {
        menu->close();
        menu->menuAction()->setVisible(modern && native);
    }
    if (!native) {
        if (modern) appMenuBar->setCornerWidget(abyssMenuControls, Qt::TopLeftCorner);
        abyssMenuControls->setVisible(modern);
    }
    for (auto* button : abyssMenuControls->findChildren<QToolButton*>()) {
        GUIUtil::setTintedSvgIcon(button, ":/icons/tabler/" + button->property("abyssMenuGlyph").toString() + ".svg",
            QSize(22, 22), GUIUtil::getThemedQColor(GUIUtil::ThemedColor::BLUE));
    }
}

namespace {
/** Some late layout pass re-applies a stale sidebar width to the navigation
 *  bar after the theme layout has already run -- first seen on a modern
 *  theme in horizontal mode, where the bar collapsed to the width of a single
 *  sidebar item and every tab vanished into the overflow chevron. The writer acts between
 *  theme application and the first paints, so a one-shot reset cannot win;
 *  this guard undoes the constraint the moment it lands. Vertical mode sizes
 *  its width through the stylesheet and is deliberately left alone. */
class ToolBarWidthGuard final : public QObject
{
public:
    explicit ToolBarWidthGuard(QToolBar* tb) : QObject(tb), m_tb(tb) {}
    bool eventFilter(QObject*, QEvent*) override
    {
        if (m_tb->orientation() == Qt::Horizontal) {
            if (m_tb->maximumWidth() != QWIDGETSIZE_MAX) {
                m_tb->setMinimumWidth(0);
                m_tb->setMaximumWidth(QWIDGETSIZE_MAX);
            }
            // The same stale constraints land on the tab buttons themselves
            // (a 120px cap elides "Overview" to "Ov...ew"); the horizontal
            // bar wants every label whole, so free the buttons with the bar.
            for (QObject* child : m_tb->children()) {
                auto* button = qobject_cast<QToolButton*>(child);
                if (button && button->maximumWidth() != QWIDGETSIZE_MAX) {
                    button->setMinimumSize(0, 0);
                    button->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
                }
            }
        }
        return false;
    }

private:
    QToolBar* const m_tb;
};

} // namespace

void BitcoinGUI::createToolBars()
{
#ifdef ENABLE_WALLET
    if(walletFrame)
    {
        QToolBar *toolbar = new QToolBar(tr("Tabs toolbar"));
        appToolBar = toolbar;
        toolbar->setObjectName("navigationToolBar");
        toolbar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        toolbar->setToolButtonStyle(Qt::ToolButtonTextOnly);
        toolbar->setMovable(false); // remove unused icon in upper left corner
        toolbar->installEventFilter(new ToolBarWidthGuard(toolbar));

        tabGroup = new QButtonGroup(this);

        overviewButton = new QToolButton(this);
        overviewButton->setText(tr("&Overview"));
        overviewButton->setStatusTip(tr("Show general overview of wallet"));
        tabGroup->addButton(overviewButton);

        sendCoinsButton = new QToolButton(this);
        sendCoinsButton->setText(sendCoinsMenuAction->text());
        sendCoinsButton->setStatusTip(sendCoinsMenuAction->statusTip());
        tabGroup->addButton(sendCoinsButton);

        receiveCoinsButton = new QToolButton(this);
        receiveCoinsButton->setText(receiveCoinsMenuAction->text());
        receiveCoinsButton->setStatusTip(receiveCoinsMenuAction->statusTip());
        tabGroup->addButton(receiveCoinsButton);

        historyButton = new QToolButton(this);
        historyButton->setText(tr("&Transactions"));
        historyButton->setStatusTip(tr("Browse transaction history"));
        tabGroup->addButton(historyButton);

        coinJoinCoinsButton = new QToolButton(this);
        coinJoinCoinsButton->setText(coinJoinCoinsMenuAction->text());
        coinJoinCoinsButton->setStatusTip(coinJoinCoinsMenuAction->statusTip());
        tabGroup->addButton(coinJoinCoinsButton);

        QSettings settings;
        if (settings.value("fShowMultisigTab", false).toBool()) {
            multisigButton = new QToolButton(this);
            multisigButton->setText(tr("M&ultisig"));
            multisigButton->setStatusTip(tr("Manage multisignature addresses and partially signed transactions"));
            tabGroup->addButton(multisigButton);
            connect(multisigButton, &QToolButton::clicked, this, &BitcoinGUI::gotoMultisigPage);
        }
        if (settings.value("fShowMasternodesTab").toBool()) {
            masternodeButton = new QToolButton(this);
            masternodeButton->setText(tr("&Masternodes"));
            masternodeButton->setStatusTip(tr("Browse masternodes"));
            tabGroup->addButton(masternodeButton);
            connect(masternodeButton, &QToolButton::clicked, this, &BitcoinGUI::gotoMasternodePage);
            masternodeButton->setEnabled(true);
        }

        if (settings.value("fShowGovernanceTab").toBool()) {
            governanceButton = new QToolButton(this);
            governanceButton->setText(tr("&Governance"));
            governanceButton->setStatusTip(tr("View Governance Proposals"));
            tabGroup->addButton(governanceButton);
            connect(governanceButton, &QToolButton::clicked, this, &BitcoinGUI::gotoGovernancePage);
            governanceButton->setEnabled(true);
        }

        connect(overviewButton, &QToolButton::clicked, this, &BitcoinGUI::gotoOverviewPage);
        connect(sendCoinsButton, &QToolButton::clicked, [this]{ gotoSendCoinsPage(); });
        connect(coinJoinCoinsButton, &QToolButton::clicked, [this]{ gotoCoinJoinCoinsPage(); });
        connect(receiveCoinsButton, &QToolButton::clicked, this, &BitcoinGUI::gotoReceiveCoinsPage);
        connect(historyButton, &QToolButton::clicked, this, &BitcoinGUI::gotoHistoryPage);

        // Give the selected tab button a bolder font.
        connect(tabGroup, qOverload<QAbstractButton *, bool>(&QButtonGroup::buttonToggled), this, &BitcoinGUI::highlightTabButton);

        for (auto button : tabGroup->buttons()) {
            GUIUtil::setFont({button}, GUIUtil::FontWeight::Normal, 16);
            button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            button->setToolTip(button->statusTip());
            button->setCheckable(true);
            QAction* toolbarAction = toolbar->addWidget(button);
            if (button == overviewButton) {
                firstNavigationAction = toolbarAction;
            } else if (button == coinJoinCoinsButton) {
                coinJoinToolbarAction = toolbarAction;
            }
        }

        // Abyss folds the pages used less often under one header, right above
        // the first of them (updateMoreGroup). Not a page: it is outside the
        // tab group, so it is never the checked one and takes no Alt+N.
        moreButton = new QToolButton(this);
        moreButton->setObjectName("abyssMoreButton");
        moreButton->setText(tr("More"));
        moreButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        moreButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        moreButton->setIconSize(QSize(22, 22));
        moreToolbarAction = toolbar->insertWidget(coinJoinToolbarAction, moreButton);
        moreToolbarAction->setVisible(false);
        m_more_open = settings.value("fSidebarMoreOpen", false).toBool();
        connect(moreButton, &QToolButton::clicked, this, [this] { setMoreGroupOpen(!m_more_open); });
        for (QToolButton* page : moreGroupPages()) {
            auto* folded = new QShortcut(this);
            folded->setEnabled(false);
            // Opened first: hiding a toolbar action disables its button as well
            // (QAction::setVisible, QWidgetAction), and a disabled button ignores
            // click(). Then the page's own click, through its goto slot.
            connect(folded, &QShortcut::activated, page, [this, page] {
                setMoreGroupOpen(true);
                page->click();
            });
            m_folded_shortcuts.insert(page, folded);
        }
        // A page made current in any way, in any theme, ends a closing of the
        // header on the page before it; updateMoreGroup then opens the header
        // over the new page.
        connect(tabGroup, qOverload<QAbstractButton*, bool>(&QButtonGroup::buttonToggled), this, [this](QAbstractButton*, bool checked) {
            if (checked) m_more_closed_on_current = false;
            updateMoreGroup();
        });

        overviewButton->setChecked(true);
        GUIUtil::updateFonts();

#ifdef ENABLE_WALLET
        m_wallet_selector = new QComboBox(this);
        m_wallet_selector->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        connect(m_wallet_selector, qOverload<int>(&QComboBox::currentIndexChanged), this, &BitcoinGUI::setCurrentWalletBySelectorIndex);

        // The padlock delegates to the very actions the Settings menu carries
        // rather than calling the wallet itself. That is the lesson the console
        // button next to it already records: a second button that reimplements
        // an action's logic drifts away from it, and the drift shows up as a
        // control that looks enabled and does nothing.
        walletLockButton = new QToolButton(this);
        walletLockButton->setObjectName("walletLockButton");
        walletLockButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
        walletLockButton->setAutoRaise(true);
        walletLockButton->setFocusPolicy(Qt::NoFocus);
        walletLockButton->setCursor(Qt::PointingHandCursor);
        walletLockButton->setIconSize(QSize(20, 20));
        // Hidden until a wallet reports its encryption status. Showing it
        // earlier would put a clickable control with no icon in the toolbar,
        // which is exactly the fault recorded beside the console button.
        walletLockButton->setVisible(false);
        connect(walletLockButton, &QToolButton::clicked, this, &BitcoinGUI::toggleWalletLock);

        // A short hairline between the dropdown and the padlock. It is its
        // own widget with a fixed height rather than a border on the button,
        // because a border runs the button's full height and pokes past the
        // frame's rounded top and bottom.
        QFrame* walletLockDivider = new QFrame(this);
        walletLockDivider->setObjectName("walletLockDivider");
        walletLockDivider->setFrameShape(QFrame::NoFrame);
        walletLockDivider->setFixedSize(1, 18);

        QHBoxLayout* walletSelectorLayout = new QHBoxLayout();
        walletSelectorLayout->addWidget(m_wallet_selector, 1);
        walletSelectorLayout->addWidget(walletLockDivider, 0, Qt::AlignVCenter);
        walletSelectorLayout->addWidget(walletLockButton, 0);
        walletSelectorLayout->setSpacing(0);
        // Inset top, bottom and right, so the padlock's hover fill stays inside
        // the frame instead of meeting its border.
        walletSelectorLayout->setContentsMargins(0, 3, 3, 3);
        QWidget* walletSelector = new QWidget(this);
        walletSelector->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        walletSelector->setObjectName("walletSelector");
        walletSelector->setLayout(walletSelectorLayout);
        m_wallet_selector_action = appToolBar->insertWidget(appToolBarLogoAction, walletSelector);
        m_wallet_selector_action->setVisible(false);
#endif

        QLabel *logoLabel = new QLabel();
        logoLabel->setObjectName("lblToolbarLogo");
        logoLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

        appToolBarLogoAction = toolbar->addWidget(logoLabel);

        abyssQuickControls = new QWidget(this);
        abyssQuickControls->setObjectName("abyssQuickControls");
        auto* quickLayout = new QHBoxLayout(abyssQuickControls);
        quickLayout->setContentsMargins(4, 2, 4, 2);
        quickLayout->setSpacing(4);
        const auto addQuickAction = [this, quickLayout](QAction* action, const char* name) {
            auto* button = new QToolButton(abyssQuickControls);
            button->setObjectName(name);
            button->setAutoRaise(true);
            button->setFocusPolicy(Qt::StrongFocus);
            button->setToolButtonStyle(Qt::ToolButtonIconOnly);
            button->setIconSize(QSize(22, 22));
            button->setCursor(Qt::PointingHandCursor);
            // Keep the icon separate from the menu action, as for consoleButton.
            // DefaultAction would replace it when the action's state changes.
            const auto mirror = [this, action, button] {
                button->setEnabled(action->isEnabled());
                button->setCheckable(action->isCheckable());
                button->setChecked(action->isChecked());
                button->setToolTip(action->statusTip());
                button->setAccessibleName(action->text().remove('&'));
                updateQuickControls();
            };
            connect(button, &QToolButton::clicked, action, &QAction::trigger);
            connect(action, &QAction::changed, button, mirror);
            mirror();
            quickLayout->addWidget(button);
        };
        addQuickAction(optionsAction, "abyssOptionsButton");
        addQuickAction(m_mask_values_action, "abyssPrivacyButton");
        // The existing lock is inserted before this console button by applyThemeLayout.
        addQuickAction(openRPCConsoleAction, "abyssConsoleButton");
        abyssQuickControls->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        abyssQuickControls->hide();
        // Native/global menus cannot display QWidget corner controls. Keep the
        // existing system menu intact and use an in-window top bar there.
#ifdef Q_OS_MAC
        const bool separateMenuBar = true; // appMenuBar is deliberately decoupled.
#else
        const bool separateMenuBar = appMenuBar->isNativeMenuBar();
#endif
        if (separateMenuBar) {
            abyssQuickControlsBar = new QToolBar(this);
            abyssQuickControlsBar->setObjectName("abyssQuickControlsBar");
            abyssQuickControlsBar->setMovable(false);
            abyssQuickControlsBar->setFloatable(false);
            auto* spacer = new QWidget(abyssQuickControlsBar);
            spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            abyssQuickControlsBar->addWidget(spacer);
            abyssQuickControlsBar->addWidget(abyssQuickControls);
            addToolBar(Qt::TopToolBarArea, abyssQuickControlsBar);
            abyssQuickControlsBar->hide();
        }
        for (QAction* action : {encryptWalletAction, lockWalletAction, unlockWalletAction}) {
            connect(action, &QAction::changed, this, [this] {
                if (GUIUtil::isModernTheme()) updateWalletLockButton(m_encryption_status);
            });
        }

        /** Create additional container for toolbar and walletFrame and make it the central widget.
            This is a workaround mostly for toolbar styling on Mac OS but should work fine for every other OSes too.
        */
        walletLayout = new QBoxLayout(QBoxLayout::TopToBottom);
        walletLayout->addWidget(toolbar);
        walletLayout->addWidget(walletFrame);
        walletLayout->setSpacing(0);
        walletLayout->setContentsMargins(QMargins());
        QWidget* containerWidget = new StarfieldWidget();
        containerWidget->setObjectName("walletContainer");
        containerWidget->setLayout(walletLayout);
        setCentralWidget(containerWidget);
        applyThemeLayout();
    }
#endif // ENABLE_WALLET
}

namespace {
/** A sidebar glyph from the Tabler outline set in res/icons/tabler/, in the
 *  theme's blue, the tint every other icon in the window carries. The checked
 *  button is itself filled with blue and turns its label white, so its glyph
 *  turns white with it. Drawn for the screen's pixel ratio, as the console
 *  glyph is, and redrawn on every theme switch because applyThemeLayout
 *  re-runs. */
void setNavigationIcon(QAbstractButton* button, const QString& name)
{
    GUIUtil::setTintedSvgIcon(button, ":/icons/tabler/" + name + ".svg", QSize(22, 22),
        GUIUtil::getThemedQColor(GUIUtil::ThemedColor::BLUE), true);
}
} // namespace

void BitcoinGUI::applyThemeLayout()
{
    updateAbyssMenus();
    updateProgressBarVisibility();
    // Before the wallet-only work below, and outside its early return: the
    // console button exists in a build without a wallet too.
    if (consoleButton != nullptr) {
        consoleButton->setIcon(makeConsoleIcon(consoleButton));
        consoleButton->setVisible(!GUIUtil::isModernTheme() || !abyssQuickControls);
    }

#ifdef ENABLE_WALLET
    // The status bar's lock follows the theme too (see setEncryptionStatus).
    if (walletFrame && walletFrame->currentWalletView()) updateWalletStatus();
    if (!appToolBar || !walletLayout || !tabGroup) {
        return;
    }

    const bool modern = GUIUtil::isModernTheme();
    const bool vertical = modern;

    // Into Abyss from a classic theme: the window has the classic theme's
    // size, and the minimum no longer grows it to the page (the pages
    // scroll), so the page on show is fitted once, as on a first start.
    if (modern && m_theme_layout_applied && !m_theme_layout_modern) {
        m_page_fit_pending = true;
        m_page_fit_centre = false;
        QTimer::singleShot(0, this, &BitcoinGUI::fitWalletPage);
    }
    m_theme_layout_applied = true;
    m_theme_layout_modern = modern;

    // Abyss is the only theme that asks for a backdrop behind the wallet:
    // the waves while the night sky rests, else the sky.
    if (auto* sky = qobject_cast<StarfieldWidget*>(centralWidget())) {
        sky->setWaves(SkyTiers::dormant());
        sky->setSkyVisible(modern);
        sky->setAnimated(QSettings().value("fAnimateNightSky", true).toBool());
    }

    if (abyssQuickControls) {
        if (abyssQuickControlsBar) {
            abyssQuickControlsBar->setVisible(modern);
        } else {
            // setCornerWidget does not hide the previous widget. Hide the
            // quick row explicitly on classic return; console visibility is
            // restored above, and its original corner slot is restored here.
            appMenuBar->setCornerWidget(modern ? abyssQuickControls : consoleButton, Qt::TopRightCorner);
        }
        abyssQuickControls->setVisible(modern);
        auto* selector = appToolBar->findChild<QWidget*>("walletSelector");
        if (selector && walletLockButton) {
            if (modern) {
                auto* row = qobject_cast<QHBoxLayout*>(abyssQuickControls->layout());
                row->insertWidget(2, walletLockButton);
            } else {
                selector->layout()->addWidget(walletLockButton);
            }
            selector->findChild<QFrame*>("walletLockDivider")->setVisible(!modern);
            walletLockButton->setFocusPolicy(modern ? Qt::StrongFocus : Qt::NoFocus);
            walletLockButton->setIconSize(modern ? QSize(22, 22) : QSize(20, 20));
        }
        updateQuickControls();
    }
    // Redraw the existing padlock, without changing its wallet action.
    updateWalletLockButton(m_encryption_status);

    // A wallet on a test chain must say so where the eye rests. The window
    // title already carries the network suffix, but nobody reads the title
    // bar; a badge in the navigation is unmissable and cannot be mistaken
    // for mainnet. Mainnet has no suffix, so the badge never exists there.
    if (devnetBadgeLabel == nullptr && !m_network_style.getTitleAddText().isEmpty()) {
        devnetBadgeLabel = new QLabel(m_network_style.getTitleAddText().trimmed());
        devnetBadgeLabel->setObjectName("devnetBadge");
        GUIUtil::setFont({devnetBadgeLabel}, GUIUtil::FontWeight::Bold);
        devnetBadgeLabel->setAlignment(Qt::AlignCenter);
        devnetBadgeLabel->setToolTip(tr("This wallet is not on mainnet."));
        devnetBadgeAction = appToolBar->addWidget(devnetBadgeLabel);
    }
    appToolBar->setProperty("modern", modern);
    appToolBar->setOrientation(vertical ? Qt::Vertical : Qt::Horizontal);
    appToolBar->setToolButtonStyle(modern ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonTextOnly);
    appToolBar->setSizePolicy(vertical ? QSizePolicy::Fixed : QSizePolicy::Expanding,
                              vertical ? QSizePolicy::Expanding : QSizePolicy::Preferred);
    walletLayout->setDirection(vertical ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);

    for (QAbstractButton* abstractButton : tabGroup->buttons()) {
        auto* button = qobject_cast<QToolButton*>(abstractButton);
        if (!button) {
            continue;
        }
        button->setSizePolicy(QSizePolicy::Expanding,
                              modern ? QSizePolicy::Fixed : QSizePolicy::Preferred);
        // The toolbar-level setToolButtonStyle() above only reaches buttons a
        // toolbar creates for QActions; these are hand-made QToolButtons added
        // as widgets, which keep their own style -- and their default is
        // icon-only. The classic themes never noticed because they carry no
        // icons, so Qt fell back to text; the moment the modern branch set
        // icons, every label vanished.
        button->setToolButtonStyle(modern ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonTextOnly);
        // The modern themes ran the smallest type in the app on the horizontal
        // tab bar, at 11px, and readability complaints started exactly there.
        // One size up still fits the bar.
        const int fontSize = modern ? 12 : 16;
        GUIUtil::setFont({button}, button->isChecked() ? GUIUtil::FontWeight::Bold : GUIUtil::FontWeight::Normal, fontSize);
        if (!modern) {
            button->setIcon(QIcon());
        }
    }

    if (modern) {
        // One family for the whole sidebar, so no two pages share a glyph.
        setNavigationIcon(overviewButton, "home");
        setNavigationIcon(sendCoinsButton, "send");
        setNavigationIcon(receiveCoinsButton, "qrcode");
        setNavigationIcon(historyButton, "history");
        setNavigationIcon(coinJoinCoinsButton, "arrows-shuffle");
        if (multisigButton) {
            // A pen signing, not the key the status bar uses for HD wallets.
            setNavigationIcon(multisigButton, "signature");
        }
        if (masternodeButton) {
            setNavigationIcon(masternodeButton, "topology-star-3");
        }
        if (governanceButton) {
            setNavigationIcon(governanceButton, "gavel");
        }
        for (QAbstractButton* button : tabGroup->buttons()) {
            button->setIconSize(QSize(22, 22));
        }

        if (appToolBarLogoAction && firstNavigationAction) {
            appToolBar->removeAction(appToolBarLogoAction);
            appToolBar->insertAction(firstNavigationAction, appToolBarLogoAction);
            // A widget added to a toolbar sits at the start of its line unless
            // its layout item says otherwise, and the wordmark is narrower than
            // the sidebar. Re-inserting the action made a fresh item, so this
            // is set again on every pass and never leaks into the classic bar.
            appToolBar->layout()->setAlignment(appToolBar->widgetForAction(appToolBarLogoAction), Qt::AlignHCenter);
        }
        if (m_wallet_selector_action && firstNavigationAction) {
            appToolBar->removeAction(m_wallet_selector_action);
            appToolBar->insertAction(firstNavigationAction, m_wallet_selector_action);
        }
    } else {
        if (m_wallet_selector_action) {
            appToolBar->removeAction(m_wallet_selector_action);
            appToolBar->addAction(m_wallet_selector_action);
        }
        if (appToolBarLogoAction) {
            appToolBar->removeAction(appToolBarLogoAction);
            appToolBar->addAction(appToolBarLogoAction);
        }
    }

    if (devnetBadgeAction) {
        // Always the last item, whichever orientation the theme just chose.
        appToolBar->removeAction(devnetBadgeAction);
        appToolBar->addAction(devnetBadgeAction);
        devnetBadgeAction->setVisible(modern);
    }

    GUIUtil::updateFonts();
    appToolBar->style()->unpolish(appToolBar);
    appToolBar->style()->polish(appToolBar);
    for (QWidget* child : appToolBar->findChildren<QWidget*>()) {
        child->style()->unpolish(child);
        child->style()->polish(child);
    }
    // The More header exists in Abyss only; a classic bar shows every page.
    // After the polish above, which put back the header's first font: its
    // state is set again, weight included.
    if (moreButton) moreButton->setProperty("currentInside", QVariant());
    updateMoreGroup();
    if (!vertical) {
        // Coming from (or racing with) the vertical layout, a stale fixed
        // width can survive on the toolbar and squeeze the whole horizontal
        // tab row into an extension chevron -- seen live, with the bar
        // collapsed to the width of one sidebar item and every navigation
        // button gone into the overflow popup. Horizontal mode
        // never wants a width constraint, so clear it explicitly.
        appToolBar->setMinimumWidth(0);
        appToolBar->setMaximumWidth(QWIDGETSIZE_MAX);
    }
    appToolBar->updateGeometry();
    updateWidth();
#endif // ENABLE_WALLET
}


void BitcoinGUI::updateQuickControls()
{
#ifdef ENABLE_WALLET
    if (!abyssQuickControls) return;
    const auto set = [this](const char* object, const char* glyph) {
        if (auto* button = abyssQuickControls->findChild<QToolButton*>(object)) {
            GUIUtil::setTintedSvgIcon(button, QString(":/icons/tabler/") + glyph + ".svg",
                QSize(22, 22), button->isChecked() ? QColor(Qt::white) : GUIUtil::getThemedQColor(GUIUtil::ThemedColor::BLUE));
        }
    };
    set("abyssOptionsButton", "settings");
    set("abyssPrivacyButton", m_mask_values_action->isChecked() ? "eye-off" : "eye");
    set("abyssConsoleButton", "terminal-2");
#endif
}

QList<QToolButton*> BitcoinGUI::moreGroupPages() const
{
    QList<QToolButton*> pages;
    for (QToolButton* page : {coinJoinCoinsButton, multisigButton, masternodeButton, governanceButton}) {
        if (page) pages << page;
    }
    return pages;
}

QAction* BitcoinGUI::navigationAction(QAbstractButton* page) const
{
    if (!appToolBar) return nullptr;
    for (QAction* action : appToolBar->actions()) {
        if (appToolBar->widgetForAction(action) == page) return action;
    }
    return nullptr;
}

void BitcoinGUI::setPageUsable(QAbstractButton* page, bool usable)
{
    // Through the bar's action as well as the button: showing a hidden
    // toolbar action enables it, and its button with it, unless the action
    // itself was disabled (QAction::setVisible, QWidgetAction). Without this,
    // opening the More header or a classic theme would make a page that needs
    // a wallet clickable without one. The property tells a folded page's
    // shortcut the same (updateNavigationShortcuts). Whoever changes an input
    // of a page's usability calls this again: the state is kept, not derived.
    page->setEnabled(usable);
    page->setProperty("abyssUsable", usable);
    if (QAction* action = navigationAction(page)) action->setEnabled(usable);
}

QToolButton* BitcoinGUI::currentMorePage() const
{
    if (!tabGroup) return nullptr;
    auto* current = qobject_cast<QToolButton*>(tabGroup->checkedButton());
    if (!moreGroupPages().contains(current)) return nullptr;
    // CoinJoin's page, current while CoinJoin is turned off, is not offered.
    return current != coinJoinCoinsButton || m_coinjoin_tab_enabled ? current : nullptr;
}

void BitcoinGUI::setMoreGroupOpen(bool open)
{
    if (!moreButton) return;
    // Closed on one of its pages, the header leaves that page folded away
    // until a page is chosen again (revealMorePage, the tab group's toggle).
    m_more_closed_on_current = !open && currentMorePage() != nullptr;
    if (m_more_open != open) {
        m_more_open = open;
        QSettings().setValue("fSidebarMoreOpen", open);
    }
    updateMoreGroup();
}

void BitcoinGUI::revealMorePage()
{
    // Chosen again -- its menu entry, its Alt+N -- the page shows even when it
    // is already the current one and was folded away by hand.
    m_more_closed_on_current = false;
    updateMoreGroup();
}

void BitcoinGUI::updateMoreGroup()
{
    if (!appToolBar || !tabGroup) return;
    const bool modern = GUIUtil::isModernTheme();
    // The page on display is folded away only when the header was closed on it
    // by hand. Otherwise -- the page was reached while the header was closed,
    // chosen in a classic theme, or CoinJoin came back on under it -- the
    // header opens, and the choice is kept as if it had been clicked.
    if (modern && moreButton && !m_more_open && !m_more_closed_on_current && currentMorePage()) {
        m_more_open = true;
        QSettings().setValue("fSidebarMoreOpen", true);
    }
    bool offered{false};
    bool current_folded{false};
    for (QToolButton* page : moreGroupPages()) {
        const bool available = page != coinJoinCoinsButton || m_coinjoin_tab_enabled;
        const bool shown = available && (!modern || !moreButton || m_more_open);
        // As CoinJoin always did: hiding the toolbar's action is what hides the
        // button in the bar, and the button is hidden with it at once, because
        // the bar applies the action's state only on its next layout. Touched
        // only on a change: a short window's bar hides the pages that do not
        // fit by itself, and showing one on every page switch would fight it.
        QAction* action = navigationAction(page);
        if (action && action->isVisible() != shown) {
            action->setVisible(shown);
            page->setVisible(shown);
        }
        offered = offered || available;
        current_folded = current_folded || (available && !shown && page->isChecked());
    }
    if (moreButton && moreToolbarAction) {
        // Without a page to fold -- CoinJoin off and no optional page -- there is no header.
        moreToolbarAction->setVisible(modern && offered);
        if (modern) {
            GUIUtil::setTintedSvgIcon(moreButton, QString(":/icons/tabler/") + (m_more_open ? "chevron-down" : "chevron-right") + ".svg",
                QSize(22, 22), GUIUtil::getThemedQColor(GUIUtil::ThemedColor::BLUE), true);
            moreButton->setToolTip(m_more_open ? tr("Hide the pages below") : tr("Show more pages"));
            const QVariant was_inside = moreButton->property("currentInside");
            if (!was_inside.isValid() || was_inside.toBool() != current_folded) {
                moreButton->setProperty("currentInside", current_folded);
                moreButton->style()->unpolish(moreButton);
                moreButton->style()->polish(moreButton);
                // After the polish: unpolishing puts back the font the widget
                // had when it was first polished (QStyleSheetStyle::unsetPalette),
                // so a weight set before it would be lost.
                GUIUtil::setFont({moreButton}, current_folded ? GUIUtil::FontWeight::Bold : GUIUtil::FontWeight::Normal, 12);
                GUIUtil::updateFonts();
            }
        }
    }
    updateNavigationShortcuts();
}

void BitcoinGUI::updateNavigationShortcuts()
{
    if (!tabGroup) return;
#ifdef Q_OS_MAC
    const char* modifier = "Ctrl";
#else
    const char* modifier = "Alt";
#endif
    const bool folding = GUIUtil::isModernTheme() && moreButton && !m_more_open;
    // Numbered in sidebar order. A page folded under the header keeps the
    // number an open header would give it; the header folds the sidebar's
    // last pages, so no page in the bar comes after one and no number shifts.
    // A page counts when its action is in the bar -- what the wallet means to
    // show -- not when its button is on screen at this moment: the bar hides
    // the buttons it has no room for on its own, and a theme switch renumbers
    // while the bar is still laid out for the old theme.
    int key{1};
    for (QAbstractButton* button : tabGroup->buttons()) {
        auto* page = qobject_cast<QToolButton*>(button);
        const bool folded = folding && moreGroupPages().contains(page) && (page != coinJoinCoinsButton || m_coinjoin_tab_enabled);
        const QAction* action = navigationAction(button);
        const bool numbered = folded || (action && action->isVisible());
        const QKeySequence sequence = numbered ? QKeySequence(QString("%1+%2").arg(modifier).arg(key++)) : QKeySequence();
        button->setShortcut(folded ? QKeySequence() : sequence);
        if (QShortcut* shortcut = m_folded_shortcuts.value(button)) {
            // A disabled button's own shortcut does not fire; neither does a
            // folded page's that needs a wallet when there is none
            // (setWalletActionsEnabled). Its number is kept, as for a button.
            const QVariant usable = button->property("abyssUsable");
            const bool live = folded && (!usable.isValid() || usable.toBool());
            shortcut->setKey(folded ? sequence : QKeySequence());
            shortcut->setEnabled(live);
        }
    }
}

void BitcoinGUI::setClientModel(ClientModel *_clientModel, interfaces::BlockAndHeaderTipInfo* tip_info)
{
    this->clientModel = _clientModel;
    if(_clientModel)
    {
        // Create system tray menu (or setup the dock menu) that late to prevent users from calling actions,
        // while the client has not yet fully loaded
        if (trayIcon) {
            // do so only if trayIcon is already set
            trayIcon->setContextMenu(trayIconMenu.get());
            createIconMenu(trayIconMenu.get());

#ifndef Q_OS_MAC
            // Show main window on tray icon click
            // Note: ignore this on Mac - this is not the way tray should work there
            connect(trayIcon, &QSystemTrayIcon::activated, this, &BitcoinGUI::trayIconActivated);
#else
            // Note: on macOS, the Dock icon is also used to provide menu functionality
            // similar to one for tray icon
            MacDockIconHandler *dockIconHandler = MacDockIconHandler::instance();
            connect(dockIconHandler, &MacDockIconHandler::dockIconClicked, this, &BitcoinGUI::macosDockIconActivated);

            dockIconMenu = new QMenu(this);
            dockIconMenu->setAsDockMenu();

            createIconMenu(dockIconMenu);
#endif
        }

        // Keep up to date with client
        setNetworkActive(m_node.getNetworkActive());
        setNumConnections(_clientModel->getNumConnections());
        connect(labelConnectionsIcon, &GUIUtil::ClickableLabel::clicked, [this] {
            GUIUtil::PopupMenu(m_network_context_menu, QCursor::pos());
        });
        connect(_clientModel, &ClientModel::numConnectionsChanged, this, &BitcoinGUI::setNumConnections);
        connect(_clientModel, &ClientModel::networkActiveChanged, this, &BitcoinGUI::setNetworkActive);

        modalOverlay->setKnownBestHeight(tip_info->header_height, QDateTime::fromSecsSinceEpoch(tip_info->header_time));
        setNumBlocks(tip_info->block_height, QDateTime::fromSecsSinceEpoch(tip_info->block_time), QString::fromStdString(tip_info->block_hash.ToString()), tip_info->verification_progress, SyncType::BLOCK_SYNC, SynchronizationState::INIT_DOWNLOAD);
        connect(_clientModel, &ClientModel::numBlocksChanged, this, &BitcoinGUI::setNumBlocks);

        connect(_clientModel, &ClientModel::additionalDataSyncProgressChanged, this, &BitcoinGUI::setAdditionalDataSyncProgress);

        // Receive and report messages from client model
        connect(_clientModel, &ClientModel::message, [this](const QString &title, const QString &message, unsigned int style){
            this->message(title, message, style);
        });

        // Show progress dialog
        connect(_clientModel, &ClientModel::showProgress, this, &BitcoinGUI::showProgress);

        rpcConsole->setClientModel(_clientModel, tip_info->block_height, tip_info->block_time, tip_info->block_hash, tip_info->verification_progress);

        updateProxyIcon();

#ifdef ENABLE_WALLET
        if(walletFrame)
        {
            // The staking clock reads the height and the tip's time from the
            // model's caches, and the first read of each asks the node behind
            // the chain lock. Asked here, where the window is being set up, so
            // that no tick of the clock waits for that lock. Only with a
            // wallet frame: without one the clock reads neither.
            _clientModel->getNumBlocks();
            _clientModel->getTipTime();
            walletFrame->setClientModel(_clientModel);
        }
#endif // ENABLE_WALLET
        unitDisplayControl->setOptionsModel(_clientModel->getOptionsModel());

        OptionsModel* optionsModel = _clientModel->getOptionsModel();
        if (optionsModel && trayIcon) {
            // be aware of the tray icon disable state change reported by the OptionsModel object.
            connect(optionsModel, &OptionsModel::showTrayIconChanged, trayIcon, &QSystemTrayIcon::setVisible);

            // initialize the disable state of the tray icon with the current value in the model.
            trayIcon->setVisible(optionsModel->getShowTrayIcon());

            connect(optionsModel, &OptionsModel::coinJoinEnabledChanged, this, &BitcoinGUI::updateCoinJoinVisibility);
        }
    } else {
        // Disable possibility to show main window via action
        toggleHideAction->setEnabled(false);
        if(trayIconMenu)
        {
            // Disable context menu on tray icon
            trayIconMenu->clear();
        }
        // The menus too: their actions use the wallet controller, which is about to be deleted
        appMenuBar->clear();
        // Propagate cleared model to child objects
        rpcConsole->setClientModel(nullptr);
#ifdef ENABLE_WALLET
        if (walletFrame)
        {
            walletFrame->setClientModel(nullptr);
        }
#endif // ENABLE_WALLET
        unitDisplayControl->setOptionsModel(nullptr);

#ifdef Q_OS_MAC
        if(dockIconMenu)
        {
            // Disable context menu on dock icon
            dockIconMenu->clear();
        }
#endif
    }

    updateCoinJoinVisibility();
}

#ifdef ENABLE_WALLET
void BitcoinGUI::setWalletController(WalletController* wallet_controller)
{
    assert(!m_wallet_controller);
    assert(wallet_controller);

    m_wallet_controller = wallet_controller;

    m_create_wallet_action->setEnabled(true);
    m_open_wallet_action->setEnabled(true);
    m_open_wallet_action->setMenu(m_open_wallet_menu);
    if (walletFrame) walletFrame->setOpenWalletMenu(m_open_wallet_menu);
    toggleStakingAction->setEnabled(true);
    toggleStakingAction->setMenu(toggleStakingMenu);

    GUIUtil::ExceptionSafeConnect(wallet_controller, &WalletController::walletAdded, this, &BitcoinGUI::addWallet);
    connect(wallet_controller, &WalletController::walletRemoved, this, &BitcoinGUI::removeWallet);

    // Building a view can deliver a queued unload of any of these wallets (see
    // addWallet), so a model further down the list may be gone by its turn.
    const std::vector<WalletModel*> open_wallets = m_wallet_controller->getOpenWallets();
    const std::vector<QPointer<WalletModel>> wallet_models(open_wallets.begin(), open_wallets.end());
    for (const QPointer<WalletModel>& wallet_model : wallet_models) {
        if (wallet_model) addWallet(wallet_model);
    }
}

WalletController* BitcoinGUI::getWalletController()
{
    return m_wallet_controller;
}

void BitcoinGUI::addWallet(WalletModel* walletModel)
{
    if (!walletFrame) return;

    // Building the view spins the event loop (SendCoinsDialog::addEntry calls
    // processEvents), which can deliver a queued unload of this very wallet:
    // the controller then deletes the model while its view is still being
    // built, and the view below would be given a dead model. A model gone by
    // the time the view is ready gets no view.
    const QPointer<WalletModel> model_alive(walletModel);
    WalletView* wallet_view = new WalletView(walletFrame);
    if (model_alive.isNull()) {
        delete wallet_view;
        return;
    }
    if (!walletFrame->addWallet(walletModel, wallet_view)) return;

    rpcConsole->addWallet(walletModel);
    if (m_wallet_selector->count() == 0) {
        setWalletActionsEnabled(true);
    } else if (m_wallet_selector->count() == 1) {
        m_wallet_selector_action->setVisible(true);
    }

    connect(wallet_view, &WalletView::outOfSyncWarningClicked, this, &BitcoinGUI::showModalOverlay);
    connect(wallet_view, &WalletView::transactionClicked, this, &BitcoinGUI::gotoHistoryPage);
    connect(wallet_view, &WalletView::coinsSent, this, &BitcoinGUI::gotoHistoryPage);
    connect(wallet_view, &WalletView::receiveClicked, this, &BitcoinGUI::gotoReceiveCoinsPage);
    connect(wallet_view, &WalletView::sendMixedClicked, this, [this] { gotoCoinJoinCoinsPage(); });
    connect(wallet_view, &WalletView::message, [this](const QString& title, const QString& message, unsigned int style) {
        this->message(title, message, style);
    });
    connect(wallet_view, &WalletView::mixingDone, this, [this](const QString& title, const QString& message, bool& told) {
        // By the switch itself: the pages learn of it one after the other, and in between one of them can ask the user something.
        if (isPrivacyModeActivated()) return;
        this->message(title, message, CClientUIInterface::MSG_INFORMATION);
        told = true;
    });
    connect(wallet_view, &WalletView::encryptionStatusChanged, this, &BitcoinGUI::updateWalletStatus);
    connect(wallet_view, &WalletView::incomingTransaction, this, &BitcoinGUI::incomingTransaction);
    connect(this, &BitcoinGUI::setPrivacy, wallet_view, &WalletView::setPrivacy);
    connect(wallet_view, &WalletView::skyTierChanged, this, &BitcoinGUI::updateSkyTier);
    wallet_view->setPrivacy(isPrivacyModeActivated());
    const QString display_name = walletModel->getDisplayName();
    m_wallet_selector->addItem(display_name, QVariant::fromValue(walletModel));
    updateSkyTier();
}

void BitcoinGUI::removeWallet(WalletModel* walletModel)
{
    if (!walletFrame) return;

    labelWalletHDStatusIcon->hide();
    labelWalletEncryptionIcon->hide();

    int index = m_wallet_selector->findData(QVariant::fromValue(walletModel));
    m_wallet_selector->removeItem(index);
    if (m_wallet_selector->count() == 0) {
        setWalletActionsEnabled(false);
        overviewButton->setChecked(true);
    } else if (m_wallet_selector->count() == 1) {
        m_wallet_selector_action->setVisible(false);
    }
    rpcConsole->removeWallet(walletModel);
    walletFrame->removeWallet(walletModel);
    updateSkyTier();
    updateWindowTitle();
}

void BitcoinGUI::setCurrentWallet(WalletModel* wallet_model)
{
    if (!walletFrame) return;
    walletFrame->setCurrentWallet(wallet_model);
    updateSkyTier();
    for (int index = 0; index < m_wallet_selector->count(); ++index) {
        if (m_wallet_selector->itemData(index).value<WalletModel*>() == wallet_model) {
            m_wallet_selector->setCurrentIndex(index);
            break;
        }
    }
    updateWindowTitle();
}

void BitcoinGUI::setCurrentWalletBySelectorIndex(int index)
{
    WalletModel* wallet_model = m_wallet_selector->itemData(index).value<WalletModel*>();
    if (wallet_model) setCurrentWallet(wallet_model);
}

void BitcoinGUI::removeAllWallets()
{
    if(!walletFrame)
        return;
    setWalletActionsEnabled(false);
    walletFrame->removeAllWallets();
    updateSkyTier();
}

void BitcoinGUI::updateSkyTier()
{
    // The sky shows the level of the wallet on screen. Another wallet's
    // level is not its business, and no wallet means the plain field.
    auto* sky = qobject_cast<StarfieldWidget*>(centralWidget());
    if (sky == nullptr) return;
    const WalletView* view = walletFrame ? walletFrame->currentWalletView() : nullptr;
    sky->setSkyTier(view ? view->skyTier() : 0);
}
#endif // ENABLE_WALLET

void BitcoinGUI::setWalletActionsEnabled(bool enabled)
{
    m_wallet_actions_enabled = enabled;
#ifdef ENABLE_WALLET
    if (walletFrame != nullptr) {
        // NOTE: overviewButton is always enabled
        setPageUsable(sendCoinsButton, enabled);
        // CoinJoin's page also needs CoinJoin on; updateCoinJoinVisibility
        // sets it again when that changes.
        setPageUsable(coinJoinCoinsButton, enabled && clientModel->coinJoinOptions().isEnabled());
        setPageUsable(receiveCoinsButton, enabled);
        setPageUsable(historyButton, enabled);
        if (multisigButton) setPageUsable(multisigButton, enabled);
        updateNavigationShortcuts();
    }
#endif // ENABLE_WALLET

    sendCoinsMenuAction->setEnabled(enabled);
#ifdef ENABLE_WALLET
    coinJoinCoinsMenuAction->setEnabled(enabled && clientModel->coinJoinOptions().isEnabled());
#else
    coinJoinCoinsMenuAction->setEnabled(enabled);
#endif // ENABLE_WALLET
    receiveCoinsMenuAction->setEnabled(enabled);

    toggleStakingAction->setEnabled(enabled);
    encryptWalletAction->setEnabled(enabled);
    backupWalletAction->setEnabled(enabled);
    changePassphraseAction->setEnabled(enabled);
    unlockWalletAction->setEnabled(enabled);
    lockWalletAction->setEnabled(enabled);
    signMessageAction->setEnabled(enabled);
    verifyMessageAction->setEnabled(enabled);
    if (multisigAction) multisigAction->setEnabled(enabled);
    usedSendingAddressesAction->setEnabled(enabled);
    usedReceivingAddressesAction->setEnabled(enabled);
    openAction->setEnabled(enabled);
    m_close_wallet_action->setEnabled(enabled);
    m_close_all_wallets_action->setEnabled(enabled);
#ifdef ENABLE_WALLET
    if (GUIUtil::isModernTheme()) updateWalletLockButton(m_encryption_status);
#endif
}

void BitcoinGUI::createTrayIcon()
{
    assert(QSystemTrayIcon::isSystemTrayAvailable());

    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        trayIcon = new QSystemTrayIcon(m_network_style.getTrayAndWindowIcon(), this);
        QString toolTip = tr("%1 client").arg(PACKAGE_NAME) + " " + m_network_style.getTitleAddText();
        trayIcon->setToolTip(toolTip);
    }
}

void BitcoinGUI::createIconMenu(QMenu *pmenu)
{
    // Configuration of the tray icon (or dock icon) icon menu
#ifndef Q_OS_MAC
    // Note: On macOS, the Dock icon is used to provide the tray's functionality.
    trayIconMenu->addAction(toggleHideAction);
    trayIconMenu->addSeparator();
#endif
    if (enableWallet) {
        pmenu->addAction(sendCoinsMenuAction);
        pmenu->addAction(coinJoinCoinsMenuAction);
        pmenu->addAction(receiveCoinsMenuAction);
        pmenu->addSeparator();
        pmenu->addAction(signMessageAction);
        pmenu->addAction(verifyMessageAction);
        pmenu->addSeparator();
    }
    pmenu->addAction(optionsAction);
    pmenu->addAction(openInfoAction);
    pmenu->addAction(openRPCConsoleAction);
    pmenu->addAction(openGraphAction);
    pmenu->addAction(openPeersAction);
    if (enableWallet) {
        pmenu->addAction(openRepairAction);
    }
    pmenu->addSeparator();
    pmenu->addAction(openConfEditorAction);
    if (enableWallet) {
        pmenu->addAction(showBackupsAction);
    }
#ifndef Q_OS_MAC // This is built-in on macOS
    pmenu->addSeparator();
    pmenu->addAction(quitAction);
#endif
}

#ifndef Q_OS_MAC
void BitcoinGUI::trayIconActivated(QSystemTrayIcon::ActivationReason reason)
{
    if(reason == QSystemTrayIcon::Trigger)
    {
        // Click on system tray icon triggers show/hide of the main window
        toggleHidden();
    }
}
#else
void BitcoinGUI::macosDockIconActivated()
{
    showNormalIfMinimized();
    activateWindow();
}
#endif

void BitcoinGUI::optionsClicked()
{
    openOptionsDialogWithTab(OptionsDialog::TAB_MAIN);
}

void BitcoinGUI::aboutClicked()
{
    if(!clientModel)
        return;

    HelpMessageDialog dlg(this, HelpMessageDialog::about);
    dlg.exec();
}

void BitcoinGUI::showDebugWindow()
{
    GUIUtil::bringToFront(rpcConsole);
    Q_EMIT consoleShown(rpcConsole);
}

void BitcoinGUI::showInfo()
{
    rpcConsole->setTabFocus(RPCConsole::TabTypes::INFO);
    showDebugWindow();
}

void BitcoinGUI::showConsole()
{
    rpcConsole->setTabFocus(RPCConsole::TabTypes::CONSOLE);
    showDebugWindow();
}

void BitcoinGUI::showGraph()
{
    rpcConsole->setTabFocus(RPCConsole::TabTypes::GRAPH);
    showDebugWindow();
}

void BitcoinGUI::showPeers()
{
    rpcConsole->setTabFocus(RPCConsole::TabTypes::PEERS);
    showDebugWindow();
}

void BitcoinGUI::showRepair()
{
    rpcConsole->setTabFocus(RPCConsole::TabTypes::REPAIR);
    showDebugWindow();
}

void BitcoinGUI::showConfEditor()
{
    GUIUtil::openConfigfile();
}

void BitcoinGUI::showBackups()
{
    GUIUtil::showBackups();
}

void BitcoinGUI::showHelpMessageClicked()
{
    GUIUtil::bringToFront(helpMessageDialog);
}

void BitcoinGUI::showCoinJoinHelpClicked()
{
    if(!clientModel)
        return;

    HelpMessageDialog dlg(this, HelpMessageDialog::pshelp);
    dlg.exec();
}

#ifdef ENABLE_WALLET
void BitcoinGUI::openClicked()
{
    OpenURIDialog dlg(this);
    if(dlg.exec())
    {
        Q_EMIT receivedURI(dlg.getURI());
    }
}

void BitcoinGUI::highlightTabButton(QAbstractButton *button, bool checked)
{
    const int fontSize = GUIUtil::isModernTheme() ? 12 : 16;
    GUIUtil::setFont({button}, checked ? GUIUtil::FontWeight::Bold : GUIUtil::FontWeight::Normal,
                     fontSize);
    GUIUtil::updateFonts();
}

void BitcoinGUI::gotoGovernancePage()
{
    QSettings settings;
    if (settings.value("fShowGovernanceTab").toBool() && governanceButton) {
        governanceButton->setChecked(true);
        revealMorePage();
        if (walletFrame) walletFrame->gotoGovernancePage();
    }
}

void BitcoinGUI::gotoOverviewPage()
{
    overviewButton->setChecked(true);
    if (walletFrame) walletFrame->gotoOverviewPage();
}

void BitcoinGUI::gotoHistoryPage()
{
    historyButton->setChecked(true);
    if (walletFrame) walletFrame->gotoHistoryPage();
}

void BitcoinGUI::gotoMultisigPage()
{
    QSettings settings;
    if (settings.value("fShowMultisigTab", false).toBool() && multisigButton) {
        multisigButton->setChecked(true);
        revealMorePage();
        if (walletFrame) walletFrame->gotoMultisigPage();
    }
}

void BitcoinGUI::gotoMasternodePage()
{
    QSettings settings;
    if (settings.value("fShowMasternodesTab").toBool() && masternodeButton) {
        masternodeButton->setChecked(true);
        revealMorePage();
        if (walletFrame) walletFrame->gotoMasternodePage();
    }
}

void BitcoinGUI::gotoReceiveCoinsPage()
{
    receiveCoinsButton->setChecked(true);
    if (walletFrame) walletFrame->gotoReceiveCoinsPage();
}

void BitcoinGUI::gotoSendCoinsPage(QString addr)
{
    sendCoinsButton->setChecked(true);
    if (walletFrame) walletFrame->gotoSendCoinsPage(addr);
}

void BitcoinGUI::gotoCoinJoinCoinsPage(QString addr)
{
    coinJoinCoinsButton->setChecked(true);
    revealMorePage();
    if (walletFrame) walletFrame->gotoCoinJoinCoinsPage(addr);
}

void BitcoinGUI::gotoSignMessageTab(QString addr)
{
    if (walletFrame) walletFrame->gotoSignMessageTab(addr);
}

void BitcoinGUI::gotoVerifyMessageTab(QString addr)
{
    if (walletFrame) walletFrame->gotoVerifyMessageTab(addr);
}
void BitcoinGUI::gotoLoadPSBT(bool from_clipboard)
{
    if (walletFrame) walletFrame->gotoLoadPSBT(from_clipboard);
}
#endif // ENABLE_WALLET

void BitcoinGUI::updateNetworkState()
{
    if (clientModel == nullptr) {
        return;
    }

    static int nCountPrev{0};
    static bool fNetworkActivePrev{false};
    int count = clientModel->getNumConnections();
    bool fNetworkActive = m_node.getNetworkActive();
    QString icon;
    GUIUtil::ThemedColor color = GUIUtil::ThemedColor::ORANGE;
    switch(count)
    {
    case 0: icon = "connect_4"; color = GUIUtil::ThemedColor::ICON_ALTERNATIVE_COLOR; break;
    case 1: case 2: icon = "connect_1"; break;
    case 3: case 4: case 5: icon = "connect_2"; break;
    case 6: case 7: icon = "connect_3"; break;
    default: icon = "connect_4"; color = GUIUtil::ThemedColor::GREEN; break;
    }

    labelBlocksIcon->setVisible(count > 0);
    updateProgressBarVisibility();

    bool fNetworkBecameActive = (!fNetworkActivePrev && fNetworkActive) || (nCountPrev == 0 && count > 0);
    bool fNetworkBecameInactive = (fNetworkActivePrev && !fNetworkActive) || (nCountPrev > 0 && count == 0);

    if (fNetworkBecameActive) {
        // If the sync process still signals synced after five seconds represent it in the UI.
        if (m_node.masternodeSync().isSynced()) {
            QTimer::singleShot(5000, this, [&]() {
                if (clientModel->getNumConnections() > 0 && m_node.masternodeSync().isSynced()) {
                    setAdditionalDataSyncProgress(1);
                }
            });
        }
        startSpinner();
    } else if (fNetworkBecameInactive) {
        labelBlocksIcon->hide();
        stopSpinner();
    }

    if (fNetworkBecameActive || fNetworkBecameInactive) {
        setNumBlocks(m_node.getNumBlocks(), QDateTime::fromSecsSinceEpoch(m_node.getLastBlockTime()), QString::fromStdString(m_node.getLastBlockHash()), m_node.getVerificationProgress(), SyncType::BLOCK_SYNC, SynchronizationState::INIT_DOWNLOAD);
    }

    nCountPrev = count;
    fNetworkActivePrev = fNetworkActive;

    QString tooltip;
    if (fNetworkActive) {
        //: A substring of the tooltip.
        tooltip = tr("%n active connection(s) to DeFCoN network", "", count);
    } else {
        tooltip = tr("Network activity disabled");
        icon = "connect_4";
        color = GUIUtil::ThemedColor::RED;
    }

    // Don't word-wrap this (fixed-width) tooltip
    tooltip = QLatin1String("<nobr>") + tooltip + QLatin1String("<br>") +
              //: A substring of the tooltip. "More actions" are available via the context menu.
              tr("Click for more actions.") + QLatin1String("</nobr>");

    if (fNetworkActive && count == 0) {
        startConnectingAnimation();
    }
    if (!fNetworkActive || count > 0) {
        stopConnectingAnimation();
        const int bars = count == 0 ? 1 : icon.right(1).toInt() + 1;
        const QString glyph = !fNetworkActive ? QStringLiteral("network-off") : QStringLiteral("antenna-bars-%1").arg(bars);
        GUIUtil::setThemedPixmap(labelConnectionsIcon, icon, glyph, QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), color);
    }
    labelConnectionsIcon->setToolTip(tooltip);
}

void BitcoinGUI::setNumConnections(int count)
{
    updateNetworkState();
}

void BitcoinGUI::setNetworkActive(bool network_active)
{
    updateNetworkState();
    m_network_context_menu->clear();
    m_network_context_menu->addAction(
        //: A context menu item. The "Peers tab" is an element of the "Node window".
        tr("Show Peers tab"),
        [this] {
            rpcConsole->setTabFocus(RPCConsole::TabTypes::PEERS);
            showDebugWindow();
        });
    m_network_context_menu->addAction(
        network_active ?
            //: A context menu item.
            tr("Disable network activity") :
            //: A context menu item. The network activity was disabled previously.
            tr("Enable network activity"),
        [this, new_state = !network_active] { m_node.setNetworkActive(new_state); });
}

void BitcoinGUI::updateHeadersSyncProgressLabel()
{
    int64_t headersTipTime = clientModel->getHeaderTipTime();
    int headersTipHeight = clientModel->getHeaderTipHeight();
    int estHeadersLeft = (GetTime() - headersTipTime) / Params().GetConsensus().nPowTargetSpacing;
    if (estHeadersLeft > HEADER_HEIGHT_DELTA_SYNC)
        progressBarLabel->setText(tr("Syncing Headers (%1%)…").arg(QString::number(100.0 / (headersTipHeight+estHeadersLeft)*headersTipHeight, 'f', 1)));
}

void BitcoinGUI::openOptionsDialogWithTab(OptionsDialog::Tab tab)
{
    if (!clientModel || !clientModel->getOptionsModel())
        return;

    const QString previousTheme = GUIUtil::getActiveTheme();
    OptionsDialog dlg(this, enableWallet);
    dlg.setCurrentTab(tab);
    dlg.setModel(clientModel->getOptionsModel());
    connect(&dlg, &OptionsDialog::appearanceChanged, [=]() {
        applyThemeLayout();
        updateWidth();
    });
    const int result = dlg.exec();

    applyThemeLayout();
    updateCoinJoinVisibility();

    if (result == QDialog::Accepted && previousTheme != GUIUtil::getActiveTheme() && rpcConsole) {
        rpcConsole->restartClient();
    }
}

void BitcoinGUI::updateProgressBarVisibility()
{
    if (clientModel == nullptr) {
        return;
    }
    // Show the progress bar label if the network is active + we are out of sync or we have no connections.
    bool fShowProgressBarLabel = m_node.getNetworkActive() && (!m_node.masternodeSync().isSynced() || clientModel->getNumConnections() == 0);
    // Show the progress bar only if the the network active + we are not synced + we have any connection. Unlike with the label
    // which gives an info text about the connecting phase there is no reason to show the progress bar if we don't have connections
    // since it will not get any updates in this case.
    bool fShowProgressBar = m_node.getNetworkActive() && !m_node.masternodeSync().isSynced() && clientModel->getNumConnections() > 0;
    // Abyss says this once, in the Overview's network bar. The status bar keeps
    // only the block icon, which opens the detailed sync window on a click.
    const bool classic = !GUIUtil::isModernTheme();
    progressBarLabel->setVisible(classic && fShowProgressBarLabel);
    progressBar->setVisible(classic && fShowProgressBar);
}

void BitcoinGUI::updateCoinJoinVisibility()
{
#ifdef ENABLE_WALLET
    bool fEnabled = m_node.coinJoinOptions().isEnabled();
#else
    bool fEnabled = false;
#endif
    // The CoinJoin page shows or hides with the More header's state in Abyss,
    // and the Alt+N numbers follow (updateMoreGroup). Its usability has two
    // inputs, a wallet and CoinJoin on, and this is where the second changes.
    if (appToolBar != nullptr) {
        m_coinjoin_tab_enabled = fEnabled;
        setPageUsable(coinJoinCoinsButton, m_wallet_actions_enabled && fEnabled);
        updateMoreGroup();
    }
    coinJoinCoinsMenuAction->setVisible(fEnabled);
    showCoinJoinHelpAction->setVisible(fEnabled);
    updateWidth();
}

namespace {
//! The least page area the Abyss window keeps beside the sidebar.
constexpr QSize MODERN_PAGE_AREA_MINIMUM{480, 360};
} // namespace

QSize BitcoinGUI::modernWindowSize(const QSize& page_area) const
{
    // The sidebar stands beside the frame, as tall as its buttons need.
    const bool sidebar = appToolBar != nullptr && !appToolBar->isHidden();
#ifdef ENABLE_WALLET
    // Once the window has been laid out, what stands around the page area is
    // measured, not added up: the sidebar is often wider than its hint, and
    // the bars taller. Across: the window less the frame's scroll area (the
    // sidebar, the frame's padding). Down: the frame's padding, then what
    // stands outside the central widget (the menu, tool and status bars).
    const QWidget* central = centralWidget();
    if (walletFrame != nullptr && central != nullptr && isVisible()) {
        const auto* area = walletFrame->findChild<QScrollArea*>("abyssPageScroll", Qt::FindDirectChildrenOnly);
        if (area != nullptr && area->isVisible()) {
            int column = page_area.height() + walletFrame->height() - area->height();
            if (sidebar) column = std::max(column, appToolBar->sizeHint().height());
            return {page_area.width() + width() - area->width(), column + height() - central->height()};
        }
    }
#endif // ENABLE_WALLET
    // Before that, from margins and size hints (applyModernWindowMinimum asks
    // before the first layout too). The page area stands in the wallet frame,
    // inside its margins (the stylesheet's padding becomes the frame's
    // contents margins) and its layout's.
    int width = page_area.width();
    int height = page_area.height();
#ifdef ENABLE_WALLET
    if (walletFrame != nullptr) {
        QMargins around = walletFrame->contentsMargins();
        if (const QLayout* inner = walletFrame->layout()) around += inner->contentsMargins();
        width += around.left() + around.right();
        height += around.top() + around.bottom();
    }
#endif // ENABLE_WALLET
    if (sidebar) {
        const QSize bar = appToolBar->sizeHint();
        width += bar.width();
        height = std::max(height, bar.height());
    }
    // Above and below: the menu bar when it is the window's own, the quick
    // controls' bar when they stand apart from a native menu bar (macOS), and
    // the status bar.
    if (appMenuBar != nullptr && !appMenuBar->isNativeMenuBar() && !appMenuBar->isHidden()) height += appMenuBar->sizeHint().height();
    if (abyssQuickControlsBar != nullptr && !abyssQuickControlsBar->isHidden()) height += abyssQuickControlsBar->sizeHint().height();
    if (const QStatusBar* bar = findChild<QStatusBar*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (!bar->isHidden()) height += bar->sizeHint().height();
    }
    return {width, height};
}

void BitcoinGUI::fitWalletPage()
{
#ifdef ENABLE_WALLET
    if (!m_page_fit_pending || !GUIUtil::isModernTheme() || walletFrame == nullptr || walletFrame->currentWalletView() == nullptr) return;
    if (m_initial_geometry_pending || !isVisible() || isMinimized() || isMaximized() || isFullScreen()) return;
    m_page_fit_pending = false;
    QSize page_whole = modernWindowSize(walletFrame->pageWhole());
    if (const QScreen* display = screen()) {
        const QSize frame_extra = frameGeometry().size() - size();
        page_whole = page_whole.boundedTo(display->availableGeometry().size() - frame_extra);
    }
    // Only ever grows: a window already larger keeps its size. A first start
    // was centred at its opening size; grown, it is centred again, so that it
    // grows to both sides. Switched into Abyss, it keeps its place.
    const bool centre = m_page_fit_centre;
    m_page_fit_centre = false;
    const QSize wanted = size().expandedTo(page_whole);
    if (wanted != size()) {
        resize(wanted);
        GUIUtil::fitWindowToScreen(this, centre);
    }
#endif // ENABLE_WALLET
}

//! The window may not be dragged smaller than the sidebar and a working page
//! area; a page that needs more than the window gives it scrolls (the pages
//! stand in WalletFrame's scroll area, which asks the layout for no more than
//! a scroll area does). The pages still publish what they need: WalletFrame's
//! pageMinimum() is what fitWalletPage grows a new window to, once.
//!
//! setMinimumSize() replaces the minimum the layout derives from its content
//! rather than raising it, so the value handed to it has to include that
//! content minimum: the sidebar with every button it shows, the menu and the
//! status bar.
//!
//! Held under the screen either way. A window that cannot be resized onto the
//! display is a worse fault than a page that has to scroll.
//!
//! Because it replaces rather than raises, the figure also goes stale: a
//! sidebar button shown or hidden changes it. That is why this is called on
//! every layout request and not only when the theme changes. Setting the same
//! value again is skipped, so the layout request it would itself provoke stops
//! there.
void BitcoinGUI::applyModernWindowMinimum()
{
    if (!GUIUtil::isModernTheme() || walletFrame == nullptr) {
        return;
    }
    // The pages scroll (WalletFrame's scroll area), so the layout no longer
    // asks for the page on show: the window may be made smaller than a page.
    // What it keeps is the sidebar with every button it shows in sight,
    // beside a page area one can still work in.
    const QSize content = (layout() != nullptr ? layout()->minimumSize() : minimumSizeHint()).expandedTo(modernWindowSize(MODERN_PAGE_AREA_MINIMUM));
    QSize limit(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    if (const QScreen* display = screen()) {
        const QSize frame_extra = frameGeometry().size() - size();
        limit = (display->availableGeometry().size() - frame_extra).expandedTo(QSize(1, 1));
    }
    const QSize wanted(std::min(content.width(), limit.width()), std::min(content.height(), limit.height()));
    if (minimumSize() != wanted) {
        setMinimumSize(wanted);
    }
}

bool BitcoinGUI::event(QEvent* e)
{
    if (e->type() == QEvent::LayoutRequest) {
        const QSize previous_minimum = minimumSize();
        applyModernWindowMinimum();
        if (minimumSize() != previous_minimum && !m_initial_geometry_pending && isVisible() && GUIUtil::isModernTheme()) {
            // A wallet can finish loading after the window was first shown.
            // Keep its enlarged layout on-screen without recentering it.
            QTimer::singleShot(0, this, [this] {
                if (GUIUtil::isModernTheme()) GUIUtil::fitWindowToScreen(this, false);
            });
        }
        // The minimum no longer grows the window to its first wallet: a window
        // opened without a saved geometry, or switched into Abyss, does that
        // once, from the event loop, when the page has been laid out.
        if (m_page_fit_pending) QTimer::singleShot(0, this, &BitcoinGUI::fitWalletPage);
    }
    return QMainWindow::event(e);
}

void BitcoinGUI::updateWidth()
{
    if (walletFrame == nullptr) {
        return;
    }
    if (windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen)) {
        return;
    }
    if (GUIUtil::isModernTheme()) {
        constexpr int modernMinimumWidth{1200};
        applyModernWindowMinimum();
        // 1200 is the width a window opens at without a saved geometry. Once
        // it is on screen it keeps the size it was given, smaller than a page
        // too (the pages scroll): a restore from the tray (showEvent), a
        // CoinJoin switch or a saved geometry no longer widens it.
        const int preferred_width = m_initial_geometry_pending && !m_window_geometry_restored ? modernMinimumWidth : 0;
        QSize wanted(std::max({width(), minimumWidth(), preferred_width}), std::max(height(), minimumHeight()));
        // The preferred width gives way to the screen, as the minimum does in
        // applyModernWindowMinimum. Below 1200 logical pixels -- a small display
        // or a high scaling factor -- every call, showEvent's included, pushed
        // the window past the screen edge.
        if (const QScreen* display = screen()) {
            const QSize frame_extra = frameGeometry().size() - size();
            wanted = wanted.boundedTo(display->availableGeometry().size() - frame_extra).expandedTo(minimumSize());
        }
        if (wanted != size()) {
            resize(wanted);
            // Grown in place, the window can still cross the right or bottom edge.
            if (!m_initial_geometry_pending && isVisible()) {
                QTimer::singleShot(0, this, [this] {
                    if (GUIUtil::isModernTheme()) GUIUtil::fitWindowToScreen(this, false);
                });
            }
        }
        return;
    }
    int nWidthWidestButton{0};
    int nButtonsVisible{0};
    for (QAbstractButton* button : tabGroup->buttons()) {
        if (!button->isEnabled()) {
            continue;
        }
        QFontMetrics fm(button->font());
        nWidthWidestButton = std::max<int>(nWidthWidestButton, GUIUtil::TextWidth(fm, button->text()));
        ++nButtonsVisible;
    }
    // Add 30 per button as padding and use minimum 980 which is the minimum required to show all tab's contents
    // Use nButtonsVisible + 1 <- for the dash logo
    int nWidth = std::max<int>(980, (nWidthWidestButton + 30) * (nButtonsVisible + 1));
    // Both dimensions, not the width alone: the modern theme sets a minimum
    // height too (applyModernWindowMinimum), and these themes never had one.
    // Setting only the width would leave the Abyss height in force after a
    // switch, and the window could not be made shorter until a restart.
    setMinimumSize(nWidth, 0);

    // Resize to new minimum width but don't shrink window
    resize(std::max(width(), nWidth), height());
}

void BitcoinGUI::setNumBlocks(int count, const QDateTime& blockDate, const QString& blockHash, double nVerificationProgress, SyncType synctype, SynchronizationState sync_state)
{
#ifdef Q_OS_MAC
    // Disabling macOS App Nap on initial sync, disk, reindex operations and mixing.
    bool disableAppNap = !m_node.masternodeSync().isSynced() || sync_state != SynchronizationState::POST_INIT;
#ifdef ENABLE_WALLET
    if (enableWallet) {
        for (const auto& wallet : m_node.walletLoader().getWallets()) {
            m_node.coinJoinLoader()->WithClient(wallet->getWalletName(), [&](auto& client) { disableAppNap |= client.isMixing(); });
        }
    }
#endif // ENABLE_WALLET
    if (disableAppNap) {
        m_app_nap_inhibitor->disableAppNap();
    } else {
        m_app_nap_inhibitor->enableAppNap();
    }
#endif // Q_OS_MAC

    if (modalOverlay)
    {
        if (synctype != SyncType::BLOCK_SYNC)
            modalOverlay->setKnownBestHeight(count, blockDate);
        else
            modalOverlay->tipUpdate(count, blockDate, nVerificationProgress);
    }
    if (!clientModel)
        return;

    updateProgressBarVisibility();

    // Prevent orphan statusbar messages (e.g. hover Quit in main menu, wait until chain-sync starts -> garbled text)
    statusBar()->clearMessage();

    // Acquire current block source
    enum BlockSource blockSource = clientModel->getBlockSource();
    switch (blockSource) {
        case BlockSource::NETWORK:
            if (synctype == SyncType::HEADER_SYNC) {
                updateHeadersSyncProgressLabel();
                return;
            }
            progressBarLabel->setText(tr("Synchronizing with network…"));
            updateHeadersSyncProgressLabel();
            break;
        case BlockSource::DISK:
            if (synctype != SyncType::BLOCK_SYNC) {
                progressBarLabel->setText(tr("Indexing blocks on disk…"));
            } else {
                progressBarLabel->setText(tr("Processing blocks on disk…"));
            }
            break;
        case BlockSource::REINDEX:
            progressBarLabel->setText(tr("Reindexing blocks on disk…"));
            break;
        case BlockSource::NONE:
            if (synctype != SyncType::BLOCK_SYNC) {
                return;
            }
            progressBarLabel->setText(tr("Connecting to peers…"));
            break;
    }

    QString tooltip;

    QDateTime currentDate = QDateTime::currentDateTime();
    qint64 secs = blockDate.secsTo(currentDate);

    tooltip = tr("Processed %n block(s) of transaction history.", "", count);

    // Set icon state: spinning if catching up, tick otherwise
#ifdef ENABLE_WALLET
    if (walletFrame) {
        if(secs < MAX_BLOCK_TIME_GAP) {
            modalOverlay->showHide(true, true);
            // TODO instead of hiding it forever, we should add meaningful information about MN sync to the overlay
            modalOverlay->hideForever();
        } else {
            modalOverlay->showHide();
        }
    }
#endif // ENABLE_WALLET

    if(!m_node.masternodeSync().isBlockchainSynced())
    {
        QString timeBehindText = GUIUtil::formatNiceTimeOffset(secs);

        progressBar->setFormat(tr("%1 behind").arg(timeBehindText));
        progressBar->setMaximum(1000000000);
        progressBar->setValue(nVerificationProgress * 1000000000.0 + 0.5);

        tooltip = tr("Catching up…") + QString("<br>") + tooltip;

#ifdef ENABLE_WALLET
        if(walletFrame)
        {
            walletFrame->showOutOfSyncWarning(true);
        }
#endif // ENABLE_WALLET

        tooltip += QString("<br>");
        tooltip += tr("Last received block was generated %1 ago.").arg(timeBehindText);
        tooltip += QString("<br>");
        tooltip += tr("Transactions after this will not yet be visible.");
    } else if (!m_node.gov().isEnabled()) {
        setAdditionalDataSyncProgress(1);
    }

    // Don't word-wrap this (fixed-width) tooltip
    tooltip = QString("<nobr>") + tooltip + QString("</nobr>");

    labelBlocksIcon->setToolTip(tooltip);
    progressBarLabel->setToolTip(tooltip);
    progressBar->setToolTip(tooltip);
}

void BitcoinGUI::setAdditionalDataSyncProgress(double nSyncProgress)
{
    if(!clientModel)
        return;

    // If masternodeSync->Reset() has been called make sure status bar shows the correct information.
    if (nSyncProgress == -1) {
        setNumBlocks(m_node.getNumBlocks(), QDateTime::fromSecsSinceEpoch(m_node.getLastBlockTime()), QString::fromStdString(m_node.getLastBlockHash()), m_node.getVerificationProgress(), SyncType::BLOCK_SYNC, SynchronizationState::INIT_DOWNLOAD);
        if (clientModel->getNumConnections()) {
            labelBlocksIcon->show();
            startSpinner();
        }
        return;
    }

    // No additional data sync should be happening while blockchain is not synced, nothing to update
    if(!m_node.masternodeSync().isBlockchainSynced())
        return;

    // Prevent orphan statusbar messages (e.g. hover Quit in main menu, wait until chain-sync starts -> garbelled text)
    statusBar()->clearMessage();

    QString tooltip;

    // Set icon state: spinning if catching up, tick otherwise
    QString strSyncStatus;
    tooltip = tr("Up to date") + QString(".<br>") + tooltip;

#ifdef ENABLE_WALLET
    if(walletFrame)
        walletFrame->showOutOfSyncWarning(false);
#endif // ENABLE_WALLET

    updateProgressBarVisibility();

    if(m_node.masternodeSync().isSynced()) {
        stopSpinner();
        GUIUtil::setThemedPixmap(labelBlocksIcon, "synced", "circle-check", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::GREEN);
        uiReadyForStaking = true;
    } else {
        progressBar->setFormat(tr("Synchronizing additional data: %p%"));
        progressBar->setMaximum(1000000000);
        progressBar->setValue(nSyncProgress * 1000000000.0 + 0.5);
        uiReadyForStaking = false;
    }

    strSyncStatus = QString(m_node.masternodeSync().getSyncStatus().c_str());
    progressBarLabel->setText(strSyncStatus);
    tooltip = strSyncStatus + QString("<br>") + tooltip;

    // Don't word-wrap this (fixed-width) tooltip
    tooltip = QString("<nobr>") + tooltip + QString("</nobr>");

    labelBlocksIcon->setToolTip(tooltip);
    progressBarLabel->setToolTip(tooltip);
    progressBar->setToolTip(tooltip);
}

void BitcoinGUI::message(const QString& title, QString message, unsigned int style, bool* ret, const QString& detailed_message)
{
    // Default title. On macOS, the window title is ignored (as required by the macOS Guidelines).
    QString strTitle{PACKAGE_NAME};
    // Default to information icon
    int nMBoxIcon = QMessageBox::Information;
    int nNotifyIcon = Notificator::Information;

    QString msgType;
    if (!title.isEmpty()) {
        msgType = title;
    } else {
        switch (style) {
        case CClientUIInterface::MSG_ERROR:
            msgType = tr("Error");
            message = tr("Error: %1").arg(message);
            break;
        case CClientUIInterface::MSG_WARNING:
            msgType = tr("Warning");
            message = tr("Warning: %1").arg(message);
            break;
        case CClientUIInterface::MSG_INFORMATION:
            msgType = tr("Information");
            // No need to prepend the prefix here.
            break;
        default:
            break;
        }
    }

    if (!msgType.isEmpty()) {
        strTitle += " - " + msgType;
    }

    if (style & CClientUIInterface::ICON_ERROR) {
        nMBoxIcon = QMessageBox::Critical;
        nNotifyIcon = Notificator::Critical;
    } else if (style & CClientUIInterface::ICON_WARNING) {
        nMBoxIcon = QMessageBox::Warning;
        nNotifyIcon = Notificator::Warning;
    }

    if (style & CClientUIInterface::MODAL) {
        // Check for buttons, use OK as default, if none was supplied
        QMessageBox::StandardButton buttons;
        if (!(buttons = (QMessageBox::StandardButton)(style & CClientUIInterface::BTN_MASK)))
            buttons = QMessageBox::Ok;

        showNormalIfMinimized();
        QMessageBox mBox(static_cast<QMessageBox::Icon>(nMBoxIcon), strTitle, message, buttons, this);
        mBox.setTextFormat(Qt::PlainText);
        mBox.setDetailedText(detailed_message);
        int r = mBox.exec();
        if (ret != nullptr)
            *ret = r == QMessageBox::Ok;
    } else {
        notificator->notify(static_cast<Notificator::Class>(nNotifyIcon), strTitle, message);
    }
}

void BitcoinGUI::changeEvent(QEvent *e)
{
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::WindowStateChange) QTimer::singleShot(0, this, &BitcoinGUI::fitInitialWindowGeometry);
#ifndef Q_OS_MAC // Ignored on macOS
    if(e->type() == QEvent::WindowStateChange)
    {
        if(clientModel && clientModel->getOptionsModel() && clientModel->getOptionsModel()->getMinimizeToTray())
        {
            QWindowStateChangeEvent *wsevt = static_cast<QWindowStateChangeEvent*>(e);
            if(!(wsevt->oldState() & Qt::WindowMinimized) && isMinimized())
            {
                QTimer::singleShot(0, this, &BitcoinGUI::hide);
                e->ignore();
            }
            else if((wsevt->oldState() & Qt::WindowMinimized) && !isMinimized())
            {
                QTimer::singleShot(0, this, &BitcoinGUI::show);
                e->ignore();
            }
        }
    }
#endif
    if (e->type() == QEvent::StyleChange) {
        applyThemeLayout();
        updateNetworkState();
#ifdef ENABLE_WALLET
        if (walletFrame) {
            updateWalletStatus();
            setStakingStatus();
        }
#endif
        if (clientModel && GUIUtil::HasPixmap(labelProxyIcon)) {
            // Repaint a cached icon without clearing it or changing visibility.
            // A hidden proxy can then be enabled by the original cached path.
            GUIUtil::setThemedPixmap(labelProxyIcon, "proxy", "plug-connected",
                QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::GREEN);
        }
        if (m_node.masternodeSync().isSynced()) {
            GUIUtil::setThemedPixmap(labelBlocksIcon, "synced", "circle-check", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::GREEN);
        }
    }
}

void BitcoinGUI::closeEvent(QCloseEvent *event)
{
#ifndef Q_OS_MAC // Ignored on macOS
    if(clientModel && clientModel->getOptionsModel())
    {
        if(!clientModel->getOptionsModel()->getMinimizeOnClose())
        {
            // close rpcConsole in case it was open to make some space for the shutdown window
            rpcConsole->close();

            QApplication::quit();
        }
        else
        {
            QMainWindow::showMinimized();
            event->ignore();
        }
    }
#else
    QMainWindow::closeEvent(event);
#endif
}

void BitcoinGUI::fitInitialWindowGeometry()
{
    if (!m_initial_geometry_pending || !isVisible() || !windowHandle() || !windowHandle()->isExposed()
        || isMinimized() || isMaximized() || isFullScreen()) return;
    m_initial_geometry_pending = false;
    if (GUIUtil::isModernTheme()) {
        applyModernWindowMinimum();
        GUIUtil::fitWindowToScreen(this, !m_window_geometry_restored);
    }
}

void BitcoinGUI::showEvent(QShowEvent *event)
{
    // enable the debug window when the main window shows up
    openInfoAction->setEnabled(true);
    openRPCConsoleAction->setEnabled(true);
    openGraphAction->setEnabled(true);
    openPeersAction->setEnabled(true);
    openRepairAction->setEnabled(true);
    aboutAction->setEnabled(true);
    optionsAction->setEnabled(true);

    if (!event->spontaneous()) {
        updateCoinJoinVisibility();
    }
    // Show precedes native mapping. Expose supplies the final frame margins.
    if (windowHandle()) windowHandle()->installEventFilter(this);
    QTimer::singleShot(0, this, &BitcoinGUI::fitInitialWindowGeometry);
}

#ifdef ENABLE_WALLET
void BitcoinGUI::incomingTransaction(const QString& date, int unit, const CAmount& amount, const QString& type, const QString& address, const QString& label, const QString& walletName)
{
    IncomingTransactionMessage itx = {
            date, unit, amount, type, address, label, walletName
    };
    incomingTransactions.emplace_back(itx);

    if (incomingTransactions.size() == 1) {
        // first TX since we last showed pending messages, let's wait 100ms and then show each individual message
        incomingTransactionsTimer->start(100);
    } else if (incomingTransactions.size() == 10) {
        // we seem to have received 10 TXs in 100ms and we can expect even more, so let's pause for 1 sec and
        // show a "Multiple TXs sent/received!" message instead of individual messages
        incomingTransactionsTimer->start(1000);
    }
}
void BitcoinGUI::showIncomingTransactions()
{
    auto txs = std::move(this->incomingTransactions);

    if (txs.empty()) {
        return;
    }

    if (txs.size() >= 100) {
        // Show one balloon for all transactions instead of showing one for each individual one
        // (which would kill some systems)

        CAmount sentAmount = 0;
        CAmount receivedAmount = 0;
        int sentCount = 0;
        int receivedCount = 0;
        for (auto& itx : txs) {
            if (itx.amount < 0) {
                sentAmount += itx.amount;
                sentCount++;
            } else {
                receivedAmount += itx.amount;
                receivedCount++;
            }
        }

        QString title;
        if (sentCount > 0 && receivedCount > 0) {
            title = tr("Received and sent multiple transactions");
        } else if (sentCount > 0) {
            title = tr("Sent multiple transactions");
        } else if (receivedCount > 0) {
            title = tr("Received multiple transactions");
        } else {
            return;
        }

        // Use display unit of last entry
        int unit = txs.back().unit;

        QString msg;
        if (sentCount > 0) {
            msg += tr("Sent Amount: %1\n").arg(BitcoinUnits::formatWithUnit(unit, sentAmount, true));
        }
        if (receivedCount > 0) {
            msg += tr("Received Amount: %1\n").arg(BitcoinUnits::formatWithUnit(unit, receivedAmount, true));
        }

        message(title, msg, CClientUIInterface::MSG_INFORMATION);
    } else {
        for (auto& itx : txs) {
            // On new transaction, make an info balloon
            QString msg = tr("Date: %1\n").arg(itx.date) +
                          tr("Amount: %1\n").arg(BitcoinUnits::formatWithUnit(itx.unit, itx.amount, true));
            if (m_node.walletLoader().getWallets().size() > 1 && !itx.walletName.isEmpty()) {
                msg += tr("Wallet: %1\n").arg(itx.walletName);
            }
            msg += tr("Type: %1\n").arg(itx.type);
            if (!itx.label.isEmpty())
                msg += tr("Label: %1\n").arg(itx.label);
            else if (!itx.address.isEmpty())
                msg += tr("Address: %1\n").arg(itx.address);
            message((itx.amount)<0 ? tr("Sent transaction") : tr("Incoming transaction"),
                    msg, CClientUIInterface::MSG_INFORMATION);
        }
    }
}
#endif // ENABLE_WALLET

void BitcoinGUI::dragEnterEvent(QDragEnterEvent *event)
{
    // Accept only URIs
    if(event->mimeData()->hasUrls())
        event->acceptProposedAction();
}

void BitcoinGUI::dropEvent(QDropEvent *event)
{
    if(event->mimeData()->hasUrls())
    {
        for (const QUrl &uri : event->mimeData()->urls())
        {
            Q_EMIT receivedURI(uri.toString());
        }
    }
    event->acceptProposedAction();
}

bool BitcoinGUI::eventFilter(QObject *object, QEvent *event)
{
    if (object == windowHandle() && event->type() == QEvent::Expose && m_initial_geometry_pending) {
        QTimer::singleShot(0, this, &BitcoinGUI::fitInitialWindowGeometry);
    }
    if (object == this && (event->type() == QEvent::ScreenChangeInternal ||
        event->type() == QEvent::Show) && GUIUtil::isModernTheme() && consoleButton) {
        consoleButton->setIcon(makeConsoleIcon(consoleButton));
    }

    // Catch status tip events
    if (event->type() == QEvent::StatusTip)
    {
        // Prevent adding text from setStatusTip(), if we currently use the status bar for displaying other stuff
        if (progressBarLabel->isVisible() || progressBar->isVisible())
            return true;
    }
    return QMainWindow::eventFilter(object, event);
}

#ifdef ENABLE_WALLET
bool BitcoinGUI::handlePaymentRequest(const SendCoinsRecipient& recipient)
{
    // URI has to be valid
    if (walletFrame && walletFrame->handlePaymentRequest(recipient))
    {
        showNormalIfMinimized();
        gotoSendCoinsPage();
        return true;
    }
    return false;
}

void BitcoinGUI::setHDStatus(int hdEnabled)
{
    if (hdEnabled) {
        GUIUtil::setThemedPixmap(labelWalletHDStatusIcon, "hd_enabled", "key", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::GREEN);
        labelWalletHDStatusIcon->setToolTip(tr("HD key generation is <b>enabled</b>"));
        labelWalletHDStatusIcon->show();
    }
    labelWalletHDStatusIcon->setVisible(hdEnabled);
}

int64_t BitcoinGUI::stakingTipTime() const
{
    // From the client model's cache, which every block notice writes before
    // the GUI's throttling drops any: in the initial download a notice within
    // 250 ms of the last one shown never reaches setNumBlocks, and nothing
    // repeats it. No chain lock for the tick.
    return clientModel != nullptr ? clientModel->getTipTime() : 0;
}

void BitcoinGUI::setStakingStatus()
{
    const auto icon = [this](const char* classic, const char* glyph, GUIUtil::ThemedColor color) {
        const QSize size(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE);
        const QString svg{QString(":/icons/tabler/") + glyph + ".svg"};
        if (GUIUtil::isModernTheme()) {
            GUIUtil::setTintedSvgPixmap(labelStakingIcon, svg, size, GUIUtil::getThemedQColor(color));
        } else if (GUIUtil::dashThemeActive()) {
            // Light and Dark: the same glyphs. setTintedSvgPixmap draws in the modern theme only; here the next tick
            // follows a move to a screen with another scale. Two tints are not the themed ones, which would be
            // fainter than the pictures these glyphs replace: red for a stall on the light bar (the orange gives
            // 2.5:1), and the picture's own green for staking on the dark one.
            QColor tint{GUIUtil::getThemedQColor(color)};
            if (GUIUtil::themeIsDark()) {
                if (color == GUIUtil::ThemedColor::GREEN) tint = QColor(83, 189, 92);
            } else if (color == GUIUtil::ThemedColor::ORANGE) {
                tint = GUIUtil::getThemedQColor(GUIUtil::ThemedColor::RED);
            }
            labelStakingIcon->setPixmap(GUIUtil::getTintedSvgPixmap(svg, size, tint, labelStakingIcon->devicePixelRatioF()));
        } else {
            labelStakingIcon->setPixmap(QIcon(QString(":/icons/") + classic).pixmap(size));
        }
    };
    // The list of the wallets is in use: at the next tick
    const std::optional<StakingWalletCounts> wallets{TryCountStakingWallets()};
    if (!wallets) return;
    if (wallets->switched_on > 0) {
        const QString wallet_message{tr("Staking on %n wallet(s)", "", wallets->staking)};
        // The thread's flag stays set when the wallet it searched with last is then locked, has no balance to stake or no
        // coin that can stake; the wallet's own state says so.
        if (fMinterRunning && fIsStaking && !fTryToSync && wallets->staking > 0) {
            labelStakingIcon->show();
            icon("staking_active", "leaf", GUIUtil::ThemedColor::GREEN);
            labelStakingIcon->setToolTip(wallet_message);
        } else if (!fIsStaking && fTryToSync) {
            labelStakingIcon->show();
            icon("staking_stalled", "clock-pause", GUIUtil::ThemedColor::ORANGE);
            labelStakingIcon->setToolTip(tr("Staking is stalled"));
        } else {
            labelStakingIcon->show();
            icon("staking_inactive", "leaf-off", GUIUtil::ThemedColor::UNCONFIRMED);
            labelStakingIcon->setToolTip(tr("Staking is inactive"));
        }
    } else {
        labelStakingIcon->show();
        icon("staking_inactive", "leaf-off", GUIUtil::ThemedColor::UNCONFIRMED);
        labelStakingIcon->setToolTip(tr("Staking is inactive"));
    }
    // The same tick feeds the Overview's staking card: the node's part here,
    // each wallet view adds its own. "Syncing" is the thread's own gates read
    // from the node, not its fTryToSync flag: that one flips on each pass
    // without peers on the main network, and off the main network nothing
    // clears it once the masternode data is in.
    // Only while the client model is set: from the end of the node's start to
    // the start of its shutdown. This timer runs from the window's birth, when
    // the node has no chain yet (the initial download question asserts on
    // it), and on through the shutdown, which deletes the wallet models while
    // the views still point at them. The card keeps its last state meanwhile.
    if (walletFrame != nullptr && clientModel != nullptr) {
        OverviewPage::StakingStatus status;
        status.configured = gArgs.GetBoolArg("-staking", DEFAULT_STAKING);
        status.minter = fMinterRunning;
        status.searching = fIsStaking;
        OverviewPage::StakingGates gates;
        gates.mainnet = Params().NetworkIDString() == CBaseChainParams::MAIN;
        gates.height = clientModel->getNumBlocks();
        gates.masternodes_synced = m_node.masternodeSync().allowsStakingAt(gates.height + 1);
        // Without waiting for the chain lock: this tick runs on the GUI thread
        // every 1.5 s, and whoever holds that lock for long (a batch of headers
        // while the chain synchronizes, a flush, verifychain) would hold the
        // window with it. A busy lock leaves the last answer, which changes
        // once in a run, when the download ends.
        if (const std::optional<bool> initial_download = m_node.tryIsInitialBlockDownload()) {
            m_staking_initial_download = *initial_download;
        }
        gates.initial_download = m_staking_initial_download;
        gates.peers = m_node.getNodeCount(ConnectionDirection::Both);
        gates.last_pow_block = Params().GetConsensus().lastPowBlock;
        gates.tip_time = stakingTipTime();
        gates.adjusted_time = GetAdjustedTime();
        status.syncing = OverviewPage::stakingWaitsForSync(gates);
        walletFrame->setStakingStatus(status);
    }
}

void BitcoinGUI::updateWalletLockButton(int status)
{
    if (walletLockButton == nullptr) return;
    const bool modern = GUIUtil::isModernTheme();
    if (modern && !m_wallet_actions_enabled) status = -1;

    // The icon is the state, and the tooltip is the consequence of a click.
    // The colours are the ones the status bar icon already uses, so the two
    // never disagree about what the wallet is doing.
    switch (status) {
    case WalletModel::Unencrypted:
        GUIUtil::setThemedIcon(walletLockButton, "lock_open", "lock-open", walletLockButton->iconSize(), GUIUtil::ThemedColor::RED);
        walletLockButton->setToolTip(tr("Wallet is <b>unencrypted</b>. Click to encrypt it."));
        break;
    case WalletModel::Unlocked:
        GUIUtil::setThemedIcon(walletLockButton, "lock_open", "lock-open", walletLockButton->iconSize(), GUIUtil::ThemedColor::RED);
        walletLockButton->setToolTip(tr("Wallet is <b>unlocked</b>. Click to lock it."));
        break;
    case WalletModel::UnlockedForMixingOnly:
        GUIUtil::setThemedIcon(walletLockButton, "lock_open", "lock-open", walletLockButton->iconSize(), GUIUtil::ThemedColor::ORANGE);
        // Abyss names staking, which its Overview card unlocks for; the
        // classic themes keep their text. A theme change refreshes it.
        walletLockButton->setToolTip(modern ? tr("Wallet is <b>unlocked for mixing and staking only</b>. Click to lock it.")
                                            : tr("Wallet is <b>unlocked for mixing only</b>. Click to lock it."));
        break;
    case WalletModel::Locked:
        GUIUtil::setThemedIcon(walletLockButton, "lock_closed", "lock", walletLockButton->iconSize(), GUIUtil::ThemedColor::GREEN);
        walletLockButton->setToolTip(tr("Wallet is <b>locked</b>. Click to unlock it."));
        break;
    default:
        // No wallet has reported yet, so there is no lock state to show.
        if (!modern) {
            walletLockButton->setEnabled(true);
            walletLockButton->setAccessibleName(QString());
            walletLockButton->setVisible(false);
            return;
        }
        GUIUtil::setThemedIcon(walletLockButton, "lock_closed", "lock", walletLockButton->iconSize(), GUIUtil::ThemedColor::UNCONFIRMED);
        walletLockButton->setToolTip(tr("No wallet loaded."));
        walletLockButton->setAccessibleName(walletLockButton->toolTip());
        walletLockButton->setEnabled(false);
        walletLockButton->setVisible(modern);
        return;
    }

    QAction* action = status == WalletModel::Unencrypted ? encryptWalletAction :
                      status == WalletModel::Locked ? unlockWalletAction : lockWalletAction;
    walletLockButton->setEnabled(modern ? action->isEnabled() : true);
    walletLockButton->setAccessibleName(modern ? action->text().remove('&') : QString());
    walletLockButton->setVisible(true);
}

void BitcoinGUI::toggleWalletLock()
{
    // An open padlock closes, a closed one opens, and a wallet with no
    // passphrase at all is offered one -- there is nothing else a lock can
    // mean there. Unlocked-for-mixing counts as open: the menu still carries
    // the full unlock for anyone who wants it.
    switch (m_encryption_status) {
    case WalletModel::Unencrypted:
        encryptWalletAction->trigger();
        break;
    case WalletModel::Unlocked:
    case WalletModel::UnlockedForMixingOnly:
        lockWalletAction->trigger();
        break;
    case WalletModel::Locked:
        unlockWalletAction->trigger();
        break;
    default:
        break;
    }
}

void BitcoinGUI::setEncryptionStatus(int status)
{
    m_encryption_status = status;

    switch(status)
    {
    case WalletModel::Unencrypted:
        labelWalletEncryptionIcon->show();
        GUIUtil::setThemedPixmap(labelWalletEncryptionIcon, "lock_open", "lock-open", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::RED);
        labelWalletEncryptionIcon->setToolTip(tr("Wallet is <b>unencrypted</b>"));
        changePassphraseAction->setEnabled(false);
        unlockWalletAction->setVisible(false);
        lockWalletAction->setVisible(false);
        encryptWalletAction->setEnabled(true);
        break;
    case WalletModel::Unlocked:
        labelWalletEncryptionIcon->show();
        GUIUtil::setThemedPixmap(labelWalletEncryptionIcon, "lock_open", "lock-open", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::RED);
        labelWalletEncryptionIcon->setToolTip(tr("Wallet is <b>encrypted</b> and currently <b>unlocked</b>"));
        changePassphraseAction->setEnabled(true);
        unlockWalletAction->setVisible(false);
        lockWalletAction->setVisible(true);
        encryptWalletAction->setEnabled(false);
        break;
    case WalletModel::UnlockedForMixingOnly:
        labelWalletEncryptionIcon->show();
        GUIUtil::setThemedPixmap(labelWalletEncryptionIcon, "lock_open", "lock-open", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::ORANGE);
        labelWalletEncryptionIcon->setToolTip(GUIUtil::isModernTheme() ?
            tr("Wallet is <b>encrypted</b> and currently <b>unlocked</b> for mixing and staking only") :
            tr("Wallet is <b>encrypted</b> and currently <b>unlocked</b> for mixing only"));
        changePassphraseAction->setEnabled(true);
        unlockWalletAction->setVisible(true);
        lockWalletAction->setVisible(true);
        encryptWalletAction->setEnabled(false);
        break;
    case WalletModel::Locked:
        labelWalletEncryptionIcon->show();
        GUIUtil::setThemedPixmap(labelWalletEncryptionIcon, "lock_closed", "lock", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::GREEN);
        labelWalletEncryptionIcon->setToolTip(tr("Wallet is <b>encrypted</b> and currently <b>locked</b>"));
        changePassphraseAction->setEnabled(true);
        unlockWalletAction->setVisible(true);
        lockWalletAction->setVisible(false);
        encryptWalletAction->setEnabled(false);
        break;
    }
    // Abyss has this lock in its quick row, with the same state and action.
    if (GUIUtil::isModernTheme()) labelWalletEncryptionIcon->hide();

    updateWalletLockButton(status);
}

void BitcoinGUI::updateWalletStatus()
{
    assert(walletFrame);

    WalletView * const walletView = walletFrame->currentWalletView();
    if (!walletView) {
        return;
    }
    WalletModel * const walletModel = walletView->getWalletModel();
    setEncryptionStatus(walletModel->getEncryptionStatus());
    setHDStatus(walletModel->wallet().hdEnabled());
}
#endif // ENABLE_WALLET

void BitcoinGUI::updateProxyIcon()
{
    std::string ip_port;
    const bool enabled = clientModel->getProxyInfo(ip_port);
    setProxyIcon(enabled, QString::fromStdString(ip_port));
}

void BitcoinGUI::setProxyIcon(bool enabled, const QString& endpoint)
{
    if (enabled) {
        if (!GUIUtil::HasPixmap(labelProxyIcon)) {
            GUIUtil::setThemedPixmap(labelProxyIcon, "proxy", "plug-connected", QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::ThemedColor::GREEN);
            labelProxyIcon->setToolTip(tr("Proxy is <b>enabled</b>: %1").arg(endpoint));
            if (GUIUtil::isModernTheme()) labelProxyIcon->show();
        } else {
            labelProxyIcon->show();
        }
    } else {
        labelProxyIcon->hide();
    }
}

void BitcoinGUI::updateWindowTitle()
{
    QString window_title = PACKAGE_NAME;
#ifdef ENABLE_WALLET
    if (walletFrame) {
        WalletModel* const wallet_model = walletFrame->currentWalletModel();
        QString userWindowTitle = QString::fromStdString(gArgs.GetArg("-windowtitle", ""));
        if (!userWindowTitle.isEmpty()) {
            window_title += " - " + userWindowTitle;
        }
        if (wallet_model && !wallet_model->getWalletName().isEmpty()) {
            window_title += " - " + wallet_model->getDisplayName();
        }
    }
#endif
    if (!m_network_style.getTitleAddText().isEmpty()) {
        window_title += " - " + m_network_style.getTitleAddText();
    }
    setWindowTitle(window_title);
}

void BitcoinGUI::showNormalIfMinimized(bool fToggleHidden)
{
    if(!clientModel)
        return;

    if (!isHidden() && !isMinimized() && !GUIUtil::isObscured(this) && fToggleHidden) {
        hide();
    } else {
        GUIUtil::bringToFront(this);
    }
}

void BitcoinGUI::toggleHidden()
{
    showNormalIfMinimized(true);
}

void BitcoinGUI::detectShutdown()
{
    if (m_node.shutdownRequested())
    {
        if(rpcConsole)
            rpcConsole->hide();
        qApp->quit();
    }
}

void BitcoinGUI::showProgress(const QString &title, int nProgress)
{
    if (nProgress == 0) {
        progressDialog = new QProgressDialog(title, QString(), 0, 100, this);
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
        progressDialog->setValue(nProgress);
    }
}

void BitcoinGUI::showModalOverlay()
{
    if (!modalOverlay) return;
    // Abyss hides the status bar's progress bar, so there the gate is the sync
    // state itself: while the node has not caught up, the block icon and the
    // wallet's warning open the window. The classic themes keep their gate.
    const bool catching_up = GUIUtil::isModernTheme()
        ? (clientModel != nullptr && m_node.getNetworkActive() && !m_node.masternodeSync().isSynced())
        : progressBar->isVisible();
    if (catching_up || modalOverlay->isLayerVisible())
        modalOverlay->toggleVisibility();
}

static bool ThreadSafeMessageBox(BitcoinGUI* gui, const bilingual_str& message, const std::string& caption, unsigned int style)
{
    bool modal = (style & CClientUIInterface::MODAL);
    // The SECURE flag has no effect in the Qt GUI.
    // bool secure = (style & CClientUIInterface::SECURE);
    style &= ~CClientUIInterface::SECURE;
    bool ret = false;

    QString detailed_message; // This is original message, in English, for googling and referencing.
    if (message.original != message.translated) {
        detailed_message = BitcoinGUI::tr("Original message:") + "\n" + QString::fromStdString(message.original);
    }

    // In case of modal message, use blocking connection to wait for user to click a button
    bool invoked = QMetaObject::invokeMethod(gui, "message",
                               modal ? GUIUtil::blockingGUIThreadConnection() : Qt::QueuedConnection,
                               Q_ARG(QString, QString::fromStdString(caption)),
                               Q_ARG(QString, QString::fromStdString(message.translated)),
                               Q_ARG(unsigned int, style),
                               Q_ARG(bool*, &ret),
                               Q_ARG(QString, detailed_message));
    assert(invoked);
    return ret;
}

void BitcoinGUI::subscribeToCoreSignals()
{
    // Connect signals to client
    m_handler_message_box = m_node.handleMessageBox(std::bind(ThreadSafeMessageBox, this, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3));
    m_handler_question = m_node.handleQuestion(std::bind(ThreadSafeMessageBox, this, std::placeholders::_1, std::placeholders::_3, std::placeholders::_4));
}

void BitcoinGUI::unsubscribeFromCoreSignals()
{
    // Disconnect signals from client
    m_handler_message_box->disconnect();
    m_handler_question->disconnect();
}

/** Get restart command-line parameters and request restart */
void BitcoinGUI::handleRestart(QStringList args)
{
    if (!m_node.shutdownRequested())
        Q_EMIT requestedRestart(args);
}

bool BitcoinGUI::isPrivacyModeActivated() const
{
    assert(m_mask_values_action);
    return m_mask_values_action->isChecked();
}

UnitDisplayStatusBarControl::UnitDisplayStatusBarControl() :
    optionsModel(nullptr),
    menu(nullptr)
{
    createContextMenu();
    setToolTip(tr("Unit to show amounts in. Click to select another unit."));
    QList<BitcoinUnits::Unit> units = BitcoinUnits::availableUnits();
    int max_width = 0;
    const QFontMetrics fm(GUIUtil::getFontNormal());
    for (const BitcoinUnits::Unit unit : units)
    {
        max_width = qMax(max_width, GUIUtil::TextWidth(fm, BitcoinUnits::name(unit)));
    }
    setMinimumSize(max_width, 0);
    setAlignment(Qt::AlignRight | Qt::AlignVCenter);
}

/** So that it responds to button clicks */
void UnitDisplayStatusBarControl::mousePressEvent(QMouseEvent *event)
{
    onDisplayUnitsClicked(event->pos());
}

/** Creates context menu, its actions, and wires up all the relevant signals for mouse events. */
void UnitDisplayStatusBarControl::createContextMenu()
{
    menu = new QMenu(this);
    for (const BitcoinUnits::Unit u : BitcoinUnits::availableUnits()) {
        menu->addAction(BitcoinUnits::name(u))->setData(QVariant(u));
    }
    connect(menu, &QMenu::triggered, this, &UnitDisplayStatusBarControl::onMenuSelection);
}

/** Lets the control know about the Options Model (and its signals) */
void UnitDisplayStatusBarControl::setOptionsModel(OptionsModel *_optionsModel)
{
    if (_optionsModel)
    {
        this->optionsModel = _optionsModel;

        // be aware of a display unit change reported by the OptionsModel object.
        connect(_optionsModel, &OptionsModel::displayUnitChanged, this, &UnitDisplayStatusBarControl::updateDisplayUnit);

        // initialize the display units label with the current value in the model.
        updateDisplayUnit(_optionsModel->getDisplayUnit());
    }
}

/** When Display Units are changed on OptionsModel it will refresh the display text of the control on the status bar */
void UnitDisplayStatusBarControl::updateDisplayUnit(int newUnits)
{
    setText(BitcoinUnits::name(newUnits));
}

/** Shows context menu with Display Unit options by the mouse coordinates */
void UnitDisplayStatusBarControl::onDisplayUnitsClicked(const QPoint& point)
{
    QPoint globalPos = mapToGlobal(point);
    menu->exec(globalPos);
}

/** Tells underlying optionsModel to update its current display unit. */
void UnitDisplayStatusBarControl::onMenuSelection(QAction* action)
{
    if (action)
    {
        optionsModel->setDisplayUnit(action->data());
    }
}
