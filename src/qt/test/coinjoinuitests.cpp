// Copyright (c) 2026 The Defcon Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#if defined(HAVE_CONFIG_H)
#include <config/bitcoin-config.h>
#endif

#include <qt/test/coinjoinuitests.h>

#include <chainparams.h>
#include <coinjoin/common.h>
#include <coinjoin/largecoins.h>
#include <coinjoin/options.h>
#include <consensus/amount.h>
#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <qt/appearancewidget.h>
#include <qt/forms/ui_optionsdialog.h>
#include <qt/guiutil.h>
#include <qt/optionsdialog.h>
#include <qt/optionsmodel.h>
#include <qt/utilitydialog.h>
#include <qt/wholenumberspinbox.h>
#include <util/system.h>
#ifdef ENABLE_WALLET
#include <coinjoin/client.h>
#include <wallet/wallet.h>
#endif

#include <univalue.h>

#include <QApplication>
#include <QCheckBox>
#include <QDataWidgetMapper>
#include <QDialog>
#include <QDir>
#include <QLabel>
#include <QLayout>
#include <QLocale>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <QWindow>

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <utility>

namespace {
//! An amount of whole DFCN as the English texts write it ("10,000").
QString Written(int amount) { return QLocale(QLocale::English).toString(amount); }

//! An amount as the texts write one to type into an amount field: no
//! separators, no trailing zeros ("10000.1").
QString Typed(CAmount amount)
{
    QString text = QString("%1.%2").arg(amount / COIN).arg(amount % COIN, 8, 10, QLatin1Char('0'));
    while (text.endsWith('0')) text.chop(1);
    if (text.endsWith('.')) text.chop(1);
    return text;
}

//! The larger (DFCN-scale) amounts, bits 5-7 of the wire table, as typed.
QStringList LargerAmounts()
{
    QStringList amounts;
    for (size_t bit = 5; bit < CoinJoin::vecDenominationsByBit.size(); ++bit) {
        amounts << Typed(CoinJoin::vecDenominationsByBit[bit]);
    }
    return amounts;
}
} // namespace

void CoinJoinUiTests::initTestCase()
{
    // The options dialog needs the application fonts (savedTargetKept).
    if (!GUIUtil::fontsLoaded()) GUIUtil::loadFonts();
}

void CoinJoinUiTests::targetFieldIsCapped()
{
    // A target of thousands is made of the larger amounts, and only a part of
    // it of the small ones of the chain this one forked from (at most about
    // 10 DFCN), so the field goes up to a million and says from which
    // target on that is so. The form is read on its own: the dialog raises the
    // cap only for a target saved above it (savedTargetKept), and it cannot be
    // built without the application fonts.
    QDialog dialog;
    Ui::OptionsDialog form;
    form.setupUi(&dialog);
    QSpinBox* target = form.coinJoinAmount;
    QCOMPARE(target->minimum(), AUTOMATIC_COINJOIN_AMOUNT);
    QCOMPARE(target->maximum(), 1000000);
    QCOMPARE(target->value(), 1000);
    // A larger value typed in stops at the cap.
    target->setValue(2000000);
    QCOMPARE(target->value(), 1000000);
    // The lowest value is the target that the wallet chooses, and reads so.
    target->setValue(AUTOMATIC_COINJOIN_AMOUNT);
    QCOMPARE(target->text(), QString("Automatic"));
    const QString tip = target->toolTip();
    // Its values, for a balance at each of the limits
    const auto chosen = [](int balance) { return Written(CoinJoin::GetAutomaticTarget(balance * COIN) / COIN); };
    QVERIFY2(tip.startsWith(QString("Automatic is %1, %2 or %3 DFCN: the largest that is at most a tenth of your balance, and %1 DFCN for a smaller balance.")
                                .arg(chosen(99999), chosen(100000), chosen(1000000))), qPrintable(tip));
    QVERIFY2(tip.contains(QString("another target of at most %1 DFCN.").arg(Written(target->maximum()))), qPrintable(tip));
    QVERIFY2(tip.endsWith("The rest, and what no address has enough for, is made in the standard amounts, which are at most about 10 DFCN."), qPrintable(tip));
    // The larger amounts by their values in the wire table, and the target from which on the wallet makes them.
    const QStringList larger = LargerAmounts();
    QCOMPARE(larger.size(), 3);
    QVERIFY2(tip.contains(QString("From %1 DFCN on, your wallet also makes coins of %2, %3 and %4 DFCN for it")
                              .arg(Written(CoinJoin::LARGE_COINS_TARGET / COIN), larger[0], larger[1], larger[2])), qPrintable(tip));
    QVERIFY2(tip.contains("None is more than about a tenth of the target."), qPrintable(tip));
    // The numbers of inputs are for the standard amounts only.
    for (const QLabel* label : {form.lblCoinJoinDenoms, form.lblCoinJoinDenomsTarget}) QVERIFY2(label->toolTip().contains("each standard amount"), qPrintable(label->toolTip()));
    QVERIFY2(form.lblCoinJoinDenomsMaximum->toolTip().contains("each standard amount except the largest, 10.0001 DFCN"), qPrintable(form.lblCoinJoinDenomsMaximum->toolTip()));
    // The label says what the target is for.
    QCOMPARE(form.lblCoinJoinAmountText->toolTip(), QString("Your wallet makes at most about this much in coins to mix. It mixes larger coins that it already has, too."));
}

void CoinJoinUiTests::helpDescribesLargerAmounts()
{
    // The three larger amounts are bits 5-7 of the wire table: the wallet makes
    // them for a target that is large enough, and mixes them whatever the
    // target is. The help names them as they are typed, and says from which
    // target on they are made, of which money, and from which block they are
    // made and mixed: the height the mixing client reads, or that this version
    // has none yet.
    const QString start = "Mixing these amounts starts at block 123456. From then on, with a target balance";
    const QString no_start = "The block at which mixing these amounts starts is not set in this version yet. "
                             "From then on, with a target balance";
    const QString set = HelpMessageDialog::coinJoinHelp(int64_t{123456});
    const QString unset = HelpMessageDialog::coinJoinHelp(std::nullopt);
    QVERIFY2(set.contains(start) && !set.contains("is not set in this version"), qPrintable(set));
    QVERIFY2(unset.contains(no_start) && !unset.contains("starts at block"), qPrintable(unset));
    // Apart from that sentence the two are one text.
    QCOMPARE(QString(set).replace(start, no_start), unset);
    // The dialog shows the text of the chain's own height: none while the
    // activation height is unset, as on every network today, and the height
    // the client mixes from once it is set. The chain's two values are put back.
    auto& consensus = const_cast<Consensus::Params&>(Params().GetConsensus());
    struct PutBack {
        Consensus::Params& params;
        const int height;
        const std::optional<int> mixing_override;
        ~PutBack()
        {
            params.nV231ActivationHeight = height;
            params.nDfcnScaleMixingHeightOverride = mixing_override;
        }
    } put_back{consensus, consensus.nV231ActivationHeight, consensus.nDfcnScaleMixingHeightOverride};
    const auto shown = [] {
        HelpMessageDialog help(nullptr, HelpMessageDialog::pshelp);
        auto* message = help.findChild<QLabel*>("aboutMessage");
        return message ? message->text() : QString();
    };
    consensus.nV231ActivationHeight = std::numeric_limits<int>::max();
    consensus.nDfcnScaleMixingHeightOverride = std::nullopt;
    QCOMPARE(shown(), unset);
    consensus.nV231ActivationHeight = 123456 - CoinJoin::DFCN_SCALE_MIXING_DELAY;
    QCOMPARE(shown(), set);

    // The section stands between the list and the size section.
    const int list_end = set.indexOf("</ul>");
    const int section = set.indexOf("<hr><b>Larger amounts</b>");
    const int size = set.indexOf("<hr><b>How much to mix</b>");
    QVERIFY2(list_end > 0 && section > list_end && size > section, qPrintable(set));
    const QString text = set.mid(section, size - section);
    // The amounts by their values in the wire table, none of them a standard one.
    for (size_t bit = 5; bit < CoinJoin::vecDenominationsByBit.size(); ++bit) {
        const CAmount amount = CoinJoin::vecDenominationsByBit[bit];
        QVERIFY(CoinJoin::IsDfcnScaleDenomination(CoinJoin::AmountToDenomination(amount)));
        QVERIFY(!CoinJoin::IsDenominatedAmount(amount));
    }
    const QStringList larger = LargerAmounts();
    QCOMPARE(larger.size(), 3);
    for (const QString& expected : {QString("three more amounts: %1, %2 and %3 DFCN").arg(larger[0], larger[1], larger[2]),
                                    QString("with a target balance of %1 DFCN or more, your wallet also makes coins of these amounts for it")
                                        .arg(Written(CoinJoin::LARGE_COINS_TARGET / COIN)),
                                    QString("and at most about 600 DFCN in the standard amounts"),
                                    QString("What no address has enough money for is made in the standard amounts, too, and what is more than 1,000 coins of each "
                                            "larger amount. Money that does not stake is preferred"),
                                    QString("mixes every coin of these amounts that it holds on a P2PKH address of its own, whatever the target balance is"),
                                    QString("To keep a coin out, lock it before you start mixing: enable the coin control features in Options, "
                                            "then use Inputs… on the Send page"),
                                    QString("Your wallet makes the mixing collaterals of these amounts from ordinary, unmixed money"),
                                    QString("A normal payment can spend these coins like any other coin, mixed or not"),
                                    // Locking is for before mixing starts: a session that has sent its
                                    // collateral counts on its coin until its entry is in.
                                    QString("Lock the ones you want to keep before you start mixing, or choose the coins of the payment yourself"),
                                    // While mixing runs, a payment's coins are to be of no CoinJoin amount at
                                    // all: a session of a standard amount counts on its coin in the same way.
                                    QString("While mixing is running, choose coins that are not of a standard or a larger amount, "
                                            "and neither lock nor spend a coin of these amounts that is waiting to be mixed "
                                            "until its session has ended"),
                                    QString("A session needs other wallets that mix the same amount at the same time")}) {
        QVERIFY2(text.contains(expected), qPrintable(expected));
    }
    QVERIFY2(!text.contains("%1"), qPrintable(text));
#ifdef ENABLE_WALLET
    QCOMPARE(CoinJoin::GetSmallTarget(CoinJoin::LARGE_COINS_TARGET, /*small_coins=*/0), 500 * COIN);
#endif
    // What the list before it says about staking covers these amounts too.
    QVERIFY2(set.left(section).contains("coins of exactly a standard amount, or of one of the larger amounts below, "
                                        "do not earn staking rewards, whether they are mixed or not"),
             qPrintable(set));
}

void CoinJoinUiTests::helpStatesThePracticalSize()
{
    // The help says what the small amounts mean in practice and what a
    // payment from mixed coins needs, in a section of its own at the end, and
    // names the field's cap and the wallet's default fee limit for one.
    QDialog dialog;
    Ui::OptionsDialog form;
    form.setupUi(&dialog);
    HelpMessageDialog help(nullptr, HelpMessageDialog::pshelp);
    auto* message = help.findChild<QLabel*>("aboutMessage");
    QVERIFY(message);
    const QString text = message->text();
    const int larger = text.indexOf("<hr><b>Larger amounts</b>");
    const int section = text.indexOf("<hr><b>How much to mix</b>");
    QVERIFY2(larger > 0 && section > larger, qPrintable(text));
    const QString added = text.mid(section);
    for (const QString& expected : {QString("at most about 10 DFCN, so on their own they suit smaller sums"),
                                    QString("one payment from coins of the standard amounts can be at most about 6,700 DFCN"),
                                    QString("if that is less than the smallest stake, 10,000 DFCN on the main network"),
                                    QString("Your wallet chooses the target balance itself: 1,000, 10,000 or 100,000 DFCN, the largest that is at most "
                                            "a tenth of your balance, and 1,000 DFCN for a smaller balance. Coins that are locked, by you or as the collateral of a masternode, do not count"),
                                    QString("You can set another target in Options, up to %1 DFCN. From %2 DFCN on, your wallet makes larger coins for it, too, once mixing these has started")
                                        .arg(Written(form.coinJoinAmount->maximum()), Written(CoinJoin::LARGE_COINS_TARGET / COIN)),
                                    QString("A payment from your CoinJoin balance normally has no change"),
                                    QString("what is left over goes to the fee, and by default the fee can be at most 0.1 DFCN plus one percent of the payment, and never more than 1.1 DFCN"),
                                    // Both ends of what a payment from larger coins can leave over, and the
                                    // setting that would take the difference from the recipient as well.
                                    QString("switch off \"Subtract fee from amount\" for every recipient and send a little less than the coins add up to"),
                                    // The upper end is the wallet's own limit; 1.1 DFCN is only its default.
                                    QString("the difference is the fee, so it has to cover the normal network fee and stay within the wallet's fee limit"),
                                    QString("your wallet can usually pay with change, which comes back as unmixed money. It asks you first")}) {
        QVERIFY2(added.contains(expected), qPrintable(expected));
    }
#ifdef ENABLE_WALLET
    // How often the wallet lends a coin to a mix of others
    const QString limit = QString("It starts this at most %1 times a day while it stays open").arg(CCoinJoinClientManager::MAX_HELPS_PER_DAY);
    QVERIFY2(text.contains(limit), qPrintable(limit));
    // The fee limit the text names is the wallet's default: the network's part, and what the coins hold more.
    QCOMPARE(Typed(DEFAULT_TRANSACTION_MAXFEE), QString("0.1"));
    QCOMPARE(Typed(DEFAULT_TRANSACTION_MAXFEE + DEFAULT_MAX_MIXED_SURPLUS), QString("1.1"));
#endif
    QVERIFY2(!added.contains("%1"), qPrintable(added));
    QVERIFY2(text.endsWith("</p>"), qPrintable(added));
    // Most of the help is below its first screen: with DEFCON_QT_SCREENSHOTS
    // set, a picture of the whole text and one of the help scrolled to its
    // end, for review.
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) {
        help.show();
        QApplication::processEvents();
        QVERIFY(QDir().mkpath(output));
        QVERIFY(message->grab().save(QDir(output).filePath("coinjoin-help-text.png")));
        auto* scroll = help.findChild<QScrollArea*>("scrollArea");
        QVERIFY(scroll);
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        QApplication::processEvents();
        QVERIFY(help.grab().save(QDir(output).filePath("coinjoin-help-end.png")));
    }
}

void CoinJoinUiTests::savedTargetKept()
{
#ifndef ENABLE_WALLET
    QSKIP("The CoinJoin options are a wallet build's");
#else
    if (!GUIUtil::fontsLoaded()) QSKIP("The options dialog needs the application fonts; run minimal:enable_fonts");
    // What the model and the dialogs write is put back: the settings, the
    // arguments the model sets from them, the running target.
    struct PutBack {
        interfaces::Node& node;
        const int amount;
        const int rounds;
        util::Settings args;
        std::map<QString, QVariant> preferences;
        explicit PutBack(interfaces::Node& n) : node(n), amount(n.coinJoinOptions().getAmount()), rounds(n.coinJoinOptions().getRounds())
        {
            gArgs.LockSettings([&](util::Settings& s) { args = s; });
            QSettings settings;
            settings.setFallbacksEnabled(false);
            for (const QString& key : settings.allKeys()) preferences.emplace(key, settings.value(key));
        }
        ~PutBack()
        {
            node.coinJoinOptions().setAmount(amount);
            node.coinJoinOptions().setRounds(rounds);
            gArgs.LockSettings([&](util::Settings& s) { s = std::move(args); });
            QSettings settings;
            settings.setFallbacksEnabled(false);
            settings.clear();
            for (const auto& entry : preferences) settings.setValue(entry.first, entry.second);
        }
    } put_back(m_node);
    // A target saved when the field went higher, and a running one apart from
    // it, as -coinjoinamount and setcoinjoinamount set it. The rounds in use
    // are not the saved ones either; the other values are.
    QSettings().setValue("nCoinJoinAmount", 5000000);
    QSettings().setValue("nCoinJoinRounds", 2);
    QSettings().setValue("nCoinJoinSessions", m_node.coinJoinOptions().getSessions());
    QSettings().setValue("nCoinJoinDenomsGoal", m_node.coinJoinOptions().getDenomsGoal());
    QSettings().setValue("nCoinJoinDenomsHardCap", m_node.coinJoinOptions().getDenomsHardCap());
    // "Start at login" is read from the system and not from the settings (on
    // Windows the read makes the startup folder where it is missing): the
    // dialog gets a fixed answer for it, and nothing can be written through it.
    struct OptionsButStartup : OptionsModel {
        QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override
        {
            if (index.row() == StartAtStartup) return false;
            return OptionsModel::data(index, role);
        }
        bool setData(const QModelIndex& index, const QVariant& value, int role = Qt::EditRole) override
        {
            if (index.row() == StartAtStartup) return false;
            return OptionsModel::setData(index, value, role);
        }
    } options;
    options.setNode(m_node);
    m_node.coinJoinOptions().setAmount(500);
    m_node.coinJoinOptions().setRounds(7);
    struct Shown {
        int value;
        int maximum;
        int edited;
        QString problem;
        bool running_shown; // the values in use that the page shows apart from the fields
        QString running;
    };
    // One dialog, as the wallet opens a new one each time: the field as it is
    // shown, the user's value if any, then OK's submit() on the dialog's own
    // mapper with the target field the one widget left mapped. The other rows
    // are not this case's, and some reach past the settings ("start at login",
    // the port mapping that OK starts); the dialog is built without the
    // wallet's part of OK (the wallets' cached blocks).
    // The page with the values in use has room for all of its text, whichever page the window opens on. A screen that is too low for
    // the window, as the one of the hosted run, has no such room.
    {
        QWidget owner;
        OptionsDialog dialog(&owner, /*enableWallet=*/true);
        dialog.setModel(&options);
        auto* running = dialog.findChild<QLabel*>("coinJoinRunningValues");
        auto* pages = dialog.findChild<QStackedWidget*>("stackedWidgetOptions");
        auto* page = dialog.findChild<QWidget*>("pageCoinJoin");
        QVERIFY(running && pages && page);
        dialog.show();
        pages->setCurrentWidget(page);
        QTRY_VERIFY(dialog.windowHandle()->isExposed());
        QCoreApplication::processEvents();
        QVERIFY(running->isVisible());
        const int room{dialog.screen()->availableGeometry().height() - (dialog.frameGeometry().height() - dialog.height())};
        if (room >= dialog.layout()->totalHeightForWidth(dialog.width())) {
            QTRY_VERIFY2(running->height() >= running->heightForWidth(running->width()), "the values in use are cut off");
        }
    }
    const auto submit = [&](std::optional<int> set) {
        // The dialog gives its two proxy validators to its parent to keep: they go with this one.
        QWidget owner;
        OptionsDialog dialog(&owner, /*enableWallet=*/false);
        dialog.setModel(&options);
        auto* field = dialog.findChild<QSpinBox*>("coinJoinAmount");
        const QList<QDataWidgetMapper*> mappers = dialog.findChildren<QDataWidgetMapper*>(QString(), Qt::FindDirectChildrenOnly);
        auto* running = dialog.findChild<QLabel*>("coinJoinRunningValues");
        if (!field || !running || mappers.size() != 1) return Shown{0, 0, 0, "the dialog's target field, its running values or its mapper was not found", false, QString()};
        QDataWidgetMapper* mapper = mappers.first();
        if (mapper->mappedSection(field) != OptionsModel::CoinJoinAmount) return Shown{0, 0, 0, "the target field is not mapped to its row", false, QString()};
        Shown shown{field->value(), field->maximum(), 0, QString(), !running->isHidden(), running->text()};
        if (set) field->setValue(*set);
        shown.edited = field->value();
        for (int other = 0; other < options.rowCount(); ++other) {
            if (other == OptionsModel::CoinJoinAmount) continue;
            while (QWidget* widget = mapper->mappedWidgetAt(other)) mapper->removeMapping(widget);
        }
        if (!mapper->submit()) shown.problem = "the mapper did not submit";
        return shown;
    };
    // Left alone, OK changes neither the running target nor the saved one,
    // and the field showed the saved target.
    const Shown first = submit(std::nullopt);
    QVERIFY2(first.problem.isEmpty(), qPrintable(first.problem));
    QCOMPARE(m_node.coinJoinOptions().getAmount(), 500);
    QCOMPARE(QSettings().value("nCoinJoinAmount").toInt(), 5000000);
    QCOMPARE(first.value, 5000000);
    QCOMPARE(first.maximum, 5000000);
    // The page says which values are in use instead of the saved ones.
    const auto line = [](const char* name, int value) -> QString { return "\n" + OptionsDialog::tr(name) + ": " + QString::number(value); };
    QVERIFY(first.running_shown);
    QVERIFY2(first.running.endsWith(line("Mixing rounds", 7) + line("Target balance", 500)), qPrintable(first.running));
    // Any change brings the cap back: a new target above it stops there, and
    // that is the running and the saved one.
    const Shown second = submit(2000000);
    QVERIFY2(second.problem.isEmpty(), qPrintable(second.problem));
    QCOMPARE(m_node.coinJoinOptions().getAmount(), 1000000);
    QCOMPARE(QSettings().value("nCoinJoinAmount").toInt(), 1000000);
    QCOMPARE(second.edited, 1000000);
    // Under the cap, the next dialog has the cap from the start.
    const Shown third = submit(8000);
    QVERIFY2(third.problem.isEmpty(), qPrintable(third.problem));
    QCOMPARE(third.value, 1000000);
    QCOMPARE(third.maximum, 1000000);
    QCOMPARE(m_node.coinJoinOptions().getAmount(), 8000);
    QCOMPARE(QSettings().value("nCoinJoinAmount").toInt(), 8000);
    // The target in use was the saved one by then; without the rounds the page
    // has nothing to say.
    QVERIFY(third.running_shown);
    QVERIFY2(third.running.endsWith(line("Mixing rounds", 7)), qPrintable(third.running));
    QVERIFY2(!third.running.contains(OptionsDialog::tr("Target balance")), qPrintable(third.running));
    m_node.coinJoinOptions().setRounds(2);
    for (const int saved : {2, 1}) { // 1 is below the limit of the field and of the value in use: both are 2
        QSettings().setValue("nCoinJoinRounds", saved);
        const Shown equal = submit(std::nullopt);
        QVERIFY2(equal.problem.isEmpty(), qPrintable(equal.problem));
        QVERIFY2(!equal.running_shown && equal.running.isEmpty(), qPrintable(equal.running));
    }
    // The automatic target is saved as the default, which an older version has
    // saved by itself, and one of that size that the user sets has a mark.
    const auto saved = [] { return std::make_pair(QSettings().value("nCoinJoinAmount").toInt(), QSettings().value("fCoinJoinAmountSet").toBool()); };
    const Shown automatic = submit(0);
    QVERIFY2(automatic.problem.isEmpty(), qPrintable(automatic.problem));
    QCOMPARE(m_node.coinJoinOptions().getAmount(), AUTOMATIC_COINJOIN_AMOUNT);
    QVERIFY(saved() == std::make_pair(1000, false));
    QCOMPARE(submit(1000).value, AUTOMATIC_COINJOIN_AMOUNT);
    QCOMPARE(m_node.coinJoinOptions().getAmount(), 1000);
    QVERIFY(saved() == std::make_pair(1000, true));
    // One in use apart from the saved one is named as the field names it.
    m_node.coinJoinOptions().setAmount(AUTOMATIC_COINJOIN_AMOUNT);
    const Shown apart = submit(std::nullopt);
    QCOMPARE(apart.value, 1000);
    QVERIFY2(apart.running.endsWith("\n" + OptionsDialog::tr("Target balance") + ": " + OptionsDialog::tr("Automatic")), qPrintable(apart.running));
    // A start of the program with the default that an older version saved
    QSettings().remove("fCoinJoinAmountSet");
    gArgs.LockSettings([](util::Settings& s) { s.forced_settings.erase("coinjoinamount"); });
    OptionsButStartup started;
    started.setNode(m_node);
    QCOMPARE(QString::fromStdString(gArgs.GetArg("-coinjoinamount", "")), QString::number(AUTOMATIC_COINJOIN_AMOUNT));
    // With -coinjoinautostart, where nobody is asked, that default is kept as a target of 1000 that the user has set, until the user chooses the automatic one.
    const auto start = [&](const UniValue& by_itself, const char* given = nullptr) { // of the program; returns the target that it takes
        gArgs.LockSettings([&](util::Settings& s) {
            for (const char* name : {"coinjoinamount", "coinjoinautostart"}) s.forced_settings.erase(name);
            if (!by_itself.isNull()) s.forced_settings["coinjoinautostart"] = by_itself;
            if (given) s.forced_settings["coinjoinamount"] = given;
        });
        OptionsButStartup model;
        model.setNode(m_node);
        const int target{static_cast<int>(gArgs.GetArg("-coinjoinamount", -1))};
        m_node.coinJoinOptions().setAmount(target);
        return target;
    };
    const UniValue off, on{"1"};
    const auto unmarked = [] { return !QSettings().contains("fCoinJoinAmountSet"); };
    QCOMPARE(start(off), AUTOMATIC_COINJOIN_AMOUNT);
    QCOMPARE(start(UniValue{0}), AUTOMATIC_COINJOIN_AMOUNT); // a number in settings.json: the wallet refuses it, not the window
    QCOMPARE(start(on, "5000"), 5000); // the target that the user gives
    QVERIFY(unmarked());
    QCOMPARE(start(on), 1000);
    QVERIFY(saved() == std::make_pair(1000, true));
    const Shown kept = submit(std::nullopt);
    QCOMPARE(kept.value, 1000);
    QVERIFY2(!kept.running.contains(OptionsDialog::tr("Target balance")), qPrintable(kept.running));
    QCOMPARE(start(off), 1000);
    QCOMPARE(submit(AUTOMATIC_COINJOIN_AMOUNT).value, 1000);
    QCOMPARE(m_node.coinJoinOptions().getAmount(), AUTOMATIC_COINJOIN_AMOUNT);
    QVERIFY(saved() == std::make_pair(1000, false) && !unmarked());
    QCOMPARE(start(on), AUTOMATIC_COINJOIN_AMOUNT);
    QCOMPARE(start(off), AUTOMATIC_COINJOIN_AMOUNT);
    // One that the user has set stays, whatever its size
    for (const int target : {5000, 1000}) {
        submit(target);
        QCOMPARE(start(on), target);
        QCOMPARE(start(off), target);
    }
    // The automatic one chosen on the page while it was only the saved default: it is a choice from then on
    QSettings().setValue("nCoinJoinAmount", 1000);
    QSettings().remove("fCoinJoinAmountSet");
    QCOMPARE(start(off, "1000"), 1000);
    QVERIFY(unmarked());
    options.saveCoinJoinAmount(AUTOMATIC_COINJOIN_AMOUNT);
    QVERIFY(saved() == std::make_pair(1000, false) && !unmarked());
    QCOMPARE(start(on), AUTOMATIC_COINJOIN_AMOUNT);
    // An older version in between, which knows no automatic target and no mark: it reads 1000, by itself writes nothing, and saves what the user sets as a number.
    const auto older = [](int amount) { QSettings().setValue("nCoinJoinAmount", amount); };
    for (const UniValue& by_itself : {off, on}) {
        options.saveCoinJoinAmount(AUTOMATIC_COINJOIN_AMOUNT);
        QCOMPARE(start(by_itself), AUTOMATIC_COINJOIN_AMOUNT);
        const std::string read{QSettings().value("nCoinJoinAmount").toString().toStdString()};
        gArgs.LockSettings([&](util::Settings& s) { s.forced_settings["coinjoinamount"] = read; });
        QCOMPARE(gArgs.GetArg("-coinjoinamount", int64_t{-1}), int64_t{1000});
        QVERIFY(QSettings().value("nCoinJoinAmount") != QVariant{1000}); // so it saves the number that its options show when the user closes them with OK
        older(5000);
        QCOMPARE(start(by_itself), 5000);
        older(1000);
        QCOMPARE(start(by_itself), 1000);
        QCOMPARE(submit(std::nullopt).value, 1000);
        QCOMPARE(start(by_itself), 1000);
        // The same where the user had set a target before
        submit(8000);
        older(1000);
        QCOMPARE(start(by_itself), 1000);
    }
    // Where nobody has started mixing by itself, the first start of a new user has the automatic one, and with it 1000
    for (const char* name : {"nCoinJoinAmount", "fCoinJoinAmountSet"}) QSettings().remove(name);
    QCOMPARE(start(on), 1000);
    gArgs.LockSettings([](util::Settings& s) { s.forced_settings.erase("coinjoinautostart"); });
    // Negated, it is listed as that: listed as 0 it would read as the automatic target.
    gArgs.LockSettings([](util::Settings& s) { s.forced_settings["coinjoinamount"] = UniValue{false}; });
    OptionsButStartup negated;
    negated.setNode(m_node);
    QVERIFY2(negated.getOverriddenByCommandLine().contains("-nocoinjoinamount=1 "), qPrintable(negated.getOverriddenByCommandLine()));
#endif
}

void CoinJoinUiTests::targetAsItIsMeant()
{
    // People write a whole number in more than one way. What follows a point
    // or a comma is a fraction, which does not count, unless it is a group of
    // three digits. The field in the options takes it so, too: a plain one
    // would make 100000 of 1000,00.
    const std::vector<std::pair<QString, int>> numbers{
        {"1000", 1000}, {"1000,00", 1000}, {"1000.5", 1000}, {"10,50", 10}, {"10.", 10}, {"007", 7}, {"1 000", 1000}, {"10,000", 10000}, {"10.000", 10000},
        {"1,000,000", 1000000}, {"1.000.000,25", 1000000}, {"1,000.000", 1000}, {"1000,000", 1000}, {"0", 0}, {"0,0", 0}, {"0.5", 1}, {"0,500", 1},
        {"99999999999", std::numeric_limits<int>::max()}};
    for (const auto& [text, number] : numbers) {
        QVERIFY2(WholeNumberSpinBox::Number(text) == std::make_optional(number), qPrintable(text + " is " + QString::number(WholeNumberSpinBox::Number(text).value_or(-1))));
    }
    // Arabic digits, with the sign that sets groups apart, and with the point before a fraction, which it always is; half a group; both
    QVERIFY(WholeNumberSpinBox::Number(QString::fromUtf16(u"\u0661\u0660\u066C\u0660\u0660\u0660")) == std::make_optional(10000));
    QVERIFY(WholeNumberSpinBox::Number(QString::fromUtf16(u"\u0661\u0660\u066B\u0665\u0660\u0660")) == std::make_optional(10));
    QVERIFY(!WholeNumberSpinBox::Number(QString::fromUtf16(u"\u0661\u0660\u066C\u0665\u0660")));
    QVERIFY(WholeNumberSpinBox::Number(QString::fromUtf16(u"\u0661\u066C\u0660\u0660\u0660\u066B\u0660\u0660\u0665")) == std::make_optional(1000));
    QVERIFY(WholeNumberSpinBox::Number(QString("1") + QChar(0x2009) + "000") == std::make_optional(1000)); // a thin space, as the card sets them apart
    for (const char* text : {"", " ", ",", ".5", "1,000,00", "1,00,000", "1,,000", "1e5", "-5"}) QVERIFY2(!WholeNumberSpinBox::Number(text), text);

    WholeNumberSpinBox field;
    field.setRange(0, 1000000);
    field.setSpecialValueText("Automatic");
    field.show();
    for (const auto& [text, number] : numbers) {
        field.setValue(500);
        field.selectAll();
        QTest::keyClicks(&field, text);
        QCOMPARE(field.value(), std::min(number, 1000000));
        QTest::keyClick(&field, Qt::Key_Return);
        QCOMPARE(field.value(), std::min(number, 1000000));
        QCOMPARE(field.text(), number == 0 ? QString("Automatic") : QString::number(std::min(number, 1000000)));
    }
    field.setValue(500);
    field.selectAll();
    QTest::keyClicks(&field, "x-");
    QCOMPARE(field.text(), QString("500"));
    field.selectAll();
    QTest::keyClick(&field, Qt::Key_Delete);
    QTest::keyClick(&field, Qt::Key_Return);
    QCOMPARE(field.value(), 500);
    // Of a group that is not complete, those before it count: what was last a number.
    field.selectAll();
    QTest::keyClicks(&field, "12,000,00");
    QTest::keyClick(&field, Qt::Key_Return);
    QCOMPARE(field.value(), 12000);
    // One between the special value and the least that it takes, typed or stepped to
    field.setLeast(2);
    field.setSingleStep(10);
    field.setValue(11);
    for (const int number : {2, 0, 0}) {
        QTest::keyClick(&field, Qt::Key_Down);
        QCOMPARE(field.value(), number);
    }
    QTest::keyClick(&field, Qt::Key_Up);
    QCOMPARE(field.value(), 10);
    const std::vector<std::pair<const char*, int>> small{{"0.5", 2}, {"1.99", 2}, {"1", 2}, {"2", 2}, {"0", 0}, {"3", 3}};
    for (const auto& [text, number] : small) {
        field.selectAll();
        QTest::keyClicks(&field, text);
        QTest::keyClick(&field, Qt::Key_Return);
        QCOMPARE(field.value(), number);
    }

#ifdef ENABLE_WALLET
    if (!GUIUtil::fontsLoaded()) QSKIP("The options dialog needs the application fonts; run minimal:enable_fonts");
    QWidget owner;
    OptionsDialog dialog(&owner, /*enableWallet=*/true);
    QVERIFY(dynamic_cast<WholeNumberSpinBox*>(dialog.findChild<QSpinBox*>("coinJoinAmount")) != nullptr);
#endif
}

void CoinJoinUiTests::rareSettingsHidden()
{
    // Multi-session mixing, parallel sessions and the number of coins of each
    // amount are needed only rarely: the page shows them with the advanced
    // interface, and always when one of them is not at its default, so that no
    // changed setting is out of sight. The classic themes always show them, as
    // every theme did before the change.
#ifndef ENABLE_WALLET
    QSKIP("The CoinJoin options are a wallet build's");
#else
    if (!GUIUtil::fontsLoaded()) QSKIP("The options dialog needs the application fonts; run minimal:enable_fonts");
    // The settings, the arguments that the model sets from them and the values in use are put back.
    struct PutBack {
        interfaces::Node& node;
        const bool multi_session{node.coinJoinOptions().isMultiSessionEnabled()};
        const int sessions{node.coinJoinOptions().getSessions()}, goal{node.coinJoinOptions().getDenomsGoal()}, hard_cap{node.coinJoinOptions().getDenomsHardCap()};
        util::Settings args;
        std::map<QString, QVariant> preferences;
        explicit PutBack(interfaces::Node& n) : node(n)
        {
            gArgs.LockSettings([&](util::Settings& s) { args = s; });
            QSettings settings;
            settings.setFallbacksEnabled(false);
            for (const QString& key : settings.allKeys()) preferences.emplace(key, settings.value(key));
        }
        ~PutBack()
        {
            Use(multi_session, sessions, goal, hard_cap);
            gArgs.LockSettings([&](util::Settings& s) { s = std::move(args); });
            QSettings settings;
            settings.setFallbacksEnabled(false);
            settings.clear();
            for (const auto& entry : preferences) settings.setValue(entry.first, entry.second);
        }
        void Use(bool multi, int parallel, int denoms_goal, int denoms_hard_cap)
        {
            node.coinJoinOptions().setMultiSessionEnabled(multi);
            node.coinJoinOptions().setSessions(parallel);
            node.coinJoinOptions().setDenomsGoal(denoms_goal);
            node.coinJoinOptions().setDenomsHardCap(denoms_hard_cap);
        }
    } put_back(m_node);
    struct OptionsButStartup : OptionsModel { // see savedTargetKept
        QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override
        {
            return index.row() == StartAtStartup ? QVariant(false) : OptionsModel::data(index, role);
        }
    };
    const struct {
        const char* key;
        QVariant value;
        bool changed;
    } cases[] = {
        {"nCoinJoinSessions", DEFAULT_COINJOIN_SESSIONS, false},
        {"nCoinJoinSessions", DEFAULT_COINJOIN_SESSIONS + 1, true},
        {"fCoinJoinMultiSession", !DEFAULT_COINJOIN_MULTISESSION, true},
        {"nCoinJoinDenomsGoal", DEFAULT_COINJOIN_DENOMS_GOAL + 10, true},
        {"nCoinJoinDenomsHardCap", DEFAULT_COINJOIN_DENOMS_HARDCAP + 10, true},
        {"in use", DEFAULT_COINJOIN_SESSIONS + 1, true}, // set by the command line, for one
    };
    const auto theme = [](const QString& name) {
        QSettings().setValue("theme", name);
        GUIUtil::loadTheme(/*fForce=*/true);
    };
    const QString theme_before{GUIUtil::getActiveTheme()};
    const auto restore_theme = interfaces::MakeHandler([&theme, theme_before] { theme(theme_before); });
    theme("Abyss");
    for (const auto& [key, value, changed] : cases) {
        for (const bool advanced : {false, true}) {
            QSettings().setValue("fShowAdvancedCJUI", advanced);
            QSettings().setValue("nCoinJoinSessions", DEFAULT_COINJOIN_SESSIONS);
            QSettings().setValue("fCoinJoinMultiSession", DEFAULT_COINJOIN_MULTISESSION);
            QSettings().setValue("nCoinJoinDenomsGoal", DEFAULT_COINJOIN_DENOMS_GOAL);
            QSettings().setValue("nCoinJoinDenomsHardCap", DEFAULT_COINJOIN_DENOMS_HARDCAP);
            const bool in_use = QString(key) == "in use";
            if (!in_use) QSettings().setValue(key, value);
            put_back.Use(DEFAULT_COINJOIN_MULTISESSION, in_use ? value.toInt() : DEFAULT_COINJOIN_SESSIONS, DEFAULT_COINJOIN_DENOMS_GOAL, DEFAULT_COINJOIN_DENOMS_HARDCAP);
            OptionsButStartup options;
            options.setNode(m_node);
            QWidget owner; // of the dialog's two validators
            OptionsDialog dialog(&owner, /*enableWallet=*/false);
            dialog.setModel(&options);
            const auto shown = [&dialog](bool expected) {
                for (const char* name : {"coinJoinMultiSession", "lblCoinJoinSessionsText", "coinJoinSessions", "lblCoinJoinDenoms", "lblCoinJoinDenomsTarget",
                                         "coinJoinDenomsGoal", "lblCoinJoinDenomsMaximum", "coinJoinDenomsHardCap"}) {
                    const auto* widget = dialog.findChild<QWidget*>(name);
                    if (!widget || widget->isHidden() == expected) return false;
                }
                return !dialog.findChild<QWidget*>("coinJoinRounds")->isHidden() && !dialog.findChild<QWidget*>("coinJoinAmount")->isHidden();
            };
            const QString what = QString("%1 = %2, advanced: %3").arg(key, value.toString()).arg(advanced);
            QVERIFY2(shown(advanced || changed), qPrintable(what));
            auto* advanced_switch = dialog.findChild<QCheckBox*>("showAdvancedCJUI");
            QVERIFY(advanced_switch && advanced_switch->isChecked() == advanced);
            advanced_switch->setChecked(!advanced);
            QVERIFY2(shown(!advanced || changed), qPrintable(what + ", switched"));
            // One that is changed here stays in sight, too.
            advanced_switch->setChecked(true);
            dialog.findChild<QSpinBox*>("coinJoinSessions")->setValue(DEFAULT_COINJOIN_SESSIONS + 2);
            advanced_switch->setChecked(false);
            QVERIFY2(shown(true), qPrintable(what + ", changed in the dialog"));
            // One that was changed when the dialog opened, and is put back here, does not go from under the user's hand
            const bool stays = QString(key) == "nCoinJoinSessions" && changed;
            if (!stays && QString(key) != "nCoinJoinSessions") continue;
            dialog.findChild<QSpinBox*>("coinJoinSessions")->setValue(DEFAULT_COINJOIN_SESSIONS);
            advanced_switch->setChecked(true);
            advanced_switch->setChecked(false);
            QVERIFY2(shown(stays), qPrintable(what + ", put back in the dialog"));
            // A classic theme shows them, also when it is chosen in the open dialog
            theme("Light");
            Q_EMIT dialog.findChild<AppearanceWidget*>()->appearanceChanged();
            QVERIFY2(shown(true), qPrintable(what + ", Light"));
            theme("Abyss");
            Q_EMIT dialog.findChild<AppearanceWidget*>()->appearanceChanged();
            QVERIFY2(shown(stays), qPrintable(what + ", Abyss again"));
        }
    }
#endif
}
