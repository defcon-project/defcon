// Copyright (c) 2017-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/test/addressbooktests.h>
#include <qt/test/util.h>
#include <test/util/setup_common.h>

#include <interfaces/chain.h>
#include <interfaces/node.h>
#include <qt/addresstablemodel.h>
#include <qt/clientmodel.h>
#include <qt/editaddressdialog.h>
#include <qt/guiutil.h>
#include <qt/modaloverlay.h>
#include <qt/optionsmodel.h>
#include <qt/qvalidatedlineedit.h>
#include <qt/signverifymessagedialog.h>
#include <qt/walletmodel.h>

#include <key.h>
#include <key_io.h>
#include <wallet/wallet.h>
#include <walletinitinterface.h>

#include <chrono>
#include <functional>

#include <QApplication>
#include <QDataWidgetMapper>
#include <QIntValidator>
#include <QTimer>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStandardItemModel>
#include <QStyleHints>
#include <QVBoxLayout>

namespace
{

/**
 * Submit the edit address dialog box, and ensure that the resulting message
 * meets expectations. `meanwhile` is what happens while the message is shown.
 */
void SubmitAddress(EditAddressDialog* dialog, const QString& expected_msg, const std::function<void()>& meanwhile = {})
{
    QString warning_text;

    // It goes with this call: without a message here, one that is left over would answer the next message.
    QTimer answer;
    answer.setSingleShot(true);
    QObject::connect(&answer, &QTimer::timeout, [&] {
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            auto* message = qobject_cast<QMessageBox*>(widget);
            if (message == nullptr || !message->isVisible()) continue;
            if (meanwhile) meanwhile();
            warning_text = message->text();
            message->defaultButton()->click();
            return;
        }
    });
    answer.start(5ms);
    dialog->accept();
    QCOMPARE(warning_text, expected_msg);
}

/** Fill the edit address dialog box with data, and submit it. */
void EditAddressAndSubmit(EditAddressDialog* dialog, const QString& label, const QString& address, const QString& expected_msg)
{
    dialog->findChild<QLineEdit*>("labelEdit")->setText(label);
    dialog->findChild<QValidatedLineEdit*>("addressEdit")->setText(address);
    SubmitAddress(dialog, expected_msg);
}

/**
 * Test adding various send addresses to the address book.
 *
 * There are three cases tested:
 *
 *   - new_address: a new address which should add as a send address successfully.
 *   - existing_s_address: an existing sending address which won't add successfully.
 *   - existing_r_address: an existing receiving address which won't add successfully.
 *
 * In each case, verify the resulting state of the address book and optionally
 * the warning message presented to the user.
 */
void TestAddAddressesToSendBook(interfaces::Node& node)
{
    TestChain100Setup test;
    node.setContext(&test.m_node);
    std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(node.context()->chain.get(), node.context()->coinjoin_loader.get(), "", CreateMockWalletDatabase());
    wallet->SetupLegacyScriptPubKeyMan();
    wallet->LoadWallet();

    auto build_address = [wallet]() {
        CKey key;
        key.MakeNewKey(true);
        CTxDestination dest = PKHash(key.GetPubKey());

        return std::make_pair(dest, QString::fromStdString(EncodeDestination(dest)));
    };

    CTxDestination r_key_dest, s_key_dest, new_address_dest;

    // Add a preexisting "receive" entry in the address book.
    QString preexisting_r_address;
    QString r_label("already here (r)");

    // Add a preexisting "send" entry in the address book.
    QString preexisting_s_address;
    QString s_label("already here (s)");

    // Define a new address (which should add to the address book successfully).
    QString new_address;

    std::tie(r_key_dest, preexisting_r_address) = build_address();
    std::tie(s_key_dest, preexisting_s_address) = build_address();
    std::tie(new_address_dest, new_address) = build_address();

    {
        LOCK(wallet->cs_wallet);
        wallet->SetAddressBook(r_key_dest, r_label.toStdString(), "receive");
        wallet->SetAddressBook(s_key_dest, s_label.toStdString(), "send");
    }

    auto check_addbook_size = [wallet](int expected_size) {
        LOCK(wallet->cs_wallet);
        QCOMPARE(static_cast<int>(wallet->m_address_book.size()), expected_size);
    };

    // We should start with the two addresses we added earlier and nothing else.
    check_addbook_size(2);

    // Initialize relevant QT models.
    OptionsModel optionsModel;
    ClientModel clientModel(node, &optionsModel);
    AddWallet(wallet);
    WalletModel walletModel(interfaces::MakeWallet(wallet), clientModel);
    RemoveWallet(wallet, std::nullopt);
    EditAddressDialog editAddressDialog(EditAddressDialog::NewSendingAddress);
    editAddressDialog.setModel(walletModel.getAddressTableModel());

    EditAddressAndSubmit(
        &editAddressDialog, QString("uhoh"), preexisting_r_address,
        QString(
            "Address \"%1\" already exists as a receiving address with label "
            "\"%2\" and so cannot be added as a sending address."
            ).arg(preexisting_r_address).arg(r_label));

    check_addbook_size(2);

    EditAddressAndSubmit(
        &editAddressDialog, QString("uhoh, different"), preexisting_s_address,
        QString(
            "The entered address \"%1\" is already in the address book with "
            "label \"%2\"."
            ).arg(preexisting_s_address).arg(s_label));

    check_addbook_size(2);

    // Submit a new address which should add successfully - we expect the
    // warning message to be blank.
    EditAddressAndSubmit(
        &editAddressDialog, QString("new"), new_address, QString(""));

    check_addbook_size(3);

    // Another address for a contact: the contact keeps its label.
    AddressTableModel* table{walletModel.getAddressTableModel()};
    EditAddressDialog edit_contact(EditAddressDialog::EditSendingAddress);
    edit_contact.setModel(table);
    edit_contact.loadRow(table->lookupAddress(preexisting_s_address));
    const auto [replacement_dest, replacement] = build_address();
    EditAddressAndSubmit(&edit_contact, s_label, replacement, QString(""));
    check_addbook_size(3);
    {
        LOCK(wallet->cs_wallet);
        QVERIFY(wallet->FindAddressBookEntry(s_key_dest) == nullptr);
        const auto* contact{wallet->FindAddressBookEntry(replacement_dest)};
        QVERIFY(contact != nullptr);
        QCOMPARE(QString::fromStdString(contact->GetLabel()), s_label);
    }

    // The name and the address at once: the contact gets both.
    const auto label_of = [&wallet](const CTxDestination& dest) {
        LOCK(wallet->cs_wallet);
        const auto* entry{wallet->FindAddressBookEntry(dest)};
        return entry == nullptr ? QString("none") : QString::fromStdString(entry->GetLabel());
    };
    QCoreApplication::processEvents(); // the table follows the wallet
    EditAddressDialog edit_both(EditAddressDialog::EditSendingAddress);
    edit_both.setModel(table);
    edit_both.loadRow(table->lookupAddress(replacement));
    const auto [both_dest, both] = build_address();
    EditAddressAndSubmit(&edit_both, QString("renamed"), both, QString(""));
    QCOMPARE(edit_both.result(), int{QDialog::Accepted});
    check_addbook_size(3);
    QCOMPARE(label_of(both_dest), QString("renamed"));
    QCOMPARE(label_of(replacement_dest), QString("none"));

    // An address that is refused: the window says why, and stays with what was entered. Nothing is saved, not even a new name.
    QCoreApplication::processEvents();
    EditAddressDialog edit_refused(EditAddressDialog::EditSendingAddress);
    edit_refused.setModel(table);
    edit_refused.loadRow(table->lookupAddress(both));
    edit_refused.show();
    auto* const name = edit_refused.findChild<QLineEdit*>("labelEdit");
    auto* const address = edit_refused.findChild<QValidatedLineEdit*>("addressEdit");
    const auto refuses = [&](const QString& refused, const QString& message) {
        EditAddressAndSubmit(&edit_refused, "again", refused, message);
        QCoreApplication::processEvents(); // what the model would have to say about a change
        QVERIFY(edit_refused.isVisible());
        QCOMPARE(name->text(), QString("again"));
        QCOMPARE(address->text(), refused);
        check_addbook_size(3);
    };
    const QString not_valid{"The entered address \"yNotAnAddress\" is not a valid DeFCoN address."};
    refuses("yNotAnAddress", not_valid);
    QCOMPARE(label_of(both_dest), QString("renamed"));
    refuses(new_address, QString("The entered address \"%1\" is already in the address book with label \"%2\".").arg(new_address).arg("new"));
    QCOMPARE(label_of(both_dest), QString("renamed"));
    QCOMPARE(label_of(new_address_dest), QString("new"));

    // A command can rename the contact while the message is shown, and the window hears of it then: it has the new name
    // from there on, also when the address is put right and saved.
    address->setText("yNotAnAddress");
    SubmitAddress(&edit_refused, not_valid, [&, contact = both_dest, its_address = both] {
        WITH_LOCK(wallet->cs_wallet, wallet->SetAddressBook(contact, "command", "send"));
        QCoreApplication::processEvents();
        QCOMPARE(name->text(), QString("command"));
        QCOMPARE(address->text(), its_address);
    });
    QCOMPARE(name->text(), QString("command"));
    QCOMPARE(address->text(), QString("yNotAnAddress"));
    address->setText(both);
    SubmitAddress(&edit_refused, "");
    QCOMPARE(edit_refused.result(), int{QDialog::Accepted});
    QCOMPARE(label_of(both_dest), QString("command"));

    // What was entered goes with the window: it shows the contact as the wallet has it when it is opened again.
    QCoreApplication::processEvents();
    {
        EditAddressDialog cancelled(EditAddressDialog::EditSendingAddress);
        cancelled.setModel(table);
        cancelled.loadRow(table->lookupAddress(both));
        EditAddressAndSubmit(&cancelled, "again", "yNotAnAddress", not_valid);
        cancelled.reject();
    }
    QCoreApplication::processEvents();
    // Its own address does not keep it from a new name.
    EditAddressDialog edit_name(EditAddressDialog::EditSendingAddress);
    edit_name.setModel(table);
    edit_name.loadRow(table->lookupAddress(both));
    QCOMPARE(edit_name.findChild<QLineEdit*>("labelEdit")->text(), QString("command"));
    QCOMPARE(edit_name.findChild<QValidatedLineEdit*>("addressEdit")->text(), both);
    EditAddressAndSubmit(&edit_name, QString("again"), both, QString(""));
    QCOMPARE(edit_name.result(), int{QDialog::Accepted});
    check_addbook_size(3);
    QCOMPARE(label_of(both_dest), QString("again"));
}

} // namespace

void AddressBookTests::addressBookTests()
{
#ifdef Q_OS_MAC
    if (QApplication::platformName() == "minimal") {
        // Disable for mac on "minimal" platform to avoid crashes inside the Qt
        // framework when it tries to look up unimplemented cocoa functions,
        // and fails to handle returned nulls
        // (https://bugreports.qt.io/browse/QTBUG-49686).
        QWARN("Skipping AddressBookTests on mac build with 'minimal' platform set due to Qt bugs. To run AppTests, invoke "
              "with 'QT_QPA_PLATFORM=cocoa test_dash-qt' on mac, or else use a linux or windows build.");
        return;
    }
#endif
    TestAddAddressesToSendBook(m_node);
}

// The Tab key goes from field to field, each of which can be seen, and comes back to where it began.
void AddressBookTests::tabKey()
{
#ifdef Q_OS_MAC
    if (QApplication::platformName() == "minimal") return; // see addressBookTests
#endif
    if (QGuiApplication::styleHints()->tabFocusBehavior() != Qt::TabFocusAllControls) return; // Tab goes to the text fields only here
    TestChain100Setup test;
    struct RestoreContext {
        interfaces::Node& node;
        NodeContext* previous;
        ~RestoreContext() { node.setContext(previous); }
    } restore{m_node, m_node.context()};
    m_node.setContext(&test.m_node);
    // The widgets that have the focus one after the other, from `first` on, until one comes again.
    const auto walk = [](QWidget& window, QWidget* first, Qt::Key key) {
        QList<QWidget*> stops;
        first->setFocus();
        while (window.focusWidget() != nullptr && !stops.contains(window.focusWidget()) && stops.size() < 50) {
            stops << window.focusWidget();
            QTest::keyClick(stops.last(), key);
        }
        return stops;
    };

    // The address of a new contact: empty, and one that is not valid.
    {
        std::shared_ptr<CWallet> wallet = std::make_shared<CWallet>(m_node.context()->chain.get(), m_node.context()->coinjoin_loader.get(), "", CreateMockWalletDatabase());
        wallet->SetupLegacyScriptPubKeyMan();
        wallet->LoadWallet();
        OptionsModel options;
        ClientModel client(m_node, &options);
        AddWallet(wallet);
        WalletModel model(interfaces::MakeWallet(wallet), client);
        RemoveWallet(wallet, std::nullopt);
        EditAddressDialog dialog(EditAddressDialog::NewSendingAddress);
        dialog.setModel(model.getAddressTableModel());
        dialog.show();
        auto* label = dialog.findChild<QLineEdit*>("labelEdit");
        auto* address = dialog.findChild<QValidatedLineEdit*>("addressEdit");
        QVERIFY(label && address);
        for (const char* text : {"", "yNotAnAddress"}) { // the second passes as typing, and is no address
            address->setText(text);
            for (const Qt::Key key : {Qt::Key_Tab, Qt::Key_Backtab}) {
                const auto stops = walk(dialog, address, key);
                QVERIFY2(stops.size() > 2 && stops.contains(label), qPrintable(QString("%1 stops").arg(stops.size())));
                QVERIFY(dialog.focusWidget() == address);
            }
            QCOMPARE(address->text(), QString(text));
        }
    }

    // The options keep the key in a proxy port that is out of range: saving them does not check it.
    {
        QStandardItemModel values(1, 1);
        for (const bool moves_on : {false, true}) {
            QWidget form;
            auto* rows = new QVBoxLayout(&form);
            auto* port = new QLineEdit(&form);
            auto* next = new QLineEdit(&form);
            rows->addWidget(port);
            rows->addWidget(next);
            port->setValidator(new QIntValidator(1, 65535, &form));
            QDataWidgetMapper mapper;
            mapper.setSubmitPolicy(QDataWidgetMapper::ManualSubmit);
            mapper.setModel(&values);
            mapper.setItemDelegate(moves_on ? new GUIUtil::ItemDelegate(&mapper, true) : new GUIUtil::ItemDelegate(&mapper));
            mapper.addMapping(port, 0);
            mapper.toFirst();
            form.show();
            for (const char* text : {"65536", "65535"}) {
                port->setText(text);
                port->setFocus();
                QTest::keyClick(port, Qt::Key_Tab);
                const bool stays{!moves_on && text == std::string{"65536"}};
                QVERIFY2(form.focusWidget() == (stays ? port : next), text);
                if (text == std::string{"65535"}) QCOMPARE(port->text(), QString(text)); // the validator writes the other one its own way
            }
        }
    }

    // The message to sign and the one to verify
    SignVerifyMessageDialog messages(nullptr);
    messages.show();
    for (const char* name : {"messageIn_SM", "messageIn_VM"}) {
        auto* message = messages.findChild<QPlainTextEdit*>(name);
        QVERIFY(message);
        QVERIFY(QMetaObject::invokeMethod(&messages, "showPage", Q_ARG(int, name == std::string{"messageIn_VM"} ? 1 : 0)));
        QVERIFY(message->isVisible());
        message->setPlainText("text");
        const auto stops = walk(messages, message, Qt::Key_Tab);
        QVERIFY(stops.size() > 2 && messages.focusWidget() == message);
        for (const QWidget* stop : stops) QVERIFY2(stop->isVisible(), qPrintable(stop->objectName()));
        QCOMPARE(message->toPlainText(), QString("text"));
    }
    messages.close();

    // The layer over a window that is not synced: gone, it is no stop, and it comes back.
    QWidget window;
    auto* layout = new QVBoxLayout(&window);
    auto* one = new QLineEdit(&window);
    auto* two = new QLineEdit(&window);
    layout->addWidget(one);
    layout->addWidget(two);
    ModalOverlay overlay(/*enable_wallet=*/true, &window);
    window.resize(700, 500);
    window.show();
    auto* close = overlay.findChild<QPushButton*>("closeButton");
    QVERIFY(close);
    for (int i{0}; i < 2; ++i) {
        overlay.showHide(/*hide=*/false, /*userRequested=*/true);
        QTRY_COMPARE(overlay.pos(), QPoint(0, 0));
        QVERIFY(close->isVisible() && window.focusWidget() == close);
        close->click();
        QTRY_VERIFY(!overlay.isVisible());
        QVERIFY(!overlay.isLayerVisible());
        QVERIFY(window.focusWidget() == nullptr || window.focusWidget()->isVisible()); // not left on the button that is gone
        QCOMPARE(walk(window, one, Qt::Key_Tab), (QList<QWidget*>{one, two}));
    }
    // Called back while it goes, it stays.
    overlay.showHide(/*hide=*/false, /*userRequested=*/true);
    QTRY_COMPARE(overlay.pos(), QPoint(0, 0));
    overlay.showHide(/*hide=*/true, /*userRequested=*/true);
    QTest::qWait(50);
    overlay.showHide(/*hide=*/false, /*userRequested=*/true);
    QTest::qWait(700); // both animations are over
    QVERIFY(overlay.isVisible() && overlay.isLayerVisible() && overlay.pos() == QPoint(0, 0));
}
