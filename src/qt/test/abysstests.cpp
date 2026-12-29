// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT software license, see COPYING.
#if defined(HAVE_CONFIG_H)
#include <config/bitcoin-config.h>
#endif
#include <qt/test/abysstests.h>
#include <qt/abyssmenus.h>
#include <qt/abysstoast.h>
#include <qt/transactionfilterproxy.h>
#include <qt/abyssunits.h>
#include <qt/editaddressdialog.h>
#include <qt/receiverequestdialog.h>
#include <qt/transactionrecord.h>
#include <qt/transactiontablemodel.h>
#include <interfaces/node.h>
#include <script/descriptor.h>
#include <util/strencodings.h>
#include <interfaces/wallet.h>
#include <masternode/sync.h>
#include <netfulfilledman.h>
#include <node/interface_ui.h>
#include <chainparams.h>
#include <key_io.h>
#include <qt/addressbookpage.h>
#include <qt/addresstablemodel.h>
#include <qt/appearancewidget.h>
#include <qt/askpassphrasedialog.h>
#include <qt/bitcoinunits.h>
#include <qt/bitcoinamountfield.h>
#include <qt/bitcoingui.h>
#include <qt/guiconstants.h>
#include <qt/modaloverlay.h>
#include <qt/networkstyle.h>
#include <qt/nightsky.h>
#include <qt/sendcoinsentry.h>
#include <qt/clientmodel.h>
#include <qt/coincontroldialog.h>
#include <qt/coincontroltreewidget.h>
#include <qt/emptystatewidget.h>
#include <qt/guiutil.h>
#include <qt/intro.h>
#include <qt/openuridialog.h>
#include <qt/optionsdialog.h>
#include <qt/optionsmodel.h>
#include <qt/overviewpage.h>
#include <qt/starfieldwidget.h>
#include <qt/qrimagewidget.h>
#include <qt/qrdialog.h>
#include <qt/qvalidatedlineedit.h>
#include <qt/qvaluecombobox.h>
#include <qt/transactionview.h>
#include <qt/masternodelist.h>
#include <qt/multisigpage.h>
#include <qt/receivecoinsdialog.h>
#include <qt/recentrequeststablemodel.h>
#include <qt/rpcconsole.h>
#include <qt/sendcoinsdialog.h>
#include <qt/signverifymessagedialog.h>
#include <qt/utilitydialog.h>
#include <qt/walletmodel.h>
#include <qt/walletframe.h>
#include <qt/walletcontroller.h>
#include <qt/walletview.h>
#include <qt/wavebackdrop.h>
#include <pos/minter.h>
#include <pos/multiwallet.h>
#include <psbt.h>
#include <qt/multisigdialog.h>
#include <qt/multisigspenddialog.h>
#include <qt/multisigutil.h>
#include <qt/psbtoperationsdialog.h>
#include <streams.h>
#include <version.h>
#include <test/util/setup_common.h>
#include <timedata.h>
#include <util/settings.h>
#include <util/system.h>
#include <univalue.h>
#include <validation.h>
#include <warnings.h>
#include <util/check.h>
#include <wallet/coincontrol.h>
#include <coinjoin/client.h>
#include <coinjoin/context.h>
#include <coinjoin/options.h>
#include <wallet/wallet.h>

#ifndef WIN32
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <QAbstractEventDispatcher>
#include <QAbstractItemView>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QPlainTextEdit>
#include <QSet>
#include <QStringList>
#include <QAction>
#include <QSignalSpy>
#include <QStyleHints>
#include <QToolButton>
#include <QToolBar>
#include <QTranslator>
#include <QCursor>
#include <QThread>
#include <QWidgetAction>
#include <QWindow>
#if defined(Q_OS_LINUX)
#include <time.h>
#endif
#include <QCalendarWidget>
#include <QRegularExpression>
#include <QCheckBox>
#include <QDateTimeEdit>
#include <QClipboard>
#include <QComboBox>
#include <QDataWidgetMapper>
#include <QDebug>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QKeySequence>
#include <QLabel>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QLineEdit>
#include <QSettings>
#include <QShortcut>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QSlider>
#include <QSpinBox>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QStyle>
#include <QStyleOption>
#include <QStyleOptionButton>
#include <QStatusBar>
#include <QPainter>
#include <QPointer>
#include <QTableView>
#include <QTableWidget>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <QTest>
#include <QTextStream>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextEdit>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolTip>
#include <QtMath>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <thread>
#include <tuple>
#include <utility>
#include <unordered_set>
#include <vector>
#ifdef USE_QRCODE
#include <qrencode.h>
#endif

extern RecursiveMutex cs_wallets; // the lock of all wallets, in wallet/wallet.cpp

namespace {
// All model state is disposable; the original node context is restored even
// when a QVERIFY returns early. No real wallet or on-disk chain is opened.
struct WalletFixture {
    TestChain100Setup chain;
    interfaces::Node& node;
    NodeContext* previous;
    std::shared_ptr<CWallet> wallet;
    std::unique_ptr<OptionsModel> options;
    std::unique_ptr<ClientModel> client;
    std::unique_ptr<WalletModel> model;
    //! The mock Berkeley database cannot be encrypted (its rewrite reloads an
    //! environment with no path); a wallet that will be, takes the dummy one.
    //! A legacy wallet without private keys has no key manager until something is imported (legacy_keys = false).
    explicit WalletFixture(interfaces::Node& n, bool dummy_database = false, uint64_t wallet_flags = 0, bool legacy_keys = true) : node(n), previous(n.context())
    {
        node.setContext(&chain.m_node);
        wallet = std::make_shared<CWallet>(node.context()->chain.get(), node.context()->coinjoin_loader.get(), "",
                                           dummy_database ? CreateDummyWalletDatabase() : CreateMockWalletDatabase());
        AddWallet(wallet);
        // The dummy database's cursor never reports its end: LoadWallet() would
        // not return. There is nothing in it to load.
        if (!dummy_database) wallet->LoadWallet();
        if (wallet_flags) wallet->SetWalletFlag(wallet_flags);
        if (legacy_keys) wallet->GetOrCreateLegacyScriptPubKeyMan();
        options = std::make_unique<OptionsModel>();
        options->setNode(node);
        client = std::make_unique<ClientModel>(node, options.get());
        model = std::make_unique<WalletModel>(interfaces::MakeWallet(wallet), *client);
    }
    ~WalletFixture()
    {
        model.reset(); client.reset(); options.reset();
        RemoveWallet(wallet, std::nullopt); wallet.reset();
        node.setContext(previous);
    }
};
struct RestoreAppearance {
    QVariant theme{QSettings().value("theme")};
    GUIUtil::FontFamily family{GUIUtil::getFontFamily()};
    bool explicit_family{GUIUtil::hasExplicitFontFamily()};
    int scale{GUIUtil::getFontScale()};
    ~RestoreAppearance()
    {
        if (theme.isValid()) QSettings().setValue("theme", theme); else QSettings().remove("theme");
        GUIUtil::setFontFamily(family, explicit_family);
        GUIUtil::setFontScale(scale);
        GUIUtil::loadTheme(true);
    }
};
void Theme(const char* theme)
{
    QSettings().setValue("theme", theme);
    GUIUtil::loadTheme(true);
    QApplication::processEvents();
}
void Settle()
{
    // Deliver coalesced font/layout callbacks and the resulting layout requests.
    for (int i = 0; i < 8; ++i) QApplication::processEvents();
}
//! Whether `font` draws `weight` as GUIUtil asks for it. The macOS branch of getFont picks a bundled family's face by
//! its style name and sets no weight: there the family and the face the font resolves to are compared with those of
//! GUIUtil's font for the weight.
bool DrawsWeight(const QFont& font, QFont::Weight weight)
{
#ifdef Q_OS_MAC
    const QFontInfo info(font), face(GUIUtil::getFont(weight));
    return info.family() == face.family() && info.styleName() == face.styleName();
#else
    return font.weight() == int(weight);
#endif
}
//! Whether the application font draws `weight`.
bool AppFontWeightIs(QFont::Weight weight)
{
    return DrawsWeight(qApp->font(), weight);
}
QRect OnPage(QWidget& page, QWidget* child)
{
    return {child->mapTo(&page, {}), child->size()};
}
//! The text with thin spaces where the test writes plain ones, as amounts group
//! their thousands.
QString Thin(const char* text) { return QString::fromUtf8(text).replace(QLatin1Char(' '), QChar(THIN_SP_CP)); }
// A translation with three plural forms, as Russian has them: 1 and 21 take
// the first, 2 to 4 the second, 5 to 20 the third. Only the network bar's age
// strings are translated; everything else falls through untranslated.
class RussianPlurals : public QTranslator
{
public:
    using QTranslator::QTranslator;
    static int form(int n)
    {
        if (n % 10 == 1 && n % 100 != 11) return 0;
        if (n % 10 >= 2 && n % 10 <= 4 && (n % 100 < 10 || n % 100 >= 20)) return 1;
        return 2;
    }
    QString translate(const char* context, const char* source, const char* disambiguation, int n) const override
    {
        Q_UNUSED(disambiguation);
        if (qstrcmp(context, "OverviewPage") != 0) return QString();
        static const std::map<QByteArray, std::array<const char*, 3>> plurals{
            {"%n minutes", {"%n минута", "%n минуты", "%n минут"}},
            {"%n hours", {"%n час", "%n часа", "%n часов"}},
            {"%n days", {"%n день", "%n дня", "%n дней"}},
            {"masternodes", {"мастернода", "мастерноды", "мастернод"}},
        };
        if (qstrcmp(source, "masternode") == 0) return QString::fromUtf8("мастернода");
        if (qstrcmp(source, "1 minute") == 0) return QString::fromUtf8("1 минута");
        if (qstrcmp(source, "%1 ago") == 0) return QString::fromUtf8("%1 назад");
        const auto it = plurals.find(source);
        if (it == plurals.end() || n < 0) return QString();
        return QString::fromUtf8(it->second[form(n)]);
    }
    bool isEmpty() const override { return false; }
};
// Minimal has no window-system mouse. Exercise the actual QSS paint path with
// explicit QStyle states instead of pretending a synthetic enter moved a cursor.
class StateButton : public QPushButton {
public:
    using QPushButton::QPushButton;
    QImage paintedState(int state)
    {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.state.setFlag(QStyle::State_MouseOver, state == 1);
        option.state.setFlag(QStyle::State_Sunken, state == 2);
        option.state.setFlag(QStyle::State_Enabled, state != 3);
        // The pointer's states only: a shown dialog gives its first button the
        // focus, and Abyss shows the focus on these buttons (U11-A).
        option.state.setFlag(QStyle::State_HasFocus, false);
        QImage image(size(), QImage::Format_RGB32);
        image.fill(QColor("#0b1727"));
        QPainter painter(&image);
        style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);
        return image;
    }
};
//! A push button painted as the style paints it in a given state, the
//! keyboard focus included (U11-A): the focus reached with the keyboard, which
//! is the one the platforms' own styles show.
class RoleButton : public QPushButton {
public:
    using QPushButton::QPushButton;
    QImage painted(bool hover, bool pressed, bool focus, const QColor& behind = QColor("#0b1727"))
    {
        QStyleOptionButton option = stateOption(hover, pressed, focus);
        QImage image(size(), QImage::Format_RGB32);
        image.fill(behind);
        QPainter painter(&image);
        style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);
        return image;
    }
    //! Where the style puts the button's text and icon, focused or not.
    QRect contents(bool focus)
    {
        const QStyleOptionButton option = stateOption(false, false, focus);
        return style()->subElementRect(QStyle::SE_PushButtonContents, &option, this);
    }
private:
    QStyleOptionButton stateOption(bool hover, bool pressed, bool focus)
    {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.state.setFlag(QStyle::State_MouseOver, hover);
        option.state.setFlag(QStyle::State_Sunken, pressed);
        option.state.setFlag(QStyle::State_HasFocus, focus);
        option.state.setFlag(QStyle::State_KeyboardFocusChange, focus);
        option.state.setFlag(QStyle::State_Enabled, true);
        return option;
    }
};
//! WCAG contrast of two colours (1 to 21).
double Contrast(const QColor& a, const QColor& b)
{
    const auto luminance = [](const QColor& c) {
        const auto channel = [](int value) {
            const double v = value / 255.0;
            return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(c.red()) + 0.7152 * channel(c.green()) + 0.0722 * channel(c.blue());
    };
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}
//! An image to paint a widget's part on, at the widget's device pixel ratio
//! (text drawn at another ratio has another size), in logical coordinates.
QImage Canvas(const QWidget* widget, const QSize& logical, const QColor& fill)
{
    const qreal dpr = widget->devicePixelRatioF();
    QImage image((QSizeF(logical) * dpr).toSize(), QImage::Format_RGB32);
    image.setDevicePixelRatio(dpr);
    image.fill(fill);
    return image;
}
//! The logical rectangle an image covers.
QRect Logical(const QImage& image) { return QRect(QPoint(), (QSizeF(image.size()) / image.devicePixelRatio()).toSize()); }
// The same for a menu entry: QMenu makes a disabled entry current only where
// the style allows it (Windows: a pointer on it), so that state is painted.
class StateMenu : public QMenu {
public:
    using QMenu::QMenu;
    QImage paintedEntry(QAction* action, bool selected, const QColor& behind)
    {
        QStyleOptionMenuItem option;
        initStyleOption(&option, action);
        option.state.setFlag(QStyle::State_Selected, selected);
        option.rect = QRect(QPoint(), actionGeometry(action).size());
        QImage image = Canvas(this, option.rect.size(), behind);
        QPainter painter(&image);
        style()->drawControl(QStyle::CE_MenuItem, &option, &painter, this);
        return image;
    }
};
// A combo box and a spin box painted with one part active in `extra` (hover:
// State_MouseOver, press: State_Sunken) or disabled; `part` is that part's
// rectangle in the image.
class StateCombo : public QComboBox {
public:
    using QComboBox::QComboBox;
    QImage paintedArrow(QStyle::State extra, bool enabled, QRect& part)
    {
        QStyleOptionComboBox option;
        initStyleOption(&option);
        option.state |= extra;
        option.state.setFlag(QStyle::State_Enabled, enabled);
        option.activeSubControls = QStyle::SC_ComboBoxArrow;
        QImage image = Canvas(this, size(), Qt::black);
        QPainter painter(&image);
        style()->drawComplexControl(QStyle::CC_ComboBox, &option, &painter, this);
        part = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        return image;
    }
};
class StateSpin : public QSpinBox {
public:
    using QSpinBox::QSpinBox;
    QImage paintedArrow(QStyle::SubControl button, QStyle::State extra, bool enabled, QRect& part)
    {
        QStyleOptionSpinBox option;
        initStyleOption(&option);
        option.state |= extra;
        option.state.setFlag(QStyle::State_Enabled, enabled);
        option.activeSubControls = button;
        QImage image = Canvas(this, size(), Qt::black);
        QPainter painter(&image);
        style()->drawComplexControl(QStyle::CC_SpinBox, &option, &painter, this);
        part = style()->subControlRect(QStyle::CC_SpinBox, &option, button, this);
        return image;
    }
};
// A header section painted with the pointer on it or not.
class StateHeader : public QHeaderView {
public:
    explicit StateHeader(QWidget* parent) : QHeaderView(Qt::Horizontal, parent) {}
    QImage paintedSection(const QString& text, bool hover)
    {
        QStyleOptionHeader option;
        initStyleOption(&option);
        option.rect = QRect(0, 0, 160, 36);
        option.section = 0;
        option.text = text;
        option.position = QStyleOptionHeader::OnlyOneSection;
        option.state.setFlag(QStyle::State_MouseOver, hover);
        QImage image = Canvas(this, option.rect.size(), Qt::black);
        QPainter painter(&image);
        style()->drawControl(QStyle::CE_Header, &option, &painter, this);
        return image;
    }
};
// A tool button painted with the pointer on it or not, over the colour behind
// it (a navigation button's own background is clear: the bar's shows).
class StateToolButton : public QToolButton {
public:
    using QToolButton::QToolButton;
    QImage painted(bool hover, const QColor& behind)
    {
        QStyleOptionToolButton option;
        initStyleOption(&option);
        option.state.setFlag(QStyle::State_MouseOver, hover);
        option.state.setFlag(QStyle::State_HasFocus, false);
        QImage image = Canvas(this, size(), behind);
        QPainter painter(&image);
        style()->drawComplexControl(QStyle::CC_ToolButton, &option, &painter, this);
        return image;
    }
};
// A scroll bar's part as the style places it, and the bar painted with one
// part active in `extra`.
class StateScroll : public QScrollBar {
public:
    using QScrollBar::QScrollBar;
    QRect part(QStyle::SubControl sub)
    {
        QStyleOptionSlider option;
        initStyleOption(&option);
        return style()->subControlRect(QStyle::CC_ScrollBar, &option, sub, this);
    }
    QImage painted(QStyle::SubControl active, QStyle::State extra)
    {
        QStyleOptionSlider option;
        initStyleOption(&option);
        option.subControls = QStyle::SC_All;
        // On a real desktop the pointer can be over the probe.
        option.state.setFlag(QStyle::State_MouseOver, false);
        option.state.setFlag(QStyle::State_Sunken, false);
        option.state |= extra;
        option.activeSubControls = active;
        QImage image = Canvas(this, size(), Qt::black);
        QPainter painter(&image);
        style()->drawComplexControl(QStyle::CC_ScrollBar, &option, &painter, this);
        return image;
    }
};
// A slider painted with the pointer on its handle or not; `handle` is the
// handle's rectangle in the image.
class StateSlider : public QSlider {
public:
    using QSlider::QSlider;
    QImage painted(bool hover, QRect& handle)
    {
        QStyleOptionSlider option;
        initStyleOption(&option);
        option.subControls = QStyle::SC_SliderGroove | QStyle::SC_SliderHandle;
        option.state.setFlag(QStyle::State_MouseOver, hover);
        option.activeSubControls = hover ? QStyle::SC_SliderHandle : QStyle::SC_None;
        QImage image = Canvas(this, size(), Qt::black);
        QPainter painter(&image);
        style()->drawComplexControl(QStyle::CC_Slider, &option, &painter, this);
        handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        return image;
    }
};
//! A logical rectangle of a picture in the picture's own pixels.
QRect Pixels(const QImage& image, const QRect& logical)
{
    const qreal dpr = image.devicePixelRatio();
    return QRectF(logical.x() * dpr, logical.y() * dpr, logical.width() * dpr, logical.height() * dpr).toAlignedRect() & image.rect();
}
//! The colour behind a part: the one most of its pixels have (text and
//! rounded corners cover few).
QColor Ground(const QImage& image, const QRect& logical)
{
    const QRect r = Pixels(image, logical);
    std::map<QRgb, int> count;
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x) ++count[image.pixel(x, y)];
    }
    if (count.empty()) return QColor();
    return QColor(std::max_element(count.begin(), count.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first);
}
//! The colour in a part that stands out most from the one behind it.
QColor Strongest(const QImage& image, const QRect& logical)
{
    const QColor ground = Ground(image, logical);
    QColor strongest = ground;
    const QRect r = Pixels(image, logical);
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x) {
            const QColor c = image.pixelColor(x, y);
            if (Contrast(c, ground) > Contrast(strongest, ground)) strongest = c;
        }
    }
    return strongest;
}
//! Whether some pixel of a part is exactly `ink` (a font-capable platform
//! draws the declared text colour in full somewhere; a scaled arrow image its
//! colour inside the shape).
bool Inked(const QImage& image, const QRect& logical, const QColor& ink)
{
    const QRect r = Pixels(image, logical);
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x) {
            if (image.pixelColor(x, y) == ink) return true;
        }
    }
    return false;
}
bool AmountFits(QLabel* label)
{
    const int padding = 2 * label->margin() + std::max(0, label->indent());
    return QFontMetricsF(label->font()).horizontalAdvance(label->text()) <= label->contentsRect().width() - padding;
}
//! Closes every open popup, the innermost first.
void CloseMenus()
{
    for (int i = 0; i < 16 && QApplication::activePopupWidget(); ++i) QApplication::activePopupWidget()->close();
}
QPoint Centre(const QWidget* widget) { return widget->mapToGlobal(widget->rect().center()); }
//! Moves the pointer the way the window system does (QTest's QWindow path):
//! enter and leave between widgets, every move to the open popup while one is.
//! It arrives with a one-pixel step, as a real pointer does: a menu ignores the
//! first move after its Enter (Qt 5.15 QMenu::enterEvent sets motions to -1).
void PointAt(QWidget* widget, const QPoint& global)
{
    QWindow* handle = widget->window()->windowHandle();
    QTest::mouseMove(handle, handle->mapFromGlobal(global + QPoint(1, 0)));
    QTest::mouseMove(handle, handle->mapFromGlobal(global));
}
//! Steps a test through the event loops of open menus. A menu opened by
//! QToolButton::showMenu() runs its own exec(), so the test cannot wait in its
//! own code for what happens while that menu is open. Each step waits until
//! it is ready, then acts, from a ticking timer that runs in whatever loop is
//! current; a step's action must not block (one that opens a menu with exec()
//! goes through post()). A step not ready within its time fails the run, and
//! every popup is closed then, so a failure never leaves an exec() running.
class MenuScript
{
public:
    using Ready = std::function<bool(qint64 ms_in_step)>;
    void step(const QString& name, Ready ready, std::function<void()> act = {}, int timeout_ms = 5000)
    {
        m_steps.push_back({name, std::move(ready), std::move(act), timeout_ms});
    }
    void then(const QString& name, std::function<void()> act) { step(name, [](qint64) { return true; }, std::move(act)); }
    void until(const QString& name, std::function<bool()> condition, int timeout_ms = 5000)
    {
        step(name, [condition = std::move(condition)](qint64) { return condition(); }, {}, timeout_ms);
    }
    void pause(const QString& name, int ms) { step(name, [ms](qint64 elapsed) { return elapsed >= ms; }, {}, ms + 5000); }
    static void post(std::function<void()> act) { QTimer::singleShot(0, std::move(act)); }
    //! What a failed step reports besides its name (the state it was waiting on).
    void describe(std::function<QString()> state) { m_describe = std::move(state); }
    //! Runs the steps; returns the failure, empty when every step was reached.
    QString run()
    {
        QEventLoop loop;
        QTimer ticker;
        ticker.setInterval(10);
        size_t index = 0;
        QElapsedTimer clock;
        clock.start();
        QString failure;
        bool done = false;
        const auto finish = [&](const QString& why) {
            if (done) return;
            done = true;
            failure = why;
            ticker.stop();
            CloseMenus();
            loop.quit();
        };
        // A step's action blocked in a nested loop (a menu's exec() it should
        // not have run) stalls the ticker, whose slot cannot run again while it
        // is on the stack; the watchdog, another timer, still fires there.
        bool in_action = false;
        const auto tick = [&] {
            if (done) return;
            if (in_action) {
                if (clock.elapsed() > 10000) finish(QString("step %1 \"%2\": its action did not return").arg(index - 1).arg(m_steps[index - 1].name));
                return;
            }
            if (index >= m_steps.size()) return finish(QString());
            Step& current = m_steps[index];
            if (current.ready(clock.elapsed())) {
                ++index;
                clock.restart();
                if (current.act) {
                    in_action = true;
                    current.act();
                    in_action = false;
                }
            } else if (clock.elapsed() > current.timeout_ms) {
                finish(QString("step %1 \"%2\" not reached in %3 ms%4").arg(index).arg(current.name).arg(current.timeout_ms)
                           .arg(m_describe ? "; " + m_describe() : QString()));
            }
        };
        QTimer watchdog;
        watchdog.setInterval(100);
        QObject::connect(&ticker, &QTimer::timeout, tick);
        QObject::connect(&watchdog, &QTimer::timeout, tick);
        ticker.start();
        watchdog.start();
        loop.exec();
        watchdog.stop();
        m_steps.clear();
        return failure;
    }

private:
    struct Step {
        QString name;
        Ready ready;
        std::function<void()> act;
        int timeout_ms;
    };
    std::vector<Step> m_steps;
    std::function<QString()> m_describe;
};
//! The pointer's state as Qt sees it, for a failed step's report.
QString PointerState(QWidget* window)
{
    const QPoint pointer = QCursor::pos();
    QWidget* under = QApplication::widgetAt(pointer);
    QWidget* popup = QApplication::activePopupWidget();
    QWidget* active = QApplication::activeWindow();
    const auto name = [](QWidget* w) -> QString { return w ? w->metaObject()->className() + QString("#") + w->objectName() : QString("none"); };
    return QString("pointer %1,%2 under %3 popup %4 active %5 (%6) tracking %7")
        .arg(pointer.x()).arg(pointer.y())
        .arg(name(under), name(popup))
        .arg(window->isActiveWindow() ? 1 : 0)
        .arg(name(active))
        .arg(popup && popup->hasMouseTracking() ? 1 : 0);
}
} // namespace

void AbyssTests::initTestCase()
{
    if (!GUIUtil::fontsLoaded()) GUIUtil::loadFonts();
}

void AbyssTests::init()
{
    // OptionsModel soft arguments and GUI preferences survive earlier cases
    // and suites. Isolate each case and retain all original assertions.
    util::Settings old_args;
    gArgs.LockSettings([&](util::Settings& args) { old_args = args; });
    const QString app_name = QCoreApplication::applicationName();
    auto settings = std::make_shared<QSettings>();
    settings->setFallbacksEnabled(false);
    std::map<QString, QVariant> old_preferences;
    for (const QString& key : settings->allKeys()) {
        old_preferences.emplace(key, settings->value(key));
    }
    m_restore_test_settings = [old_args = std::move(old_args), old_preferences, settings, app_name]() mutable {
        QCoreApplication::setApplicationName(app_name);
        gArgs.LockSettings([&](util::Settings& args) { args = std::move(old_args); });
        settings->clear();
        for (const auto& entry : old_preferences) settings->setValue(entry.first, entry.second);
    };
    // This suite does not test weight CLI overrides. Let each OptionsModel
    // normalize the stored weights for the family's actual supported weights.
    gArgs.ForceRemoveArg("font-weight-normal");
    gArgs.ForceRemoveArg("font-weight-bold");
}

void AbyssTests::cleanup()
{
    // QTest calls cleanup even after a QVERIFY/QSKIP returns from a case.
    auto restore = std::move(m_restore_test_settings);
    if (restore) restore();
    // A key sent with a modifier leaves the application with that modifier
    // held, and views select by it (QTableView::selectRow), also in the suites
    // that run after this one. A release without it takes it away.
    QWidget keys;
    QTest::keyRelease(&keys, Qt::Key_Shift);
}

void AbyssTests::qrPixels_data()
{
    QTest::addColumn<QString>("theme");
    QTest::addColumn<QString>("payload");
    for (const char* theme : {"Abyss", "Light", "Dark", "Traditional"}) {
        QTest::newRow((QString(theme) + "-address").toUtf8()) << QString(theme) << QString("defcon:XtestAddress123456789");
        QTest::newRow((QString(theme) + "-payment").toUtf8()) << QString(theme) << QString("defcon:XtestAddress123456789?amount=1234.56789&label=Regression");
        QTest::newRow((QString(theme) + "-long").toUtf8()) << QString(theme) << QString(900, 'A');
        // The largest that the wallet makes a code of (MAX_QR_PAYLOAD), in bytes: 177 modules, one pixel each before.
        QTest::newRow((QString(theme) + "-largest").toUtf8()) << QString(theme) << QString(2900, 'a');
    }
}

void AbyssTests::qrPixels()
{
#ifdef USE_QRCODE
    RestoreAppearance restore;
    QFETCH(QString, theme);
    QFETCH(QString, payload);
    Theme(theme.toUtf8().constData());
    QRImageWidget widget;
    QVERIFY(widget.setQR(payload, "Black caption on white", 2900));
    const QImage image = widget.exportImage();
    QVERIFY(!image.isNull());
    QRcode* code = QRcode_encodeString(payload.toUtf8().constData(), 0, QR_ECLEVEL_L, QR_MODE_8, 1);
    QVERIFY(code);
    const auto release = interfaces::MakeHandler([code] { QRcode_free(code); });
    qInfo() << "QR physical pixels / DPR" << image.size() << image.devicePixelRatio();
    const int side = image.width();
    const int module = side / (code->width + 8);
    QVERIFY(module >= 2);
    if (payload.size() == 2900) QCOMPARE(code->width, 177);
    const int offset = (side - code->width * module) / 2;
    QVERIFY(offset >= 4 * module);
    QVERIFY(side - offset - code->width * module >= 4 * module);
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            const int col = (x - offset) / module, row = (y - offset) / module;
            const bool inside = x >= offset && y >= offset && col < code->width && row < code->width;
            const QRgb expected = inside && (code->data[row * code->width + col] & 1) ? qRgb(0, 0, 0) : qRgb(255, 255, 255);
            if (image.pixel(x, y) != expected) QFAIL(qPrintable(QString("Nonuniform/tinted QR pixel at %1,%2").arg(x).arg(y)));
        }
    }
    widget.copyImage();
    QCOMPARE(QApplication::clipboard()->image().convertToFormat(QImage::Format_RGB32), image.convertToFormat(QImage::Format_RGB32));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString filename = directory.filePath("qr.png");
    QVERIFY(image.save(filename));
    // PNG retains physical pixels, not Qt's device-pixel-ratio metadata.
    QImage pixels = image.convertToFormat(QImage::Format_RGB32);
    pixels.setDevicePixelRatio(1);
    QCOMPARE(QImage(filename).convertToFormat(QImage::Format_RGB32), pixels);
#else
    QSKIP("Built without USE_QRCODE");
#endif
}

void AbyssTests::networkStyleLifetime()
{
    // NetworkStyle::instantiate changes the application/settings name. Keep
    // this test in the same isolated namespace as the surrounding suite.
    const QString app_name = QCoreApplication::applicationName();
    const auto restore_name = interfaces::MakeHandler([app_name] { QCoreApplication::setApplicationName(app_name); });
    std::unique_ptr<const NetworkStyle> caller_style(NetworkStyle::instantiate("main"));
    QCoreApplication::setApplicationName(app_name);
    RestoreAppearance restore;
    Theme("Abyss");
    BitcoinGUI window(m_node, caller_style.get());
    const QString title = window.windowTitle();
    const qint64 icon_key = window.windowIcon().cacheKey();

    // AppTests releases its local style while BitcoinApplication still owns
    // the window. A later stylesheet change previously read freed style data.
    caller_style.reset();
    Theme("Light");
    Theme("Abyss");
    QCOMPARE(window.windowTitle(), title);
    QCOMPARE(window.windowIcon().cacheKey(), icon_key);
    QVERIFY(!window.findChild<QLabel*>("devnetBadge"));
}



void AbyssTests::overviewTotalHeight_data()
{
    QTest::addColumn<int>("height");
    QTest::addColumn<bool>("coinjoin_visible");
    QTest::newRow("ample-with-coinjoin") << 850 << true;
    QTest::newRow("compact-without-coinjoin") << 550 << false;
    QTest::newRow("compact-with-coinjoin") << 550 << true;
}

void AbyssTests::overviewTotalHeight()
{
    QFETCH(int, height);
    QFETCH(bool, coinjoin_visible);
    if (!GUIUtil::fontsLoaded()) QSKIP("Vertical text geometry requires a font-capable platform");
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    // Match the default Abyss family seen in the native zero-balance trial.
    GUIUtil::setFontFamily(GUIUtil::FontFamily::Roboto);
    GUIUtil::setFontScale(0);
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    interfaces::WalletBalances balances{};
    page.setBalance(balances);
    auto* total = page.findChild<QLabel*>("labelTotal");
    auto* coinjoin = page.findChild<QFrame*>("frameCoinJoin");
    QVERIFY(total && coinjoin);
    // Abyss keeps the CoinJoin card away until mixing; the row's link pins it open past the status timer.
    if (coinjoin_visible) page.findChild<QPushButton*>("coinJoinRowShow")->click();
    coinjoin->setVisible(coinjoin_visible);
    page.resize(1100, height);
    page.show(); Settle();
    QVERIFY(total->isVisible());
    QCOMPARE(coinjoin->isVisible(), coinjoin_visible);
    const QFontMetricsF metrics(total->font());
    const QString geometry = QString("page=%1x%2 CoinJoin=%3 total=%4x%5 contents=%6x%7 minimumHint=%8x%9 lineHeight=%10 DPR=%11")
        .arg(page.width()).arg(page.height()).arg(coinjoin_visible)
        .arg(total->width()).arg(total->height())
        .arg(total->contentsRect().width()).arg(total->contentsRect().height())
        .arg(total->minimumSizeHint().width()).arg(total->minimumSizeHint().height())
        .arg(metrics.height()).arg(page.devicePixelRatioF());
    qInfo().noquote() << "OVERVIEW_TOTAL_HEIGHT" << QTest::currentDataTag() << geometry;
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) {
        QVERIFY(QDir().mkpath(output));
        const QString name = QString("overview-total-height-%1").arg(QTest::currentDataTag());
        QVERIFY(page.grab().save(output + "/" + name + ".png"));
        QVERIFY(total->grab().save(output + "/" + name + "-label.png"));
    }
    // Existing AmountFits checks only width; all three rows pass that check.
    QVERIFY2(AmountFits(total), qPrintable("Unexpected horizontal clipping: " + geometry));
    // Ask the rendered QLabel for the vertical floor of its current text/font
    // and style, rather than hardcoding one platform's point/pixel conversion.
    QVERIFY2(total->height() >= total->minimumSizeHint().height(),
             qPrintable("Total text is vertically clipped: " + geometry));
    auto* normal = page.findChild<QLabel*>("labelBalance");
    QVERIFY(normal);
    QVERIFY(total->font().pointSizeF() >= normal->font().pointSizeF());
    // A shared font refresh must refit a compact total without changing its
    // balance; growing the page must also restore room for the larger font.
    const qreal fitted = total->font().pointSizeF();
    GUIUtil::updateFonts(); Settle();
    QCOMPARE(total->font().pointSizeF(), fitted);
    page.resize(1100, 850); Settle();
    QVERIFY(total->height() >= total->minimumSizeHint().height());
    QVERIFY(total->font().pointSizeF() >= fitted);
    page.resize(1100, height); Settle();
    QVERIFY(total->height() >= total->minimumSizeHint().height());
    QVERIFY(total->font().pointSizeF() >= normal->font().pointSizeF());
}

void AbyssTests::overviewResponsive()
{
    if (!GUIUtil::fontsLoaded()) QSKIP("Font metrics require a font-capable platform; run minimal:enable_fonts");
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    auto* total = page.findChild<QLabel*>("labelTotal");
    auto* normal = page.findChild<QLabel*>("labelBalance");
    auto* left = page.findChild<QFrame*>("frame");
    auto* right = page.findChild<QFrame*>("frame_2");
    auto* network = page.findChild<QFrame*>("networkCard");
    QVERIFY(total && normal && left && right && network);
    interfaces::WalletBalances balances{};
    balances.balance = 5082097599LL * COIN / 100;
    balances.unconfirmed_balance = 123456789;
    balances.immature_balance = 234567890;
    balances.watch_only_balance = balances.balance;
    for (int unit : BitcoinUnits::availableUnits()) {
        QVERIFY(fixture.options->setData(fixture.options->index(OptionsModel::DisplayUnit), unit));
        for (bool watch : {false, true}) {
            QVERIFY(QMetaObject::invokeMethod(&page, "updateWatchOnlyLabels", Q_ARG(bool, watch)));
            for (bool privacy : {false, true}) {
                page.setBalance(balances);
                page.setPrivacy(privacy);
                page.show();
                for (int width : {0, 1280, 1920, 2560}) {
                    page.resize(width ? width : page.minimumWidth(), 850);
                    Settle();
                    QVERIFY2(AmountFits(total), qPrintable(QString("Total clipped unit=%1 width=%2 watch=%3 privacy=%4").arg(unit).arg(page.width()).arg(watch).arg(privacy)));
                    QVERIFY(total->font().pointSizeF() >= normal->font().pointSizeF());
                    QCOMPARE(OnPage(page, left).left(), OnPage(page, network).left());
                    QCOMPARE(OnPage(page, right).right(), OnPage(page, network).right());
                    QCOMPARE(OnPage(page, right).left() - OnPage(page, left).right() - 1, 12);
                }
            }
        }
    }
    // The staking card sits under the balances one with the same gap the
    // network card leaves above them, and with CoinJoin opened, its card under
    // the staking card with that gap again.
    auto* staking = page.findChild<QFrame*>("frameStaking");
    auto* coinjoin = page.findChild<QFrame*>("frameCoinJoin");
    auto* open_coinjoin = page.findChild<QPushButton*>("coinJoinRowShow");
    QVERIFY(staking && coinjoin && open_coinjoin);
    open_coinjoin->click();
    Settle();
    QVERIFY(coinjoin->isVisible());
    const int gap = OnPage(page, left).top() - OnPage(page, network).bottom() - 1;
    QCOMPARE(OnPage(page, staking).top() - OnPage(page, left).bottom() - 1, gap);
    QCOMPARE(OnPage(page, coinjoin).top() - OnPage(page, staking).bottom() - 1, gap);
    // The balance never changes here: scale, family and bold-weight changes
    // must remeasure/refit the total without another setBalance() call.
    page.setPrivacy(false);
    const QString text = total->text();
    for (auto family : {GUIUtil::FontFamily::SystemDefault, GUIUtil::FontFamily::Montserrat, GUIUtil::FontFamily::Roboto}) {
        GUIUtil::setFontFamily(family);
        const auto previous_weight = GUIUtil::getFontWeightBold();
        const auto restore_weight = interfaces::MakeHandler([previous_weight] {
            GUIUtil::setFontWeightBold(previous_weight);
        });
        const auto weights = GUIUtil::getSupportedWeights();
        QVERIFY(!weights.empty());
        for (auto weight : {weights.front(), weights.back()}) {
            GUIUtil::setFontWeightBold(weight);
            for (int scale : {25, 50, 0}) {
                GUIUtil::setFontScale(scale);
                page.resize(page.minimumWidth(), 850);
                Settle();
                QCOMPARE(total->text(), text);
                QVERIFY(AmountFits(total));
                QCOMPARE(total->font().family(), GUIUtil::getFont(GUIUtil::FontWeight::Bold, false, 26).family());
                QCOMPARE(total->font().weight(), int(GUIUtil::getFontWeightBold()));
                const qreal fitted = total->font().pointSizeF();
                GUIUtil::updateFonts();
                Settle();
                QCOMPARE(total->font().pointSizeF(), fitted);
                // At 2560px a large scaled duffs amount and watch-only column
                // can still require shrinking. Give the cap test enough room
                // and assert that premise, independently of the no-clip cases:
                // the page leaves out the total's indent and two pixels more.
                page.resize(5120, 850);
                Settle();
                const QFont cap = GUIUtil::getFont(GUIUtil::FontWeight::Bold, false, 26);
                QVERIFY(QFontMetricsF(cap).horizontalAdvance(total->text()) <= total->contentsRect().width() - 2 * total->margin() - std::max(0, total->indent()) - 2);
                QVERIFY(total->height() >= total->minimumSizeHint().height());
                QCOMPARE(total->font().pointSizeF(), cap.pointSizeF());
            }
        }
    }
    // A pixel-sized normal font must yield a usable positive floor as well.
    QFont pixel_font = normal->font();
    pixel_font.setPixelSize(16);
    normal->setFont(pixel_font);
    page.resize(page.minimumWidth(), 850);
    Settle();
    QVERIFY(total->font().pointSizeF() > 0);
    QVERIFY(AmountFits(total));
}

void AbyssTests::themeRestoresLayout()
{
    RestoreAppearance restore;
    Theme("Light");
    OverviewPage page;
    page.show(); Settle();
    auto* row = page.findChild<QHBoxLayout*>("horizontalLayout");
    auto* column = page.findChild<QVBoxLayout*>("verticalLayout_2");
    auto* grid = page.findChild<QGridLayout*>("gridLayout");
    auto* total = page.findChild<QLabel*>("labelTotal");
    QVERIFY(row && column && grid && total);
    const int columnSpacing = column->spacing();
    std::vector<int> stretches;
    std::vector<std::pair<QSize, QSizePolicy>> spacers;
    for (int i = 0; i < row->count(); ++i) {
        stretches.push_back(row->stretch(i));
        if (auto* spacer = row->itemAt(i)->spacerItem()) spacers.emplace_back(spacer->sizeHint(), spacer->sizePolicy());
    }
    const auto policy = total->sizePolicy();
    const int gridStretch = grid->columnStretch(1);
    std::map<QWidget*, int> minimums;
    auto* balances = page.findChild<QFrame*>("frame");
    QVERIFY(balances);
    for (QLabel* child : balances->findChildren<QLabel*>()) minimums.emplace(child, child->minimumWidth());
    minimums.emplace(balances, balances->minimumWidth());
    minimums.emplace(&page, page.minimumWidth());
    for (const char* classic : {"Light", "Dark", "Traditional"}) {
        Theme("Abyss"); Settle();
        QCOMPARE(row->stretch(0), 0);
        QCOMPARE(row->stretch(1), 1);
        Theme(classic); Settle();
        size_t index = 0;
        for (int i = 0; i < row->count(); ++i) {
            QCOMPARE(row->stretch(i), stretches[i]);
            if (auto* spacer = row->itemAt(i)->spacerItem()) {
                QCOMPARE(spacer->sizeHint(), spacers[index].first);
                QCOMPARE(spacer->sizePolicy(), spacers[index++].second);
            }
        }
        QCOMPARE(total->sizePolicy(), policy);
        QCOMPARE(column->spacing(), columnSpacing);
        QCOMPARE(grid->columnStretch(1), gridStretch);
        // Traditional has no general.css floors. Its own fresh-page baseline
        // is compared in themeSwitchFromUnpolished rather than to Light's CSS.
        if (QString(classic) != "Traditional") {
            for (const auto& entry : minimums) QVERIFY2(entry.first->minimumWidth() == entry.second, qPrintable(entry.first->objectName()));
        }
    }
}

void AbyssTests::themeSwitchFromUnpolished_data()
{
    QTest::addColumn<QString>("classic");
    QTest::addColumn<bool>("hidden");
    QTest::addColumn<bool>("without_stylesheet");
    for (const QString& theme : {QString("Light"), QString("Dark"), QString("Traditional")}) {
        QTest::newRow(qPrintable(theme + "-visible")) << theme << false << false;
        QTest::newRow(qPrintable(theme + "-hidden")) << theme << true << false;
        QTest::newRow(qPrintable(theme + "-before-stylesheet")) << theme << true << true;
    }
}

void AbyssTests::themeSwitchFromUnpolished()
{
    if (!GUIUtil::fontsLoaded()) QSKIP("Theme geometry requires minimal:enable_fonts or a native platform");
    QFETCH(QString, classic);
    QFETCH(bool, hidden);
    QFETCH(bool, without_stylesheet);
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    if (without_stylesheet) qApp->setStyleSheet({});
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    interfaces::WalletBalances balances{};
    balances.balance = 5082097599LL * COIN / 100;
    page.setBalance(balances);
    page.resize(1280, 850);
    if (!hidden) page.show();
    Settle(); // Also drain queued work for pages hidden by a multiwallet stack.
    Theme(classic.toUtf8().constData());
    page.show();
    Settle();

    OverviewPage fresh;
    fresh.setClientModel(fixture.client.get());
    fresh.setWalletModel(fixture.model.get());
    fresh.setBalance(balances);
    fresh.resize(1280, 850);
    fresh.show();
    Settle();
    QCOMPARE(page.minimumWidth(), fresh.minimumWidth());
    for (const char* name : {"frame", "frame_2", "labelBalance", "labelBalanceText", "labelTotal", "labelTotalText"}) {
        auto* actual = page.findChild<QWidget*>(name);
        auto* expected = fresh.findChild<QWidget*>(name);
        QVERIFY(actual && expected);
        QCOMPARE(actual->minimumSize(), expected->minimumSize());
        QCOMPARE(actual->sizePolicy(), expected->sizePolicy());
        QCOMPARE(actual->font(), expected->font());
        if (OnPage(page, actual) != OnPage(fresh, expected)) {
            qInfo() << "CLASSIC_LAYOUT_DIAGNOSTIC" << name << actual->sizeHint() << expected->sizeHint()
                    << actual->contentsMargins() << expected->contentsMargins();
            for (QLabel* label : page.findChild<QFrame*>("frame")->findChildren<QLabel*>()) {
                auto* reference = fresh.findChild<QLabel*>(label->objectName());
                if (reference) qInfo() << label->objectName() << label->font().toString() << reference->font().toString()
                                      << label->sizeHint() << reference->sizeHint() << label->margin() << reference->margin()
                                      << label->contentsMargins() << reference->contentsMargins()
                                      << label->minimumSize() << reference->minimumSize()
                                      << label->maximumSize() << reference->maximumSize()
                                      << label->frameWidth() << reference->frameWidth()
                                      << label->indent() << reference->indent()
                                      << label->textFormat() << reference->textFormat();
            }
        }
        QCOMPARE(OnPage(page, actual), OnPage(fresh, expected));
    }
    QCOMPARE(page.findChild<QLabel*>("labelAnonymized")->font(), fresh.findChild<QLabel*>("labelAnonymized")->font());
    QCOMPARE(page.findChild<QLabel*>("labelAnonymized")->minimumSize(), fresh.findChild<QLabel*>("labelAnonymized")->minimumSize());
    if (classic != "Traditional") {
        QCOMPARE(page.findChild<QFrame*>("frame")->minimumWidth(), 490);
        QCOMPARE(page.findChild<QLabel*>("labelBalance")->minimumWidth(), 60);
    }
    auto* row = page.findChild<QHBoxLayout*>("horizontalLayout");
    auto* expected_row = fresh.findChild<QHBoxLayout*>("horizontalLayout");
    auto* grid = page.findChild<QGridLayout*>("gridLayout");
    auto* expected_grid = fresh.findChild<QGridLayout*>("gridLayout");
    QVERIFY(row && expected_row && grid && expected_grid);
    QCOMPARE(row->contentsMargins(), expected_row->contentsMargins());
    QCOMPARE(row->spacing(), expected_row->spacing());
    for (int i = 0; i < row->count(); ++i) {
        QCOMPARE(row->stretch(i), expected_row->stretch(i));
        if (auto* spacer = row->itemAt(i)->spacerItem()) {
            auto* expected = expected_row->itemAt(i)->spacerItem();
            QVERIFY(expected);
            QCOMPARE(spacer->sizeHint(), expected->sizeHint());
            QCOMPARE(spacer->sizePolicy(), expected->sizePolicy());
        }
    }
    QCOMPARE(grid->contentsMargins(), expected_grid->contentsMargins());
    QCOMPARE(grid->spacing(), expected_grid->spacing());
    for (int col = 0; col < grid->columnCount(); ++col) {
        QCOMPARE(grid->columnStretch(col), expected_grid->columnStretch(col));
    }
    auto* spacer = grid->itemAtPosition(2, 3)->spacerItem();
    auto* expected_spacer = expected_grid->itemAtPosition(2, 3)->spacerItem();
    QVERIFY(spacer && expected_spacer);
    QCOMPARE(spacer->sizeHint(), expected_spacer->sizeHint());
    QCOMPARE(spacer->sizePolicy(), expected_spacer->sizePolicy());
    // Resizing a classic page must not reapply a minimum captured in Abyss.
    for (int width : {960, 1920, 1280}) {
        page.resize(width, 850);
        fresh.resize(width, 850);
        Settle();
        QCOMPARE(page.minimumWidth(), fresh.minimumWidth());
        QCOMPARE(OnPage(page, page.findChild<QFrame*>("frame")), OnPage(fresh, fresh.findChild<QFrame*>("frame")));
        QCOMPARE(OnPage(page, page.findChild<QLabel*>("labelTotal")), OnPage(fresh, fresh.findChild<QLabel*>("labelTotal")));
    }
}

void AbyssTests::cliFontDoesNotPersist_data()
{
    QTest::addColumn<QString>("family");
    QTest::addColumn<int>("marker");
    for (const QString& family : {QString("SystemDefault"), QString("Roboto")}) {
        for (int marker : {-1, 0, 1}) {
            QTest::newRow(qPrintable(family + QString("-marker-%1").arg(marker))) << family << marker;
        }
    }
}

void AbyssTests::cliFontDoesNotPersist()
{
    if (!GUIUtil::fontsLoaded()) QSKIP("Font preferences require minimal:enable_fonts or a native platform");
    QFETCH(QString, family);
    QFETCH(int, marker);
    RestoreAppearance restore;
    const bool had_arg = gArgs.IsArgSet("-font-family");
    const std::string old_arg = gArgs.GetArg("-font-family", "");
    QSettings settings;
    const QVariant old_family = settings.value("fontFamily");
    const QVariant old_marker = settings.value("fontFamilyExplicit");
    const auto restore_preferences = interfaces::MakeHandler([&] {
        if (had_arg) gArgs.ForceSetArg("-font-family", old_arg); else gArgs.ForceRemoveArg("font-family");
        for (const auto& entry : {std::make_pair(QString("fontFamily"), old_family), std::make_pair(QString("fontFamilyExplicit"), old_marker)}) {
            if (entry.second.isValid()) settings.setValue(entry.first, entry.second); else settings.remove(entry.first);
        }
    });
    settings.setValue("fontFamily", "SystemDefault");
    if (marker < 0) settings.remove("fontFamilyExplicit"); else settings.setValue("fontFamilyExplicit", bool(marker));
    const QVariant expected_marker = settings.value("fontFamilyExplicit");
    gArgs.ForceSetArg("-font-family", family.toStdString());
    GUIUtil::setFontFamily(GUIUtil::fontFamilyFromString(family));
    OptionsModel options;
    QVERIFY(options.getOverriddenByCommandLine().contains("-font-family"));
    QVERIFY(options.setData(options.index(OptionsModel::FontFamily), "SystemDefault"));
    QCOMPARE(settings.value("fontFamilyExplicit"), expected_marker);
    {
        AppearanceWidget appearance;
        appearance.setModel(&options);
        appearance.accept(); // The mapper submits every field, even untouched ones.
    }
    QCOMPARE(settings.value("fontFamilyExplicit"), expected_marker);
    QCOMPARE(settings.value("fontFamily").toString(), QString("SystemDefault"));
    // A later launch without CLI must retain the original persisted intent.
    gArgs.ForceRemoveArg("font-family");
    OptionsModel next_launch;
    QCOMPARE(GUIUtil::hasExplicitFontFamily(), marker == 1);
}

void AbyssTests::storedFontsNotValid()
{
    // U13-D: a stored font setting that the wallet does not start with gives way to the default, as if none had been
    // stored. Before, an unknown family left the start with an exception, and a weight or a scale out of range ended it
    // as an argument would. Any other stays as it is, also one that is read as another number than it looks, and all do
    // while an argument is given.
    RestoreAppearance restore;
    QSettings settings;
    std::vector<std::pair<QString, QVariant>> old_settings;
    for (const char* key : {"fontFamily", "fontFamilyExplicit", "fontScale", "fontWeightNormal", "fontWeightNormalExplicit", "fontWeightBold"}) {
        old_settings.emplace_back(key, settings.value(key));
    }
    std::vector<std::pair<std::string, std::optional<std::string>>> old_args;
    for (const char* arg : {"font-family", "font-scale", "font-weight-normal", "font-weight-bold"}) {
        const std::string name{std::string("-") + arg};
        old_args.emplace_back(arg, gArgs.IsArgSet(name) ? std::make_optional(gArgs.GetArg(name, "")) : std::nullopt);
    }
    // A model sets the weights of the family it sets: each family gets its own back, as in abyssNormalWeight.
    const GUIUtil::FontFamily old_family = GUIUtil::getFontFamily();
    const bool old_family_explicit = GUIUtil::hasExplicitFontFamily();
    const bool old_weight_explicit = GUIUtil::hasExplicitFontWeightNormal();
    std::vector<std::tuple<GUIUtil::FontFamily, QFont::Weight, QFont::Weight>> old_weights;
    if (GUIUtil::fontsLoaded()) {
        for (const auto family : {GUIUtil::FontFamily::SystemDefault, GUIUtil::FontFamily::Montserrat, GUIUtil::FontFamily::Roboto}) {
            GUIUtil::setFontFamily(family, old_family_explicit);
            old_weights.emplace_back(family, GUIUtil::getFontWeightNormal(), GUIUtil::getFontWeightBold());
        }
        GUIUtil::setFontFamily(old_family, old_family_explicit);
    }
    const auto restore_fonts = interfaces::MakeHandler([&] {
        for (const auto& [arg, value] : old_args) {
            if (value) gArgs.ForceSetArg("-" + arg, *value); else gArgs.ForceRemoveArg(arg);
        }
        for (const auto& [key, value] : old_settings) {
            if (value.isValid()) settings.setValue(key, value); else settings.remove(key);
        }
        for (const auto& [family, normal, bold] : old_weights) {
            GUIUtil::setFontFamily(family, old_family_explicit);
            GUIUtil::setFontWeightNormal(normal, old_weight_explicit);
            GUIUtil::setFontWeightBold(bold);
        }
    });

    struct Setting {
        QString key;
        std::string arg;
        QString fallback;
        QString chosen;
        std::vector<QVariant> ending; // the start
        std::vector<QVariant> starting;
    };
    const std::vector<Setting> fonts{
        {"fontFamily", "-font-family", GUIUtil::fontFamilyToString(GUIUtil::getFontFamilyDefault()), "fontFamilyExplicit",
         {"Open Sans", "", "montserrat", QString(QString(QChar(0xfeff)) + "Roboto") /* "Roboto" as an argument */}, {"Montserrat", "Roboto", "SystemDefault"}},
        {"fontScale", "-font-scale", QString::number(GUIUtil::getFontScaleDefault()), "",
         {101, -101, "200%"}, {100, -100, 0, "25%", "large"}},
        {"fontWeightNormal", "-font-weight-normal", QString::number(GUIUtil::weightToArg(GUIUtil::getFontWeightNormalDefault())), "fontWeightNormalExplicit",
         {9, -1, "9"}, {0, 8, "thin"}},
        {"fontWeightBold", "-font-weight-bold", QString::number(GUIUtil::weightToArg(GUIUtil::getFontWeightBoldDefault())), "",
         {9, 9e-8 /* 0 as a number, "9e-08" as an argument */}, {0, 8, QChar('2') /* 50 as a number */}},
    };
    // What is stored for the key, whether a choice is, and the argument, after a start with `stored`.
    const auto start = [&](const Setting& font, const QVariant& stored, const std::optional<std::string>& given) {
        for (const auto& [arg, value] : old_args) gArgs.ForceRemoveArg(arg);
        for (const auto& [key, value] : old_settings) settings.remove(key);
        settings.setValue(font.key, stored);
        if (!font.chosen.isEmpty()) settings.setValue(font.chosen, true);
        if (given) gArgs.ForceSetArg(font.arg, *given);
        try {
            OptionsModel options;
        } catch (const std::exception& e) {
            return QStringList{e.what()};
        }
        const bool chosen = !font.chosen.isEmpty() && settings.value(font.chosen).toBool();
        return QStringList{settings.value(font.key).toString(), chosen ? "chosen" : "", QString::fromStdString(gArgs.GetArg(font.arg, ""))};
    };
    // With the fonts loaded, Init fits a stored weight to the family in use, unless one is given: one that the family
    // does not have becomes the lightest, or the second lightest for the bold.
    const auto fitted = [](const Setting& font, const QVariant& stored) {
        if (!GUIUtil::fontsLoaded() || !font.key.startsWith("fontWeight")) return stored.toString();
        QFont::Weight weight;
        if (GUIUtil::weightFromArg(stored.toInt(), weight) && GUIUtil::isSupportedWeight(weight)) return stored.toString();
        const std::vector<QFont::Weight> supported = GUIUtil::getSupportedWeights();
        return QString::number(GUIUtil::weightToArg(supported[font.key == "fontWeightBold" && supported.size() > 1 ? 1 : 0]));
    };
    for (const Setting& font : fonts) {
        const QString chosen = font.chosen.isEmpty() ? "" : "chosen";
        for (const QVariant& stored : font.ending) {
            QStringList after = start(font, stored, std::nullopt);
            QVERIFY2(after == QStringList({fitted(font, font.fallback), "", font.fallback}), qPrintable(QString("%1 '%2': %3").arg(font.key, stored.toString(), after.join("|"))));
            after = start(font, stored, font.fallback.toStdString());
            QVERIFY2(after == QStringList({stored.toString(), chosen, font.fallback}), qPrintable(QString("%1 '%2', given: %3").arg(font.key, stored.toString(), after.join("|"))));
        }
        for (const QVariant& stored : font.starting) {
            const QStringList after = start(font, stored, std::nullopt);
            QVERIFY2(after == QStringList({fitted(font, stored), chosen, stored.toString()}), qPrintable(QString("%1 '%2': %3").arg(font.key, stored.toString(), after.join("|"))));
        }
    }
}

void AbyssTests::appearanceFonts()
{
    if (!GUIUtil::fontsLoaded()) QSKIP("Font preferences require minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    Theme("Abyss");
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
    QVERIFY(GUIUtil::getFontNormal().family().startsWith("Roboto"));
    Theme("Light");
    QCOMPARE(GUIUtil::getFontNormal().family(), GUIUtil::getFont(GUIUtil::FontFamily::SystemDefault, QFont::Normal).family());
    Theme("Abyss");
    OptionsModel options;
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
    {
        AppearanceWidget appearance;
        appearance.setModel(&options);
        QVERIFY(!GUIUtil::hasExplicitFontFamily());
        auto* family = appearance.findChild<QComboBox*>("fontFamily");
        QVERIFY(family);
        QVERIFY(QMetaObject::invokeMethod(family, "activated", Q_ARG(int, 0)));
        QVERIFY(GUIUtil::hasExplicitFontFamily());
    }
    QVERIFY(!GUIUtil::hasExplicitFontFamily()); // Cancel restores even same-family intent.
    QLabel label("Appearance preference");
    GUIUtil::setFont({&label}, GUIUtil::FontWeight::Bold, 18);
    for (auto family : {GUIUtil::FontFamily::SystemDefault, GUIUtil::FontFamily::Montserrat, GUIUtil::FontFamily::Roboto}) {
        GUIUtil::setFontFamily(family);
        GUIUtil::setFontScale(25);
        GUIUtil::updateFonts();
        QCOMPARE(label.font().family(), GUIUtil::getFont(GUIUtil::FontWeight::Bold, false, 18).family());
        QCOMPARE(label.font().pointSizeF(), double(GUIUtil::getScaledFontSize(18)));
        QCOMPARE(label.font().weight(), int(GUIUtil::getFontWeightBold()));
    }
}

// Abyss draws normal text Regular while no normal weight was chosen: the Light the other themes start with is thin
// on its dark background. The stored weight stays the default, the other themes draw it, a chosen weight (the Light
// too) is drawn in every theme, and the Appearance slider shows the weight drawn. A -font-weight-normal argument is
// drawn as given and is not kept as a choice, as for the family.
void AbyssTests::abyssNormalWeight()
{
    if (!GUIUtil::fontsLoaded()) QSKIP("Font preferences require minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    const QFont::Weight old_weight = GUIUtil::getFontWeightNormal();
    const bool old_explicit = GUIUtil::hasExplicitFontWeightNormal();
    const bool had_arg = gArgs.IsArgSet("-font-weight-normal");
    const std::string old_arg = gArgs.GetArg("-font-weight-normal", "");
    const bool had_bold_arg = gArgs.IsArgSet("-font-weight-bold");
    const std::string old_bold_arg = gArgs.GetArg("-font-weight-bold", "");
    // Each family's weights, put back into that family: the dialog's family change resets the new family's weights,
    // and a weight set while another family is active lands in that one (review r1, R10).
    const GUIUtil::FontFamily old_family = GUIUtil::getFontFamily();
    const bool old_family_explicit = GUIUtil::hasExplicitFontFamily();
    std::vector<std::tuple<GUIUtil::FontFamily, QFont::Weight, QFont::Weight>> old_family_weights;
    for (const auto family : {GUIUtil::FontFamily::SystemDefault, GUIUtil::FontFamily::Montserrat, GUIUtil::FontFamily::Roboto}) {
        GUIUtil::setFontFamily(family, old_family_explicit);
        old_family_weights.emplace_back(family, GUIUtil::getFontWeightNormal(), GUIUtil::getFontWeightBold());
    }
    GUIUtil::setFontFamily(old_family, old_family_explicit);
    QSettings settings;
    const std::vector<std::pair<QString, QVariant>> old_settings{
        {"fontWeightNormal", settings.value("fontWeightNormal")}, {"fontWeightNormalExplicit", settings.value("fontWeightNormalExplicit")},
        {"fontWeightBold", settings.value("fontWeightBold")},
        {"fontFamily", settings.value("fontFamily")}, {"fontFamilyExplicit", settings.value("fontFamilyExplicit")}};
    const auto restore_weight = interfaces::MakeHandler([&] {
        if (had_arg) gArgs.ForceSetArg("-font-weight-normal", old_arg); else gArgs.ForceRemoveArg("font-weight-normal");
        if (had_bold_arg) gArgs.ForceSetArg("-font-weight-bold", old_bold_arg); else gArgs.ForceRemoveArg("font-weight-bold");
        for (const auto& [key, value] : old_settings) {
            if (value.isValid()) settings.setValue(key, value); else settings.remove(key);
        }
        for (const auto& [family, normal, bold] : old_family_weights) {
            GUIUtil::setFontFamily(family, old_family_explicit);
            GUIUtil::setFontWeightNormal(normal, old_explicit);
            GUIUtil::setFontWeightBold(bold);
        }
        GUIUtil::setFontFamily(old_family, old_family_explicit);
        GUIUtil::setFontWeightNormal(old_weight, old_explicit);
    });
    const QFont::Weight light = GUIUtil::getFontWeightNormalDefault();
    // Abyss draws Roboto while no family was chosen; Roboto has a Regular face.
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
    const auto shown = [](AppearanceWidget& appearance) {
        auto* slider = appearance.findChild<QSlider*>("fontWeightNormalSlider");
        return slider ? GUIUtil::supportedWeightFromIndex(slider->value()) : QFont::Thin;
    };
    const auto drawn = [](const char* when, QFont::Weight weight) {
        QLabel label("Normal text");
        GUIUtil::setFont({&label}, GUIUtil::FontWeight::Normal, 14);
        GUIUtil::updateFonts();
        QVERIFY2(DrawsWeight(GUIUtil::getFontNormal(), weight), when);
        // The application font follows the weight where a family is drawn: in Abyss Roboto. The classic themes draw
        // the system font there while no family was chosen, at its own weight, as on the base.
        if (GUIUtil::isDefconDarkTheme()) {
            QVERIFY2(AppFontWeightIs(weight), when);
            // A bold font made from it, as the command browser's group rows are, is the bold face (review r6, R19).
            QFont bold = qApp->font();
            bold.setBold(true);
            QVERIFY2(DrawsWeight(bold, QFont::Bold), when);
        }
        QVERIFY2(DrawsWeight(label.font(), weight), when);
    };
    const auto open = [&settings](int stored, int marker) {
        // No family chosen, so that Abyss draws Roboto, whatever earlier cases stored.
        settings.setValue("fontFamily", "SystemDefault");
        settings.setValue("fontFamilyExplicit", false);
        settings.setValue("fontWeightNormal", stored);
        if (marker < 0) settings.remove("fontWeightNormalExplicit"); else settings.setValue("fontWeightNormalExplicit", bool(marker));
        // A bold weight with room for the Regular under it, whatever earlier cases stored (review r2, R10).
        settings.setValue("fontWeightBold", GUIUtil::weightToArg(GUIUtil::getSupportedFontWeightBoldDefault()));
        // Every OptionsModel sets the arguments from the settings when none is given; a test process makes many.
        gArgs.ForceRemoveArg("font-weight-normal");
        gArgs.ForceRemoveArg("font-weight-bold");
    };

    // (1) Abyss, the default not chosen: drawn Regular; the weight the wallet holds is the default.
    Theme("Abyss");
    GUIUtil::setFontWeightNormal(light, false);
    GUIUtil::loadTheme(true);
    QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), QFont::Normal);
    drawn("Abyss, not chosen", QFont::Normal);
    QCOMPARE(GUIUtil::getFontWeightNormal(), light);
    // (3) The Light chosen: drawn Light in Abyss too.
    GUIUtil::setFontWeightNormal(light, true);
    GUIUtil::loadTheme(true);
    drawn("Abyss, Light chosen", light);
    // (4) Another theme, the default not chosen: drawn as stored. Also with one of the wallet's own families, which
    // Abyss would draw Regular: the system font is never swapped (review r1, R6), so it alone would not show that the
    // swap is Abyss's.
    GUIUtil::setFontWeightNormal(light, false);
    Theme("Light");
    QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), light);
    drawn("Light theme, not chosen", light);
    GUIUtil::setFontFamily(GUIUtil::FontFamily::Montserrat, true);
    GUIUtil::setFontWeightNormal(light, false);
    QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), light);
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);

    // (11) The system font chosen as the family: drawn at the weight held in Abyss too. The system font is drawn at its
    // own weight, so the Regular is for the wallet's own families (review r1, R6).
    Theme("Abyss");
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, true);
    GUIUtil::setFontWeightNormal(light, false);
    QVERIFY(GUIUtil::isDefconDarkTheme());
    QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), light);
    GUIUtil::setFontFamily(GUIUtil::FontFamily::Roboto, true);
    GUIUtil::setFontWeightNormal(light, false);
    QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), QFont::Normal);
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);

    // The slider parts below move between the Light and the Regular on the system font's slider (the family selected
    // here): a system font that offers neither is no failure of the change, and the parts above have run (review r2
    // and r6, R9).
    if (!GUIUtil::isSupportedWeight(light) || !GUIUtil::isSupportedWeight(QFont::Normal)) {
        QSKIP("The system font's slider offers no Light and Regular to move between; the slider parts are left out");
    }

    // (2), (5) The settings as every start leaves them (the default stored, no marker): not chosen. The slider shows
    // the Regular drawn in Abyss and the weight stored in Light, also after a theme switch in the dialog; an OK
    // that touched nothing stores no weight and no choice.
    Theme("Abyss");
    open(GUIUtil::weightToArg(light), -1);
    {
        OptionsModel options;
        QVERIFY(!options.getOverriddenByCommandLine().contains("-font-weight-normal"));
        QVERIFY(!GUIUtil::hasExplicitFontWeightNormal());
        AppearanceWidget appearance;
        appearance.setModel(&options);
        QCOMPARE(shown(appearance), QFont::Normal);
        auto* theme = appearance.findChild<QComboBox*>("theme");
        QVERIFY(theme);
        theme->setCurrentText("Light");
        QCOMPARE(shown(appearance), light);
        drawn("Light theme in the dialog", light);
        theme->setCurrentText("Abyss");
        QCOMPARE(shown(appearance), QFont::Normal);
        drawn("Abyss again in the dialog", QFont::Normal);
        QVERIFY(!GUIUtil::hasExplicitFontWeightNormal());
        appearance.accept();
    }
    QCOMPARE(settings.value("fontWeightNormal").toInt(), GUIUtil::weightToArg(light));
    QCOMPARE(settings.value("fontWeightNormalExplicit").toBool(), false);
    QVERIFY(!GUIUtil::hasExplicitFontWeightNormal());
    QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), QFont::Normal);

    // (6) Moving the slider chooses: to the Light, Cancel puts back the weight, the marker and the Regular drawn;
    // to the Light, OK stores the weight and the choice, and the Light is drawn.
    for (const bool accepted : {false, true}) {
        open(GUIUtil::weightToArg(light), -1);
        OptionsModel options;
        {
            AppearanceWidget appearance;
            appearance.setModel(&options);
            auto* slider = appearance.findChild<QSlider*>("fontWeightNormalSlider");
            QVERIFY(slider);
            slider->setValue(GUIUtil::supportedWeightToIndex(light));
            QVERIFY(GUIUtil::hasExplicitFontWeightNormal());
            QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), light);
            if (accepted) appearance.accept();
        }
        QCOMPARE(GUIUtil::hasExplicitFontWeightNormal(), accepted);
        QCOMPARE(settings.value("fontWeightNormal").toInt(), GUIUtil::weightToArg(light));
        QCOMPARE(settings.value("fontWeightNormalExplicit").toBool(), accepted);
        QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), accepted ? light : QFont::Normal);
        // The application font follows, without a theme reload (review r1, R2).
        QVERIFY2(AppFontWeightIs(accepted ? light : QFont::Normal), "(6) application font");
    }
    // The stored choice holds at the next start.
    open(GUIUtil::weightToArg(light), 1);
    {
        OptionsModel next_launch;
        QVERIFY(GUIUtil::hasExplicitFontWeightNormal());
        QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), light);
    }

    // (6b) Two moves in a row, from the Regular shown to a heavier weight and then to the Light: the application font
    // keeps the weight it was set from, the Light, as on the base, and draws that Light once a weight is chosen,
    // without a theme reload (review r2, R2; review r5, R2: it is set where the base sets it, from the weight held then).
    // (6c) A heavier weight given as an argument draws the application font; opening the dialog, which fills the
    // slider with the stored Regular (the weight held follows, as before), and an OK that touched nothing leave the
    // application font as it was (review r4, R2); so does a second dialog with the Light chosen, and Cancel (review r5,
    // R17). Both need a third weight on the slider, above the Regular; a system font without one leaves them out
    // (review r4, R9).
    const int heavier = GUIUtil::supportedWeightToIndex(QFont::Normal) + 1;
    if (heavier >= int(GUIUtil::getSupportedWeights().size())) {
        qInfo("abyssNormalWeight (6b), (6c): the system font's slider offers no weight above the Regular; left out");
    } else {
        const QFont::Weight heavy = GUIUtil::supportedWeightFromIndex(heavier);
        open(GUIUtil::weightToArg(light), -1);
        settings.setValue("fontWeightBold", GUIUtil::weightToArg(GUIUtil::getSupportedWeights().back()));
        {
            OptionsModel options;
            // As a start sets it: from the Light held, the Regular standing in.
            GUIUtil::loadTheme(true);
            QVERIFY2(AppFontWeightIs(QFont::Normal), "(6b) at the start");
            AppearanceWidget appearance;
            appearance.setModel(&options);
            auto* slider = appearance.findChild<QSlider*>("fontWeightNormalSlider");
            QVERIFY(slider);
            QCOMPARE(shown(appearance), QFont::Normal);
            slider->setValue(heavier);
            QVERIFY2(AppFontWeightIs(light), "(6b) after the first move");
            slider->setValue(GUIUtil::supportedWeightToIndex(light));
            QVERIFY2(AppFontWeightIs(light), "(6b) after the second move");
            appearance.accept();
        }
        QVERIFY2(AppFontWeightIs(light), "(6b) after OK");
        QCOMPARE(settings.value("fontWeightNormal").toInt(), GUIUtil::weightToArg(light));

        open(GUIUtil::weightToArg(QFont::Normal), -1);
        settings.setValue("fontWeightBold", GUIUtil::weightToArg(GUIUtil::getSupportedWeights().back()));
        gArgs.ForceSetArg("-font-weight-normal", strprintf("%d", GUIUtil::weightToArg(heavy)));
        {
            OptionsModel options;
            GUIUtil::setFontWeightNormal(heavy, true);
            GUIUtil::loadTheme(true);
            QVERIFY2(AppFontWeightIs(heavy), "(6c) the argument's weight");
            AppearanceWidget appearance;
            appearance.setModel(&options);
            QVERIFY2(AppFontWeightIs(heavy), "(6c) after opening the dialog");
            appearance.accept();
        }
        QVERIFY2(AppFontWeightIs(heavy), "(6c) after OK");
        {
            OptionsModel options;
            AppearanceWidget appearance;
            appearance.setModel(&options);
            auto* slider = appearance.findChild<QSlider*>("fontWeightNormalSlider");
            QVERIFY(slider);
            slider->setValue(GUIUtil::supportedWeightToIndex(light));
            QVERIFY2(AppFontWeightIs(heavy), "(6c) the Light chosen in a second dialog");
        }
        QVERIFY2(AppFontWeightIs(heavy), "(6c) after Cancel in a second dialog");
        gArgs.ForceRemoveArg("font-weight-normal");
    }

    // (7) Another family in the dialog resets the weight to the family's default: not a choice, as it was not one
    // before the change; Cancel puts back the choice there was.
    open(GUIUtil::weightToArg(light), 1);
    {
        OptionsModel options;
        QVERIFY(GUIUtil::hasExplicitFontWeightNormal());
        AppearanceWidget appearance;
        appearance.setModel(&options);
        auto* family = appearance.findChild<QComboBox*>("fontFamily");
        QVERIFY(family);
        const int montserrat = family->findData(static_cast<int>(GUIUtil::FontFamily::Montserrat));
        const int roboto = family->findData(static_cast<int>(GUIUtil::FontFamily::Roboto));
        family->setCurrentIndex(family->currentIndex() == montserrat ? roboto : montserrat);
        QVERIFY(!GUIUtil::hasExplicitFontWeightNormal());
    }
    QVERIFY(GUIUtil::hasExplicitFontWeightNormal());
    // The application font is the Light chosen again, though the family was put back first (review r1, R2).
    QVERIFY2(AppFontWeightIs(light), "(7) application font after Cancel");

    // (7b) A family chosen, no weight: the dialog sets a heavier weight and the Light theme, then Cancel. Cancel puts
    // the theme back first, which sets the application font from the heavier weight held then, and it keeps that, as
    // on the base; the weight put back is the default, not chosen, so Abyss draws the Regular, and a plain label (not
    // registered with GUIUtil::setFont) too. Where the application font names its face, as on macOS, the plain label
    // takes the weight alone while the Regular stands in (review r7, R20); the other platforms set the application
    // font by its weight, so the test names a face for it.
    {
        open(GUIUtil::weightToArg(light), -1);
        settings.setValue("fontFamily", "Montserrat");
        settings.setValue("fontFamilyExplicit", true);
        GUIUtil::setFontFamily(GUIUtil::FontFamily::Montserrat, true);
        const int heavier_index = GUIUtil::supportedWeightToIndex(QFont::Normal) + 1;
        if (GUIUtil::supportedWeightToIndex(QFont::Normal) < 0 || heavier_index >= int(GUIUtil::getSupportedWeights().size())) {
            qInfo("abyssNormalWeight (7b): Montserrat's slider offers no weight above the Regular; left out");
        } else {
            const QFont::Weight heavier_weight = GUIUtil::supportedWeightFromIndex(heavier_index);
            settings.setValue("fontWeightBold", GUIUtil::weightToArg(GUIUtil::getSupportedWeights().back()));
            QLabel plain("Plain text");
            {
                OptionsModel options;
                QVERIFY(GUIUtil::hasExplicitFontFamily());
                GUIUtil::setFontWeightNormal(light, false);
                GUIUtil::loadTheme(true);
                AppearanceWidget appearance;
                appearance.setModel(&options);
                auto* slider = appearance.findChild<QSlider*>("fontWeightNormalSlider");
                auto* theme = appearance.findChild<QComboBox*>("theme");
                QVERIFY(slider && theme);
                slider->setValue(heavier_index);
                theme->setCurrentText("Light");
            }
            QVERIFY(GUIUtil::isDefconDarkTheme());
            QVERIFY(!GUIUtil::hasExplicitFontWeightNormal());
            QCOMPARE(GUIUtil::getPresentationFontWeightNormal(), QFont::Normal);
            QVERIFY2(AppFontWeightIs(heavier_weight), "(7b) the application font keeps the heavier weight");
            QVERIFY2(DrawsWeight(plain.font(), QFont::Normal), "(7b) a plain label");
            const QFont app_font = qApp->font();
            QFont named = app_font;
            named.setStyleName("Medium");
            qApp->setFont(named);
            GUIUtil::updateFonts();
            QVERIFY2(plain.font().styleName().isEmpty(), "(7b) a plain label, the application font naming its face");
            qApp->setFont(app_font);
        }
        GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
    }

    // (8) A -font-weight-normal argument: drawn as given in Abyss, and not kept as a choice by an OK.
    open(GUIUtil::weightToArg(light), -1);
    gArgs.ForceSetArg("-font-weight-normal", strprintf("%d", GUIUtil::weightToArg(light)));
    {
        OptionsModel options;
        QVERIFY(options.getOverriddenByCommandLine().contains("-font-weight-normal"));
        // GuiMain, after the options model: the argument is a choice for this launch.
        GUIUtil::setFontWeightNormal(light, true);
        GUIUtil::loadTheme(true);
        drawn("Abyss, weight given as an argument", light);
        AppearanceWidget appearance;
        appearance.setModel(&options);
        appearance.accept();
    }
    QVERIFY(!settings.contains("fontWeightNormalExplicit"));
    QCOMPARE(settings.value("fontWeightNormal").toInt(), GUIUtil::weightToArg(light));

    // (8b) With the argument, another family in the dialog, then OK: the slider shows the Regular drawn, and what is
    // stored is the family's default weight the wallet holds, as on the base; the next start without the argument
    // holds that weight (review r1, R1).
    open(GUIUtil::weightToArg(light), -1);
    gArgs.ForceSetArg("-font-weight-normal", strprintf("%d", GUIUtil::weightToArg(light)));
    QFont::Weight held = QFont::Thin;
    {
        OptionsModel options;
        GUIUtil::setFontWeightNormal(light, true);
        AppearanceWidget appearance;
        appearance.setModel(&options);
        auto* family = appearance.findChild<QComboBox*>("fontFamily");
        QVERIFY(family);
        family->setCurrentIndex(family->findData(static_cast<int>(GUIUtil::FontFamily::Montserrat)));
        held = GUIUtil::getFontWeightNormal();
        QVERIFY(held != QFont::Normal);
        QCOMPARE(shown(appearance), QFont::Normal);
        appearance.accept();
    }
    QCOMPARE(settings.value("fontWeightNormal").toInt(), GUIUtil::weightToArg(held));
    gArgs.ForceRemoveArg("font-weight-normal");
    {
        OptionsModel next_launch;
        QCOMPARE(GUIUtil::weightToArg(GUIUtil::getFontWeightNormal()), GUIUtil::weightToArg(held));
    }

    // (8c) With the argument, in a classic theme, an OK that touched nothing: the slider's weight is stored, as on the
    // base, though the weight held is the argument's (the slider filled with the value it already had raises no
    // change), and the next start without the argument holds it (review r2, R1).
    Theme("Light");
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
    const QFont::Weight first = GUIUtil::getSupportedWeights().front();
    open(GUIUtil::weightToArg(first), -1);
    gArgs.ForceSetArg("-font-weight-normal", strprintf("%d", GUIUtil::weightToArg(QFont::Normal)));
    {
        OptionsModel options;
        GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
        GUIUtil::setFontWeightNormal(QFont::Normal, true);
        AppearanceWidget appearance;
        appearance.setModel(&options);
        QCOMPARE(shown(appearance), first);
        appearance.accept();
    }
    QCOMPARE(settings.value("fontWeightNormal").toInt(), GUIUtil::weightToArg(first));
    gArgs.ForceRemoveArg("font-weight-normal");
    {
        OptionsModel next_launch;
        QCOMPARE(GUIUtil::weightToArg(GUIUtil::getFontWeightNormal()), GUIUtil::weightToArg(first));
    }

    // (8d) In a classic theme no weight stands in: the slider keeps the value the settings filled it with, though the
    // weight held differs (a start that set another weight, unchosen), and an OK that touched nothing stores that
    // value, as on the base (review r4, R1). A switch to Abyss in the dialog shows the Regular in its place; an OK
    // there, or back in the classic theme, stores the slider's own value all the same (review r5, R1).
    if (first == light) {
        qInfo("abyssNormalWeight (8d): the slider's first weight is the default; left out");
    } else {
        for (const char* path : {"no switch", "OK in Abyss", "Abyss and back"}) {
            const std::string step{path};
            Theme("Light");
            open(GUIUtil::weightToArg(first), -1);
            {
                OptionsModel options;
                GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
                GUIUtil::setFontWeightNormal(light, false);
                AppearanceWidget appearance;
                appearance.setModel(&options);
                QCOMPARE(shown(appearance), first);
                auto* theme = appearance.findChild<QComboBox*>("theme");
                QVERIFY(theme);
                if (step != "no switch") {
                    theme->setCurrentText("Abyss");
                    QCOMPARE(shown(appearance), QFont::Normal);
                }
                if (step == "Abyss and back") {
                    theme->setCurrentText("Light");
                    QCOMPARE(shown(appearance), first);
                }
                appearance.accept();
            }
            QVERIFY2(settings.value("fontWeightNormal").toInt() == GUIUtil::weightToArg(first), path);
        }
    }
    Theme("Abyss");

    // (9) A bold weight the family's slider does not offer, given as an argument: the dialog resets both weights to the
    // family's defaults, as on the base, and the normal weight chosen stays chosen through an OK that touched nothing
    // (review r1, R4). The slider lists the weights whose text width differs from the next lighter one's; a system
    // font that offers every weight leaves nothing to give, and the part is skipped there (review r2, R9).
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
    QFont::Weight missing = QFont::Normal;
    for (const QFont::Weight weight : {QFont::Thin, QFont::ExtraLight, QFont::Light, QFont::Medium, QFont::DemiBold,
                                       QFont::Bold, QFont::ExtraBold, QFont::Black}) {
        if (!GUIUtil::isSupportedWeight(weight)) {
            missing = weight;
            break;
        }
    }
    // The normal weight chosen is not the default, and the application font draws it: the dialog's reset and the
    // settings filling it leave the application font on it, as on the base (review r5, R2).
    if (missing == QFont::Normal) {
        qInfo("abyssNormalWeight (9): the system font's slider offers every weight; the part is skipped");
    } else {
        open(GUIUtil::weightToArg(QFont::Normal), 1);
        {
            OptionsModel options;
            QVERIFY(GUIUtil::hasExplicitFontWeightNormal());
            GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
            GUIUtil::setFontWeightNormal(QFont::Normal, true);
            gArgs.ForceSetArg("-font-weight-bold", strprintf("%d", GUIUtil::weightToArg(missing)));
            GUIUtil::setFontWeightBold(missing);
            GUIUtil::loadTheme(true);
            QVERIFY2(AppFontWeightIs(QFont::Normal), "(9) before the dialog");
            AppearanceWidget appearance;
            QVERIFY(GUIUtil::hasExplicitFontWeightNormal());
            QVERIFY2(AppFontWeightIs(QFont::Normal), "(9) after the dialog's reset");
            appearance.setModel(&options);
            appearance.accept();
        }
        QVERIFY(GUIUtil::hasExplicitFontWeightNormal());
        QCOMPARE(settings.value("fontWeightNormalExplicit").toBool(), true);
        QVERIFY2(AppFontWeightIs(QFont::Normal), "(9) after OK");
        gArgs.ForceRemoveArg("font-weight-bold");
    }
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);

    // (10) Not chosen, with the bold weight stored at the Light: the dialog cannot show the Regular above it; raised
    // to the Regular, the bold weight makes room, and the normal slider shows the Regular, the weight and the
    // choice unchanged (review r1, R5).
    open(GUIUtil::weightToArg(light), -1);
    settings.setValue("fontWeightBold", GUIUtil::weightToArg(light));
    gArgs.ForceRemoveArg("font-weight-bold");
    {
        OptionsModel options;
        AppearanceWidget appearance;
        appearance.setModel(&options);
        QCOMPARE(shown(appearance), light);
        auto* bold = appearance.findChild<QSlider*>("fontWeightBoldSlider");
        QVERIFY(bold);
        bold->setValue(GUIUtil::supportedWeightToIndex(QFont::Normal));
        QCOMPARE(shown(appearance), QFont::Normal);
        QVERIFY(!GUIUtil::hasExplicitFontWeightNormal());
        QCOMPARE(GUIUtil::getFontWeightNormal(), light);
    }
    // (10b) Not chosen, the Regular shown in place of the Light: the bold slider goes down to the Light, as on the
    // base, since the normal slider's own value is the Light, and the normal slider shows that again (review r5, R1).
    open(GUIUtil::weightToArg(light), -1);
    {
        OptionsModel options;
        AppearanceWidget appearance;
        appearance.setModel(&options);
        QCOMPARE(shown(appearance), QFont::Normal);
        auto* bold = appearance.findChild<QSlider*>("fontWeightBoldSlider");
        QVERIFY(bold);
        bold->setValue(GUIUtil::supportedWeightToIndex(light));
        QCOMPARE(bold->value(), GUIUtil::supportedWeightToIndex(light));
        QCOMPARE(shown(appearance), light);
        QVERIFY(!GUIUtil::hasExplicitFontWeightNormal());
    }

    // (12) No family and no weight chosen: in Abyss the slider shows the Regular of the Roboto drawn. Choosing the
    // system font the list already shows (only `activated` comes) makes it the family drawn, which is not swapped, and
    // the slider shows its weight; the weight's choice stays as it was (review r2, R12). Cancel puts the family back.
    GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
    open(GUIUtil::weightToArg(light), -1);
    {
        OptionsModel options;
        GUIUtil::setFontFamily(GUIUtil::FontFamily::SystemDefault, false);
        AppearanceWidget appearance;
        appearance.setModel(&options);
        QCOMPARE(shown(appearance), QFont::Normal);
        auto* family = appearance.findChild<QComboBox*>("fontFamily");
        QVERIFY(family);
        QCOMPARE(family->currentData().toInt(), static_cast<int>(GUIUtil::FontFamily::SystemDefault));
        QVERIFY(QMetaObject::invokeMethod(family, "activated", Q_ARG(int, family->currentIndex())));
        QVERIFY(GUIUtil::hasExplicitFontFamily());
        QCOMPARE(shown(appearance), light);
        QVERIFY(!GUIUtil::hasExplicitFontWeightNormal());
    }
    QVERIFY(!GUIUtil::hasExplicitFontFamily());
}

void AbyssTests::buttonFocusVisible_data()
{
    QTest::addColumn<QString>("theme");
    for (const char* theme : {"Abyss", "Light", "Dark", "Traditional"}) QTest::newRow(theme) << QString(theme);
}

void AbyssTests::buttonFocusVisible()
{
    // Keyboard focus shows on a button in every theme, looks neither plain nor
    // pointed, and a focused button keeps its size. Abyss (U11-A): the blue
    // filled button (a white frame), a dark framed one and the text link (the
    // accent blue frame). Light and Dark (U12-A): a frame on the blue button,
    // on a grey one and on an icon button, the last two with border rules of
    // their own in general.css; the frame stays under the pointer and while
    // the button is held down, and the text stays where it is. Their tabs
    // look the same focused or not. Traditional leaves its buttons to the
    // platform's style: a focused one differs from a plain one.
    QFETCH(QString, theme);
    RestoreAppearance restore;
    Theme(theme.toUtf8().constData());
    const bool abyss = theme == "Abyss";
    const bool classic_sheet = theme == "Light" || theme == "Dark";
    const QString shots = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    // Abyss's pictures keep the names they had; the other themes' carry the theme.
    const QString prefix = abyss ? QString("button") : QString("button-%1").arg(theme);
    // The page's colour behind a button without a fill of its own.
    const QColor behind = abyss ? QColor("#0b1727") : theme == "Light" ? QColor("#f2f2f4") : theme == "Dark" ? QColor("#323233") : QApplication::palette().color(QPalette::Window);
    // The Verify page's address book button has no frame in Abyss, focused or
    // not (general.css's rule for it is stronger than Abyss's focus frame):
    // there it has to look the same focused, also against Dark's frame for
    // it, and keep its size.
    struct Role { const char* what; const char* page; const char* holder; const char* name; bool frame; };
    const std::vector<Role> roles = abyss ? std::vector<Role>{{"filled", "abyssFocusProbe", "", "", true},
                                                             {"framed", "SendCoinsDialog", "", "addButton", true},
                                                             {"text-link", "OverviewPage", "coinJoinRow", "coinJoinRowShow", true},
                                                             {"icon", "SignVerifyMessageDialog", "", "addressBookButton_VM", false}}
                                  : classic_sheet ? std::vector<Role>{{"filled", "focusProbe", "", "", true},
                                                                     {"grey", "SendCoinsDialog", "", "addButton", true},
                                                                     {"icon", "SignVerifyMessageDialog", "", "addressBookButton_VM", true}}
                                  : std::vector<Role>{{"plain", "focusProbe", "", "", true}};
    const auto top = [](const QImage& image) { return image.pixelColor(image.width() / 2, 0); };
    for (const Role& role : roles) {
        QDialog page;
        page.setObjectName(role.page);
        auto* layout = new QVBoxLayout(&page);
        auto* holder = new QWidget(&page);
        holder->setObjectName(role.holder);
        auto* inner = new QVBoxLayout(holder);
        auto* button = new RoleButton("Action", holder);
        button->setObjectName(role.name);
        inner->addWidget(button);
        layout->addWidget(holder);
        page.resize(300, 180);
        page.show();
        QApplication::setActiveWindow(&page);
        Settle();
        const QImage plain = button->painted(false, false, false, behind);
        const QImage pointed = button->painted(true, false, false, behind);
        const QImage focused = button->painted(false, false, true, behind);
        if (!role.frame) {
            QVERIFY2(focused == plain, qPrintable(QString("%1 %2: focused differs").arg(theme, role.what)));
        } else if (abyss || classic_sheet) {
            QVERIFY2(top(focused) != top(plain) && top(focused) != top(pointed),
                     qPrintable(QString("%1 %2: frame plain %3, pointed %4, focused %5").arg(theme, role.what, top(plain).name(), top(pointed).name(), top(focused).name())));
        } else {
            QVERIFY2(focused != plain && focused != pointed, qPrintable(QString("%1 %2: a focused button looks plain or pointed").arg(theme, role.what)));
        }
        if (classic_sheet) {
            const QImage pointed_focused = button->painted(true, false, true, behind);
            const QImage held_focused = button->painted(false, true, true, behind);
            QVERIFY2(top(pointed_focused) == top(focused) && top(held_focused) == top(focused),
                     qPrintable(QString("%1 %2: frame focused %3, under the pointer %4, held down %5")
                                    .arg(theme, role.what, top(focused).name(), top(pointed_focused).name(), top(held_focused).name())));
        }
        // The text's place, in every theme. A button caches its size hint, so
        // the one compared below may date from before the focus: a focus rule
        // with another padding (Dark's, without Abyss's own) shows here.
        QCOMPARE(button->contents(true), button->contents(false));
        if (!shots.isEmpty()) {
            QVERIFY(QDir().mkpath(shots));
            QVERIFY(plain.save(QDir(shots).filePath(QString("%1-%2-plain.png").arg(prefix, role.what))));
            QVERIFY(pointed.save(QDir(shots).filePath(QString("%1-%2-pointed.png").arg(prefix, role.what))));
            QVERIFY(focused.save(QDir(shots).filePath(QString("%1-%2-focused.png").arg(prefix, role.what))));
        }
        // Measured without focus first: the shown dialog has given its only
        // button the focus already.
        button->clearFocus();
        Settle();
        QVERIFY(!button->hasFocus());
        const QSize size = button->size(), hint = button->sizeHint();
        button->setFocus(Qt::TabFocusReason);
        Settle();
        QVERIFY(button->hasFocus());
        QCOMPARE(button->sizeHint(), hint);
        QCOMPARE(button->size(), size);
    }

    if (classic_sheet) {
        // A tab is marked by its underline and stays as it is when focused:
        // no frame, the same size, selected or not, under the pointer or not.
        QDialog page;
        page.setObjectName("RPCConsole");
        auto* layout = new QVBoxLayout(&page);
        auto* tab = new RoleButton("Tab", &page);
        tab->setObjectName("btnInfo");
        tab->setCheckable(true);
        layout->addWidget(tab);
        page.resize(300, 180);
        page.show();
        QApplication::setActiveWindow(&page);
        Settle();
        for (const bool selected : {false, true}) {
            tab->setChecked(selected);
            Settle();
            for (const bool hover : {false, true}) {
                QVERIFY2(tab->painted(hover, false, true, behind) == tab->painted(hover, false, false, behind),
                         qPrintable(QString("%1 tab selected=%2 pointed=%3: focused differs").arg(theme).arg(selected).arg(hover)));
            }
            QCOMPARE(tab->contents(true), tab->contents(false));
            tab->clearFocus();
            Settle();
            QVERIFY(!tab->hasFocus());
            const QSize size = tab->size(), hint = tab->sizeHint();
            tab->setFocus(Qt::TabFocusReason);
            Settle();
            QVERIFY(tab->hasFocus());
            QCOMPARE(tab->sizeHint(), hint);
            QCOMPARE(tab->size(), size);
        }
    }
    if (!abyss) return;

    // MultisigPage's blue button, with a frame rule of its own: a white frame too.
    MultisigPage multisig;
    multisig.resize(480, 360);
    multisig.show();
    QApplication::setActiveWindow(&multisig);
    Settle();
    auto* create = multisig.findChild<QPushButton*>("multisigCreate");
    QVERIFY(create && create->isVisible());
    create->setEnabled(true);
    create->setFocus(Qt::TabFocusReason);
    Settle();
    QVERIFY(create->hasFocus());
    const QImage image = create->grab().toImage();
    const QColor frame = image.pixelColor(image.width() / 2, 0);
    QVERIFY2(frame == QColor("#ffffff"), qPrintable(QString("focused multisigCreate frame %1").arg(frame.name())));
}

void AbyssTests::classicTabRules()
{
    // U12-A: in Traditional a selected tab is marked whether the pointer is on
    // it or not. The Network Traffic tab was marked under the pointer only:
    // the :checked rule named btnNetwork twice and btnNetTraffic never. The
    // same slip stood in general.css, where each theme's own rules cover it,
    // so the stylesheets are read as written too: a rule that names one of a
    // window's tabs in some state names all of them in it, each once.
    RestoreAppearance restore;
    Theme("Traditional");
    const std::vector<std::pair<const char*, QStringList>> windows{
        {"RPCConsole", {"Info", "Commands", "Console", "NetTraffic", "Peers", "Repair"}},
        {"OptionsDialog", {"Main", "Wallet", "CoinJoin", "Network", "Display", "Appearance"}},
        {"SignVerifyMessageDialog", {"SignMessage", "VerifyMessage"}}};
    for (const auto& window : windows) {
        QDialog page;
        page.setObjectName(window.first);
        auto* layout = new QVBoxLayout(&page);
        for (const QString& name : window.second) {
            StateButton button("Tab", &page);
            button.setObjectName("btn" + name);
            button.setCheckable(true);
            layout->addWidget(&button);
            page.resize(300, 180);
            page.show();
            Settle();
            for (const bool selected : {false, true}) {
                button.setChecked(selected);
                for (const bool pointed : {false, true}) {
                    // The underline: the bottom border, three pixels high.
                    const QImage image = button.paintedState(pointed ? 1 : 0);
                    const QColor line = image.pixelColor(image.width() / 2, image.height() - 2);
                    const QColor expected = selected ? QColor("#333333") : pointed ? QColor("#047ac2") : QColor("#008de4");
                    QVERIFY2(line == expected, qPrintable(QString("btn%1 selected=%2 pointed=%3: underline %4, expected %5")
                                                              .arg(name).arg(selected).arg(pointed).arg(line.name(), expected.name())));
                }
            }
            layout->removeWidget(&button);
        }
    }

    for (const char* sheet : {"general", "Light", "Dark", "Abyss", "Traditional"}) {
        QFile file(QString(":/css/%1").arg(sheet));
        QVERIFY2(file.open(QFile::ReadOnly), sheet);
        QString text = QString::fromLatin1(file.readAll());
        text.remove(QRegularExpression("/\\*.*?\\*/", QRegularExpression::DotMatchesEverythingOption));
        int rules_with_tabs = 0;
        QRegularExpressionMatchIterator rule = QRegularExpression("([^{}]+)\\{[^{}]*\\}").globalMatch(text);
        while (rule.hasNext()) {
            QStringList selectors;
            for (const QString& selector : rule.next().captured(1).split(',', Qt::SkipEmptyParts)) selectors << selector.simplified();
            for (const auto& window : windows) {
                // What stands before and after each tab's name: its state.
                std::map<QString, QStringList> named;
                for (const QString& selector : selectors) {
                    for (const QString& name : window.second) {
                        const QString tab = "#btn" + name;
                        const int at = selector.indexOf(tab);
                        if (at < 0) continue;
                        const QString state = selector.mid(at + tab.size());
                        if (!state.isEmpty() && !state.startsWith(':')) continue; // a longer name
                        named[selector.left(at) + "<tab>" + state] << name;
                    }
                }
                for (const auto& [state, tabs] : named) {
                    ++rules_with_tabs;
                    QStringList sorted = tabs, all = window.second;
                    sorted.sort();
                    all.sort();
                    QVERIFY2(sorted == all, qPrintable(QString("%1: %2 names %3 of %4's tabs").arg(sheet, state, tabs.join(' '), window.first)));
                }
            }
        }
        QVERIFY2(rules_with_tabs >= 3, qPrintable(QString("%1: %2 tab rules read").arg(sheet).arg(rules_with_tabs)));
    }
}

void AbyssTests::classicWalletFrame()
{
    // U12-A: Light's and Dark's rule for the windows' background reaches the
    // wallet frame: a comma was missing after QMessageBox, so the rule spoke
    // of a wallet frame inside a message box. In the main window the frame
    // stands on that window's colour either way; on its own it shows which
    // background it has.
    RestoreAppearance restore;
    const std::pair<const char*, const char*> themes[]{{"Light", "#f2f2f4"}, {"Dark", "#323233"}};
    for (const auto& [theme, colour] : themes) {
        Theme(theme);
        WalletFrame frame(nullptr);
        frame.resize(480, 360);
        frame.show();
        Settle();
        // In the frame's top padding (general.css: 20px), above its pages.
        const QImage image = frame.grab().toImage();
        const QColor top = image.pixelColor(image.width() / 2, qRound(4 * image.devicePixelRatio()));
        QVERIFY2(top == QColor(colour), qPrintable(QString("%1: the frame's own background is %2, the windows' %3").arg(theme, top.name(), colour)));
    }
}

namespace {
QStringList g_stylesheet_warnings;
QtMessageHandler g_before_stylesheet_warnings = nullptr;
void StylesheetWarnings(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (type == QtWarningMsg && message.contains("stylesheet", Qt::CaseInsensitive)) g_stylesheet_warnings << message;
    if (g_before_stylesheet_warnings) g_before_stylesheet_warnings(type, context, message);
}
} // namespace

void AbyssTests::classicRoundTrip()
{
    // U12-A: every theme's stylesheet parses (of one it cannot parse Qt only
    // warns), and going round the themes twice with the same widgets -- Light,
    // Dark, Traditional, Abyss -- each looks the second time as it did the
    // first: a focused button's frame and size, a tree's selected row.
    RestoreAppearance restore;
    g_stylesheet_warnings.clear();
    g_before_stylesheet_warnings = qInstallMessageHandler(StylesheetWarnings);
    const auto restore_handler = interfaces::MakeHandler([] { qInstallMessageHandler(g_before_stylesheet_warnings); });
    QDialog page;
    page.setObjectName("roundTripProbe");
    auto* layout = new QVBoxLayout(&page);
    auto* button = new RoleButton("Action", &page);
    auto* tree = new QTreeWidget(&page);
    tree->setHeaderHidden(true);
    for (int row = 0; row < 3; ++row) new QTreeWidgetItem(tree, {QString("row %1").arg(row)});
    tree->setCurrentItem(tree->topLevelItem(1));
    layout->addWidget(button);
    layout->addWidget(tree);
    page.resize(320, 260);
    page.show();
    QApplication::setActiveWindow(&page);
    Settle();
    struct Look {
        QColor frame, row;
        QSize size;
        bool operator==(const Look& other) const { return frame == other.frame && row == other.row && size == other.size; }
        QString text() const { return QString("frame %1, row %2, %3x%4").arg(frame.name(), row.name()).arg(size.width()).arg(size.height()); }
    };
    std::map<QString, Look> first;
    for (int round = 0; round < 2; ++round) {
        for (const char* theme : {"Light", "Dark", "Traditional", "Abyss"}) {
            Theme(theme);
            Settle();
            const QImage focused = button->painted(false, false, true);
            const QRect row = tree->visualItemRect(tree->topLevelItem(1));
            const Look look{focused.pixelColor(focused.width() / 2, 0), Ground(tree->viewport()->grab().toImage(), row), button->size()};
            if (round == 0) {
                first[theme] = look;
            } else {
                QVERIFY2(look == first[theme], qPrintable(QString("%1 the second time: %2; the first: %3").arg(theme, look.text(), first[theme].text())));
            }
        }
    }
    // The four are not one look under four names.
    QVERIFY(!(first["Light"] == first["Dark"]) && !(first["Dark"] == first["Abyss"]) && !(first["Light"] == first["Traditional"]));
    QVERIFY2(g_stylesheet_warnings.isEmpty(), qPrintable(g_stylesheet_warnings.join("; ")));
}

void AbyssTests::lightControlContrast()
{
    // U12-A5 (U12-A's point 5): Light's working controls read. The blue
    // button's label against its fill at 4.5:1 or more, plain, pointed, held
    // down and focused (the plain fill gave 3.17:1, the pointed one 4.44:1),
    // and the pointer still darkens the fill; a grey button's text under the
    // pointer at 4.5:1 (3.10:1); an unselected tab's text at 3:1 or more
    // (2.15:1; the roadmap's mark for these large labels), still lighter than
    // a selected tab's, so that the selected one stands out. The text is read
    // where the font draws it in full: of the button's contents, the pixel
    // that stands out most against their ground. Disabled controls stay as
    // they are.
    // U12-A6 (U12-A5's review, R2 and R3): the grey buttons' text plain and
    // held down at 4.5:1 too (4.41:1); the white text of the table header and
    // of the navigation bar on their blue at 4.5:1 or more, plain and pointed
    // (3.17:1; the bar's pointed text, #dcdcdc, 3.62:1), the pointer still
    // darkening the blue.
    RestoreAppearance restore;
    Theme("Light");
    const QColor page_colour("#f2f2f4"), label("#f2f2f4");
    const bool fonts = GUIUtil::fontsLoaded();
    const QString shots = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto shot = [&](const QString& name, const QImage& image) {
        return shots.isEmpty() || (QDir().mkpath(shots) && image.save(QDir(shots).filePath(name + ".png")));
    };
    struct Reading { QColor ground, ink; double contrast; };
    const auto read = [](const QImage& image, const QRect& contents) {
        const QColor ground = Ground(image, contents);
        QColor ink = ground;
        const QRect r = Pixels(image, contents);
        for (int y = r.top(); y <= r.bottom(); ++y) {
            for (int x = r.left(); x <= r.right(); ++x) {
                const QColor c = image.pixelColor(x, y);
                if (Contrast(c, ground) > Contrast(ink, ground)) ink = c;
            }
        }
        return Reading{ground, ink, Contrast(ground, ink)};
    };
    const auto text = [](const QString& what, const Reading& r) {
        return QString("%1: %2 on %3 is %4:1").arg(what, r.ink.name(), r.ground.name()).arg(r.contrast, 0, 'f', 2);
    };

    // The blue button (QPushButton's own rule).
    {
        QDialog page;
        page.setObjectName("lightContrastProbe");
        auto* layout = new QVBoxLayout(&page);
        auto* button = new RoleButton("HHH", &page);
        layout->addWidget(button);
        page.resize(300, 180);
        page.show();
        QApplication::setActiveWindow(&page);
        Settle();
        struct State { const char* what; bool hover, pressed, focus; };
        std::map<QString, QColor> fill;
        for (const State state : {State{"plain", false, false, false}, State{"pointed", true, false, false},
                                  State{"pressed", false, true, false}, State{"focused", false, false, true}}) {
            const QImage image = button->painted(state.hover, state.pressed, state.focus, page_colour);
            QVERIFY(shot(QString("contrast-Light-blue-%1").arg(state.what), image));
            const Reading r = read(image, button->contents(state.focus));
            fill[state.what] = r.ground;
            const QString what = QString("blue button %1").arg(state.what);
            QVERIFY2(Contrast(r.ground, label) >= 4.5, qPrintable(QString("%1: the label %2 on %3 is %4:1").arg(what, label.name(), r.ground.name()).arg(Contrast(r.ground, label), 0, 'f', 2)));
            if (fonts) QVERIFY2(r.contrast >= 4.5, qPrintable(text(what, r)));
        }
        QVERIFY2(fill["pointed"].lightness() < fill["plain"].lightness(),
                 qPrintable(QString("the pointer does not darken the fill: %1 plain, %2 pointed").arg(fill["plain"].name(), fill["pointed"].name())));
    }

    // The grey buttons, plain, under the pointer and held down (one rule for
    // the 13 of them in each state).
    struct Grey { const char* page; const char* frame; const char* name; };
    for (const Grey spec : {
        Grey{"AddressBookPage", "", "newAddress"}, {"AddressBookPage", "", "copyAddress"},
        {"AddressBookPage", "", "showAddressQRCode"}, {"AddressBookPage", "", "deleteAddress"},
        {"OpenURIDialog", "", "selectFileButton"}, {"OptionsDialog", "", "resetButton"},
        {"SendCoinsDialog", "", "addButton"}, {"SendCoinsDialog", "", "clearButton"},
        {"ReceiveCoinsDialog", "frame", "removeRequestButton"}, {"ReceiveCoinsDialog", "frame2", "clearButton"},
        {"ReceiveCoinsDialog", "frame", "showRequestButton"}, {"SignVerifyMessageDialog", "", "clearButton_SM"},
        {"SignVerifyMessageDialog", "", "clearButton_VM"}}) {
        QDialog page;
        page.setObjectName(spec.page);
        auto* layout = new QVBoxLayout(&page);
        QWidget* holder = &page;
        if (*spec.frame) {
            auto* frame = new QFrame(&page);
            frame->setObjectName(spec.frame);
            new QVBoxLayout(frame);
            layout->addWidget(frame);
            holder = frame;
        }
        auto* button = new RoleButton("HHH", holder);
        button->setObjectName(spec.name);
        holder->layout()->addWidget(button);
        page.resize(300, 180);
        page.show();
        Settle();
        struct GreyState { const char* what; bool hover, pressed; const char* fill; };
        for (const GreyState state : {GreyState{"plain", false, false, "#c7c7c7"}, GreyState{"pointed", true, false, "#a7a7a7"},
                                      GreyState{"pressed", false, true, "#c7c7c7"}}) {
            const QImage image = button->painted(state.hover, state.pressed, false, page_colour);
            const QString what = QString("%1 %2 %3").arg(spec.page, spec.name, state.what);
            if (qstrcmp(spec.name, "clearButton_VM") == 0) QVERIFY(shot(QString("contrast-Light-grey-%1").arg(state.what), image));
            const Reading r = read(image, button->contents(false));
            // The grey rule is the one reached (its fill in this state).
            QVERIFY2(r.ground == QColor(state.fill), qPrintable(QString("%1: fill %2").arg(what, r.ground.name())));
            if (fonts) QVERIFY2(r.contrast >= 4.5, qPrintable(text(what, r)));
        }
    }

    // A table's header section, plain and pointed at: white text on blue.
    {
        QDialog page;
        page.setObjectName("lightContrastProbe");
        auto* layout = new QVBoxLayout(&page);
        auto* header = new StateHeader(&page);
        layout->addWidget(header);
        page.resize(300, 180);
        page.show();
        Settle();
        std::map<bool, QColor> fill;
        for (const bool hover : {false, true}) {
            const QImage section = header->paintedSection("HHH", hover);
            QVERIFY(shot(hover ? "contrast-Light-header-pointed" : "contrast-Light-header-plain", section));
            const Reading r = read(section, Logical(section).adjusted(2, 2, -2, -2));
            fill[hover] = r.ground;
            const QString what = hover ? "header pointed" : "header plain";
            QVERIFY2(Contrast(r.ground, label) >= 4.5, qPrintable(QString("%1: the text %2 on %3 is %4:1").arg(what, label.name(), r.ground.name()).arg(Contrast(r.ground, label), 0, 'f', 2)));
            if (fonts) QVERIFY2(r.contrast >= 4.5, qPrintable(text(what, r)));
        }
        QVERIFY2(fill[true].lightness() < fill[false].lightness(),
                 qPrintable(QString("the pointer does not darken the header: %1 plain, %2 pointed").arg(fill[false].name(), fill[true].name())));
    }

    // The navigation bar and a page's button on it: plain, the bar's blue
    // shows through the button; pointed, the button's own fill under its
    // #dcdcdc text.
    {
        QDialog page;
        page.setObjectName("lightContrastProbe");
        auto* layout = new QVBoxLayout(&page);
        auto* bar = new QToolBar(&page);
        bar->setObjectName("navigationToolBar");
        bar->setMovable(false);
        bar->setToolButtonStyle(Qt::ToolButtonTextOnly);
        auto* button = new StateToolButton(bar);
        button->setText("HHH");
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setCheckable(true);
        bar->addWidget(button);
        layout->addWidget(bar);
        page.resize(400, 180);
        page.show();
        Settle();
        QCOMPARE(button->parentWidget(), bar);
        const QImage plain_image = bar->grab().toImage();
        QVERIFY(shot("contrast-Light-toolbar-plain", plain_image));
        const QColor bar_ground = Ground(plain_image, Logical(plain_image));
        QVERIFY2(Contrast(bar_ground, label) >= 4.5, qPrintable(QString("navigation bar: the text %1 on %2 is %3:1").arg(label.name(), bar_ground.name()).arg(Contrast(bar_ground, label), 0, 'f', 2)));
        const Reading plain = read(plain_image, button->geometry());
        QVERIFY2(plain.ground == bar_ground, qPrintable(QString("navigation button plain: ground %1, the bar's %2").arg(plain.ground.name(), bar_ground.name())));
        if (fonts) QVERIFY2(plain.contrast >= 4.5, qPrintable(text("navigation button plain", plain)));
        const QImage pointed_image = button->painted(true, bar_ground);
        QVERIFY(shot("contrast-Light-toolbar-pointed", pointed_image));
        const Reading pointed = read(pointed_image, Logical(pointed_image));
        const QColor pointed_text("#dcdcdc");
        QVERIFY2(Contrast(pointed.ground, pointed_text) >= 4.5, qPrintable(QString("navigation button pointed: the text %1 on %2 is %3:1").arg(pointed_text.name(), pointed.ground.name()).arg(Contrast(pointed.ground, pointed_text), 0, 'f', 2)));
        QVERIFY2(pointed.ground.lightness() < bar_ground.lightness(),
                 qPrintable(QString("the pointer does not darken the navigation button: the bar %1, pointed %2").arg(bar_ground.name(), pointed.ground.name())));
        if (fonts) QVERIFY2(pointed.contrast >= 4.5, qPrintable(text("navigation button pointed", pointed)));
    }

    // The tabs, unselected and selected, not pointed at.
    const std::vector<std::pair<const char*, QStringList>> windows{
        {"RPCConsole", {"Info", "Commands", "Console", "NetTraffic", "Peers", "Repair"}},
        {"OptionsDialog", {"Main", "Wallet", "CoinJoin", "Network", "Display", "Appearance"}},
        {"SignVerifyMessageDialog", {"SignMessage", "VerifyMessage"}}};
    for (const auto& window : windows) {
        for (const QString& name : window.second) {
            QDialog page;
            page.setObjectName(window.first);
            auto* layout = new QVBoxLayout(&page);
            auto* tab = new RoleButton("HHH", &page);
            tab->setObjectName("btn" + name);
            tab->setCheckable(true);
            layout->addWidget(tab);
            page.resize(300, 180);
            page.show();
            Settle();
            const QImage unselected_image = tab->painted(false, false, false, page_colour);
            const Reading unselected = read(unselected_image, tab->contents(false));
            tab->setChecked(true);
            Settle();
            const QImage selected_image = tab->painted(false, false, false, page_colour);
            const Reading selected = read(selected_image, tab->contents(false));
            if (name == "Commands") QVERIFY(shot("contrast-Light-tab-unselected", unselected_image) && shot("contrast-Light-tab-selected", selected_image));
            const QString what = QString("%1 btn%2").arg(window.first, name);
            QVERIFY2(unselected.ground == page_colour, qPrintable(QString("%1: ground %2").arg(what, unselected.ground.name())));
            if (!fonts) continue;
            QVERIFY2(unselected.contrast >= 3.0, qPrintable(text(what + " unselected", unselected)));
            QVERIFY2(selected.contrast > unselected.contrast, qPrintable(QString("%1: selected %2, unselected %3").arg(what, text("", selected), text("", unselected))));
        }
    }
}

void AbyssTests::fieldHintContrast()
{
    // F369: the hint of an empty field reads at 4.5:1 or more in Light and Dark (2.2:1 and 3.2:1 before), at 3:1 or
    // more on the focused field's own ground, and stays weaker than typed text. Qt's own hint stays in a disabled
    // field, in an invalid one, whose ground is red, in the other themes, also after a switch from the two, and with
    // style sheets of the user's own.
    RestoreAppearance restore;
    QDialog page;
    page.setObjectName("fieldHintProbe");
    auto* layout = new QVBoxLayout(&page);
    auto* line = new QValidatedLineEdit(&page);
    auto* area = new QPlainTextEdit(&page);
    auto* elsewhere = new QPushButton("H", &page);
    line->setPlaceholderText("HHH");
    area->setPlaceholderText("HHH");
    layout->addWidget(line);
    layout->addWidget(area);
    layout->addWidget(elsewhere);
    page.resize(400, 300);
    const std::vector<QWidget*> fields{line, area};
    const auto hint = [](const QWidget* field, QPalette::ColorGroup group = QPalette::Active) { return field->palette().color(group, QPalette::PlaceholderText); };
    const auto show = [&](const char* theme) {
        Theme(theme);
        page.show();
        QApplication::setActiveWindow(&page);
        elsewhere->setFocus();
        Settle();
    };
    // Without the filter: Qt's own hint of an enabled and of a disabled field, by theme.
    struct Own { QColor enabled, disabled; };
    std::map<QString, std::vector<Own>> own;
    for (const char* theme : {"Traditional", "Light", "Dark", "Abyss"}) {
        show(theme);
        for (const QWidget* field : fields) own[theme].push_back({hint(field), hint(field, QPalette::Disabled)});
    }

    GUIUtil::HintColorFilter filter(nullptr);
    qApp->installEventFilter(&filter);
    for (const QString theme : {"Traditional", "Light", "Dark", "Abyss", "Dark", "Light", "Traditional"}) {
        show(qPrintable(theme));
        for (size_t i{0}; i < fields.size(); ++i) {
            QWidget* const field = fields[i];
            const QString what = QString("%1 %2").arg(theme, field->metaObject()->className());
            const QColor ink = hint(field);
            QCOMPARE(hint(field, QPalette::Disabled), own[theme][i].disabled);
            if (theme != "Light" && theme != "Dark") {
                QVERIFY2(ink == own[theme][i].enabled, qPrintable(QString("%1: %2, Qt's own is %3").arg(what, ink.name(QColor::HexArgb), own[theme][i].enabled.name(QColor::HexArgb))));
                continue;
            }
            const QImage plain = field->grab().toImage();
            const QColor ground = Ground(plain, Logical(plain));
            QCOMPARE(ink.alpha(), 255);
            QCOMPARE(hint(field, QPalette::Inactive), ink);
            QVERIFY2(Contrast(ink, ground) >= 4.5, qPrintable(QString("%1: %2 on %3 is %4:1").arg(what, ink.name(), ground.name()).arg(Contrast(ink, ground), 0, 'f', 2)));
            QVERIFY2(Contrast(field->palette().color(QPalette::Active, QPalette::Text), ground) > Contrast(ink, ground), qPrintable(what));
            field->setFocus();
            Settle();
            QVERIFY2(field->hasFocus(), qPrintable(what));
            const QImage focused = field->grab().toImage();
            const QColor focused_ground = Ground(focused, Logical(focused));
            QVERIFY2(focused_ground != ground, qPrintable(what));
            QCOMPARE(hint(field), ink);
            QVERIFY2(Contrast(ink, focused_ground) >= 3.0, qPrintable(QString("%1 focused: %2 on %3 is %4:1").arg(what, ink.name(), focused_ground.name()).arg(Contrast(ink, focused_ground), 0, 'f', 2)));
            elsewhere->setFocus();
            Settle();
        }
        if (theme != "Light" && theme != "Dark") continue;
        const QColor ink = hint(line);
        line->setValid(false);
        Settle();
        QCOMPARE(hint(line), own[theme][0].enabled);
        line->setValid(true);
        Settle();
        QCOMPARE(hint(line), ink);
    }

    // The same style sheets from a folder, as -custom-css-dir gives them.
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    const std::vector<std::pair<QString, QString>> sheets{{"general", "general.css"}, {"Light", "light.css"}, {"Dark", "dark.css"},
                                                          {"Abyss", "defcon-dark.css"}, {"Traditional", "traditional.css"}};
    for (const auto& sheet : sheets) QVERIFY(QFile::copy(":css/" + sheet.first, folder.filePath(sheet.second)));
    const auto built_in = interfaces::MakeHandler([] { GUIUtil::setStyleSheetDirectory(":css"); });
    GUIUtil::setStyleSheetDirectory(folder.path());
    for (const QString theme : {"Light", "Dark"}) {
        show(qPrintable(theme));
        for (size_t i{0}; i < fields.size(); ++i) QCOMPARE(hint(fields[i]), own[theme][i].enabled);
    }
}

void AbyssTests::darkIconContrast()
{
    // F369: Dark's blue icons stand out at 3:1 or more from its two grounds, the page and the fields (they had the
    // fill colour of the buttons, 1.8:1 and 1.9:1).
    RestoreAppearance restore;
    Theme("Dark");
    const QColor icon = GUIUtil::getThemedQColor(GUIUtil::ThemedColor::BLUE);
    for (const char* ground : {"#323233", "#2d2d2e"}) {
        QVERIFY2(Contrast(icon, QColor(ground)) >= 3.0, qPrintable(QString("%1 on %2").arg(icon.name(), ground)));
    }
}

void AbyssTests::darkLinkContrast()
{
    // F369: links and the console's commands read at 4.5:1 or more in Dark (1.8:1 and 1.9:1 before). Their colour is
    // part of a window's text: in a window left open while another theme is previewed it goes back to the one the text
    // was written with, and comes again with Dark. It goes by the style sheet in use, not by the stored theme, and
    // leaves style sheets of the user's own alone.
    RestoreAppearance restore;
    const auto colours = [](const QString& html) {
        const QRegularExpression link("<a style=\"color:(#[0-9a-f]{6});\"");
        QStringList found;
        for (auto it = link.globalMatch(html); it.hasNext();) found << it.next().captured(1);
        found.removeDuplicates();
        return found;
    };
    const auto reads = [](const QStringList& found) {
        return found.size() == 1 && Contrast(QColor(found.front()), QColor("#323233")) >= 4.5 && Contrast(QColor(found.front()), QColor("#2d2d2e")) >= 4.5;
    };
    const QStringList dark_written{"#00599a"}, light_written{"#008de4"};
    WalletFixture fixture(m_node);
    const auto windows = [&] {
        std::vector<std::unique_ptr<QDialog>> made;
        made.push_back(std::make_unique<HelpMessageDialog>(nullptr, HelpMessageDialog::about));
        auto request = std::make_unique<ReceiveRequestDialog>();
        request->setModel(fixture.model.get());
        request->setInfo(SendCoinsRecipient("XtestAddress123456789", "a label", 100000000, "a message"));
        made.push_back(std::move(request));
        for (auto& window : made) window->ensurePolished(); // As when it was shown once.
        return made;
    };
    const auto text = [](const std::unique_ptr<QDialog>& window) {
        auto* label = window->findChild<QLabel*>("aboutMessage");
        if (!label) label = window->findChild<QLabel*>("uri_content");
        return label ? label->text() : QString();
    };

    Theme("Dark");
    const auto made_in_dark = windows();
    for (const auto& window : made_in_dark) QVERIFY2(reads(colours(text(window))), qPrintable(text(window)));
    const QString request = text(made_in_dark.back());
    QCOMPARE(request.count("defcon:"), 2);
    for (const char* theme : {"Light", "Abyss", "Traditional"}) {
        Theme(theme);
        for (const auto& window : made_in_dark) QCOMPARE(colours(text(window)), dark_written);
        Theme("Dark");
        for (const auto& window : made_in_dark) QVERIFY2(reads(colours(text(window))), theme);
        QCOMPARE(text(made_in_dark.back()), request);
    }
    Theme("Light");
    const auto made_in_light = windows();
    for (const auto& window : made_in_light) QCOMPARE(colours(text(window)), light_written);
    Theme("Dark");
    for (const auto& window : made_in_light) QVERIFY(reads(colours(text(window))));
    Theme("Light");
    for (const auto& window : made_in_light) QCOMPARE(colours(text(window)), light_written);

    // Another running wallet stored Dark; this one still wears Light.
    QSettings().setValue("theme", "Dark");
    for (const auto& window : windows()) QCOMPARE(colours(text(window)), dark_written);

    // The console starts its text anew when the style changes. Its commands: those named in the welcome, and those typed.
    Theme("Dark");
    RPCConsole console(m_node, nullptr, Qt::Window);
    console.ensurePolished();
    const auto colour = [&console](const QString& written) {
        const QTextDocument* document = console.findChild<QTextEdit*>("messagesWidget")->document();
        for (QTextBlock block = document->begin(); block.isValid(); block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                if (it.fragment().text() == written) return it.fragment().charFormat().foreground().color().name();
            }
        }
        return QString("no text %1").arg(written);
    };
    const auto commands = [&] {
        console.message(RPCConsole::CMD_REQUEST, "a-request");
        QStringList found{colour("help-console"), colour("a-request")};
        found.removeDuplicates();
        return found;
    };
    QVERIFY2(reads(commands()), qPrintable(commands().join(",")));
    Theme("Light");
    QCOMPARE(commands(), light_written);
    Theme("Dark");
    QVERIFY2(reads(commands()), qPrintable(commands().join(",")));

    // Dark from a folder of the user's own.
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    for (const auto& sheet : std::vector<std::pair<QString, QString>>{{"general", "general.css"}, {"Dark", "dark.css"}}) {
        QVERIFY(QFile::copy(":css/" + sheet.first, folder.filePath(sheet.second)));
    }
    const auto built_in = interfaces::MakeHandler([] { GUIUtil::setStyleSheetDirectory(":css"); });
    GUIUtil::setStyleSheetDirectory(folder.path());
    Theme("Dark");
    for (const auto& window : windows()) QCOMPARE(colours(text(window)), dark_written);
    QCOMPARE(commands(), dark_written);
}

void AbyssTests::abyssContrast()
{
    // U11-A: the white text on Abyss's blue buttons reads at 4.5:1 or more in
    // the four live states -- plain, pointed, pressed, focused; the pointer
    // used to lighten the fill to 3.6:1 -- and so does the calendar's selected
    // day (3.0:1 before). Disabled is the usual exception.
    RestoreAppearance restore;
    Theme("Abyss");
    QDialog page;
    page.setObjectName("abyssContrastProbe");
    auto* layout = new QVBoxLayout(&page);
    auto* button = new RoleButton("Action", &page);
    layout->addWidget(button);
    page.resize(300, 180);
    page.show();
    Settle();
    const QColor white("#ffffff");
    // The fill in the left padding, clear of the frame and the text.
    const auto fill_of = [](const QImage& image) { return image.pixelColor(6, image.height() / 2); };
    struct State { const char* what; bool hover, pressed, focus; };
    for (const State state : {State{"plain", false, false, false}, State{"pointed", true, false, false},
                              State{"pressed", false, true, false}, State{"focused", false, false, true}}) {
        const QColor fill = fill_of(button->painted(state.hover, state.pressed, state.focus));
        QVERIFY2(Contrast(fill, white) >= 4.5, qPrintable(QString("%1: white on %2 is %3:1").arg(state.what, fill.name()).arg(Contrast(fill, white), 0, 'f', 2)));
    }
    // The pointer keeps the fill as it is (only the frame lightens): not
    // dark.css's own :hover fill either.
    QCOMPARE(fill_of(button->painted(true, false, false)), fill_of(button->painted(false, false, false)));

    // MultisigPage's blue button, pointed at.
    MultisigPage multisig;
    multisig.resize(480, 360);
    multisig.show();
    Settle();
    auto* create = multisig.findChild<QPushButton*>("multisigCreate");
    QVERIFY(create);
    create->setEnabled(true);
    // Painted through the style with the pointer's state set, as above (a
    // grab does not reliably carry a hover set from outside).
    QStyleOptionButton option;
    option.initFrom(create);
    option.text = create->text();
    option.state |= QStyle::State_MouseOver | QStyle::State_Enabled;
    option.state.setFlag(QStyle::State_HasFocus, false);
    QImage pointed(create->size(), QImage::Format_RGB32);
    pointed.fill(QColor("#0b1727"));
    {
        QPainter painter(&pointed);
        create->style()->drawControl(QStyle::CE_PushButton, &option, &painter, create);
    }
    const QColor fill = pointed.pixelColor(6, pointed.height() / 2);
    QVERIFY2(Contrast(fill, white) >= 4.5, qPrintable(QString("pointed multisigCreate: white on %1 is %2:1").arg(fill.name()).arg(Contrast(fill, white), 0, 'f', 2)));

    // The calendar's selected day: the view's highlight colours.
    QCalendarWidget calendar;
    calendar.show();
    Settle();
    auto* view = calendar.findChild<QAbstractItemView*>("qt_calendar_calendarview");
    QVERIFY(view);
    const QColor day = view->palette().color(QPalette::Active, QPalette::Highlight);
    const QColor day_text = view->palette().color(QPalette::Active, QPalette::HighlightedText);
    QVERIFY2(Contrast(day, day_text) >= 4.5, qPrintable(QString("selected day: %1 on %2 is %3:1").arg(day_text.name(), day.name()).arg(Contrast(day, day_text), 0, 'f', 2)));
}

void AbyssTests::cssStates()
{
    RestoreAppearance restore;
    Theme("Abyss");
    struct Button { const char* page; const char* frame; const char* name; };
    for (const Button spec : {
        Button{"AddressBookPage", "", "newAddress"}, {"AddressBookPage", "", "copyAddress"},
        {"AddressBookPage", "", "showAddressQRCode"}, {"AddressBookPage", "", "deleteAddress"},
        {"OpenURIDialog", "", "selectFileButton"}, {"OptionsDialog", "", "resetButton"},
        {"SendCoinsDialog", "", "addButton"}, {"SendCoinsDialog", "", "clearButton"},
        {"ReceiveCoinsDialog", "frame", "removeRequestButton"}, {"ReceiveCoinsDialog", "frame", "showRequestButton"},
        {"ReceiveCoinsDialog", "frame2", "clearButton"}, {"ReceiveCoinsDialog", "frame2", "receiveButton"},
        {"ReceiveCoinsDialog", "abyssReceiveCard", "abyssReceiveNewAddress"}, {"SignVerifyMessageDialog", "", "clearButton_SM"},
        {"SignVerifyMessageDialog", "", "clearButton_VM"}}) {
        QDialog page;
        page.setObjectName(spec.page);
        auto* layout = new QVBoxLayout(&page);
        auto* frame = new QFrame(&page); frame->setObjectName(spec.frame);
        auto* inner = new QVBoxLayout(frame);
        auto* button = new StateButton("Action", frame); button->setObjectName(spec.name);
        inner->addWidget(button); layout->addWidget(frame);
        page.resize(300, 180); page.show(); Settle();
        for (int state = 0; state < 4; ++state) {
            button->setEnabled(state != 3);
            button->setAttribute(Qt::WA_UnderMouse, state == 1);
            QEvent hover(state == 1 ? QEvent::Enter : QEvent::Leave);
            QApplication::sendEvent(button, &hover);
            button->setDown(state == 2);
            button->update(); Settle();
            const QColor expected = state == 1 || state == 2 ? QColor("#10263e") : QColor("#0b1727");
            const QImage image = button->paintedState(state);
            const QColor actual = image.pixelColor(image.width() - 12, image.height() / 2);
            QVERIFY2(actual == expected, qPrintable(QString("%1/%2 state=%3 actual=%4 expected=%5")
                .arg(spec.page).arg(spec.name).arg(state).arg(actual.name()).arg(expected.name())));
            const QColor border = state == 1 ? QColor("#3a5e82") :
                                  state == 2 ? QColor("#1297ff") :
                                  state == 3 ? QColor("#1b2d43") : QColor("#29435f");
            const QColor actual_border = image.pixelColor(image.width() / 2, 0);
            if (actual_border != border) {
                qInfo() << "BUTTON_BORDER_DIAGNOSTIC" << spec.page << spec.name << state
                        << image.size() << button->font().toString() << button->styleSheet();
                const QString diagnostic = qEnvironmentVariable("DEFCON_QT_DIAGNOSTICS");
                if (!diagnostic.isEmpty()) {
                    QDir().mkpath(diagnostic);
                    image.save(QDir(diagnostic).filePath(QString("%1-%2-%3.png").arg(spec.page).arg(spec.name).arg(state)));
                }
            }
            QVERIFY2(actual_border == border, qPrintable(QString("%1/%2 state=%3 border=%4 expected=%5")
                .arg(spec.page).arg(spec.name).arg(state).arg(actual_border.name()).arg(border.name())));
            if (GUIUtil::fontsLoaded()) {
                const QColor text = state == 2 ? QColor("#ffffff") :
                                    state == 3 ? QColor("#526780") : QColor("#e6edf7");
                bool has_text_color = false;
                // A font-capable platform must render the declared foreground,
                // not merely the right background behind an inherited grey label.
                for (int y = 2; y < image.height() - 2; ++y) {
                    for (int x = 2; x < image.width() - 2; ++x) {
                        if (image.pixelColor(x, y) == text) has_text_color = true;
                    }
                }
                QVERIFY2(has_text_color, qPrintable(QString("%1/%2 state=%3 missing text color %4")
                    .arg(spec.page).arg(spec.name).arg(state).arg(text.name())));
            }
        }
    }
    // OptionsDialog's former scoped primary-button rule outranked these ID
    // rules and filled inactive tabs blue. Check every tab in its real parent.
    for (const auto& group : std::vector<std::pair<const char*, QStringList>>{
        {"OptionsDialog", {"Main", "Wallet", "CoinJoin", "Network", "Display", "Appearance"}},
        {"RPCConsole", {"Info", "Console", "Commands", "NetTraffic", "Peers", "Repair"}},
        {"SignVerifyMessageDialog", {"SignMessage", "VerifyMessage"}}}) {
        QDialog page; page.setObjectName(group.first);
        auto* layout = new QVBoxLayout(&page);
        for (const QString& name : group.second) {
            StateButton button("Tab", &page);
            button.setObjectName("btn" + name); button.setCheckable(true);
            layout->addWidget(&button); page.resize(300, 180); page.show(); Settle();
            for (bool checked : {false, true}) {
                button.setChecked(checked);
                for (int state = 0; state < 4; ++state) {
                    button.setEnabled(state != 3);
                    const QImage image = button.paintedState(state);
                    const QColor expected = state == 1 || state == 2 ? QColor("#10263e") : QColor("#0b1727");
                    const QColor actual = image.pixelColor(image.width() - 12, image.height() / 2);
                    QVERIFY2(actual == expected, qPrintable(QString("%1/btn%2 state=%3 checked=%4 actual=%5")
                        .arg(group.first).arg(name).arg(state).arg(checked).arg(actual.name())));
                }
            }
            layout->removeWidget(&button);
        }
    }
    // Calendar headers are painted using AlternateBase, not QHeaderView.
    // Its scoped Dark rule used to survive an ID-only calendar override.
    QCalendarWidget calendar;
    calendar.setVerticalHeaderFormat(QCalendarWidget::NoVerticalHeader);
    calendar.resize(420, 280); calendar.show(); Settle();
    auto* calendarView = calendar.findChild<QTableView*>("qt_calendar_calendarview");
    QVERIFY(calendarView);
    QCOMPARE(calendarView->palette().color(QPalette::AlternateBase), QColor("#10263e"));
    // The selected day: the blue buttons' fill, white on it 4.6:1 (U11-A; #1297ff gave 3.0:1).
    QCOMPARE(calendarView->palette().color(QPalette::Highlight), QColor("#0f75d6"));
    const QRect headerCell = calendarView->visualRect(calendarView->model()->index(0, 1));
    QVERIFY(headerCell.isValid());
    const QImage calendarPixels = calendarView->viewport()->grab().toImage();
    QCOMPARE(calendarPixels.pixelColor(headerCell.right() - 3, headerCell.center().y()), QColor("#10263e"));
}

void AbyssTests::controlContrast()
{
    // F369: these fills, and these arrows at rest and pressed, stand out from
    // the ground they are on at 3:1 or more. Before: in Light the progress bar
    // and the slider on their track, 2.1:1; in Dark the arrows of trees and
    // calendars, 1.7:1, and of scroll bars, 1.15:1; in Abyss, which takes the
    // trees' and the calendars' from dark.css, 2.2:1. The arrows of combo and
    // spin boxes, also pointed at and disabled: darkStateRules.
    RestoreAppearance restore;
    QStringList weak;
    for (const char* theme : {"Light", "Dark", "Abyss"}) {
        Theme(theme);
        QDialog page;
        page.setObjectName("controlContrastProbe");
        auto* layout = new QVBoxLayout(&page);
        auto* progress = new QProgressBar(&page);
        progress->setTextVisible(false);
        progress->setValue(50);
        auto* slider = new StateSlider(Qt::Horizontal, &page);
        slider->setValue(50);
        auto* tree = new QTreeWidget(&page);
        tree->setLayoutDirection(Qt::LeftToRight); // the arrows are looked for at the left edge
        tree->setHeaderHidden(true);
        for (const bool open : {false, true}) {
            auto* group = new QTreeWidgetItem(tree, {"H"});
            new QTreeWidgetItem(group, {"H"});
            group->setExpanded(open);
        }
        auto* calendar = new QCalendarWidget(&page);
        auto* vertical = new StateScroll(Qt::Vertical, &page);
        auto* horizontal = new StateScroll(Qt::Horizontal, &page);
        for (StateScroll* bar : {vertical, horizontal}) bar->setValue(50);
        vertical->setFixedHeight(120);
        for (QWidget* w : std::initializer_list<QWidget*>{progress, slider, tree, calendar, vertical, horizontal}) layout->addWidget(w);
        page.resize(400, 800);
        page.show();
        Settle();

        const auto check = [&](const QString& what, const QColor& ink, const QColor& ground) {
            const double contrast = Contrast(ink, ground);
            if (contrast < 3.0) weak << QString("%1 %2: %3 on %4 is %5:1").arg(theme, what, ink.name(), ground.name()).arg(contrast, 0, 'f', 2);
        };

        // A fill against the track beside it.
        const QImage bar_image = progress->grab().toImage();
        const QRect bar_rect = Logical(bar_image);
        const QRect filled(bar_rect.width() / 8, bar_rect.height() / 2 - 1, bar_rect.width() / 4, 3);
        check("progress bar", Ground(bar_image, filled), Ground(bar_image, filled.translated(bar_rect.width() / 2, 0)));
        std::vector<QColor> handles;
        for (const bool hover : {false, true}) {
            QRect handle;
            const QImage image = slider->painted(hover, handle);
            handles.push_back(Ground(image, QRect(handle.center() - QPoint(2, 2), QSize(5, 5))));
            check(hover ? "slider pointed at" : "slider", handles.back(), Ground(image, QRect(Logical(image).right() - 20, handle.center().y() - 2, 10, 5)));
        }
        // The pointer on the slider still shows.
        QVERIFY2(Contrast(handles[0], handles[1]) >= 1.1, qPrintable(QString("%1 slider: %2, pointed at %3").arg(theme, handles[0].name(), handles[1].name())));

        // The arrows. Light's stay as they were.
        const auto arrow = [&](const QString& what, const QImage& image, const QRect& part) {
            check(what, Strongest(image, part), Ground(image, part));
        };
        if (qstrcmp(theme, "Light") != 0) {
            const QImage rows = tree->viewport()->grab().toImage();
            for (int i = 0; i < tree->topLevelItemCount(); ++i) {
                const QRect row = tree->visualItemRect(tree->topLevelItem(i));
                arrow(tree->topLevelItem(i)->isExpanded() ? "open group" : "closed group", rows, QRect(0, row.top(), tree->indentation(), row.height()).adjusted(2, 2, -2, -2));
            }
            const QImage month = calendar->grab().toImage();
            for (const char* name : {"qt_calendar_prevmonth", "qt_calendar_nextmonth"}) {
                auto* button = calendar->findChild<QToolButton*>(name);
                QVERIFY(button);
                arrow(name, month, QRect(button->mapTo(calendar, QPoint(0, 0)), button->size()).adjusted(4, 4, -4, -4));
            }
        }
#ifndef Q_OS_MACOS // the style sheets leave its scroll bars to the platform
        if (qstrcmp(theme, "Dark") == 0) {
            for (StateScroll* bar : {vertical, horizontal}) {
                for (const QStyle::SubControl step : {QStyle::SC_ScrollBarSubLine, QStyle::SC_ScrollBarAddLine}) {
                    for (const QStyle::State state : {QStyle::State_None, QStyle::State_Sunken}) {
                        arrow(QString("%1 scroll bar step %2%3").arg(bar == vertical ? "vertical" : "horizontal", step == QStyle::SC_ScrollBarSubLine ? "back" : "on", state == QStyle::State_Sunken ? ", pressed" : ""),
                              bar->painted(step, state), bar->part(step));
                    }
                }
            }
        }
#endif
    }
    QVERIFY2(weak.isEmpty(), qPrintable(weak.join("; ")));
}

void AbyssTests::styleSheetImages()
{
    // F369: every image a built-in style sheet names is there (general.css
    // named two for the calendar that are not; light.css and dark.css name
    // their own over them).
    const QRegularExpression url("url\\(\\s*['\"]?([^'\")\\s]+)");
    QStringList missing;
    int named = 0;
    for (const char* sheet : {"general", "Light", "Dark", "Abyss", "Traditional"}) {
        QFile file(QString(":/css/") + sheet);
        QVERIFY2(file.open(QFile::ReadOnly), sheet);
        const QString text = QString::fromUtf8(file.readAll());
        for (auto it = url.globalMatch(text); it.hasNext(); ++named) {
            const QString image = it.next().captured(1);
            if (!QFile::exists(image)) missing << QString("%1: %2").arg(sheet, image);
        }
    }
    QVERIFY(named > 0);
    QVERIFY2(missing.isEmpty(), qPrintable(missing.join("; ")));
}

void AbyssTests::longHintsWrap()
{
    // A hint with a very long line is wrapped when it is shown, and keeps its
    // own line breaks. Before, that line went over the whole screen and beyond:
    // the hint of the mixing target in the options. The others are shown as
    // they were, and what a widget says is its hint does not change.
    const auto uninstall = [](GUIUtil::ToolTipToRichTextFilter* filter) { qApp->removeEventFilter(filter); delete filter; };
    const std::unique_ptr<GUIUtil::ToolTipToRichTextFilter, decltype(uninstall)> filter{new GUIUtil::ToolTipToRichTextFilter{80}, uninstall};
    qApp->installEventFilter(filter.get()); // as the program has it, before any widget is made
    const auto letters = [] { return QFontMetrics(QToolTip::font()).horizontalAdvance('x'); };
    // Asks for it as the mouse does, and gives the bubble with it.
    const auto hover = [](QWidget& widget) -> const QWidget* {
        QHelpEvent help(QEvent::ToolTip, QPoint(1, 1), QPoint(1, 1));
        QApplication::sendEvent(&widget, &help);
        for (const QWidget* window : QApplication::topLevelWidgets()) if (window->inherits("QTipLabel")) return window;
        return nullptr;
    };
    const auto words = [](const QString& hint) {
        QTextDocument document;
        document.setHtml(Qt::mightBeRichText(hint) ? hint : hint.toHtmlEscaped().replace("\n", "<br>"));
        return document.toPlainText();
    };
    QLabel label;
    const QString lines{"The first line of a hint that breaks its lines itself,<br>and the second one, which has more letters than the first."};
    for (const QString& hint : QStringList{"Short, and <plain>", "Not <b>plain</b>", lines}) {
        label.setToolTip(hint);
        const QString kept{label.toolTip()};
        QVERIFY(hover(label));
        QCOMPARE(QToolTip::text(), kept);
        QCOMPARE(kept, hint == lines ? "<qt style='white-space:pre'>" + lines + "</qt>" : hint);
    }
    const QString one{QString("A line with <b>many</b> words. ").repeated(20)}, plain{QString("Words & \"signs\" < in a line. ").repeated(20) + "\nand another one"};
    QStringList wide{one, lines + "<br>" + one, plain};
    if (GUIUtil::fontsLoaded()) wide << QString("WWW ").repeated(20).left(79); // few letters, but as wide as Chinese ones. Without fonts all are equal.
    for (const QString& hint : wide) {
        label.setToolTip(hint);
        const QString kept{label.toolTip()};
        const QWidget* shown{hover(label)};
        QVERIFY(shown);
        const QString what{QString("%1 letters wide: %2").arg(shown->width() / letters()).arg(QToolTip::text())};
        QVERIFY2(QToolTip::text().contains(QString("<table width='%1'").arg(80 * letters())), qPrintable(what));
        QVERIFY2(shown->width() < 100 * letters() + 40, qPrintable(what));
        QCOMPARE(words(QToolTip::text()).trimmed(), words(kept).trimmed()); // with its own line breaks
        QCOMPARE(label.toolTip(), kept);
        // It goes away when Qt would have taken it away. (Its timer keeps a long time in whole seconds.)
        const auto timers = QAbstractEventDispatcher::instance()->registeredTimers(const_cast<QWidget*>(shown));
        const int expected{10000 + 40 * std::max(0, kept.size() - 100)};
        QStringList intervals;
        for (const auto& timer : timers) intervals << QString::number(timer.interval);
        QVERIFY2(std::any_of(timers.begin(), timers.end(), [&](const auto& timer) { return std::abs(timer.interval - expected) <= 500; }),
                 qPrintable(QString("%1, expected about %2").arg(intervals.join(", ")).arg(expected)));
    }
    // More words are put after a long one, or before it, and it is set again: they are all there, and it is still wrapped.
    label.setToolTip(one);
    label.setToolTip(label.toolTip() + "<br/>and more");
    QVERIFY(hover(label));
    QVERIFY(QToolTip::text().startsWith("<table") && words(QToolTip::text()).contains("many words") && words(QToolTip::text()).trimmed().endsWith("and more"));

    // An amount before an explanation that is long, as the Overview has them in some languages. Before, the markup of the explanation was shown.
    label.setToolTip("An explanation of more than eighty letters, so that it was put in an envelope by the time the page reads it.");
    label.setToolTip("0.50000000 DFCN <\n" + label.toolTip());
    QVERIFY2(words(label.toolTip()).startsWith("0.50000000 DFCN <") && words(label.toolTip()).trimmed().endsWith("reads it.") && !words(label.toolTip()).contains("qt"), qPrintable(label.toolTip()));

    // All of the options, also in larger letters
    if (!GUIUtil::fontsLoaded()) return; // the dialog needs them
    RestoreAppearance restore;
    OptionsDialog dialog(nullptr, true);
    const QList<QWidget*> widgets{dialog.findChildren<QWidget*>()}; // before the first bubble, which is a child of the widget, too
    for (const int scale : {0, 25}) {
        GUIUtil::setFontScale(scale);
        GUIUtil::updateFonts();
        int wrapped{0};
        for (QWidget* widget : widgets) {
            if (widget->toolTip().isEmpty()) continue;
            const QWidget* shown{hover(*widget)};
            QVERIFY2(shown && words(QToolTip::text()).trimmed() == words(widget->toolTip()).trimmed(), qPrintable(widget->objectName()));
            QVERIFY2(shown->width() < 100 * letters() + 40, qPrintable(QString("%1: %2 letters").arg(widget->objectName()).arg(shown->width() / letters())));
            wrapped += QToolTip::text().startsWith("<table");
        }
        QVERIFY(wrapped > 0);
    }
    QToolTip::hideText();
}

void AbyssTests::calendarIconsAfterPreview()
{
    // F369: the icons of the calendars' paging buttons come from the style
    // sheets of three themes and, in Traditional, from the platform. After the
    // preview of one of the three, Traditional has the platform's again (it
    // kept the other theme's until the wallet was started again).
    RestoreAppearance restore;
    Theme("Traditional");
    TransactionView view;
    const auto edits = view.findChildren<QDateTimeEdit*>();
    QCOMPARE(edits.size(), 2);
    view.show(); Settle();
    for (QDateTimeEdit* edit : edits) {
        QVERIFY(edit->calendarWidget());
        edit->calendarWidget()->ensurePolished(); // As when it was opened once.
    }
    const auto icons = [&] {
        std::vector<QImage> images;
        for (QDateTimeEdit* edit : edits) {
            for (const char* name : {"qt_calendar_prevmonth", "qt_calendar_nextmonth"}) {
                auto* button = edit->calendarWidget()->findChild<QToolButton*>(name);
                images.push_back(button ? button->icon().pixmap(16, 16).toImage() : QImage());
            }
        }
        return images;
    };
    const std::vector<QImage> own = icons();
    for (const QImage& image : own) QVERIFY(!image.isNull());
    for (const char* theme : {"Dark", "Light", "Abyss"}) {
        Theme(theme); Settle();
        const std::vector<QImage> shown = icons();
        for (size_t i{0}; i < own.size(); ++i) QVERIFY2(shown[i] != own[i], theme);
        Theme("Traditional"); Settle();
        QVERIFY2(icons() == own, theme);
    }
}

void AbyssTests::zebraRows()
{
    RestoreAppearance restore;
    Theme("Abyss");
    QTableWidget table(3, 1);
    table.setAlternatingRowColors(true);
    for (int row = 0; row < 3; ++row) table.setItem(row, 0, new QTableWidgetItem(QString::number(row)));
    table.resize(480, 240); table.show(); Settle();
    table.setColumnWidth(0, table.viewport()->width() - 2);
    table.clearSelection(); Settle();
    const auto color = [&](int row) {
        const QRect cell = table.visualItemRect(table.item(row, 0));
        return table.viewport()->grab().toImage().pixelColor(cell.right() - 12, cell.center().y());
    };
    QCOMPARE(color(0), QColor("#0b1727"));
    QCOMPARE(color(1), QColor("#0e1f33"));
    table.selectRow(1); Settle();
    QCOMPARE(color(1), QColor("#0b6cc6"));
    // Coin Control has a subclass and ID-specific item rules. Its flat mode
    // must retain alternate rows through those rules as well.
    QDialog dialog;
    dialog.setObjectName("CoinControlDialog");
    auto* layout = new QVBoxLayout(&dialog);
    CoinControlTreeWidget tree(&dialog);
    tree.setObjectName("treeWidget");
    tree.setColumnCount(1);
    tree.setAlternatingRowColors(true);
    tree.setRootIsDecorated(false);
    for (int row = 0; row < 3; ++row) new QTreeWidgetItem(&tree, {QString::number(row)});
    layout->addWidget(&tree); dialog.resize(480, 240); dialog.show(); Settle();
    const auto treeColor = [&](int row) {
        const QRect cell = tree.visualItemRect(tree.topLevelItem(row));
        return tree.viewport()->grab().toImage().pixelColor(cell.right() - 12, cell.center().y());
    };
    QCOMPARE(treeColor(0), QColor("#0b1727"));
    QCOMPARE(treeColor(1), QColor("#0e1f33"));
    tree.setCurrentItem(tree.topLevelItem(1)); Settle();
    QCOMPARE(treeColor(1), QColor("#0b6cc6"));
}

void AbyssTests::networkBar()
{
    RestoreAppearance restore;
    Theme("Abyss");
    // No client model: its mempool poll would redraw the bar from the test
    // node every MODEL_UPDATE_DELAY and overwrite the states fed in here.
    OverviewPage page;
    page.resize(1280, 850);
    page.show(); Settle();
    auto* card = page.findChild<QFrame*>("networkCard");
    QVERIFY(card && card->isVisible());
    const auto entry = [&](const char* name) { return card->findChild<QWidget*>(name); };
    const auto part = [&](const char* name, const char* label) {
        QWidget* widget = entry(name);
        return widget ? widget->findChild<QLabel*>(label) : nullptr;
    };
    const QStringList names{"networkBlock", "networkAge", "networkSynced", "networkChainLocked", "networkSyncing",
                            "networkPeers", "networkMasternodes", "networkMempool"};
    for (const QString& name : names) QVERIFY2(entry(name.toUtf8().constData()), qPrintable(name));
    auto* progress = card->findChild<QProgressBar*>("networkSyncProgress");
    QVERIFY(progress);
    const auto shown = [&](const QStringList& expected) {
        for (const QString& name : names) {
            if (entry(name.toUtf8().constData())->isVisible() != expected.contains(name)) return name;
        }
        return QString();
    };
    // The glyph's color is that of its most opaque pixel; its edges blend.
    const auto glyph = [&](const char* name) {
        const QPixmap pixmap = part(name, "networkIcon")->pixmap(Qt::ReturnByValue);
        const QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
        QRgb densest = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                if (qAlpha(image.pixel(x, y)) > qAlpha(densest)) densest = image.pixel(x, y);
            }
        }
        return std::make_pair(pixmap.size(), QColor(qRed(densest), qGreen(densest), qBlue(densest)));
    };
    const QSize glyph_size = QSize(18, 18) * qApp->devicePixelRatio();
    const auto border = [&] {
        const QImage image = card->grab().toImage();
        return image.pixelColor(image.width() / 2, 0);
    };
    std::map<QLabel*, QFont> fonts;
    for (QLabel* label : card->findChildren<QLabel*>()) fonts.emplace(label, label->font());

    OverviewPage::NetworkStatus synced;
    synced.height = 150628;
    synced.block_age = 2 * 60;
    synced.chain_synced = synced.data_synced = true;
    synced.chain_locked = true;
    synced.peers = 20;
    synced.masternodes = 312;
    synced.mempool = 14;
    page.setNetworkStatus(synced); Settle();
    QCOMPARE(shown({"networkBlock", "networkAge", "networkSynced", "networkChainLocked", "networkPeers",
                    "networkMasternodes", "networkMempool"}), QString());
    QVERIFY(!progress->isVisible());
    QCOMPARE(part("networkBlock", "networkValue")->text(), QString("150") + QChar(0x2009) + "628");
    QCOMPARE(part("networkAge", "networkText")->text(), OverviewPage::tr("%1 ago").arg(OverviewPage::tr("%n minutes", "", 2)));
    QCOMPARE(part("networkPeers", "networkValue")->text(), QString("20"));
    QCOMPARE(part("networkPeers", "networkText")->text(), OverviewPage::tr("peers"));
    QCOMPARE(part("networkMasternodes", "networkValue")->text(), QString("312"));
    QCOMPARE(part("networkMempool", "networkValue")->text(), QString("14"));
    // In words, where the bar has the room for them.
    QCOMPARE(part("networkMasternodes", "networkText")->text(), QString("masternodes"));
    QCOMPARE(part("networkMempool", "networkText")->text(), QString("in mempool"));
    {
        OverviewPage::NetworkStatus one = synced;
        one.masternodes = 1;
        page.setNetworkStatus(one);
        QCOMPARE(part("networkMasternodes", "networkText")->text(), QString("masternode"));
        page.setNetworkStatus(synced);
    }
    // Every entry explains itself; the syncing entry's tooltip is set by state below.
    for (const QString& name : names) {
        if (name != "networkSyncing") QVERIFY2(!entry(name.toUtf8().constData())->toolTip().isEmpty(), qPrintable(name));
    }
    // The age in one unit and plain words, singular when it is one.
    const auto age_text = [&](qint64 secs) {
        OverviewPage::NetworkStatus aged = synced;
        aged.block_age = secs;
        page.setNetworkStatus(aged);
        return part("networkAge", "networkText")->text();
    };
    const auto ago = [](const QString& words) { return OverviewPage::tr("%1 ago").arg(words); };
    QCOMPARE(age_text(59), ago(OverviewPage::tr("under a minute")));
    QCOMPARE(age_text(60), ago(OverviewPage::tr("1 minute")));
    QCOMPARE(age_text(119 * 60), ago(OverviewPage::tr("%n minutes", "", 119)));
    QCOMPARE(age_text(119 * 60), ago(QString("119 minutes")));
    QCOMPARE(age_text(2 * 60 * 60), ago(OverviewPage::tr("%n hours", "", 2)));
    QCOMPARE(age_text(47 * 60 * 60), ago(OverviewPage::tr("%n hours", "", 47)));
    QCOMPARE(age_text(2 * 24 * 60 * 60), ago(OverviewPage::tr("%n days", "", 2)));
    QCOMPARE(age_text(14 * 24 * 60 * 60), ago(OverviewPage::tr("%n weeks", "", 2)));
    QCOMPARE(age_text(31556952), ago(OverviewPage::tr("1 year")));
    QCOMPARE(age_text(7 * 31556952), ago(OverviewPage::tr("%n years", "", 7)));
    // Through a translation with three plural forms the bar picks the form by
    // the number (GPT-Terra r1 R2 / r2 R1): 21 and 1 share one, 2 and 5 differ.
    {
        RussianPlurals russian;
        QVERIFY(qApp->installTranslator(&russian));
        const auto remove = interfaces::MakeHandler([&russian] { qApp->removeTranslator(&russian); });
        page.resize(2560, 850); Settle();
        OverviewPage::NetworkStatus counted = synced;
        for (const auto& [count, word] : std::vector<std::pair<int, const char*>>{
                 {1, "мастернода"}, {2, "мастерноды"}, {5, "мастернод"}, {21, "мастернода"}}) {
            counted.masternodes = count;
            page.setNetworkStatus(counted);
            QCOMPARE(part("networkMasternodes", "networkText")->text(), QString::fromUtf8(word));
        }
        const auto ru = [](const char* words) { return QString::fromUtf8("%1 назад").arg(QString::fromUtf8(words)); };
        QCOMPARE(age_text(60), ru("1 минута"));
        QCOMPARE(age_text(2 * 60), ru("2 минуты"));
        QCOMPARE(age_text(5 * 60), ru("5 минут"));
        QCOMPARE(age_text(21 * 60), ru("21 минута"));
        QCOMPARE(age_text(112 * 60), ru("112 минут"));
        QCOMPARE(age_text(3 * 60 * 60), ru("3 часа"));
        QCOMPARE(age_text(11 * 24 * 60 * 60), ru("11 дней"));
    }
    QCOMPARE(age_text(21 * 60), ago(OverviewPage::tr("%n minutes", "", 21)));
    page.resize(1280, 850);
    page.setNetworkStatus(synced); Settle();
    QCOMPARE(card->property("syncing").toBool(), false);
    QCOMPARE(border(), QColor("#20344c"));
    // Every glyph is its Tabler artwork's coverage in a theme color, drawn for
    // the screen. The words take the matching colors from the stylesheet.
    const auto themed = [](GUIUtil::ThemedColor color) { return GUIUtil::getThemedQColor(color); };
    const std::vector<std::pair<const char*, QColor>> tints{
        {"networkBlock", themed(GUIUtil::ThemedColor::BLUE)},
        {"networkAge", themed(GUIUtil::ThemedColor::UNCONFIRMED)},
        {"networkSynced", themed(GUIUtil::ThemedColor::GREEN)},
        {"networkChainLocked", themed(GUIUtil::ThemedColor::GREEN)},
        {"networkSyncing", themed(GUIUtil::ThemedColor::ORANGE)},
        {"networkPeers", themed(GUIUtil::ThemedColor::UNCONFIRMED)},
        {"networkMasternodes", themed(GUIUtil::ThemedColor::UNCONFIRMED)},
        {"networkMempool", themed(GUIUtil::ThemedColor::UNCONFIRMED)},
    };
    for (const auto& [name, color] : tints) {
        const auto [size, tint] = glyph(name);
        QVERIFY2(size == glyph_size && tint == color, qPrintable(QString("%1: %2 %3x%4").arg(name, tint.name()).arg(size.width()).arg(size.height())));
    }
    QCOMPARE(part("networkSynced", "networkText")->palette().color(QPalette::WindowText), QColor("#7ed321"));
    QCOMPARE(part("networkChainLocked", "networkText")->palette().color(QPalette::WindowText), QColor("#7ed321"));
    QCOMPARE(part("networkSyncing", "networkText")->palette().color(QPalette::WindowText), QColor("#f5b42d"));
    QCOMPARE(part("networkPeers", "networkText")->palette().color(QPalette::WindowText), QColor("#91a5bc"));
    QCOMPARE(part("networkPeers", "networkValue")->palette().color(QPalette::WindowText), QColor("#e6edf7"));

    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto capture = [&](const QString& name) {
        return output.isEmpty() || (QDir().mkpath(output) && card->grab().save(QDir(output).filePath(name + ".png")));
    };
    QVERIFY(capture("Abyss-network-synced"));

    // Catching up with the chain: how far, no ChainLock even if one is known,
    // no mempool, and no masternode count yet.
    OverviewPage::NetworkStatus syncing;
    syncing.height = 131046;
    syncing.block_age = 3 * 24 * 60 * 60;
    syncing.progress = 0.873;
    syncing.chain_locked = true;
    syncing.peers = 8;
    syncing.mempool = 5;
    page.setNetworkStatus(syncing); Settle();
    QCOMPARE(shown({"networkBlock", "networkAge", "networkSyncing", "networkPeers", "networkMasternodes"}), QString());
    QVERIFY(progress->isVisible());
    QCOMPARE(progress->value(), 873);
    QCOMPARE(progress->height(), 6);
    QCOMPARE(part("networkAge", "networkText")->text(), OverviewPage::tr("%1 behind").arg(OverviewPage::tr("%n days", "", 3)));
    QCOMPARE(part("networkSyncing", "networkText")->text(), OverviewPage::tr("Syncing %1%").arg(87));
    QCOMPARE(part("networkMasternodes", "networkValue")->text(), QString(QChar(0x2013)));
    QCOMPARE(card->property("syncing").toBool(), true);
    QCOMPARE(border(), QColor("#5a4410"));
    const QImage track = progress->grab().toImage();
    QCOMPARE(track.pixelColor(track.width() / 4, track.height() / 2), QColor("#f5b42d"));
    QCOMPARE(track.pixelColor(track.width() - 3, track.height() / 2), QColor("#20344c"));
    QVERIFY(capture("Abyss-network-syncing"));
    syncing.peers = 1;
    page.setNetworkStatus(syncing); Settle();
    QCOMPARE(part("networkPeers", "networkText")->text(), OverviewPage::tr("peer"));

    // The chain is in, the masternode data is not: still syncing, but the tip
    // is current and the masternodes can be counted.
    OverviewPage::NetworkStatus data = synced;
    data.data_synced = false;
    data.progress = 0.4;
    page.setNetworkStatus(data); Settle();
    QCOMPARE(shown({"networkBlock", "networkAge", "networkSyncing", "networkPeers", "networkMasternodes"}), QString());
    // No percentage next to a current tip, and no track: "Syncing 100%" read as stuck.
    QCOMPARE(part("networkSyncing", "networkText")->text(), OverviewPage::tr("Syncing data…"));
    QVERIFY(!progress->isVisible());
    QCOMPARE(part("networkAge", "networkText")->text(), OverviewPage::tr("%1 ago").arg(OverviewPage::tr("%n minutes", "", 2)));
    QCOMPARE(part("networkMasternodes", "networkValue")->text(), QString("312"));

    // Back in sync, the card and every label are as they were: only the card
    // was repolished, so no label lost the font GUIUtil gave it.
    page.setNetworkStatus(synced); Settle();
    QCOMPARE(card->property("syncing").toBool(), false);
    QCOMPARE(border(), QColor("#20344c"));
    for (const auto& [label, font] : fonts) QVERIFY2(label->font() == font, qPrintable(label->objectName()));

    // At the page's narrowest the bar still shows every entry whole.
    if (GUIUtil::fontsLoaded()) {
        for (const auto& status : {synced, syncing}) {
            page.setNetworkStatus(status);
            page.resize(page.minimumWidth(), 850); Settle();
            QVERIFY2(card->minimumSizeHint().width() <= card->width(),
                     qPrintable(QString("bar needs %1, has %2").arg(card->minimumSizeHint().width()).arg(card->width())));
            for (const QString& name : names) {
                QWidget* widget = entry(name.toUtf8().constData());
                if (!widget->isVisible()) continue;
                QVERIFY2(widget->width() >= widget->sizeHint().width(), qPrintable(name));
            }
        }
        // The words do not set the page's minimum: it is the same whichever are
        // up, or the window could never get narrow enough for the short ones.
        page.setNetworkStatus(synced);
        page.resize(1280, 850); Settle();
        QCOMPARE(part("networkMasternodes", "networkText")->text(), QString("masternodes"));
        const int roomy_minimum = page.minimumSizeHint().width();
        page.resize(page.minimumWidth(), 850); Settle();
        qInfo() << "NETWORK_WORDS" << card->width() << card->minimumSizeHint().width() << card->sizeHint().width()
                << part("networkMasternodes", "networkText")->text() << page.minimumWidth() << roomy_minimum;
        QCOMPARE(page.minimumSizeHint().width(), roomy_minimum);
        // Where they do not fit, the short forms, and the bar is still whole. The
        // form's placeholder amounts hold this page wide; a wallet's ordinary ones
        // leave it narrow enough.
        OverviewPage narrow;
        for (const char* name : {"labelBalance", "labelUnconfirmed", "labelImmature", "labelTotal"}) {
            narrow.findChild<QLabel*>(name)->setText("1.00 DFCN");
        }
        for (const char* name : {"labelSpendable", "labelWatchonly", "labelWatchAvailable", "labelWatchPending",
                                 "labelWatchImmature", "labelWatchTotal", "lineWatchBalance"}) {
            narrow.findChild<QWidget*>(name)->hide();
        }
        narrow.setNetworkStatus(synced);
        narrow.show(); Settle();
        auto* narrow_card = narrow.findChild<QFrame*>("networkCard");
        const auto words = [&] {
            return QStringList{narrow_card->findChild<QWidget*>("networkMasternodes")->findChild<QLabel*>("networkText")->text(),
                               narrow_card->findChild<QWidget*>("networkMempool")->findChild<QLabel*>("networkText")->text()};
        };
        narrow.resize(narrow.minimumWidth(), 850); Settle();
        qInfo() << "NETWORK_WORDS_NARROW" << narrow_card->width() << narrow_card->minimumSizeHint().width() << narrow_card->sizeHint().width()
                << words() << narrow.minimumWidth();
        GUIUtil::setFontScale(50);
        GUIUtil::updateFonts(); Settle();
        narrow.resize(narrow.minimumWidth(), 850); Settle();
        qInfo() << "NETWORK_WORDS_LARGE" << narrow_card->width() << narrow_card->minimumSizeHint().width() << narrow_card->sizeHint().width()
                << words() << narrow.minimumWidth();
        QCOMPARE(words(), (QStringList{"MN", "tx"}));
        QVERIFY(narrow_card->minimumSizeHint().width() <= narrow_card->width());
        const int short_minimum = narrow.minimumSizeHint().width();
        narrow.resize(2560, 850); Settle();
        QCOMPARE(words(), (QStringList{"masternodes", "in mempool"}));
        QCOMPARE(narrow.minimumSizeHint().width(), short_minimum);
        narrow.hide();
    }

    // The classic themes keep their pages as they were: no bar.
    Theme("Light");
    QVERIFY(!card->isVisible());
}

// The Send page's confirmation targets by the chooser's index (sendcoinsdialog.cpp).
int getConfTargetForIndex(int index);

void AbyssTests::topMenuOpenShown()
{
    // U17, 1: the top menu button whose menu is open is the one shown up (the
    // stylesheet's :pressed: Qt draws a tool button with its menu open as
    // pressed), and a click leaves no focus on a button: with that focus it
    // stayed shown up while another one's menu was open (the owner's picture,
    // 2026-11-18: the Wallet menu open, Tools shown up).
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    Theme("Abyss");
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.show();
    Settle();
    window.resize(1280, 850);
    Settle();
    QApplication::setActiveWindow(&window);
    Settle();
    QVERIFY(window.isActiveWindow());
    if (window.nativeMenuBar()) QSKIP("A native menu bar belongs to the platform");
    // The disposable fixture's sync overlay holds the keyboard focus on its
    // close button while its layer is up (ModalOverlay::eventFilter), hidden
    // or not, and would take it from a clicked or tabbed button: closed as a
    // user closes it, it lets go.
    auto* overlay = window.findChild<ModalOverlay*>();
    QVERIFY(overlay);
    overlay->closeClicked();
    Settle();
    QVERIFY(!overlay->isLayerVisible());
    auto* bar = window.findChild<QWidget*>("abyssMenuControls");
    QVERIFY(bar && bar->isVisible());
    QList<QToolButton*> buttons;
    for (const char* name : {"abyssWalletMenuButton", "abyssToolsMenuButton", "abyssHelpMenuButton"}) {
        buttons << bar->findChild<QToolButton*>(name);
        QVERIFY(buttons.last());
    }
    // The stylesheet's shown-up background (#10263e), in the button's left padding.
    const auto shown_up = [](QToolButton* button) {
        const QImage image = button->grab().toImage();
        const QColor colour = image.pixelColor(int(3 * image.devicePixelRatio()), image.height() / 2);
        return qAbs(colour.red() - 0x10) <= 2 && qAbs(colour.green() - 0x26) <= 2 && qAbs(colour.blue() - 0x3e) <= 2;
    };
    const QPoint away = window.mapToGlobal(QPoint(900, 700));
    QStringList problems;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) problems << what;
    };
    MenuScript script;
    script.describe([&]() -> QString {
        return PointerState(&window) + QString(" open %1, focus %2")
            .arg(window.abyssMenuHover && window.abyssMenuHover->openButton() ? window.abyssMenuHover->openButton()->objectName() : QString("none"))
            .arg(QApplication::focusWidget() ? QApplication::focusWidget()->objectName() : QString("none"));
    });
    script.then("away", [&] { PointAt(&window, away); });
    script.then("click Tools", [&] {
        MenuScript::post([&] { QTest::mouseClick(buttons[1], Qt::LeftButton, Qt::NoModifier, buttons[1]->rect().center()); });
    });
    script.until("the Tools menu opens", [&] { return window.abyssToolsMenu->isVisible(); });
    script.then("Tools shown up, Wallet not", [&] {
        expect(shown_up(buttons[1]), "Tools not shown up with its menu open");
        expect(!shown_up(buttons[0]), "Wallet shown up with the Tools menu open");
    });
    script.then("close it", [&] { window.abyssToolsMenu->hide(); });
    script.until("the Tools menu closes", [&] { return !window.abyssToolsMenu->isVisible(); });
    // A closed popup hands the activation back on a desktop; the test
    // platform leaves the window inactive, where no hover is tracked.
    script.then("activate the window", [&] { QApplication::setActiveWindow(&window); });
    script.until("the window is active", [&] { return window.isActiveWindow(); });
    script.then("away again", [&] { PointAt(&window, away); });
    script.then("rest on Wallet", [&] { PointAt(&window, Centre(buttons[0])); });
    script.until("the Wallet menu opens", [&] { return window.abyssWalletMenu->isVisible(); });
    script.then("Wallet shown up, Tools and Help not", [&] {
        expect(shown_up(buttons[0]), "Wallet not shown up with its menu open");
        expect(!shown_up(buttons[1]), "Tools still shown up after its click");
        expect(!shown_up(buttons[2]), "Help shown up");
        expect(!buttons[1]->hasFocus(), "Tools kept the focus of its click");
    });
    // However a button has the keyboard focus (Tab, or the window's first
    // focus when it is activated), it keeps it while another button's menu
    // is open: the focus is a ring there, not the open menu's look.
    script.then("away, close the Wallet menu", [&] {
        PointAt(&window, away);
        window.abyssWalletMenu->hide();
    });
    script.until("the Wallet menu closes", [&] { return !window.abyssWalletMenu->isVisible(); });
    script.then("activate the window again", [&] { QApplication::setActiveWindow(&window); });
    script.until("the window is active again", [&] { return window.isActiveWindow(); });
    script.then("Tab to Help", [&] { buttons[2]->setFocus(Qt::TabFocusReason); });
    script.until("Help has the focus", [&] { return buttons[2]->hasFocus(); });
    script.then("rest on Wallet again", [&] { PointAt(&window, Centre(buttons[0])); });
    script.until("the Wallet menu opens again", [&] { return window.abyssWalletMenu->isVisible(); });
    script.then("Wallet shown up, the focused Help not", [&] {
        expect(shown_up(buttons[0]), "Wallet not shown up with its menu open again");
        expect(!shown_up(buttons[2]), "Help shown up by its keyboard focus");
    });
    const QString failure = script.run();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY2(problems.isEmpty(), qPrintable(problems.join("; ")));
    // Reached with Tab; a click does not focus them.
    for (QToolButton* button : buttons) QCOMPARE(button->focusPolicy(), Qt::TabFocus);
}

void AbyssTests::feeOutOfTheWholeBalance()
{
    // On both send pages the fee is added to the amount at first, whatever an older version saved. "Use available balance" takes it out of the amount, and only while the amount is that.
    // What the user checks stays. Clear and the next recipient start again.
    RestoreAppearance restore;
    QSettings().setValue("SubFeeFromAmount", true);
    const auto forget = interfaces::MakeHandler([] { QSettings().remove("SubFeeFromAmount"); });
    for (const char* theme : {"Abyss", "Light"}) {
        Theme(theme);
        WalletFixture fixture(m_node);
        // A payment of 5, ten blocks deep (its input is made up)
        const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
        const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
        const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
        WITH_LOCK(fixture.wallet->cs_wallet, fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash()));
        CMutableTransaction fund;
        fund.vin.emplace_back(COutPoint(uint256S("0700000000000000000000000000000000000000000000000000000000000000"), 0));
        fund.vout.emplace_back(5 * COIN, GetScriptForDestination(DecodeDestination(own.toStdString())));
        QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(fund)), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));
        for (const bool coinjoin : {false, true}) {
            SendCoinsDialog send(coinjoin);
            send.setClientModel(fixture.client.get());
            send.setModel(fixture.model.get());
            send.resize(1026, 850);
            send.show(); Settle();
            const auto last = [&send] { // the recipient that was added last
                SendCoinsEntry* entry{nullptr};
                for (auto* one : send.findChildren<SendCoinsEntry*>()) if (one->isVisible()) entry = one;
                return entry;
            };
            const auto box = [](SendCoinsEntry* entry) { return entry->findChild<QCheckBox*>("checkboxSubtractFeeFromAmount"); };
            auto* entry = last();
            auto* fee = box(entry);
            auto* amount = entry->findChild<BitcoinAmountField*>("payAmount");
            auto* line = amount->findChild<QLineEdit*>();
            const auto type = [&](CAmount value) {
                line->selectAll();
                QTest::keyClicks(line, BitcoinUnits::format(fixture.options->getDisplayUnit(), value, false, BitcoinUnits::SeparatorStyle::NEVER));
            };
            const auto use_all = [&] {
                // This wallet has no mixed coins for the button of the CoinJoin page: what it does with some
                if (coinjoin) entry->setWholeBalance(5 * COIN); else entry->findChild<QPushButton*>("useAvailableBalanceButton")->click();
            };
            QVERIFY(!fee->isChecked());
            type(COIN);
            QVERIFY(amount->value() == COIN && !fee->isChecked());
            use_all();
            QVERIFY(amount->value() == 5 * COIN && fee->isChecked());
            use_all();
            QVERIFY(amount->value() == 5 * COIN && fee->isChecked());
            type(4 * COIN);
            QVERIFY(amount->value() == 4 * COIN && !fee->isChecked());
            // By hand it stays as it was put, with another amount and with all
            fee->click();
            type(2 * COIN);
            QVERIFY(fee->isChecked());
            use_all();
            type(3 * COIN);
            QVERIFY(amount->value() == 3 * COIN && fee->isChecked());
            fee->click();
            type(4 * COIN);
            QVERIFY(!fee->isChecked());
            use_all();
            fee->click(); fee->click(); // off and on again
            type(3 * COIN);
            QVERIFY(fee->isChecked());
            send.findChild<QPushButton*>("addButton")->click(); Settle();
            QVERIFY(last() != entry && !box(last())->isChecked());
            box(last())->click();
            send.findChild<QPushButton*>("clearButton")->click(); Settle();
            QVERIFY(!box(last())->isChecked());
        }
    }
}

void AbyssTests::feeOutOfWhatOthersLeave()
{
    // The second of two recipients gets all that the first one leaves, with the fee out of it. If the first one gets another amount then, or is removed, it is not all of the money any more:
    // the fee is added again, and the amount stays. What the user checks stays.
    RestoreAppearance restore;
    for (const char* theme : {"Abyss", "Light"}) {
        Theme(theme);
        WalletFixture fixture(m_node);
        // A payment of 5, ten blocks deep (its input is made up)
        const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
        const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
        const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
        WITH_LOCK(fixture.wallet->cs_wallet, fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash()));
        CMutableTransaction fund;
        fund.vin.emplace_back(COutPoint(uint256S("0700000000000000000000000000000000000000000000000000000000000000"), 0));
        fund.vout.emplace_back(5 * COIN, GetScriptForDestination(DecodeDestination(own.toStdString())));
        QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(fund)), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));
        SendCoinsDialog send;
        send.setClientModel(fixture.client.get());
        send.setModel(fixture.model.get());
        send.resize(1026, 850);
        send.show(); Settle();
        const auto entries = [&send] {
            QList<SendCoinsEntry*> ret;
            for (auto* one : send.findChildren<SendCoinsEntry*>()) if (one->isVisible()) ret << one;
            return ret;
        };
        const auto box = [](SendCoinsEntry* entry) { return entry->findChild<QCheckBox*>("checkboxSubtractFeeFromAmount"); };
        const auto use_all = [](SendCoinsEntry* entry) { entry->findChild<QPushButton*>("useAvailableBalanceButton")->click(); };
        auto* first = entries().at(0);
        first->setAmount(COIN);
        send.findChild<QPushButton*>("addButton")->click(); Settle();
        QCOMPARE(entries().size(), 2);
        auto* second = entries().at(1);
        QVERIFY(first != second);
        use_all(second);
        QVERIFY(second->amount() == 4 * COIN && box(second)->isChecked() && !box(first)->isChecked());
        // Another recipient without an amount changes nothing, nor does the unit
        send.findChild<QPushButton*>("addButton")->click(); Settle();
        QVERIFY(entries().size() == 3 && box(second)->isChecked());
        fixture.options->setDisplayUnit(int{BitcoinUnits::mDASH});
        QVERIFY(second->amount() == 4 * COIN && box(second)->isChecked());
        fixture.options->setDisplayUnit(int{BitcoinUnits::DASH});
        first->setAmount(COIN / 2);
        QVERIFY(second->amount() == 4 * COIN && !box(second)->isChecked());
        use_all(second);
        QVERIFY(second->amount() == 9 * COIN / 2 && box(second)->isChecked());
        first->findChild<QToolButton*>("deleteButton")->click(); Settle();
        QVERIFY(second->amount() == 9 * COIN / 2 && !box(second)->isChecked());
        // By hand it stays as it was put
        auto* third = entries().last();
        QVERIFY(third != second);
        box(second)->click();
        third->setAmount(COIN / 2);
        QVERIFY(box(second)->isChecked());
        use_all(second);
        third->setAmount(COIN);
        QVERIFY(second->amount() == 9 * COIN / 2 && box(second)->isChecked());
        // The largest amount for so many others that their sum does not fit into a CAmount: once is enough
        if (std::string(theme) == "Abyss") continue;
        box(second)->click();
        use_all(second);
        QVERIFY(second->amount() == 4 * COIN && box(second)->isChecked());
        constexpr int many{190};
        static_assert(std::numeric_limits<CAmount>::max() / MAX_MONEY < many);
        for (int n{0}; n < many; ++n) send.addEntry()->setAmount(MAX_MONEY);
        QVERIFY(second->amount() == 4 * COIN && !box(second)->isChecked());
        use_all(second);
        QCOMPARE(second->amount(), CAmount{0});
    }
}

void AbyssTests::sendAmountRow()
{
    // U17, 2: in Abyss the recipient card's "Use available balance" button
    // stands in the amount's row, beside the field, and "Subtract fee from
    // amount" under them. A classic theme keeps the form's row.
    if (!GUIUtil::fontsLoaded()) QSKIP("Row geometry requires minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    SendCoinsDialog send;
    send.setModel(fixture.model.get());
    send.resize(1026, 850);
    send.show(); Settle();
    auto* entry = send.findChild<SendCoinsEntry*>();
    QVERIFY(entry);
    auto* amount = entry->findChild<BitcoinAmountField*>("payAmount");
    auto* available = entry->findChild<QPushButton*>("useAvailableBalanceButton");
    auto* subtract = entry->findChild<QCheckBox*>("checkboxSubtractFeeFromAmount");
    auto* row = entry->findChild<QHBoxLayout*>("horizontalLayoutAmount");
    QVERIFY(amount && available && subtract && row);
    const auto in_entry = [&](QWidget* widget) { return QRect(widget->mapTo(entry, QPoint()), widget->size()); };
    const auto state = [&] {
        const QRect a = in_entry(amount), b = in_entry(available), c = in_entry(subtract);
        return QString("amount %1,%2 %3x%4 button %5,%6 %7x%8 check box %9,%10")
            .arg(a.x()).arg(a.y()).arg(a.width()).arg(a.height()).arg(b.x()).arg(b.y()).arg(b.width()).arg(b.height()).arg(c.x()).arg(c.y());
    };
    const auto abyss_row = [&] {
        const QRect a = in_entry(amount), b = in_entry(available), c = in_entry(subtract);
        return available->isVisible() && b.left() > a.right() &&
               qAbs(b.center().y() - a.center().y()) <= 1 && c.top() > std::max(a.bottom(), b.bottom());
    };
    QVERIFY2(abyss_row(), qPrintable(state()));
    // Tab goes as the row reads: from the amount field (through its own
    // widgets) to the button, then to the check box, wherever the button
    // stands (review r1, R2).
    QApplication::setActiveWindow(&send);
    Settle();
    QVERIFY(send.isActiveWindow());
    const auto tab_path = [&]() -> QString {
        amount->setFocus(Qt::TabFocusReason);
        Settle();
        QWidget* reached = QApplication::focusWidget();
        for (int step = 0; step < 4 && reached && (reached == amount || amount->isAncestorOf(reached)); ++step) {
            QTest::keyClick(reached, Qt::Key_Tab);
            Settle();
            reached = QApplication::focusWidget();
        }
        if (reached != available) return QString("after the amount: %1").arg(reached ? reached->objectName() : QString("none"));
        QTest::keyClick(reached, Qt::Key_Tab);
        Settle();
        reached = QApplication::focusWidget();
        if (reached != subtract) return QString("after the button: %1").arg(reached ? reached->objectName() : QString("none"));
        return QString();
    };
    QString tabbed = tab_path();
    QVERIFY2(tabbed.isEmpty(), qPrintable(tabbed + "; " + state()));
    // A right-to-left layout mirrors the row: the button to the field's left (review r1, R6).
    entry->setLayoutDirection(Qt::RightToLeft);
    Settle();
    {
        const QRect a = in_entry(amount), b = in_entry(available);
        QVERIFY2(b.right() < a.left() && qAbs(b.center().y() - a.center().y()) <= 1, qPrintable(state()));
    }
    entry->setLayoutDirection(Qt::LeftToRight);
    Settle();
    QVERIFY2(abyss_row(), qPrintable(state()));
    // Where the two do not fit side by side, the button stands under the
    // field, from its left edge, and the check box under both: the card asks
    // no more width for the row than the wider of the two, and the column
    // does not scroll across.
    auto* fields_scroll = send.findChild<QScrollArea*>("abyssSendFieldsScroll");
    QVERIFY(fields_scroll);
    const auto abyss_wrapped = [&] {
        const QRect a = in_entry(amount), b = in_entry(available), c = in_entry(subtract);
        return available->isVisible() && b.left() == a.left() && b.top() > a.bottom() && c.top() > b.bottom();
    };
    send.resize(704, 740); Settle();
    QVERIFY2(abyss_wrapped(), qPrintable(state()));
    QCOMPARE(fields_scroll->horizontalScrollBar()->maximum(), 0);
    tabbed = tab_path();
    QVERIFY2(tabbed.isEmpty(), qPrintable(tabbed + "; " + state()));
    send.resize(1026, 850); Settle();
    QVERIFY2(abyss_row(), qPrintable(state()));
    Theme("Light"); Settle();
    QVERIFY2(row->indexOf(amount) >= 0 && row->indexOf(amount) < row->indexOf(subtract) && row->indexOf(subtract) < row->indexOf(available),
             qPrintable(QString("the form's row: amount %1, check box %2, button %3").arg(row->indexOf(amount)).arg(row->indexOf(subtract)).arg(row->indexOf(available))));
    Theme("Abyss"); Settle();
    QVERIFY2(abyss_row(), qPrintable(state()));
}

void AbyssTests::sendRecommendedFee()
{
    // U17, 3: the Send page shows no fee chooser in Abyss, and Abyss pays the
    // recommended fee at the wallet's confirmation target (owner decision,
    // 2026-11-18), whatever the chooser holds. The chooser's settings are not
    // touched: a classic theme shows it again and pays as it says. Prepared on
    // a funded wallet, the transaction pays that fee for its size, and the
    // confirmation says so; the selected inputs' figures follow a theme
    // switch; neither a switch nor the smart fee label's refresh (each block)
    // leaves the page's coin control, which the Inputs dialog estimates with,
    // without the rate the theme pays; and the page closed in Abyss saves the
    // chooser as it was (review r1, R1 and R3). The Inputs dialog counts with
    // its own page's recipients, whichever page refreshed last, and a switch
    // leaves the selection as it is (review r2, R8 and R9). Nothing is
    // broadcast.
    RestoreAppearance restore;
    Theme("Light");
    WalletFixture fixture(m_node);
    // A coin of its own, ten blocks deep: 10 to an address of the wallet (its
    // own input is made up; nothing checks it, and nothing is broadcast).
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
    QVERIFY(tip && tip->nHeight > 20);
    {
        LOCK(fixture.wallet->cs_wallet);
        fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
    QVERIFY(deep);
    CMutableTransaction fund;
    fund.vin.emplace_back(COutPoint(uint256S("0700000000000000000000000000000000000000000000000000000000000000"), 0));
    fund.vout.emplace_back(10 * COIN, GetScriptForDestination(DecodeDestination(own.toStdString())));
    const CTransactionRef fund_tx = MakeTransactionRef(std::move(fund));
    QVERIFY(fixture.wallet->AddToWallet(fund_tx, CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));
    const COutPoint coin(fund_tx->GetHash(), 0);
    const QString payee = QString::fromStdString(EncodeDestination(PKHash(fixture.chain.coinbaseKey.GetPubKey())));
    const int wallet_target = int(fixture.model->wallet().getConfirmTarget());
    const int unit = fixture.model->getOptionsModel()->getDisplayUnit();
    const CFeeRate custom(2000);
    // The fee the wallet asks for `size` bytes at a custom rate or at a confirmation target.
    const auto wallet_fee = [&](unsigned int size, std::optional<CFeeRate> rate, int conf_target) {
        CCoinControl control;
        control.m_feerate = rate;
        control.m_confirm_target = conf_target;
        return fixture.model->wallet().getMinimumFee(size, control, nullptr, nullptr);
    };
    // A transaction's fee is the rate's for the size the wallet counted: its
    // inputs with dummy signatures (CalculateMaximumSignedTxSize), which the
    // signed ones can undercut by a few bytes (review r2, R10).
    const auto pays = [&](CAmount paid, const CTransactionRef& tx, std::optional<CFeeRate> rate, int conf_target) {
        const int64_t size = WITH_LOCK(fixture.wallet->cs_wallet, return CalculateMaximumSignedTxSize(*tx, fixture.wallet.get()));
        return size > 0 && paid == wallet_fee(static_cast<unsigned int>(size), rate, conf_target);
    };
    {
        SendCoinsDialog send;
        send.setModel(fixture.model.get());
        send.resize(1026, 850);
        send.show(); Settle();
        auto* fee = send.findChild<QFrame*>("frameFee");
        auto* custom_radio = send.findChild<QRadioButton*>("radioCustomFee");
        auto* custom_fee = send.findChild<BitcoinAmountField*>("customFee");
        auto* target = send.findChild<QComboBox*>("confTargetSelector");
        auto* entry = send.findChild<SendCoinsEntry*>();
        auto* input_fee = send.findChild<QLabel*>("labelCoinControlFee");
        QVERIFY(fee && custom_radio && custom_fee && target && entry && input_fee);
        QVERIFY(fee->isVisible());
        send.findChild<QPushButton*>("buttonChooseFee")->click(); Settle();
        custom_radio->click();
        custom_fee->setValue(custom.GetFeePerK());
        target->setCurrentIndex(target->count() - 1);
        Settle();
        const int classic_target = getConfTargetForIndex(target->currentIndex());
        QVERIFY(classic_target != wallet_target);
        // An input chosen in the Inputs dialog, and a payment.
        QVERIFY(QMetaObject::invokeMethod(&send, "coinControlFeatureChanged", Q_ARG(bool, true)));
        send.m_coin_control->Select(coin);
        entry->setValue(SendCoinsRecipient(payee, QString(), COIN, QString()));
        QVERIFY(QMetaObject::invokeMethod(&send, "coinControlUpdateLabels"));
        Settle();
        const QString classic_input_fee = input_fee->text();
        QVERIFY(send.m_coin_control->m_feerate && *send.m_coin_control->m_feerate == custom);
        // The smart fee label's refresh (each new block) estimates on a copy.
        send.updateSmartFeeLabel();
        QVERIFY(send.m_coin_control->m_feerate && *send.m_coin_control->m_feerate == custom);
        // Prepared in a classic theme: the custom rate, and the confirmation says so.
        const auto prepare = [&](QString& question) {
            QString informative, detailed;
            return send.PrepareSendText(question, informative, detailed);
        };
        QString classic_question;
        QVERIFY(prepare(classic_question));
        const CAmount classic_paid = send.m_current_transaction->getTransactionFee();
        const unsigned int classic_size = send.m_current_transaction->getTransactionSize();
        QVERIFY2(pays(classic_paid, send.m_current_transaction->getWtx(), custom, classic_target),
                 qPrintable(QString("paid %1 for %2 bytes").arg(classic_paid).arg(classic_size)));
        QVERIFY2(classic_question.contains(BitcoinUnits::formatHtmlWithUnit(unit, classic_paid)), qPrintable(classic_question));

        Theme("Abyss"); Settle();
        QVERIFY(!fee->isVisible());
        // After the switch alone: the coin control the Inputs dialog takes,
        // and the inputs' figures, are the recommended fee's.
        QVERIFY(!send.m_coin_control->m_feerate);
        QVERIFY(send.m_coin_control->m_confirm_target);
        QCOMPARE(int(*send.m_coin_control->m_confirm_target), wallet_target);
        QVERIFY2(input_fee->text() != classic_input_fee, qPrintable(input_fee->text()));
        auto* rate = send.findChild<QLabel*>("abyssFeeRate");
        QVERIFY(rate);
        QCOMPARE(rate->text(), send.findChild<QLabel*>("labelSmartFee")->text());
        // Prepared in Abyss: the recommended fee at the wallet's target, not the custom rate.
        QString abyss_question;
        QVERIFY(prepare(abyss_question));
        const CAmount abyss_paid = send.m_current_transaction->getTransactionFee();
        const unsigned int abyss_size = send.m_current_transaction->getTransactionSize();
        QVERIFY2(pays(abyss_paid, send.m_current_transaction->getWtx(), std::nullopt, wallet_target),
                 qPrintable(QString("paid %1 for %2 bytes").arg(abyss_paid).arg(abyss_size)));
        QVERIFY2(!pays(abyss_paid, send.m_current_transaction->getWtx(), custom, wallet_target), qPrintable(QString("paid %1, the custom rate's").arg(abyss_paid)));
        QVERIFY2(abyss_question.contains(BitcoinUnits::formatHtmlWithUnit(unit, abyss_paid)), qPrintable(abyss_question));
        // Nothing of the chooser changed.
        QVERIFY(custom_radio->isChecked());
        QCOMPARE(custom_fee->value(), custom.GetFeePerK());
        QCOMPARE(target->currentIndex(), target->count() - 1);

        // Back in the classic theme (as a cancelled Appearance preview leaves
        // it): the custom rate and its figures again.
        Theme("Light"); Settle();
        QVERIFY(fee->isVisible());
        QVERIFY(send.m_coin_control->m_feerate && *send.m_coin_control->m_feerate == custom);
        QCOMPARE(int(*send.m_coin_control->m_confirm_target), classic_target);
        QCOMPARE(input_fee->text(), classic_input_fee);

        // The Inputs dialog counts with its own page's recipients (review r2
        // and r3, R8): the wallet's other Send page (the CoinJoin page is
        // one, with an empty form) refreshing last, as on a unit switch,
        // leaves this page's dialog this page's payment when it opens; while
        // it is open, the other page's style refresh (a theme switch, or the
        // -debug-ui stylesheet reload) leaves the payment as it is.
        // The other page pays 2 with the fee subtracted, this one 1 without.
        {
            SendCoinsDialog other;
            other.setModel(fixture.model.get());
            auto* other_entry = other.findChild<SendCoinsEntry*>();
            auto* other_subtract = other.findChild<QCheckBox*>("checkboxSubtractFeeFromAmount");
            QVERIFY(other_entry && other_subtract);
            other_entry->setValue(SendCoinsRecipient(payee, QString(), 2 * COIN, QString()));
            other_subtract->setChecked(true);
            QVERIFY(QMetaObject::invokeMethod(&other, "coinControlUpdateLabels"));
            QCOMPARE(CoinControlDialog::payAmounts, QList<CAmount>{2 * COIN});
            QVERIFY(CoinControlDialog::fSubtractFeeFromAmount);
            // Read once the dialog is up in its own loop (a timer firing
            // earlier, while it is built, would leave exec() waiting); after
            // the other page's style refresh the input is selected again with
            // the dialog's own button, and the dialog shows its change anew.
            QList<CAmount> opened{-1}, restyled{-1};
            bool opened_subtract{true}, restyled_subtract{true}, measures_rows{false};
            QString change_opened, change_reselected;
            QTimer closer;
            closer.setInterval(10);
            QObject::connect(&closer, &QTimer::timeout, &send, [&] {
                auto* dialog = qobject_cast<CoinControlDialog*>(QApplication::activeModalWidget());
                if (!dialog || !dialog->isVisible()) return;
                closer.stop();
                auto* change = dialog->findChild<QLabel*>("labelCoinControlChange");
                auto* select_all = dialog->findChild<QPushButton*>("pushButtonSelectAll");
                if (change && select_all) {
                    opened = CoinControlDialog::payAmounts;
                    opened_subtract = CoinControlDialog::fSubtractFeeFromAmount;
                    change_opened = change->text();
                    QEvent style_change(QEvent::StyleChange);
                    QApplication::sendEvent(&other, &style_change);
                    restyled = CoinControlDialog::payAmounts;
                    restyled_subtract = CoinControlDialog::fSubtractFeeFromAmount;
                    select_all->click(); // unselects
                    select_all->click(); // selects again
                    change_reselected = change->text();
                    auto* coins = dialog->findChild<QTreeWidget*>("treeWidget");
                    measures_rows = coins && !coins->uniformRowHeights();
                }
                dialog->reject();
            });
            closer.start();
            QVERIFY(QMetaObject::invokeMethod(&send, "coinControlButtonClicked"));
            closer.stop();
            QCOMPARE(opened, QList<CAmount>{COIN});
            QVERIFY(!opened_subtract);
            QCOMPARE(restyled, QList<CAmount>{COIN});
            QVERIFY(!restyled_subtract);
            QVERIFY(!change_opened.isEmpty());
            QCOMPARE(change_reselected, change_opened);
            QVERIFY(measures_rows); // again: a label can make its row higher
        }

        // A switch leaves the selection as it is (review r2, R9): the selected
        // coin, spent elsewhere meanwhile, stays selected through the switch,
        // with no warning; the user's next change unselects it and warns, as
        // on the base. A warning box is noted and closed. Closed in Abyss.
        CMutableTransaction elsewhere;
        elsewhere.vin.emplace_back(coin);
        elsewhere.vout.emplace_back(9 * COIN, GetScriptForDestination(DecodeDestination(payee.toStdString())));
        QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(elsewhere)),
                                            CWalletTx::Confirmation(CWalletTx::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 2)));
        QStringList warnings;
        QTimer boxes;
        boxes.setInterval(10);
        QObject::connect(&boxes, &QTimer::timeout, &send, [&] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box || !box->isVisible()) return;
            warnings << box->text();
            box->done(QMessageBox::Ok);
        });
        boxes.start();
        Theme("Abyss"); Settle();
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("; ")));
        QVERIFY(send.m_coin_control->IsSelected(coin));
        QVERIFY(QMetaObject::invokeMethod(&send, "coinControlUpdateLabels"));
        QVERIFY(!send.m_coin_control->IsSelected(coin));
        QCOMPARE(warnings.size(), 1);
        boxes.stop();
    }
    // Opened again in a classic theme: the chooser as it was set.
    Theme("Light");
    SendCoinsDialog again;
    again.setModel(fixture.model.get());
    again.show(); Settle();
    auto* again_target = again.findChild<QComboBox*>("confTargetSelector");
    QVERIFY(again_target);
    QVERIFY(again.findChild<QRadioButton*>("radioCustomFee")->isChecked());
    QCOMPARE(again.findChild<BitcoinAmountField*>("customFee")->value(), custom.GetFeePerK());
    QCOMPARE(again_target->currentIndex(), again_target->count() - 1);
}

void AbyssTests::paymentPages()
{
    if (!GUIUtil::fontsLoaded()) QSKIP("Payment layout needs minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    const int flash = QApplication::cursorFlashTime();
    QApplication::setCursorFlashTime(0);
    const auto restore_flash = interfaces::MakeHandler([flash] { QApplication::setCursorFlashTime(flash); });
    WalletFixture fixture(m_node);
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    for (const char* classic : {"Light", "Dark", "Traditional"}) {
        Theme(classic);
        SendCoinsDialog send;
        send.setModel(fixture.model.get());
        ReceiveCoinsDialog receive;
        receive.setModel(fixture.model.get());
        send.resize(1280, 850); receive.resize(1280, 850);
        send.show(); receive.show(); Settle();
        // The unchanged r12 selectable balance has a first-switch font-cache
        // difference in Traditional. Warm it once, then compare the entire page.
        if (QString(classic) == "Traditional") {
            Theme("Abyss"); Theme(classic); Settle();
        }
        const QImage original_send = send.grab().toImage();
        const QImage original_receive = receive.grab().toImage();
        QPointer<QWidget> original_receive_focus = receive.focusWidget();
        auto* actions = send.findChild<QHBoxLayout*>("horizontalLayout");
        QVERIFY(actions);
        const int original_action_count = actions->count();
        auto* send_button = send.findChild<QPushButton*>("sendButton");
        auto* clear_button = send.findChild<QPushButton*>("clearButton");
        auto* receive_button = receive.findChild<QPushButton*>("receiveButton");
        QVERIFY(send_button && clear_button && receive_button);
        Theme("Abyss"); Settle();
        auto* summary = send.findChild<QFrame*>("abyssSendSummary");
        auto* amount = send.findChild<QLabel*>("abyssEnteredAmount");
        auto* count = send.findChild<QLabel*>("abyssRecipientCount");
        auto* rate = send.findChild<QLabel*>("abyssFeeRate");
        QVERIFY(summary && amount && count && rate && summary->isVisible());
        QCOMPARE(send.findChild<QPushButton*>("sendButton"), send_button);
        QCOMPARE(receive.findChild<QPushButton*>("receiveButton"), receive_button);
        // Abyss folds the request form behind the address card's link: open it to lay it out.
        auto* request_toggle = receive.findChild<QPushButton*>("abyssReceiveRequestToggle");
        QVERIFY(request_toggle);
        request_toggle->click(); Settle();
        QVERIFY(receive.findChild<QFrame*>("frame2")->isVisible());
        // The link hands the focus to the form; the classic comparisons want it where it was.
        if (original_receive_focus) original_receive_focus->setFocus(Qt::OtherFocusReason);
        else if (QWidget* focused = receive.focusWidget()) focused->clearFocus();
        Settle();
        QCOMPARE(count->text(), QString("1"));
        QCOMPARE(rate->text(), send.findChild<QLabel*>("labelFeeMinimized")->text());
        for (int width : {704, 1026}) {
            send.resize(width, 740); receive.resize(width, 740); Settle();
            QCOMPARE(send.width(), width);
            QCOMPARE(receive.width(), width);
            const QRect action = OnPage(send, send_button);
            QVERIFY(send.rect().contains(action));
            auto* fields_scroll = send.findChild<QScrollArea*>("abyssSendFieldsScroll");
            QVERIFY(fields_scroll);
            QVERIFY(OnPage(send, summary).left() > OnPage(send, fields_scroll).right());
            QCOMPARE(fields_scroll->horizontalScrollBar()->maximum(), 0);
            auto* label = receive.findChild<QLineEdit*>("reqLabel");
            auto* field = receive.findChild<QLabel*>("label_2");
            QVERIFY(label && field && OnPage(receive, field).bottom() < OnPage(receive, label).top());
            // The whole address on its one line, and the whole card on the page.
            auto* address = receive.findChild<QLabel*>("abyssReceiveAddress");
            auto* address_card = receive.findChild<QFrame*>("abyssReceiveCard");
            QVERIFY(address && address_card);
            QVERIFY2(AmountFits(address), qPrintable(QString("%1: %2 in %3").arg(width).arg(address->text()).arg(address->width())));
            QVERIFY2(receive.rect().contains(OnPage(receive, address_card)), qPrintable(QString::number(width)));
            if (!output.isEmpty() && QString(classic) == "Light") {
                QVERIFY(QDir().mkpath(output));
                QVERIFY(send.grab().save(QDir(output).filePath(QString("Abyss-send-stage2-%1.png").arg(width))));
                QVERIFY(receive.grab().save(QDir(output).filePath(QString("Abyss-receive-stage2-%1.png").arg(width))));
            }
        }
        Theme(classic);
        send.resize(1280, 850); receive.resize(1280, 850); Settle();
        QVERIFY(!summary->isVisible());
        QCOMPARE(send.grab().toImage(), original_send);
        QCOMPARE(receive.grab().toImage(), original_receive);
        QCOMPARE(send.findChild<QPushButton*>("clearButton"), clear_button);
        Theme("Abyss"); Theme(classic); Settle();
        QCOMPARE(actions->count(), original_action_count);
        QCOMPARE(actions->itemAt(0)->widget(), send_button);
        QCOMPARE(actions->itemAt(1)->widget(), clear_button);
        QCOMPARE(actions->itemAt(2)->widget(), send.findChild<QPushButton*>("addButton"));
        QCOMPARE(send.grab().toImage(), original_send);
        QCOMPARE(receive.grab().toImage(), original_receive);

        Theme("Abyss"); Settle();
        send.activateWindow(); Settle();
        auto* address = send.findChild<QLineEdit*>("payTo");
        auto* recipient_label = send.findChild<QLineEdit*>("addAsLabel");
        QVERIFY(address && recipient_label);
        address->setFocus(); Settle();
        QTest::keyClick(address, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), recipient_label);
        Theme(classic); Theme("Abyss"); Settle();
        QCOMPARE(QApplication::focusWidget(), recipient_label);
        send.hide();
        Theme(classic); Theme("Abyss"); Settle();
        QCOMPARE(send.focusWidget(), recipient_label);
        send.show(); QApplication::setActiveWindow(&send); Settle();
        QCOMPARE(QApplication::focusWidget(), recipient_label);
        auto* first = send.findChild<SendCoinsEntry*>();
        QVERIFY(first);
        first->setAmount(125000000);
        const auto format = [&](CAmount value) {
            return BitcoinUnits::formatWithUnit(fixture.options->getDisplayUnit(), value);
        };
        QCOMPARE(amount->text(), format(125000000));
        send.findChild<QPushButton*>("addButton")->click(); Settle();
        QCOMPARE(count->text(), QString("2"));
        auto entries = send.findChildren<SendCoinsEntry*>();
        QCOMPARE(entries.size(), 2);
        auto* second = entries.at(0) == first ? entries.at(1) : entries.at(0);
        second->setAmount(50000000);
        QCOMPARE(amount->text(), format(175000000));
        second->findChild<QToolButton*>("deleteButton")->click(); Settle();
        QCOMPARE(count->text(), QString("1"));
        QCOMPARE(amount->text(), format(125000000));
        // No fee chooser in Abyss (U17, sendRecommendedFee).
        QVERIFY(!send.findChild<QFrame*>("frameFee")->isVisible());
        send.resize(704, 1000); Settle();
        QCOMPARE(send.width(), 704);
        QVERIFY(QMetaObject::invokeMethod(&send, "coinControlFeatureChanged", Q_ARG(bool, true)));
        Settle();
        QCOMPARE(send.width(), 704);
        QVERIFY(send.findChild<QFrame*>("frameCoinControl")->isVisible());
        QCOMPARE(send.findChild<QScrollArea*>("abyssSendFieldsScroll")->horizontalScrollBar()->maximum(), 0);
        if (!output.isEmpty() && QString(classic) == "Light") {
            QVERIFY(send.grab().save(QDir(output).filePath("Abyss-send-stage2-expanded.png")));
        }
        clear_button->click(); Settle();
        QCOMPARE(count->text(), QString("1"));
        QCOMPARE(amount->text(), format(0));
        auto* request_label = receive.findChild<QLineEdit*>("reqLabel");
        request_label->setText("Sample");
        receive.findChild<QPushButton*>("clearButton")->click();
        QVERIFY(request_label->text().isEmpty());
        // Rendering/reparenting must not enable wallet actions as a side effect.
        const bool enabled = receive_button->isEnabled();
        Theme(classic); Theme("Abyss"); Settle();
        QCOMPARE(receive_button->isEnabled(), enabled);
        if (QString(classic) == "Light") {
            // Invalid input must stop before unlock/transaction preparation and
            // reveal an off-screen recipient using the actual Send connection.
            SendCoinsDialog invalid;
            invalid.setModel(fixture.model.get());
            invalid.resize(704, 740); invalid.show(); Settle();
            auto* valid_entry = invalid.findChild<SendCoinsEntry*>();
            QVERIFY(valid_entry);
            valid_entry->setAddress(QString::fromStdString(EncodeDestination(PKHash(fixture.chain.coinbaseKey.GetPubKey()))));
            valid_entry->setAmount(100000000);
            auto* middle_entry = invalid.addEntry();
            middle_entry->setAddress(QString::fromStdString(EncodeDestination(PKHash(fixture.chain.coinbaseKey.GetPubKey()))));
            middle_entry->setAmount(100000000);
            QVERIFY(valid_entry->validate(fixture.node));
            QVERIFY(middle_entry->validate(fixture.node));
            auto* bad_entry = invalid.addEntry();
            bad_entry->setAmount(100000000);
            auto* bad_address = bad_entry->findChild<QLineEdit*>("payTo");
            auto* scroller = invalid.findChild<QScrollArea*>("abyssSendFieldsScroll");
            QVERIFY(bad_address && scroller); Settle();
            QVERIFY(!bad_address->visibleRegion().isEmpty());
            scroller->verticalScrollBar()->setValue(0); Settle();
            QVERIFY(bad_address->visibleRegion().isEmpty());
            QSignalSpy sent(&invalid, &SendCoinsDialog::coinsSent);
            auto* invalid_send = invalid.findChild<QPushButton*>("sendButton");
            QVERIFY(invalid_send && invalid_send->isEnabled());
            QSignalSpy clicked(invalid_send, &QPushButton::clicked);
            invalid_send->click(); Settle();
            QCOMPARE(clicked.count(), 1);
            QCOMPARE(sent.count(), 0);
            QVERIFY(!bad_address->visibleRegion().isEmpty());
        }
        auto* custom_radio = send.findChild<QRadioButton*>("radioCustomFee");
        auto* smart_radio = send.findChild<QRadioButton*>("radioSmartFee");
        auto* custom_fee = send.findChild<BitcoinAmountField*>("customFee");
        QVERIFY(custom_radio && smart_radio && custom_fee);
        // Abyss pays the recommended fee, whatever the hidden chooser holds (U17).
        custom_radio->click(); custom_fee->setValue(2000); Settle();
        QCOMPARE(rate->text(), send.findChild<QLabel*>("labelSmartFee")->text());
        smart_radio->click(); Settle();
        QCOMPARE(rate->text(), send.findChild<QLabel*>("labelSmartFee")->text());

        const int scale = GUIUtil::getFontScale();
        GUIUtil::setFontScale(25); GUIUtil::updateFonts();
        send.resize(1026, 850); receive.resize(1026, 850); Settle();
        QCOMPARE(send.width(), 1026);
        QCOMPARE(receive.width(), 1026);
        QVERIFY(send.rect().contains(OnPage(send, send_button)));
        auto* fields_scroll = send.findChild<QScrollArea*>("abyssSendFieldsScroll");
        QCOMPARE(fields_scroll->horizontalScrollBar()->maximum(), 0);
        auto* available = send.findChild<QPushButton*>("useAvailableBalanceButton");
        QVERIFY(available);
        fields_scroll->ensureWidgetVisible(available); Settle();
        QVERIFY(available->visibleRegion().contains(available->rect()));
        auto* scaled_address = receive.findChild<QLabel*>("abyssReceiveAddress");
        QVERIFY(scaled_address && AmountFits(scaled_address));
        QVERIFY(receive.rect().contains(OnPage(receive, receive.findChild<QFrame*>("abyssReceiveCard"))));
        if (!output.isEmpty() && QString(classic) == "Light") {
            QVERIFY(send.grab().save(QDir(output).filePath("Abyss-send-stage2-font25.png")));
            QVERIFY(receive.grab().save(QDir(output).filePath("Abyss-receive-stage2-font25.png")));
        }
        GUIUtil::setFontScale(scale); GUIUtil::updateFonts();
        QPointer<QHBoxLayout> detached_actions;
        Theme(classic);
        {
            SendCoinsDialog cleanup;
            cleanup.setModel(fixture.model.get());
            detached_actions = cleanup.findChild<QHBoxLayout*>("horizontalLayout");
            QVERIFY(detached_actions);
            Theme("Abyss"); Settle();
            QVERIFY(detached_actions);
        }
        QVERIFY(detached_actions.isNull());
    }
}

void AbyssTests::paymentSummaryLifecycle()
{
    RestoreAppearance restore;
    Theme("Abyss");
    // No model/show is needed to describe one empty recipient. A real page
    // is also constructed before it is selected in the wallet's stack.
    QSettings settings;
    const QVariant previous_change = settings.value("sCustomChangeAddress");
    {
        SendCoinsDialog send;
        auto* count = send.findChild<QLabel*>("abyssRecipientCount");
        auto* amount = send.findChild<QLabel*>("abyssEnteredAmount");
        QVERIFY(count && amount);
        QCOMPARE(count->text(), QString("1"));
        auto* entry = send.findChild<SendCoinsEntry*>();
        QVERIFY(entry);
        entry->setAmount(125000000);
        QCOMPARE(amount->text(), BitcoinUnits::formatWithUnit(BitcoinUnits::DASH, 125000000));
        send.addEntry();
        QCOMPARE(count->text(), QString("2"));
        send.clear();
        QCOMPARE(count->text(), QString("1"));
        QCOMPARE(amount->text(), BitcoinUnits::formatWithUnit(BitcoinUnits::DASH, 0));
    }
    // A model-less preview must not persist a custom change address.
    QCOMPARE(settings.value("sCustomChangeAddress"), previous_change);
}

// The change address of ordinary payments that the user keeps is the last one that was set, whatever the page for mixed coins was opened with.
void AbyssTests::keptChangeAddress()
{
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node, /*dummy_database=*/true);
    QSettings settings;
    const auto put_back = interfaces::MakeHandler([change = settings.value("sCustomChangeAddress"), keep = settings.value("fKeepChangeAddress")] {
        for (const auto& [key, value] : {std::make_pair("sCustomChangeAddress", change), std::make_pair("fKeepChangeAddress", keep)}) {
            if (value.isValid()) QSettings().setValue(key, value); else QSettings().remove(key);
        }
    });
    const auto address = [&] { // of the wallet: the page asks about another one
        CKey key;
        key.MakeNewKey(true);
        LegacyScriptPubKeyMan* spk_man = fixture.wallet->GetLegacyScriptPubKeyMan();
        LOCK2(fixture.wallet->cs_wallet, spk_man->cs_KeyStore);
        assert(spk_man->AddKeyPubKey(key, key.GetPubKey()));
        return QString::fromStdString(EncodeDestination(PKHash(key.GetPubKey())));
    };
    const QString before{address()}, after{address()};
    settings.setValue("sCustomChangeAddress", before);
    QVERIFY(fixture.options->setData(fixture.options->index(OptionsModel::KeepChangeAddress, 0), true));
    // Made and gone in the order of the wallet's own pages
    auto ordinary = std::make_unique<SendCoinsDialog>();
    auto mixed = std::make_unique<SendCoinsDialog>(/*fCoinJoin=*/true);
    for (auto* page : {ordinary.get(), mixed.get()}) {
        page->setModel(fixture.model.get());
        QCOMPARE(page->findChild<QLineEdit*>("lineEditCoinControlChange")->text(), before);
    }
    ordinary->findChild<QLineEdit*>("lineEditCoinControlChange")->setText(after);
    ordinary.reset();
    QCOMPARE(settings.value("sCustomChangeAddress").toString(), after);
    mixed.reset();
    QCOMPARE(settings.value("sCustomChangeAddress").toString(), after);
    // Set back while its settings are still here
    QVERIFY(fixture.options->setData(fixture.options->index(OptionsModel::KeepChangeAddress, 0), false));
}

// The options open on the page that was asked for, as by a click on the proxy's icon, also where the wallet is off and its two pages are not there.
void AbyssTests::optionsOpenOnTheirPage()
{
    if (!GUIUtil::fontsLoaded()) QSKIP("The options dialog needs the application fonts; run minimal:enable_fonts");
    RestoreAppearance restore;
    Theme("Abyss");
    const std::vector<std::pair<OptionsDialog::Tab, const char*>> tabs{{OptionsDialog::TAB_MAIN, "pageMain"}, {OptionsDialog::TAB_WALLET, "pageWallet"},
                                                                       {OptionsDialog::TAB_COINJOIN, "pageCoinJoin"}, {OptionsDialog::TAB_NETWORK, "pageNetwork"},
                                                                       {OptionsDialog::TAB_DISPLAY, "pageDisplay"}, {OptionsDialog::TAB_APPEARANCE, "pageAppearance"}};
    for (const bool wallet : {true, false}) {
        QWidget owner; // the dialog gives it two validators to keep
        OptionsDialog dialog(&owner, /*enableWallet=*/wallet);
        auto* pages = dialog.findChild<QStackedWidget*>("stackedWidgetOptions");
        QVERIFY(pages != nullptr);
        QString shown{"pageMain"};
        for (const auto& [tab, page] : tabs) {
            dialog.setCurrentTab(tab);
            if (wallet || (tab != OptionsDialog::TAB_WALLET && tab != OptionsDialog::TAB_COINJOIN)) shown = page;
            QCOMPARE(pages->currentWidget()->objectName(), shown);
        }
    }
}

void AbyssTests::networkModelLifecycle()
{
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    ClientModel replacement(fixture.node, fixture.options.get());
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    auto* peers = page.findChild<QWidget*>("networkPeers");
    QVERIFY(peers);
    auto* value = peers->findChild<QLabel*>("networkValue");
    QVERIFY(value);
    QSignalSpy other_receiver(fixture.client.get(), &ClientModel::numConnectionsChanged);
    fixture.client->numConnectionsChanged(11);
    QCOMPARE(value->text(), QString("11"));
    page.setClientModel(&replacement);
    replacement.numConnectionsChanged(23);
    QCOMPARE(value->text(), QString("23"));
    // Disconnect this page's subscriptions, not the sender's other listeners.
    fixture.client->numConnectionsChanged(777);
    QCOMPARE(other_receiver.count(), 2);
    QCOMPARE(value->text(), QString("23"));
    QVERIFY(QMetaObject::invokeMethod(&replacement, "masternodeListChanged", Qt::QueuedConnection));
    page.setClientModel(nullptr);
    fixture.client->masternodeListChanged();
    replacement.masternodeListChanged();
    replacement.numConnectionsChanged(99);
    Settle();
    QCOMPARE(value->text(), QString("23"));
    page.setClientModel(&replacement);
    replacement.numConnectionsChanged(31);
    QCOMPARE(value->text(), QString("31"));
}

void AbyssTests::emptyStates()
{
    RestoreAppearance restore;
    // Pixel comparisons must not depend on a line edit's cursor blink phase.
    const int flash = QApplication::cursorFlashTime();
    QApplication::setCursorFlashTime(0);
    const auto restore_flash = interfaces::MakeHandler([flash] { QApplication::setCursorFlashTime(flash); });
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto capture = [&](QWidget& widget, const char* name) {
        if (output.isEmpty()) return true;
        return QDir().mkpath(output) && widget.grab().save(QDir(output).filePath(QString("Abyss-empty-%1.png").arg(name)));
    };
    WalletFixture fixture(m_node);
    // A payment request belongs to one of the wallet's receiving addresses;
    // a saved sending address is somebody else's.
    const CTxDestination receiving = PKHash(fixture.chain.coinbaseKey.GetPubKey());
    fixture.wallet->SetAddressBook(receiving, "", "receive");
    CKey other_key;
    other_key.MakeNewKey(true);
    const QString address = QString::fromStdString(EncodeDestination(receiving));
    const QString sending = QString::fromStdString(EncodeDestination(PKHash(other_key.GetPubKey())));
    // Every line of the sentence and the whole button are inside the message.
    const auto fits = [](EmptyStateWidget* empty) {
        auto* text = empty->findChild<QLabel*>("emptyStateText");
        QPushButton* button = empty->actionButton();
        return text && text->height() >= text->heightForWidth(text->width()) &&
               empty->rect().contains(QRect(button->mapTo(empty, QPoint()), button->size()));
    };

    // Overview: an empty list says so, or that it waits for the sync.
    {
        Theme("Abyss");
        OverviewPage overview;
        overview.setClientModel(fixture.client.get());
        overview.setWalletModel(fixture.model.get());
        overview.resize(1280, 820); overview.show(); Settle();
        auto* empty = overview.findChild<EmptyStateWidget*>("emptyState");
        auto* list = overview.findChild<QListView*>("listTransactions");
        auto* chip = overview.findChild<QLabel*>("labelTransactionsStatus");
        QVERIFY(empty && list && chip);
        QCOMPARE(chip->text(), OverviewPage::tr("out of sync"));
        QCOMPARE(empty->state(), EmptyStateWidget::State::Syncing);
        QVERIFY(empty->isVisible());
        QCOMPARE(empty->geometry(), list->viewport()->geometry());
        QVERIFY(capture(overview, "overview-syncing"));
        overview.showOutOfSyncWarning(false); Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        QCOMPARE(empty->actionButton()->text(), OverviewPage::tr("Receive"));
        QVERIFY(empty->actionButton()->isVisible());
        QVERIFY(fits(empty));
        QSignalSpy receive(&overview, &OverviewPage::receiveClicked);
        empty->actionButton()->click();
        QCOMPARE(receive.count(), 1);
        QVERIFY(capture(overview, "overview"));
        // Discreet mode hides the list, and with it whether anything is in it.
        overview.setPrivacy(true); Settle();
        QVERIFY(!empty->isVisible());
        overview.setPrivacy(false); Settle();
        QVERIFY(empty->isVisible());
        Theme("Light"); Settle();
        QVERIFY(!empty->isVisible());
        QCOMPARE(chip->text(), "(" + OverviewPage::tr("out of sync") + ")");
        Theme("Abyss"); Settle();
        QVERIFY(empty->isVisible());
        QCOMPARE(chip->text(), OverviewPage::tr("out of sync"));
    }

    // Transactions: nothing yet, or waiting for the sync. The header stays visible.
    {
        Theme("Light");
        TransactionView view;
        view.setModel(fixture.model.get());
        view.resize(1280, 700); view.show(); Settle();
        const QImage classic = view.grab().toImage();
        auto* empty = view.findChild<EmptyStateWidget*>("emptyState");
        auto* table = view.findChild<QTableView*>("transactionView");
        QVERIFY(empty && table);
        QVERIFY(!empty->isVisible());
        Theme("Abyss"); Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        QVERIFY(empty->isVisible());
        QVERIFY(table->horizontalHeader()->isVisible());
        QCOMPARE(empty->geometry(), table->viewport()->geometry());
        QVERIFY(!empty->geometry().intersects(table->horizontalHeader()->geometry()));
        QVERIFY(fits(empty));
        QSignalSpy receive(&view, &TransactionView::receiveClicked);
        empty->actionButton()->click();
        QCOMPARE(receive.count(), 1);
        QVERIFY(capture(view, "transactions"));
        view.setOutOfSync(true); Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Syncing);
        QVERIFY(capture(view, "transactions-syncing"));
        view.setOutOfSync(false);
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        Theme("Light"); Settle();
        QVERIFY(!empty->isVisible());
        QCOMPARE(view.grab().toImage(), classic);
        // The history page is often opened long after a theme change: an
        // unpolished page gets no StyleChange, only its first show.
        Theme("Abyss");
        TransactionView unshown;
        unshown.setModel(fixture.model.get());
        auto* unshown_empty = unshown.findChild<EmptyStateWidget*>("emptyState");
        QVERIFY(unshown_empty);
        QCOMPARE(unshown_empty->state(), EmptyStateWidget::State::Empty);
        Theme("Light");
        unshown.resize(1280, 700); unshown.show(); Settle();
        QCOMPARE(unshown_empty->state(), EmptyStateWidget::State::Hidden);
        QVERIFY(!unshown_empty->isVisible());
    }

    // Receive: the address card comes first; an empty payment history folds
    // down to its title and one line, and opens with its first request.
    {
        Theme("Abyss");
        ReceiveCoinsDialog receive;
        receive.setModel(fixture.model.get());
        receive.resize(1280, 820); receive.show(); Settle();
        auto* none = receive.findChild<QLabel*>("abyssReceiveHistoryNone");
        auto* table = receive.findChild<QTableView*>("recentRequestsView");
        auto* show = receive.findChild<QPushButton*>("showRequestButton");
        auto* remove = receive.findChild<QPushButton*>("removeRequestButton");
        auto* history = receive.findChild<QFrame*>("frame");
        QVERIFY(none && table && show && remove && history);
        auto* title = receive.findChild<QLabel*>("label_6");
        auto* folded_title = receive.findChild<QLabel*>("abyssReceiveHistoryTitle");
        QVERIFY(title && folded_title);
        QVERIFY(none->isVisible() && folded_title->isVisible() && !title->isVisible());
        QVERIFY(!table->isVisible() && !show->isVisible() && !remove->isVisible());
        QCOMPARE(none->text(), ReceiveCoinsDialog::tr("No payment requests yet"));
        QCOMPARE(folded_title->text(), title->text());
        // One line: the title and what the history says, side by side.
        QVERIFY(std::abs(OnPage(receive, none).center().y() - OnPage(receive, folded_title).center().y()) <= 1);
        // And that line is the card's middle: no room is left under it for the hidden buttons' row.
        QVERIFY2(std::abs(OnPage(receive, history).center().y() - OnPage(receive, folded_title).center().y()) <= 2,
                 qPrintable(QString("card %1, line %2").arg(OnPage(receive, history).center().y()).arg(OnPage(receive, folded_title).center().y())));
        // Folded, the card is no taller than its title and that line need.
        QVERIFY2(history->height() <= history->sizeHint().height(), qPrintable(QString("%1 > %2").arg(history->height()).arg(history->sizeHint().height())));
        QVERIFY(capture(receive, "receive"));
        RecentRequestsTableModel* requests = fixture.model->getRecentRequestsTableModel();
        requests->addNewRequest(SendCoinsRecipient(address, "Sample", 100000000, ""));
        QCOMPARE(requests->rowCount({}), 1);
        Settle();
        QVERIFY(table->isVisible() && show->isVisible() && remove->isVisible() && !none->isVisible());
        QVERIFY(title->isVisible() && !folded_title->isVisible());
        QVERIFY(capture(receive, "receive-history"));
        QVERIFY(requests->removeRows(0, 1));
        Settle();
        QVERIFY(none->isVisible() && !table->isVisible());
        Theme("Light"); Settle();
        QVERIFY(!none->isVisible() && table->isVisible() && show->isVisible() && remove->isVisible());
        QVERIFY(title->isVisible() && !folded_title->isVisible());
    }

    // Address book: Add address opens the existing dialog; a search that
    // hides every saved address offers to clear it.
    {
        Theme("Light");
        AddressBookPage book(AddressBookPage::ForEditing, AddressBookPage::SendingTab);
        book.setModel(fixture.model->getAddressTableModel());
        book.resize(760, 520); book.show(); Settle();
        const QSize classic_size = book.size();
        const QImage classic = book.grab().toImage();
        auto* empty = book.findChild<EmptyStateWidget*>("emptyState");
        auto* search = book.findChild<QLineEdit*>("searchLineEdit");
        QVERIFY(empty && search);
        QVERIFY(!empty->isVisible());
        Theme("Abyss"); Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        QCOMPARE(empty->actionButton()->text(), AddressBookPage::tr("Add address"));
        QVERIFY(fits(empty));
        QVERIFY(capture(book, "addressbook"));
        // The theme round trip alone gives the classic page back, pixel for pixel.
        Theme("Light"); Settle();
        QVERIFY(!empty->isVisible());
        // Abyss's buttons can need a wider window than the classic ones (the
        // minimal platform without fonts does), and a window keeps the width
        // it grew to. Given its old size back, the page is the same.
        book.resize(classic_size); Settle();
        QCOMPARE(book.size(), classic_size);
        QCOMPARE(book.grab().toImage(), classic);
        Theme("Abyss"); Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        QString opened;
        QTimer::singleShot(0, [&opened] {
            for (QWidget* widget : QApplication::topLevelWidgets()) {
                if (widget->inherits("EditAddressDialog") && widget->isVisible()) {
                    opened = widget->metaObject()->className();
                    qobject_cast<QDialog*>(widget)->reject();
                }
            }
        });
        empty->actionButton()->click();
        QCOMPARE(opened, QString("EditAddressDialog"));
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        // An address the search hides still changes what the empty list means.
        AddressTableModel* addresses = fixture.model->getAddressTableModel();
        search->setText("no such address"); Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        QCOMPARE(addresses->addRow(AddressTableModel::Send, "Alice", sending), sending);
        Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Filtered);
        QCOMPARE(empty->actionButton()->text(), EmptyStateWidget::tr("Clear filters"));
        QVERIFY(capture(book, "addressbook-filtered"));
        empty->actionButton()->click(); Settle();
        QVERIFY(search->text().isEmpty());
        QCOMPARE(empty->state(), EmptyStateWidget::State::Hidden);
        search->setText("no such address"); Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Filtered);
        // While hidden, the address turns into a receiving one (importprivkey
        // does that) and back: only the source model says so.
        const CTxDestination sending_dest = PKHash(other_key.GetPubKey());
        fixture.wallet->SetAddressBook(sending_dest, "Alice", "receive");
        Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        fixture.wallet->SetAddressBook(sending_dest, "Alice", "send");
        Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Filtered);
        QVERIFY(addresses->removeRows(addresses->lookupAddress(sending), 1, {}));
        Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        search->clear(); Settle();
        QCOMPARE(empty->state(), EmptyStateWidget::State::Empty);
        Theme("Light"); Settle();
        QVERIFY(!empty->isVisible());
        // A page that was never shown follows a theme change too.
        Theme("Abyss");
        AddressBookPage unshown(AddressBookPage::ForSelection, AddressBookPage::SendingTab);
        unshown.setModel(fixture.model->getAddressTableModel());
        auto* unshown_empty = unshown.findChild<EmptyStateWidget*>("emptyState");
        QVERIFY(unshown_empty);
        QCOMPARE(unshown_empty->state(), EmptyStateWidget::State::Empty);
        Theme("Light");
        unshown.show(); Settle();
        QCOMPARE(unshown_empty->state(), EmptyStateWidget::State::Hidden);
        QVERIFY(!unshown_empty->isVisible());
        unshown.hide();
        // Receiving addresses are made on the Receive page: that tab keeps its table.
        AddressBookPage receiving(AddressBookPage::ForEditing, AddressBookPage::ReceivingTab);
        receiving.setModel(fixture.model->getAddressTableModel());
        QVERIFY(!receiving.findChild<EmptyStateWidget*>());
    }

    // No wallet: Abyss has no File menu, so the card opens a wallet itself.
    {
        Theme("Light");
        WalletFrame frame(nullptr);
        frame.resize(1000, 700); frame.show(); Settle();
        const QImage classic = frame.grab().toImage();
        auto* card = frame.findChild<EmptyStateWidget*>("emptyState");
        QVERIFY(card && !card->isVisible());
        Theme("Abyss"); Settle();
        QVERIFY(card->isVisible());
        QCOMPARE(card->state(), EmptyStateWidget::State::Empty);
        QVERIFY(fits(card));
        QVERIFY(!card->actionButton()->isEnabled());
        QMenu wallets;
        frame.setOpenWalletMenu(&wallets);
        QVERIFY(card->actionButton()->isEnabled());
        QCOMPARE(card->actionButton()->menu(), &wallets);
        auto* create = card->findChild<QPushButton*>("emptyStateSecondary");
        QVERIFY(create && create->isVisible());
        QSignalSpy created(&frame, &WalletFrame::createWalletButtonClicked);
        create->click();
        QCOMPARE(created.count(), 1);
        QVERIFY(capture(frame, "nowallet"));
        Theme("Light"); Settle();
        QVERIFY(!card->isVisible());
        QCOMPARE(frame.grab().toImage(), classic);
    }

    // A history whose every row a filter hides: Clear filters shows it again.
    {
        Theme("Abyss");
        {
            auto spk_man = fixture.wallet->GetOrCreateLegacyScriptPubKeyMan();
            const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
            LOCK2(fixture.wallet->cs_wallet, spk_man->cs_KeyStore);
            spk_man->AddKeyPubKey(fixture.chain.coinbaseKey, fixture.chain.coinbaseKey.GetPubKey());
            fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
        }
        {
            WalletRescanReserver reserver(*fixture.wallet);
            reserver.reserve();
            const CWallet::ScanResult result = fixture.wallet->ScanForWalletTransactions(Params().GetConsensus().hashGenesisBlock, 0, {}, reserver, true);
            QCOMPARE(result.status, CWallet::ScanResult::SUCCESS);
        }
        WalletModel seeded(interfaces::MakeWallet(fixture.wallet), *fixture.client);
        TransactionView view;
        view.setModel(&seeded);
        view.resize(1280, 700); view.show(); Settle();
        auto* empty = view.findChild<EmptyStateWidget*>("emptyState");
        auto* table = view.findChild<QTableView*>("transactionView");
        auto* search = view.findChild<QLineEdit*>("search_widget");
        auto* amount = view.findChild<QLineEdit*>("amountWidget");
        QVERIFY(empty && table && search && amount);
        // Measure against no filter at all, which is what Clear filters restores.
        view.chooseType(0);
        view.chooseDate(TransactionView::All);
        const int rows = table->model()->rowCount();
        QVERIFY(rows > 0);
        QCOMPARE(empty->state(), EmptyStateWidget::State::Hidden);
        search->setText("no such transaction");
        view.changedSearch();
        QCOMPARE(table->model()->rowCount(), 0);
        QCOMPARE(empty->state(), EmptyStateWidget::State::Filtered);
        QCOMPARE(empty->actionButton()->text(), EmptyStateWidget::tr("Clear filters"));
        // A filter explains an empty list better than a sync still running.
        view.setOutOfSync(true);
        QCOMPARE(empty->state(), EmptyStateWidget::State::Filtered);
        view.setOutOfSync(false);
        Settle();
        QVERIFY(capture(view, "transactions-filtered"));
        amount->setText("1000000000");
        view.changedAmount();
        view.chooseType(3); // Sent to: none of these coinbase payments
        view.chooseDate(TransactionView::Today);
        empty->actionButton()->click(); Settle();
        QVERIFY(search->text().isEmpty());
        QVERIFY(amount->text().isEmpty());
        QCOMPARE(table->model()->rowCount(), rows);
        QCOMPARE(empty->state(), EmptyStateWidget::State::Hidden);
    }
}

void AbyssTests::emptyStateSyncVsLoading()
{
    // An empty transaction list on a wallet that is still catching up loads
    // nothing: its rows come with the blocks, and a first synchronization
    // takes hours. It says that it waits for the synchronization, in a title
    // and one sentence, with nothing to press. The placeholder rows under
    // "Loading…" that used to stand there all that time are gone.
    using State = EmptyStateWidget::State;
    QCOMPARE(EmptyStateWidget::stateFor(true, 0, 0, true), State::Syncing);
    QCOMPARE(EmptyStateWidget::stateFor(true, 0, 0, false), State::Empty);
    QCOMPARE(EmptyStateWidget::stateFor(true, 0, 3, true), State::Filtered); // A filter explains it better.
    QCOMPARE(EmptyStateWidget::stateFor(true, 2, 3, true), State::Hidden);
    QCOMPARE(EmptyStateWidget::stateFor(false, 0, 0, true), State::Hidden);  // The classic themes show none of it.

    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    // What is wrong with the card of a list that waits, if anything.
    const auto waiting = [](EmptyStateWidget* empty) -> QString {
        auto* title = empty->findChild<QLabel*>("emptyStateTitle");
        auto* text = empty->findChild<QLabel*>("emptyStateText");
        if (!title || !text) return "no title or no sentence";
        if (!empty->isVisible() || !title->isVisible() || !text->isVisible()) return "the card, its title or its sentence is hidden";
        if (title->text() != EmptyStateWidget::tr("Waiting for synchronization")) return "title: " + title->text();
        if (!text->text().contains("catches up with the network")) return "sentence: " + text->text();
        if (text->height() < text->heightForWidth(text->width())) return "the sentence is cut";
        for (QLabel* label : {title, text}) {
            if (!empty->rect().contains(QRect(label->mapTo(empty, QPoint()), label->size()))) return "outside the card: " + label->objectName();
        }
        if (empty->actionButton()->isVisible()) return "a button to press while waiting";
        // The words stand in the card's middle: the button's room went with the button.
        auto* ring = empty->findChild<QFrame*>("emptyStateSymbol");
        if (!ring) return "no symbol";
        const int above = ring->mapTo(empty, QPoint()).y();
        const int below = empty->height() - (text->mapTo(empty, QPoint()).y() + text->height());
        if (std::abs(above - below) > 2) return QString("off the middle: %1 above, %2 below").arg(above).arg(below);
        if (empty->accessibleName() != title->text()) return "accessible name: " + empty->accessibleName();
        for (QWidget* child : empty->findChildren<QWidget*>()) {
            if (child->objectName().contains("skeleton", Qt::CaseInsensitive)) return "placeholder rows: " + child->objectName();
            auto* label = qobject_cast<QLabel*>(child);
            if (label && label->text().contains("Loading", Qt::CaseInsensitive)) return "says: " + label->text();
        }
        return QString();
    };

    // Overview: a new page starts out of sync.
    {
        OverviewPage overview;
        overview.setClientModel(fixture.client.get());
        overview.setWalletModel(fixture.model.get());
        overview.resize(1280, 820); overview.show(); Settle();
        auto* empty = overview.findChild<EmptyStateWidget*>("emptyState");
        QVERIFY(empty);
        auto* title = empty->findChild<QLabel*>("emptyStateTitle");
        QVERIFY(title);
        QCOMPARE(empty->state(), State::Syncing);
        QVERIFY2(waiting(empty).isEmpty(), qPrintable(waiting(empty)));
        // In sync, the page's own words and its action.
        overview.showOutOfSyncWarning(false); Settle();
        QCOMPARE(empty->state(), State::Empty);
        QCOMPARE(title->text(), OverviewPage::tr("No recent transactions"));
        QCOMPARE(empty->accessibleName(), title->text());
        QVERIFY(empty->actionButton()->isVisible());
        QCOMPARE(empty->actionButton()->text(), OverviewPage::tr("Receive"));
        const auto place = [empty](QWidget* widget) { return QRect(widget->mapTo(empty, QPoint()), widget->size()); };
        const QRect title_in_sync = place(title), button_in_sync = place(empty->actionButton());
        // A wallet that falls behind waits again, and catches up to the same card:
        // the button comes back where it was, with the room above it.
        overview.showOutOfSyncWarning(true); Settle();
        QCOMPARE(empty->state(), State::Syncing);
        QVERIFY2(waiting(empty).isEmpty(), qPrintable(waiting(empty)));
        overview.showOutOfSyncWarning(false); Settle();
        QCOMPARE(empty->state(), State::Empty);
        QVERIFY(empty->actionButton()->isVisible());
        QCOMPARE(place(title), title_in_sync);
        QCOMPARE(place(empty->actionButton()), button_in_sync);
    }

    // Transactions: the same under the table's header; a classic theme shows the bare table.
    {
        TransactionView view;
        view.setModel(fixture.model.get());
        view.resize(1280, 700); view.show(); Settle();
        auto* empty = view.findChild<EmptyStateWidget*>("emptyState");
        auto* table = view.findChild<QTableView*>("transactionView");
        QVERIFY(empty && table);
        QCOMPARE(empty->state(), State::Empty);
        view.setOutOfSync(true); Settle();
        QCOMPARE(empty->state(), State::Syncing);
        QVERIFY2(waiting(empty).isEmpty(), qPrintable(waiting(empty)));
        QVERIFY(table->horizontalHeader()->isVisible());
        QVERIFY(!empty->geometry().intersects(table->horizontalHeader()->geometry()));
        Theme("Light"); Settle();
        QVERIFY(!empty->isVisible());
        Theme("Abyss"); Settle();
        QCOMPARE(empty->state(), State::Syncing);
        QVERIFY2(waiting(empty).isEmpty(), qPrintable(waiting(empty)));
        view.setOutOfSync(false); Settle();
        QCOMPARE(empty->state(), State::Empty);
        QVERIFY(empty->actionButton()->isVisible());
        QCOMPARE(empty->findChild<QLabel*>("emptyStateTitle")->text(), TransactionView::tr("No transactions yet"));
    }

    // A history page as short as it gets, first shown while it waits: the table
    // makes room for the title and the sentence. Caught up, the message is
    // taller by its button, and the table grows for it at once, not at the
    // window's next resize.
    {
        TransactionView view;
        view.setModel(fixture.model.get());
        view.setOutOfSync(true);
        view.resize(1280, 1); view.show(); Settle();
        auto* empty = view.findChild<EmptyStateWidget*>("emptyState");
        QVERIFY(empty);
        QCOMPARE(empty->state(), State::Syncing);
        QVERIFY2(waiting(empty).isEmpty(), qPrintable(waiting(empty)));
        const int waiting_height = empty->height();
        view.setOutOfSync(false); Settle();
        QCOMPARE(empty->state(), State::Empty);
        auto* text = empty->findChild<QLabel*>("emptyStateText");
        auto* ring = empty->findChild<QFrame*>("emptyStateSymbol");
        QPushButton* button = empty->actionButton();
        QVERIFY(text && ring && button->isVisible());
        QVERIFY2(empty->height() > waiting_height, qPrintable(QString("%1, was %2").arg(empty->height()).arg(waiting_height)));
        QVERIFY(text->height() >= text->heightForWidth(text->width()));
        QVERIFY2(empty->rect().contains(QRect(ring->mapTo(empty, QPoint()), ring->size())) &&
                 empty->rect().contains(QRect(button->mapTo(empty, QPoint()), button->size())),
                 qPrintable(QString("card %1 high, symbol at %2, button to %3").arg(empty->height())
                            .arg(ring->mapTo(empty, QPoint()).y()).arg(button->mapTo(empty, QPoint()).y() + button->height())));
    }
}

void AbyssTests::screenshots()
{
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (output.isEmpty()) return; // Opt-in artifacts, no production hooks.
    QVERIFY(GUIUtil::fontsLoaded());
    QVERIFY(QDir().mkpath(output));
    // Pixel comparisons must not depend on a line edit's cursor blink phase.
    const int cursor_flash_time = QApplication::cursorFlashTime();
    QApplication::setCursorFlashTime(0);
    const auto restore_cursor = interfaces::MakeHandler([cursor_flash_time] {
        QApplication::setCursorFlashTime(cursor_flash_time);
    });
    RestoreAppearance restore;
    const QString classic = qEnvironmentVariable("DEFCON_QT_CLASSIC_REFERENCE");
    if (!classic.isEmpty()) Theme(classic.toUtf8().constData());
    WalletFixture fixture(m_node);
    const auto capture = [&](QWidget& widget, const QString& name, int width = 1280) {
        GUIUtil::updateFonts();
        widget.resize(width, 850);
        widget.show(); Settle();
        if (auto* page = qobject_cast<OverviewPage*>(&widget)) {
            qInfo() << "OVERVIEW_AUDIT" << name << page->size() << "pageMin" << page->minimumWidth();
            for (QLabel* label : page->findChild<QFrame*>("frame")->findChildren<QLabel*>()) {
                for (QTextDocument* document : label->findChildren<QTextDocument*>()) {
                    qInfo() << "LABEL_DOCUMENT_AUDIT" << label->objectName()
                            << label->font().toString() << document->defaultFont().toString()
                            << label->contentsMargins() << label->frameWidth();
                }
            }
            for (const char* object : {"frame", "frame_2", "frameCoinJoin", "labelBalance", "labelTotal", "labelTotalText"}) {
                auto* child = page->findChild<QWidget*>(object);
                qInfo() << "CHILD" << object << OnPage(*page, child) << "min" << child->minimumWidth()
                        << "hint" << child->sizeHint() << "font" << child->font().toString();
            }
        }
        const bool saved = widget.grab().save(QDir(output).filePath(name + ".png"));
        widget.hide();
        return saved;
    };
    OverviewPage overview;
    overview.setClientModel(fixture.client.get());
    overview.setWalletModel(fixture.model.get());
    interfaces::WalletBalances balances{};
    balances.balance = 5082097599LL * COIN / 100;
    overview.setBalance(balances);
    SendCoinsDialog send; send.setModel(fixture.model.get());
    ReceiveCoinsDialog receive; receive.setModel(fixture.model.get());
    const QStringList themes = classic.isEmpty() ? QStringList{"Abyss", "Light", "Dark", "Traditional"} : QStringList{classic};
    for (const QString& name : themes) {
        const QByteArray bytes = name.toUtf8();
        const char* theme = bytes.constData();
        Theme(theme);
        for (int width : {0, 1280, 1920, 2560}) {
            QVERIFY(capture(overview, QString("%1-overview-%2").arg(theme).arg(width ? width : overview.minimumWidth()), width ? width : overview.minimumWidth()));
        }
        QVERIFY(capture(send, QString(theme) + "-send"));
        if (QString(theme) == "Abyss") {
            QVERIFY(capture(receive, "Abyss-receive"));
            for (int scale : {25, 50}) {
                GUIUtil::setFontScale(scale);
                QVERIFY(capture(overview, QString("Abyss-overview-fontscale-%1").arg(scale), 1280));
            }
            GUIUtil::setFontScale(0);
        }
    }
    if (!classic.isEmpty()) return;
    Theme("Abyss");
    AddressBookPage addresses(AddressBookPage::ForEditing, AddressBookPage::SendingTab);
    addresses.setModel(fixture.model->getAddressTableModel());
    QVERIFY(capture(addresses, "Abyss-address-book"));
    SignVerifyMessageDialog sign(nullptr); sign.setModel(fixture.model.get());
    QVERIFY(capture(sign, "Abyss-sign"));
    QVERIFY(QMetaObject::invokeMethod(&sign, "showPage", Q_ARG(int, 1))); QVERIFY(capture(sign, "Abyss-verify"));
    OptionsDialog options(nullptr, true); options.setModel(fixture.options.get());
    QVERIFY(capture(options, "Abyss-options-reset"));
    QVERIFY(QMetaObject::invokeMethod(&options, "showPage", Q_ARG(int, 5))); QVERIFY(capture(options, "Abyss-appearance"));
    CCoinControl control;
    CoinControlDialog coins(control, fixture.model.get());
    QVERIFY(capture(coins, "Abyss-coin-control"));
    RPCConsole debug(m_node, nullptr, Qt::Window);
    // Follow the normal GUI shutdown protocol, including early assertion returns.
    const auto stop_console = interfaces::MakeHandler([&debug] { debug.setClientModel(nullptr); });
    debug.setClientModel(fixture.client.get());
    QVERIFY(capture(debug, "Abyss-debug"));
    OpenURIDialog uri(nullptr);
    QVERIFY(capture(uri, "Abyss-open-uri"));
    TransactionView transactions;
    transactions.setModel(fixture.model.get());
    QVERIFY(capture(transactions, "Abyss-transactions"));
    auto* date = transactions.findChild<QDateTimeEdit*>();
    QVERIFY(date && date->calendarWidget());
    QVERIFY(capture(*date->calendarWidget(), "Abyss-calendar", 700));
    MasternodeList masternodes;
    masternodes.setClientModel(fixture.client.get());
    QVERIFY(capture(masternodes, "Abyss-masternodes"));
    QRDialog qr;
#ifdef USE_QRCODE
    qr.setInfo("Test payment", "defcon:XtestAddress123456789?amount=1234.56789", "Disposable regtest fixture", "Test payment");
    QVERIFY(capture(qr, "Abyss-qr-dialog", 700));
    auto* code = qr.findChild<QRImageWidget*>();
    QVERIFY(code);
    QVERIFY(code->exportImage().save(QDir(output).filePath("Abyss-qr-export.png")));
#endif
    ShutdownWindow shutdown;
    QVERIFY(capture(shutdown, "Abyss-shutdown", 700));
    HelpMessageDialog help(nullptr, HelpMessageDialog::cmdline);
    QVERIFY(capture(help, "Abyss-help"));
}


namespace {
// Deterministic device metrics stand in for different monitor DPRs. Qt's
// actual ScreenChangeInternal event is used below; no global DPI is changed.
template <typename Base>
class DpiWidget : public Base
{
public:
    using Base::Base;
    qreal ratio{1};
protected:
    int metric(QPaintDevice::PaintDeviceMetric value) const override
    {
        if (value == QPaintDevice::PdmDevicePixelRatioScaled) return qRound(ratio * QPaintDevice::devicePixelRatioFScale());
        if (value == QPaintDevice::PdmDevicePixelRatio) return qRound(ratio);
        return Base::metric(value);
    }
};

} // namespace


// An icon that was recoloured once is not made again for the same colours while it is in use, and each theme and colour gets its own. (Qt lets go of what nobody has
// used for a while, so an icon can be made anew after a look at other themes.)
void AbyssTests::recolouredIconsAreKept()
{
    RestoreAppearance restore;
    using GUIUtil::ThemedColor;
    const QSize small{16, 16};
    for (const char* name : {"synced", "transaction_2"}) {
        const QSize size{QIcon(QString(":/icons/") + name).availableSizes().value(0)};
        QVERIFY(!size.isEmpty());
        for (const char* theme : {"Abyss", "Light", "Dark", "Traditional", "Abyss"}) {
            Theme(theme);
            for (const ThemedColor color : {ThemedColor::GREEN, ThemedColor::RED}) {
                const QIcon icon{GUIUtil::getIcon(name, color)}, again{GUIUtil::getIcon(name, color)};
                QCOMPARE(icon.availableSizes(), QList<QSize>{size});
                QCOMPARE(again.pixmap(small).cacheKey(), icon.pixmap(small).cacheKey());
                const QColor tint{GUIUtil::getThemedQColor(color)}, alternative{GUIUtil::getThemedQColor(ThemedColor::ICON_ALTERNATIVE_COLOR)};
                const QImage image{icon.pixmap(size).toImage().convertToFormat(QImage::Format_ARGB32)};
                int tinted{0};
                for (int x{0}; x < image.width(); ++x) {
                    for (int y{0}; y < image.height(); ++y) {
                        const QRgb pixel{image.pixel(x, y)};
                        if (qAlpha(pixel) != 255) continue;
                        QVERIFY(pixel == tint.rgb() || pixel == alternative.rgb());
                        tinted += pixel == tint.rgb();
                    }
                }
                QVERIFY(tinted > 0);
            }
            QVERIFY(GUIUtil::getIcon(name, ThemedColor::GREEN).pixmap(small).cacheKey() != GUIUtil::getIcon(name, ThemedColor::RED).pixmap(small).cacheKey());
        }
    }
}

void AbyssTests::presentationIcons()
{
    RestoreAppearance restore;
    const bool high_dpi = QCoreApplication::testAttribute(Qt::AA_UseHighDpiPixmaps);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    const auto restore_dpi = interfaces::MakeHandler([high_dpi] { QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps, high_dpi); });
    SendCoinsEntry entry;
    entry.show(); Settle();
    struct ButtonIcon { const char* object; const char* classic; const char* glyph; GUIUtil::ThemedColor tint; };
    const std::vector<ButtonIcon> icons{
        {"addressBookButton", "address-book", "address-book", GUIUtil::ThemedColor::BLUE},
        {"pasteButton", "editpaste", "clipboard", GUIUtil::ThemedColor::BLUE},
        {"deleteButton", "remove", "trash", GUIUtil::ThemedColor::RED},
        {"deleteButton_is", "remove", "trash", GUIUtil::ThemedColor::RED},
        {"deleteButton_s", "remove", "trash", GUIUtil::ThemedColor::RED},
    };
    for (const char* theme : {"Light", "Abyss", "Dark", "Abyss", "Traditional"}) {
        Theme(theme); Settle();
        for (const auto& spec : icons) {
            auto* button = entry.findChild<QAbstractButton*>(spec.object);
            QVERIFY(button);
            const QSize size = button->iconSize();
            const QImage shown = button->icon().pixmap(entry.windowHandle(), size).toImage();
            QVERIFY(!shown.isNull());
            const QIcon expected = GUIUtil::isModernTheme() ?
                QIcon(GUIUtil::getTintedSvgPixmap(QString(":/icons/tabler/") + spec.glyph + ".svg", size, GUIUtil::getThemedQColor(spec.tint))) :
                GUIUtil::getIcon(spec.classic, spec.tint);
            QCOMPARE(shown, expected.pixmap(entry.windowHandle(), size).toImage());
            QCOMPARE(button->accessibleName(), GUIUtil::isModernTheme() ? button->toolTip() : QString());
        }
    }
    Theme("Abyss");
    // Every newly shipped glyph must really decode and draw, including all
    // connection/staking states. Resource presence alone is insufficient.
    for (const char* glyph : {"settings", "eye", "eye-off", "lock", "lock-open", "terminal-2", "address-book", "clipboard", "trash",
                             "antenna-bars-1", "antenna-bars-2", "antenna-bars-3", "antenna-bars-4", "antenna-bars-5",
                             "network-off", "leaf", "leaf-off", "clock-pause", "signature"}) {
        const QPixmap px = GUIUtil::getTintedSvgPixmap(QString(":/icons/tabler/") + glyph + ".svg", QSize(22, 22), QColor("#1297ff"));
        int ink = 0;
        const QImage image = px.toImage();
        for (int y = 0; y < image.height(); ++y) for (int x = 0; x < image.width(); ++x) if (qAlpha(image.pixel(x, y))) ++ink;
        QVERIFY2(ink > 20, glyph);
        QCOMPARE(px.devicePixelRatioF(), qApp->devicePixelRatio());
    }
}

void AbyssTests::iconPixelRatios()
{
    RestoreAppearance restore;
    Theme("Abyss");
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    BitcoinGUI window(m_node, style.get());
    DpiWidget<QLabel> status(&window);
    const auto original = window.labelStakingIcon;
    window.labelStakingIcon = &status;
    const auto restore_label = interfaces::MakeHandler([&] { window.labelStakingIcon = original; });
    status.ratio = qFuzzyCompare(qApp->devicePixelRatio(), qreal(1)) ? 2 : 1;
    QCOMPARE(status.devicePixelRatioF(), status.ratio);
    window.setStakingStatus();
    QCOMPARE(status.pixmap(Qt::ReturnByValue).devicePixelRatioF(), status.ratio);
    QCOMPARE(status.pixmap(Qt::ReturnByValue).size(), QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE) * status.ratio);
    const qint64 key = status.pixmap(Qt::ReturnByValue).cacheKey();
    window.setStakingStatus();
    QCOMPARE(status.pixmap(Qt::ReturnByValue).cacheKey(), key);

    const bool high_dpi = QCoreApplication::testAttribute(Qt::AA_UseHighDpiPixmaps);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps, false);
    const auto restore_dpi = interfaces::MakeHandler([high_dpi] { QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps, high_dpi); });
    DpiWidget<QToolButton> button;
    const QSize size(22, 22);
    const QColor tint("#1297ff");
    const QString resource(":/icons/tabler/home.svg");
    GUIUtil::setTintedSvgIcon(&button, resource, size, tint, true);
    QSignalSpy clicked(&button, &QToolButton::clicked);
    const QString tooltip = status.toolTip();
    status.hide();
    const bool enabled = status.isEnabled();
    QMap<qreal, qint64> cache_keys;
    for (const qreal ratio : {1.0, 1.25, 1.5, 2.0, 1.0}) {
        status.ratio = ratio;
        button.ratio = ratio;
        QEvent screen(QEvent::ScreenChangeInternal);
        QApplication::sendEvent(&status, &screen);
        QApplication::sendEvent(&button, &screen);
        const QPixmap image = status.pixmap(Qt::ReturnByValue);
        QCOMPARE(image.devicePixelRatioF(), ratio);
        QCOMPARE(image.size(), QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE) * ratio);
        QCOMPARE(status.toolTip(), tooltip);
        QVERIFY(status.isHidden());
        QCOMPARE(status.isEnabled(), enabled);
        if (cache_keys.contains(ratio)) QCOMPARE(image.cacheKey(), cache_keys[ratio]);
        cache_keys[ratio] = image.cacheKey();
        for (const auto state : {QIcon::Off, QIcon::On}) {
            QPixmap actual = button.icon().pixmap(size * ratio, QIcon::Normal, state);
            actual.setDevicePixelRatio(ratio);
            const QPixmap expected = GUIUtil::getTintedSvgPixmap(resource, size, state == QIcon::On ? QColor(Qt::white) : tint, ratio);
            QCOMPARE(actual.toImage(), expected.toImage());
        }
        QCOMPARE(button.findChildren<GUIUtil::SvgIconFilter*>().size(), 1);
        QCOMPARE(status.findChildren<GUIUtil::SvgIconFilter*>().size(), 1);
    }
    QCOMPARE(clicked.count(), 0); // A screen change never dispatches an action.
    const qint64 stable_button = button.icon().cacheKey();
    QEvent show(QEvent::Show);
    QApplication::sendEvent(&button, &show);
    QCOMPARE(button.icon().cacheKey(), stable_button); // No same-DPR layout churn.
    button.ratio = 1.5;
    QApplication::sendEvent(&button, &show);
    QVERIFY(button.icon().availableSizes().contains(size * 1.5));
    button.ratio = 2;
    button.setParent(&window); // ParentChange must follow a late target window.
    QVERIFY(button.icon().availableSizes().contains(size * 2));

    // Reproduce a direct spinner/status writer after a prior SVG state.
    QPixmap external(13, 11);
    external.fill(Qt::magenta);
    status.setPixmap(external);
    button.setIcon(QIcon(external));
    const qint64 external_button = button.icon().cacheKey();
    status.ratio = button.ratio = 1.25;
    QEvent changed(QEvent::ScreenChangeInternal);
    QApplication::sendEvent(&status, &changed);
    QApplication::sendEvent(&button, &changed);
    QCOMPARE(status.pixmap(Qt::ReturnByValue).cacheKey(), external.cacheKey());
    QCOMPARE(button.icon().cacheKey(), external_button);

#ifndef Q_OS_MAC
    DpiWidget<QToolButton> console(&window);
    const auto old_console = window.consoleButton;
    window.consoleButton = &console;
    const auto restore_console = interfaces::MakeHandler([&] { window.consoleButton = old_console; });
    console.ratio = 1.5;
    window.eventFilter(&window, &show);
    QVERIFY(console.icon().availableSizes().contains(size * 1.5));
    console.ratio = 2;
    window.eventFilter(&window, &changed);
    QVERIFY(console.icon().availableSizes().contains(size * 2));
#endif
    status.clear();
    QEvent screen(QEvent::ScreenChangeInternal);
    QApplication::sendEvent(&status, &screen);
    QVERIFY(!GUIUtil::HasPixmap(&status)); // Do not revive a cleared status.
    window.setStakingStatus();
    Theme("Light"); Settle();
    window.setStakingStatus();
    const QPixmap classic = status.pixmap(Qt::ReturnByValue);
    GUIUtil::setIcon(&button, "editpaste");
    const qint64 classic_button_key = button.icon().cacheKey();
    status.ratio = button.ratio = 2;
    QApplication::sendEvent(&status, &screen);
    QApplication::sendEvent(&button, &screen);
    QCOMPARE(status.pixmap(Qt::ReturnByValue).cacheKey(), classic.cacheKey());
    QCOMPARE(button.icon().cacheKey(), classic_button_key);
    Theme("Abyss"); Settle();
    window.setStakingStatus();
    QCOMPARE(status.pixmap(Qt::ReturnByValue).devicePixelRatioF(), qreal(2));

    // F369: Light and Dark draw the staking icon from the same artwork, at the
    // screen's own pixels (their 16px picture was stretched). Traditional
    // keeps its picture.
    const QSize logical(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE);
    for (const char* theme : {"Light", "Dark"}) {
        Theme(theme); Settle();
        for (const qreal ratio : {2.0, 1.5}) {
            status.ratio = ratio;
            window.setStakingStatus();
            const QPixmap drawn = status.pixmap(Qt::ReturnByValue);
            QCOMPARE(drawn.size(), logical * ratio);
            QCOMPARE(drawn.devicePixelRatioF(), ratio);
            QCOMPARE(drawn.toImage(), GUIUtil::getTintedSvgPixmap(":/icons/tabler/leaf-off.svg", logical, GUIUtil::getThemedQColor(GUIUtil::ThemedColor::UNCONFIRMED), ratio).toImage());
        }
    }
    Theme("Traditional"); Settle();
    window.setStakingStatus();
    QCOMPARE(status.pixmap(Qt::ReturnByValue).toImage(), QIcon(":/icons/staking_inactive").pixmap(logical).toImage());
}

void AbyssTests::initialWindowGeometry_data()
{
    QTest::addColumn<bool>("tools");
    QTest::newRow("main") << false;
    QTest::newRow("tools") << true;
}

void AbyssTests::initialWindowGeometry()
{
    QFETCH(bool, tools);
    if (!GUIUtil::fontsLoaded()) QSKIP("Window geometry requires a font-capable platform");
    const QRect available = QGuiApplication::primaryScreen()->availableGeometry();
    if (available.width() < 1100 || available.height() < 700) {
        QSKIP("Run the real-window geometry regression on a desktop-sized screen; minimal is 240x320");
    }
    RestoreAppearance restore;
    Theme("Abyss");
    QSettings().remove("MainWindowGeometry");
    QSettings().remove("RPCConsoleWindowGeometry");
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    const auto create = [&]() -> std::unique_ptr<QWidget> {
        std::unique_ptr<QWidget> window;
        if (tools) {
            window = std::make_unique<RPCConsole>(m_node, nullptr, Qt::Window);
        } else {
            auto main = std::make_unique<BitcoinGUI>(m_node, style.get());
            interfaces::BlockAndHeaderTipInfo tip{};
            main->setClientModel(fixture.client.get(), &tip);
            main->addWallet(fixture.model.get());
            window = std::move(main);
        }
        // WSLg's host WM shifts even a plain QWidget::move by its decoration
        // offset. Exercise Qt layout/placement without that external policy.
        // Decorated frame/DPI acceptance is a separate native Windows trial.
        if (QGuiApplication::platformName() == "xcb") window->setWindowFlag(Qt::BypassWindowManagerHint);
        return window;
    };
    auto window = create();
    const auto detach = interfaces::MakeHandler([&] {
        if (auto* main = qobject_cast<BitcoinGUI*>(window.get())) main->setClientModel(nullptr);
    });
    window->show(); Settle();
    QTRY_VERIFY(window->windowHandle() && window->windowHandle()->isExposed());
    qInfo() << "INITIAL_GEOMETRY" << (tools ? "tools" : "main") << available << window->frameGeometry() << window->geometry() << GUIUtil::getActiveTheme() << "DPR" << window->devicePixelRatioF();
    QTRY_VERIFY2(available.contains(window->frameGeometry()), "Fresh window frame must fit the available screen without maximizing");
    QTRY_VERIFY2((window->frameGeometry().center() - available.center()).manhattanLength() <= 4,
             "Center the final layout, not an earlier constructor size");

    if (!tools) {
        // A late layout request (for example after wallet loading) must also
        // clamp an enlarged window, without treating it as a fresh placement.
        window->move(available.bottomRight() - QPoint(40, 40));
        window->setMinimumSize(1, 1); // Force the next layout to publish its actual minimum.
        QApplication::postEvent(window.get(), new QEvent(QEvent::LayoutRequest));
        QTRY_VERIFY(available.contains(window->frameGeometry()));
    }

    // A valid user placement survives both hide/show and save/restore.
    const QPoint inset(std::min(20, available.width() - window->frameGeometry().width()),
                       std::min(20, available.height() - window->frameGeometry().height()));
    window->move(window->pos() + available.topLeft() + inset - window->frameGeometry().topLeft());
    Settle();
    const QRect placed = window->geometry();
    QVERIFY(available.contains(window->frameGeometry()));
    window->hide(); window->show(); Settle();
    QTRY_COMPARE(window->geometry(), placed);
    window->hide();
    if (auto* main = qobject_cast<BitcoinGUI*>(window.get())) main->setClientModel(nullptr);
    window.reset(); // Save geometry through the real destructor.
    window = create(); window->show(); Settle();
    QTRY_COMPARE(window->geometry(), placed);
    QVERIFY(available.contains(window->frameGeometry()));
    window->showMaximized(); Settle();
    QVERIFY(window->isMaximized());
    window->showNormal(); Settle();
    QTRY_COMPARE(window->geometry(), placed);
    window->showMinimized(); Settle();
    QVERIFY(window->isMinimized());
    window->showNormal(); Settle();
    QTRY_COMPARE(window->geometry(), placed);
}

void AbyssTests::statusBarOnce()
{
    // Abyss says the sync state once, in the Overview's network bar, and has
    // the wallet lock in its quick row: the status bar's own sync text,
    // progress bar and lock stay with the classic themes.
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    Theme("Light");
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.resize(1280, 850); window.show(); Settle();
    auto* text = window.findChild<QLabel*>("lblStatusBarProgress");
    auto* bar = window.statusBar()->findChild<QProgressBar*>();
    auto* lock = window.findChild<QLabel*>("labelWalletEncryptionIcon");
    QVERIFY(text && bar && lock);
    // What the classic status bar shows follows the node: the text while the
    // network is on and the node is catching up or alone, the bar only with peers.
    const bool classic_text = m_node.getNetworkActive() && (!m_node.masternodeSync().isSynced() || fixture.client->getNumConnections() == 0);
    const bool classic_bar = m_node.getNetworkActive() && !m_node.masternodeSync().isSynced() && fixture.client->getNumConnections() > 0;
    QCOMPARE(text->isVisible(), classic_text);
    QCOMPARE(bar->isVisible(), classic_bar);
    QVERIFY(lock->isVisible());
    if (!classic_text) QSKIP("The test node shows no sync text that Abyss could hide");
    Theme("Abyss"); Settle();
    QVERIFY(!text->isVisible());
    QVERIFY(!bar->isVisible());
    QVERIFY(!lock->isVisible());
    QVERIFY(window.findChild<QToolButton*>("walletLockButton")->isVisible());
    QVERIFY(window.findChild<QFrame*>("networkCard")->isVisible());
    // The detailed sync window still opens from the block icon's slot after the
    // user closed it: with the status bar's progress bar hidden, the gate is
    // the node's state (GPT-Terra r1 R1). The test node is not synced.
    auto* overlay = window.findChild<ModalOverlay*>();
    QVERIFY(overlay && m_node.getNetworkActive() && !m_node.masternodeSync().isSynced());
    if (overlay->isLayerVisible()) overlay->closeClicked();
    Settle();
    QVERIFY(!overlay->isLayerVisible());
    window.showModalOverlay(); Settle();
    QVERIFY(overlay->isLayerVisible());
    overlay->closeClicked(); Settle();
    QVERIFY(!overlay->isLayerVisible());
    // A later wallet state update keeps them hidden.
    QMetaObject::invokeMethod(&window, "updateWalletStatus", Qt::DirectConnection); Settle();
    QVERIFY(!lock->isVisible());
    Theme("Light"); Settle();
    QCOMPARE(text->isVisible(), classic_text);
    QCOMPARE(bar->isVisible(), classic_bar);
    QVERIFY(lock->isVisible());
    // The classic gate is the progress bar, as before: without peers it stays closed.
    window.showModalOverlay(); Settle();
    QCOMPARE(overlay->isLayerVisible(), classic_bar);
}

void AbyssTests::shortcutUnderlines()
{
    // Abyss hides the Alt-key underlines in button and label text; a classic
    // theme gets the platform style's own answer back. The keys still work.
    RestoreAppearance restore;
    Theme("Light");
    QWidget host;
    auto* layout = new QHBoxLayout(&host);
    auto* with = new QToolButton(&host);
    with->setText("&Send");
    with->setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto* without = new QToolButton(&host);
    without->setText("Send");
    without->setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto* label = new QLabel("&Label:", &host);
    for (QWidget* widget : {static_cast<QWidget*>(with), static_cast<QWidget*>(without), static_cast<QWidget*>(label)}) layout->addWidget(widget);
    host.show(); QApplication::setActiveWindow(&host); Settle();
    const int classic_hint = qApp->style()->styleHint(QStyle::SH_UnderlineShortcut, nullptr, with);
    const auto same_picture = [&] { Settle(); return with->grab().toImage() == without->grab().toImage(); };
    QCOMPARE(with->size(), without->size());
    QCOMPARE(same_picture(), classic_hint == 0);
    Theme("Abyss");
    QCOMPARE(qApp->style()->styleHint(QStyle::SH_UnderlineShortcut, nullptr, with), 0);
    QCOMPARE(qApp->style()->styleHint(QStyle::SH_UnderlineShortcut, nullptr, label), 0);
    QVERIFY(same_picture());
    // The mnemonic is still registered: hiding the underline changes nothing
    // about the shortcut (minimal delivers no Alt+S to the shortcut map, so
    // the registration is what can be checked here).
    QCOMPARE(with->shortcut(), QKeySequence::mnemonic("&Send"));
    QVERIFY(without->shortcut().isEmpty());
    Theme("Light");
    QCOMPARE(qApp->style()->styleHint(QStyle::SH_UnderlineShortcut, nullptr, with), classic_hint);
    QCOMPARE(same_picture(), classic_hint == 0);
}

void AbyssTests::buttonRows()
{
    // A minimum height above the maximum fails quietly: the layout places a
    // widget by its maximum and Qt then draws it at its minimum, so it hangs
    // below its row and the parent cuts off what sticks out. That took the
    // bottom edge off OK and Cancel in the passphrase dialog.
    RestoreAppearance restore;
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);

    // The dialog as reported: the buttons keep their height, inside their row,
    // and a classic theme gets its own limits back.
    Theme("Light");
    AskPassphraseDialog unlock(AskPassphraseDialog::Unlock, nullptr);
    unlock.show(); Settle();
    auto* box = unlock.findChild<QDialogButtonBox*>("buttonBox");
    QVERIFY(box);
    const QList<QAbstractButton*> buttons = box->buttons();
    QCOMPARE(buttons.size(), 2);
    const int classic_height = buttons[0]->height();
    Theme("Abyss"); Settle();
    for (QAbstractButton* button : buttons) {
        QCOMPARE(button->height(), 42); // 34 of content, 3 + 3 of padding, 1 + 1 of border.
        QCOMPARE(button->minimumHeight(), button->maximumHeight());
        QVERIFY(box->rect().contains(button->geometry()));
    }
    Theme("Light"); Settle();
    for (QAbstractButton* button : buttons) {
        QCOMPARE(button->height(), classic_height);
        QVERIFY(box->rect().contains(button->geometry()));
    }
    unlock.hide();

    // Everywhere else: every widget of each window, shown or not, and every
    // button that is on show.
    Theme("Abyss");
    const auto problems = [](QWidget& window, bool check_overflow) {
        QStringList found;
        QList<QWidget*> widgets = window.findChildren<QWidget*>();
        widgets.prepend(&window);
        for (QWidget* widget : widgets) {
            widget->ensurePolished();
            const QString name = QString("%1#%2").arg(widget->metaObject()->className(), widget->objectName());
            // Inherited and in every theme, not an Abyss rule: general.css gives the
            // debug window's ban heading a 30px minimum plus a 15px margin over the
            // form's 32px maximum. On the polish list; not this patch.
            if (widget->objectName() == "banHeading") continue;
            if (widget->minimumHeight() > widget->maximumHeight()) {
                found << QString("%1 height %2 > %3").arg(name).arg(widget->minimumHeight()).arg(widget->maximumHeight());
            }
            if (widget->minimumWidth() > widget->maximumWidth()) {
                found << QString("%1 width %2 > %3").arg(name).arg(widget->minimumWidth()).arg(widget->maximumWidth());
            }
            if (check_overflow && qobject_cast<QPushButton*>(widget) && !widget->isWindow() && widget->isVisible() &&
                !widget->parentWidget()->rect().contains(widget->geometry())) {
                found << QString("%1 outside its parent").arg(name);
            }
        }
        return found.join("; ");
    };
    AskPassphraseDialog encrypt(AskPassphraseDialog::Encrypt, nullptr);
    AskPassphraseDialog unlock_mixing(AskPassphraseDialog::UnlockMixing, nullptr);
    AskPassphraseDialog change(AskPassphraseDialog::ChangePass, nullptr);
    QMessageBox message(QMessageBox::Warning, "Warning", "A question.", QMessageBox::Ok | QMessageBox::Cancel);
    // The appearance page lists the loaded family's weights and asserts
    // without fonts (appearanceFonts skips for the same reason): on the
    // font-less platform the sweep leaves this one dialog out.
    std::unique_ptr<OptionsDialog> options;
    if (GUIUtil::fontsLoaded()) {
        options = std::make_unique<OptionsDialog>(nullptr, true);
        options->setModel(fixture.options.get());
    }
    SignVerifyMessageDialog sign(nullptr);
    sign.setModel(fixture.model.get());
    OpenURIDialog uri(nullptr);
    CCoinControl control;
    CoinControlDialog coins(control, fixture.model.get());
    HelpMessageDialog help(nullptr, HelpMessageDialog::cmdline);
    QRDialog qr;
    AddressBookPage addresses(AddressBookPage::ForEditing, AddressBookPage::SendingTab);
    addresses.setModel(fixture.model->getAddressTableModel());
    SendCoinsDialog send;
    send.setModel(fixture.model.get());
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    TransactionView transactions;
    transactions.setModel(fixture.model.get());
    BitcoinGUI main_window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    main_window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&main_window] { main_window.setClientModel(nullptr); });
    main_window.addWallet(fixture.model.get());
    for (QWidget* page : QList<QWidget*>{&addresses, &send, &receive, &transactions, &main_window}) {
        page->resize(1280, 850);
    }
    QList<QWidget*> windows{&unlock, &encrypt, &unlock_mixing, &change, &message, &sign, &uri, &coins,
                            &help, &qr, &addresses, &send, &receive, &transactions, &main_window};
    if (options) windows.insert(5, options.get());
    for (QWidget* window : windows) {
        window->show(); Settle();
        // The main window clamps itself to the screen; on minimal's 240x320 its
        // cards are squeezed below their content, which says nothing about a
        // row cutting its button off (initialWindowGeometry skips for the same
        // reason). The limits are checked regardless of size.
        const bool squeezed = window == &main_window && window->size() != QSize(1280, 850);
        if (squeezed) qInfo() << "main window is" << window->size() << ": its overflow check needs a larger screen";
        const QString found = problems(*window, !squeezed);
        QVERIFY2(found.isEmpty(), qPrintable(QString("%1: %2").arg(window->metaObject()->className(), found)));
        window->hide();
    }

    // Opt-in pictures of what was reported and of the taller buttons.
    if (!output.isEmpty()) {
        QVERIFY(QDir().mkpath(output));
        const auto capture = [&](QWidget& window, const char* name) {
            window.show(); Settle();
            const bool saved = window.grab().save(QDir(output).filePath(QString("Abyss-buttons-%1.png").arg(name)));
            window.hide();
            return saved;
        };
        QVERIFY(capture(unlock, "unlock"));
        QVERIFY(capture(message, "message"));
        QVERIFY(capture(receive, "receive"));
        QVERIFY(capture(send, "send"));
    }
}

void AbyssTests::walletGoneWhileAdding()
{
    // Building a wallet's view spins the event loop (SendCoinsDialog::addEntry),
    // and that can deliver a queued unload: createwallet followed at once by
    // unloadwallet deleted the model under a view still being built, and the view
    // then crashed on it. The unload here is the real one, queued to the real
    // controller before the window starts building views.
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    NodeContext& context = *m_node.context();
    const auto loader = interfaces::MakeWalletLoader(*context.chain, context.coinjoin_loader, *Assert(context.args));
    context.wallet_loader = loader.get();
    auto second = std::make_shared<CWallet>(context.chain.get(), context.coinjoin_loader.get(), "second", CreateMockWalletDatabase());
    AddWallet(second);
    second->LoadWallet();
    second->GetOrCreateLegacyScriptPubKeyMan();
    // Before the loader goes: it would wait for the release of the wallets still
    // registered with it, and this test holds on to both.
    const auto forget = interfaces::MakeHandler([&] {
        context.wallet_loader = nullptr;
        RemoveWallet(second, std::nullopt);
        RemoveWallet(fixture.wallet, std::nullopt);
    });

    for (const char* theme : {"Abyss", "Light"}) {
        Theme(theme);
        // The wallet whose view is being built, and the next one in line.
        for (const size_t doomed : {size_t{0}, size_t{1}}) {
            BitcoinGUI window(m_node, style.get());
            interfaces::BlockAndHeaderTipInfo tip{};
            window.setClientModel(fixture.client.get(), &tip);
            WalletController controller(*fixture.client, nullptr);
            const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
            int removed = 0;
            QObject::connect(&controller, &WalletController::walletRemoved, [&removed] { ++removed; });
            const std::vector<WalletModel*> models = controller.getOpenWallets();
            QCOMPARE(models.size(), size_t{2});
            WalletModel* const survivor = models[1 - doomed];

            Q_EMIT models[doomed]->unload();
            QCOMPARE(removed, 0);
            window.setWalletController(&controller);
            // Nothing here spun the loop: only the building of a view delivered it.
            QCOMPARE(removed, 1);
            QVERIFY(controller.getOpenWallets() == std::vector<WalletModel*>{survivor});
            QList<WalletView*> views = window.findChildren<WalletView*>();
            QCOMPARE(views.size(), 1);
            QCOMPARE(views[0]->getWalletModel(), survivor);
            Settle();

            // The one left behaves as ever: its own unload takes its view with it.
            Q_EMIT survivor->unload();
            Settle();
            QCOMPARE(removed, 2);
            QVERIFY(controller.getOpenWallets().empty());
            QVERIFY(window.findChildren<WalletView*>().isEmpty());
        }
    }
}

//! A page as the window shows it: Abyss pages leave their background to the sky behind them.
static QPixmap PageImage(QWidget& page)
{
    QPixmap picture = page.grab();
    if (!GUIUtil::isModernTheme()) return picture;
    picture.fill(QColor("#050d1a"));
    page.render(&picture, QPoint(), QRegion(), QWidget::DrawChildren);
    return picture;
}

void AbyssTests::pageHeaders()
{
    // Every page says where you are the same way: its name and what it is for,
    // at the same place and in the same type, so that nothing jumps when moving
    // between pages. The classic themes have no such header.
    RestoreAppearance restore;
    QSettings settings;
    const QStringList tabs{"fShowMultisigTab", "fShowMasternodesTab", "fShowGovernanceTab"};
    std::map<QString, QVariant> saved_tabs;
    for (const QString& tab : tabs) {
        saved_tabs.emplace(tab, settings.value(tab));
        settings.setValue(tab, true);
    }
    const auto restore_tabs = interfaces::MakeHandler([saved_tabs] {
        QSettings settings;
        for (const auto& [tab, value] : saved_tabs) {
            if (value.isValid()) settings.setValue(tab, value); else settings.remove(tab);
        }
    });
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto save = [&output](QWidget* page, const QString& name) {
        return output.isEmpty() || (QDir().mkpath(output) && PageImage(*page).save(QDir(output).filePath(name + ".png")));
    };
    const auto named = [](QWidget* page, const char* a, const char* b) -> QLabel* {
        for (QLabel* label : page->findChildren<QLabel*>()) {
            if (label->objectName() == a || label->objectName() == b) return label;
        }
        return nullptr;
    };
    const auto title_of = [&named](QWidget* page) { return named(page, "abyssPageTitle", "modernOverviewTitle"); };
    const auto subtitle_of = [&named](QWidget* page) { return named(page, "abyssPageSubtitle", "modernOverviewSubtitle"); };

    Theme("Light");
    WalletView view(nullptr);
    // Larger than any page's minimum in any theme, with or without fonts, so that
    // the view never changes size: a table's stretched last column keeps its width
    // when a view narrows in one go, whatever the theme.
    const QSize view_size{1800, 1000};
    view.resize(view_size);
    view.show(); Settle();
    // A wallet with CoinJoin has this card; without a wallet model it stays hidden.
    view.widget(0)->findChild<QFrame*>("frameCoinJoin")->setVisible(true);
    const QStringList titles{"Overview", "Transactions", "Receive DeFCoN", "Send DeFCoN", "CoinJoin", "Multisig", "Masternodes", "Governance"};
    QCOMPARE(view.count(), titles.size());
    // Which field has the keyboard depends on the way through the pages, not on
    // the theme, and a field with the keyboard looks different.
    const auto open = [&view](QWidget* page) {
        view.setCurrentWidget(page); Settle();
        if (QWidget* focus = QApplication::focusWidget()) focus->clearFocus();
        Settle();
    };
    // In a classic theme the pages keep the margins they have on their own, and
    // the empty Multisig page's note takes no free room.
    MasternodeList own_masternodes;
    GovernanceList own_governance;
    const auto classic_layouts = [&] {
        QCOMPARE(view.widget(6)->layout()->contentsMargins(), own_masternodes.layout()->contentsMargins());
        QCOMPARE(view.widget(7)->layout()->contentsMargins(), own_governance.layout()->contentsMargins());
        auto* multisig_box = qobject_cast<QBoxLayout*>(view.widget(5)->layout());
        QVERIFY(multisig_box);
        for (QLabel* label : view.widget(5)->findChildren<QLabel*>()) {
            const int item = multisig_box->indexOf(label);
            if (item >= 0) QCOMPARE(multisig_box->stretch(item), 0);
        }
    };
    classic_layouts();
    std::vector<QImage> classic;
    for (int i = 0; i < view.count(); ++i) {
        QWidget* page = view.widget(i);
        open(page);
        QLabel* title = title_of(page);
        QVERIFY2(!title || !title->isVisible(), qPrintable(titles[i]));
        QVERIFY(save(page, QString("Light-page-%1").arg(i)));
        classic.push_back(page->grab().toImage());
    }

    Theme("Abyss"); Settle();
    std::optional<QPoint> corner;
    std::optional<QFont> title_font, subtitle_font;
    for (int i = 0; i < view.count(); ++i) {
        QWidget* page = view.widget(i);
        open(page);
        QLabel* title = title_of(page);
        QLabel* subtitle = subtitle_of(page);
        QVERIFY2(title && subtitle, qPrintable(titles[i]));
        QVERIFY2(title->isVisible() && subtitle->isVisible(), qPrintable(titles[i]));
        QCOMPARE(title->text(), titles[i]);
        QVERIFY2(subtitle->text().endsWith('.'), qPrintable(subtitle->text()));
        QVERIFY(save(page, QString("Abyss-page-%1").arg(i)));
        const QPoint position = OnPage(*page, title).topLeft();
        qInfo() << "PAGE_HEADER" << titles[i] << position << OnPage(*page, subtitle) << title->font().toString() << subtitle->font().toString();
        if (!corner) {
            corner = position;
            title_font = title->font();
            subtitle_font = subtitle->font();
        }
        QCOMPARE(position, *corner);
        QVERIFY2(title->font() == *title_font, qPrintable(titles[i] + ": " + title->font().toString() + " vs " + title_font->toString()));
        QVERIFY2(subtitle->font() == *subtitle_font, qPrintable(titles[i] + ": " + subtitle->font().toString() + " vs " + subtitle_font->toString()));
        // The header keeps together, however much room the page has to spare.
        QVERIFY2(OnPage(*page, subtitle).top() - OnPage(*page, title).bottom() <= 10, qPrintable(titles[i]));
    }
    // The titles are 22 points, the Overview's as well. Without the
    // application fonts the sizes are not set (updateFonts returns first).
    if (GUIUtil::fontsLoaded()) QCOMPARE(title_font->pointSizeF(), GUIUtil::getScaledFontSize(22));
    // An empty Multisig page keeps its buttons under the header.
    QWidget* multisig = view.widget(5);
    open(multisig);
    QVERIFY(OnPage(*multisig, multisig->findChild<QPushButton*>("multisigCreate")).top() < multisig->height() / 3);

    // The same in a wallet that starts in Abyss: a page built before it joins the
    // view gets a window's margins from the style, not a child's.
    {
        WalletView started(nullptr);
        started.resize(view_size);
        started.show(); Settle();
        for (int i = 0; i < started.count(); ++i) {
            QWidget* page = started.widget(i);
            started.setCurrentWidget(page); Settle();
            QVERIFY2(OnPage(*page, title_of(page)).topLeft() == *corner, qPrintable(titles[i]));
        }
    }

    // Back in a classic theme: every page as it was, to the pixel.
    Theme("Light"); Settle();
    QCOMPARE(view.size(), view_size);
    classic_layouts();
    QStringList differing;
    for (int i = 0; i < view.count(); ++i) {
        QWidget* page = view.widget(i);
        open(page);
        QLabel* title = title_of(page);
        QVERIFY2(!title || !title->isVisible(), qPrintable(titles[i]));
        if (page->grab().toImage() != classic[i]) differing << titles[i];
    }
    QVERIFY2(differing.isEmpty(), qPrintable(differing.join(", ")));
}

void AbyssTests::primaryButtons()
{
    // One blue button to a page at most, so that the page says what it is for.
    // The rest take the dark secondary style.
    RestoreAppearance restore;
    QSettings settings;
    const QVariant multisig_tab = settings.value("fShowMultisigTab");
    settings.setValue("fShowMultisigTab", true);
    const auto restore_tab = interfaces::MakeHandler([multisig_tab] {
        QSettings settings;
        if (multisig_tab.isValid()) settings.setValue("fShowMultisigTab", multisig_tab); else settings.remove("fShowMultisigTab");
    });
    WalletFixture fixture(m_node);
    Theme("Abyss");
    WalletView view(nullptr);
    view.setClientModel(fixture.client.get());
    view.setWalletModel(fixture.model.get());
    view.showOutOfSyncWarning(false);
    view.resize(1042, 850);
    view.show(); Settle();
    auto* coinjoin = view.widget(0)->findChild<QFrame*>("frameCoinJoin");
    auto* toggle = view.widget(0)->findChild<QPushButton*>("toggleCoinJoin");
    QVERIFY(coinjoin && toggle);
    coinjoin->setEnabled(true);
    view.widget(0)->findChild<QPushButton*>("coinJoinRowShow")->click(); // Keeps it open across the status timer.
    coinjoin->show();
    toggle->setEnabled(true);
    const QColor primary("#0f75d6");
    const auto blue = [&primary](QWidget* page) {
        QStringList found;
        for (QPushButton* button : page->findChildren<QPushButton*>()) {
            if (!button->isVisible() || !button->isEnabled()) continue;
            const QImage image = button->grab().toImage();
            // Inside the border, left of the text.
            if (image.pixelColor(6, image.height() / 2) == primary) found << button->objectName();
        }
        return found;
    };
    const std::vector<std::pair<const char*, QStringList>> expected{
        {"Overview", {"stakingButton"}},
        {"Transactions", {"emptyStateAction"}},
        {"Receive", {"abyssReceiveCopy"}},
        {"Send", {"sendButton"}},
        {"CoinJoin", {"sendButton"}},
        {"Multisig", {"multisigCreate"}},
    };
    QCOMPARE(view.count(), int(expected.size()));
    for (int i = 0; i < view.count(); ++i) {
        view.setCurrentWidget(view.widget(i)); Settle();
        const QStringList found = blue(view.widget(i));
        QVERIFY2(found == expected[size_t(i)].second, qPrintable(QString("%1: %2").arg(expected[size_t(i)].first, found.join(','))));
    }
    view.setCurrentWidget(view.widget(0)); Settle();
    QVERIFY(toggle->isVisible() && toggle->isEnabled());
    // Also those a page shows only now and then. Each still reads as disabled:
    // the secondary rules outrank the general one for that state, so each has its
    // own, and its text goes dim. The text is the brightest thing inside the border.
    const auto brightest = [](const QImage& image) {
        int lightness = 0;
        for (int y = image.height() / 4; y < image.height() * 3 / 4; ++y) {
            for (int x = 8; x < image.width() - 8; ++x) lightness = std::max(lightness, image.pixelColor(x, y).lightness());
        }
        return lightness;
    };
    constexpr int DIM_TEXT{140};
    std::vector<QPushButton*> secondary{toggle, view.widget(1)->findChild<QPushButton*>("exportButton")};
    for (const char* name : {"pushButtonCoinControl", "buttonChooseFee", "buttonMinimizeFee", "useAvailableBalanceButton"}) {
        secondary.push_back(view.widget(3)->findChild<QPushButton*>(name));
    }
    for (QPushButton* button : secondary) {
        QVERIFY(button);
        button->setEnabled(true);
        const QImage enabled = button->grab().toImage();
        QVERIFY2(enabled.pixelColor(6, enabled.height() / 2) == QColor("#0b1727"), qPrintable(button->objectName()));
        if (GUIUtil::fontsLoaded()) QVERIFY2(brightest(enabled) > DIM_TEXT, qPrintable(button->objectName()));
        button->setEnabled(false);
        const QImage disabled = button->grab().toImage();
        QVERIFY2(disabled != enabled, qPrintable(button->objectName()));
        QVERIFY2(brightest(disabled) < DIM_TEXT, qPrintable(button->objectName()));
        button->setEnabled(true);
    }
    // The Receive page's dark New address answers a press like the other
    // secondary buttons do, with the primary blue border; its request form,
    // once opened, adds no second blue button.
    {
        view.setCurrentWidget(view.widget(2)); Settle();
        auto* fresh = view.widget(2)->findChild<QPushButton*>("abyssReceiveNewAddress");
        QVERIFY(fresh && fresh->isVisible());
        const QImage up = fresh->grab().toImage();
        fresh->setDown(true);
        const QImage down = fresh->grab().toImage();
        fresh->setDown(false);
        QVERIFY(down != up);
        QCOMPARE(down.pixelColor(6, down.height() / 2), QColor("#10263e"));
        view.widget(2)->findChild<QPushButton*>("abyssReceiveRequestToggle")->click(); Settle();
        auto* create = view.widget(2)->findChild<QPushButton*>("receiveButton");
        QVERIFY(create && create->isVisible() && create->isEnabled());
        QCOMPARE(blue(view.widget(2)), QStringList{"abyssReceiveCopy"});
    }
    // The dialogs a page opens keep their own blue OK: the page's rule stops at the page.
    auto* multisig = view.widget(5);
    QDialog dialog(multisig);
    QPushButton inside_dialog("OK", &dialog);
    dialog.show(); Settle();
    QCOMPARE(inside_dialog.grab().toImage().pixelColor(6, inside_dialog.height() / 2), primary);
    dialog.hide();
    // The two pages without buttons of their own stay without them.
    MasternodeList masternodes;
    GovernanceList governance;
    for (QWidget* page : {static_cast<QWidget*>(&masternodes), static_cast<QWidget*>(&governance)}) {
        page->resize(1042, 850);
        page->show(); Settle();
        QVERIFY(blue(page).isEmpty());
        page->hide();
    }
}

void AbyssTests::overviewColumns()
{
    // The balances and CoinJoin cards read as one table: the labels start at the
    // card's edge, in a column of the same width, the amounts under each other.
    if (!GUIUtil::fontsLoaded()) QSKIP("Text positions require a font-capable platform; run minimal:enable_fonts");
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    auto* coinjoin = page.findChild<QFrame*>("frameCoinJoin");
    QVERIFY(coinjoin);
    // Abyss keeps the card out of the way until mixing; the row's link opens it for good.
    page.findChild<QPushButton*>("coinJoinRowShow")->click();
    coinjoin->show();
    const QStringList labels{"labelBalanceText", "labelPendingText", "labelImmatureText", "labelTotalText", "labelCoinJoinEnabledText",
                             "labelCompletitionText", "labelAnonymizedText", "labelAmountAndRoundsText", "labelSubmittedDenomText"};
    const QStringList amounts{"labelBalance", "labelUnconfirmed", "labelImmature", "labelTotal", "labelCoinJoinEnabled",
                              "labelAnonymized", "labelAmountRounds", "labelSubmittedDenom"};
    // A row with nothing in it hides itself, also on a theme change; the checks want them all.
    const auto show_all = [&] {
        for (const QString& name : labels + amounts + QStringList{"labelSpendable"}) {
            auto* label = page.findChild<QLabel*>(name);
            QVERIFY2(label, qPrintable(name));
            label->show();
        }
    };
    show_all();
    // Where the text starts: a label's margin can indent it inside a rectangle that
    // lines up. Two pixels are left for the shapes of the first letters.
    const auto text_left = [&](const QString& name) {
        auto* label = page.findChild<QLabel*>(name);
        const QImage image = label->grab().toImage().convertToFormat(QImage::Format_ARGB32);
        for (int x = 0; x < image.width(); ++x) {
            for (int y = 0; y < image.height(); ++y) {
                if (image.pixel(x, y) != image.pixel(0, 0)) return OnPage(page, label).left() + int(x / image.devicePixelRatio());
            }
        }
        return -1;
    };
    const auto problems = [&] {
        QStringList found;
        const int left = OnPage(page, page.findChild<QLabel*>(labels[0])).left();
        const int width = page.findChild<QLabel*>(labels[0])->width();
        const int amount_left = OnPage(page, page.findChild<QLabel*>(amounts[0])).left();
        for (const QString& name : labels) {
            auto* label = page.findChild<QLabel*>(name);
            if (OnPage(page, label).left() != left) found << name + " left";
            if (label->width() != width) found << QString("%1 width %2 not %3").arg(name).arg(label->width()).arg(width);
            if (!(label->alignment() & Qt::AlignLeft)) found << name + " alignment";
        }
        for (const QString& name : amounts) {
            if (OnPage(page, page.findChild<QLabel*>(name)).left() != amount_left) {
                found << QString("%1 at %2 not %3").arg(name).arg(OnPage(page, page.findChild<QLabel*>(name)).left()).arg(amount_left);
            }
        }
        // The card titles start where the labels do.
        for (const char* name : {"label_5", "labelCoinJoinHeader"}) {
            if (qAbs(text_left(name) - text_left(labels[0])) > 2) found << QString("%1 text at %2 not %3").arg(name).arg(text_left(name)).arg(text_left(labels[0]));
        }
        if (qAbs(text_left("labelSpendable") - text_left(amounts[0])) > 2) found << QString("labelSpendable text at %1 not %2").arg(text_left("labelSpendable")).arg(text_left(amounts[0]));
        return found.join("; ");
    };
    page.resize(1280, 850);
    page.show(); Settle();
    QCOMPARE(problems(), QString());
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) QVERIFY(QDir().mkpath(output) && PageImage(page).save(QDir(output).filePath("Abyss-overview-columns.png")));
    // A larger font widens the column on both cards together.
    const int column = page.findChild<QLabel*>(labels[0])->width();
    const auto font_scale = [](int scale) {
        GUIUtil::setFontScale(scale);
        GUIUtil::updateFonts(); Settle();
    };
    // Back to the normal size. A layout can ask for the labels' size hints before
    // the page gets to lower their minimums, and the column has to come back anyway.
    const auto font_back = [&] {
        GUIUtil::setFontScale(0);
        GUIUtil::updateFonts();
        for (const QString& name : labels) page.findChild<QLabel*>(name)->sizeHint();
        Settle();
    };
    // The classic themes keep their own columns: the page back from Abyss is a
    // fresh page's equal, at whatever font size the user keeps. Read before the
    // fresh page is built, whose constructor updates every font.
    const auto classic_columns = [&] {
        std::map<QString, std::pair<int, Qt::Alignment>> back;
        for (const QString& name : labels) {
            auto* label = page.findChild<QLabel*>(name);
            back.emplace(name, std::make_pair(label->minimumWidth(), label->alignment()));
        }
        const int back_spacing = page.findChild<QFormLayout*>("coinJoinFormLayout")->horizontalSpacing();
        OverviewPage fresh;
        fresh.resize(1280, 850);
        fresh.show(); Settle();
        for (const QString& name : labels) {
            auto* original = fresh.findChild<QLabel*>(name);
            const auto& [minimum, alignment] = back.at(name);
            QVERIFY2(minimum == original->minimumWidth(), qPrintable(QString("%1 %2 %3").arg(name).arg(minimum).arg(original->minimumWidth())));
            QVERIFY2(alignment == original->alignment(), qPrintable(name));
        }
        QCOMPARE(back_spacing, fresh.findChild<QFormLayout*>("coinJoinFormLayout")->horizontalSpacing());
    };
    font_scale(50);
    QCOMPARE(problems(), QString());
    QVERIFY(page.findChild<QLabel*>(labels[0])->width() > column);
    font_back();
    QCOMPARE(problems(), QString());
    QCOMPARE(page.findChild<QLabel*>(labels[0])->width(), column);
    Theme("Light"); Settle();
    classic_columns();
    // Again with the larger font kept across the change of theme.
    Theme("Abyss"); Settle();
    show_all(); Settle();
    QCOMPARE(problems(), QString());
    font_scale(50);
    QCOMPARE(problems(), QString());
    Theme("Light"); Settle();
    classic_columns();
    // And back once more: the column still shrinks to what it was.
    Theme("Abyss"); Settle();
    show_all(); Settle();
    font_back();
    QCOMPARE(problems(), QString());
    QCOMPARE(page.findChild<QLabel*>(labels[0])->width(), column);
}

void AbyssTests::transactionFilters()
{
    // Abyss says what its filters filter, instead of two lists reading "All",
    // starts their row at the table's left edge, and has no empty scroll bar
    // strip beside a list with nothing to scroll.
    RestoreAppearance restore;
    Theme("Light");
    WalletFixture fixture(m_node);
    TransactionView view(nullptr);
    view.setModel(fixture.model.get());
    view.resize(1042, 600);
    view.show(); Settle();
    QComboBox* date = nullptr;
    QComboBox* type = nullptr;
    for (QComboBox* combo : view.findChildren<QComboBox*>()) {
        if (combo->findText(TransactionView::tr("Today")) >= 0) date = combo;
        if (combo->findText(TransactionView::tr("Most Common")) >= 0) type = combo;
    }
    auto* amount = view.findChild<QLineEdit*>("amountWidget");
    auto* table = view.findChild<QTableView*>("transactionView");
    QVERIFY(date && type && amount && table);
    const QVariant date_all = date->itemData(0);
    const QVariant type_all = type->itemData(0);
    const int classic_gap = view.width() - (amount->x() + amount->width());
    const auto classic_state = [&] {
        QCOMPARE(date->itemText(0), TransactionView::tr("All"));
        QCOMPARE(type->itemText(0), TransactionView::tr("All"));
        QVERIFY(date->toolTip().isEmpty() && type->toolTip().isEmpty() && amount->toolTip().isEmpty());
        // The filters stand over their columns: the status column's width before the first.
        QCOMPARE(date->x(), int(TransactionView::STATUS_COLUMN_WIDTH) - 2);
#ifndef Q_OS_MAC
        QCOMPARE(table->verticalScrollBarPolicy(), Qt::ScrollBarAlwaysOn);
        QVERIFY(classic_gap > 0);
#endif
        QCOMPARE(view.width() - (amount->x() + amount->width()), classic_gap);
    };
    classic_state();

    Theme("Abyss"); Settle();
    QCOMPARE(date->itemText(0), TransactionView::tr("Any date"));
    QCOMPARE(type->itemText(0), TransactionView::tr("Any type"));
    QVERIFY(!date->toolTip().isEmpty() && !type->toolTip().isEmpty() && !amount->toolTip().isEmpty());
    // Only the words: the filters mean what they meant.
    QCOMPARE(date->itemData(0), date_all);
    QCOMPARE(type->itemData(0), type_all);
    QCOMPARE(date->currentIndex(), 0);
    // The row starts where the table does.
    QCOMPARE(date->x(), table->x());
#ifndef Q_OS_MAC
    QCOMPARE(table->verticalScrollBarPolicy(), Qt::ScrollBarAsNeeded);
    QVERIFY(!table->verticalScrollBar()->isVisible());
    // The filter row reaches the list's right edge.
    QCOMPARE(amount->x() + amount->width(), table->x() + table->width());
#endif
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) QVERIFY(QDir().mkpath(output) && PageImage(view).save(QDir(output).filePath("Abyss-transaction-filters.png")));

    Theme("Light"); Settle();
    classic_state();
}

void AbyssTests::fontsAfterDeletedWidgets()
{
    // GUIUtil files its font requests in a map sorted by widget, and a deleted
    // widget's entry turns null where it stands. A request filed while one was
    // there could land where updateFonts() never finds it, and the new widget
    // kept the default size.
    if (!GUIUtil::fontsLoaded()) QSKIP("Font sizes require minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    Theme("Abyss");
    GUIUtil::updateFonts();
    QWidget parent;
    const auto requested = [&parent] {
        auto* label = new QLabel("x", &parent);
        GUIUtil::setFont({label}, GUIUtil::FontWeight::Normal, 37);
        return label;
    };
    std::vector<QLabel*> before;
    for (int i = 0; i < 256; ++i) before.push_back(requested());
    GUIUtil::updateFonts();
    const QFont wanted = before.front()->font();
    QVERIFY(wanted.pointSize() > 30);
    for (size_t i = 0; i < before.size(); i += 2) delete before[i];
    std::vector<QLabel*> after;
    for (int i = 0; i < 256; ++i) after.push_back(requested());
    GUIUtil::updateFonts();
    const auto missed = std::count_if(after.begin(), after.end(), [&wanted](QLabel* label) { return label->font() != wanted; });
    QCOMPARE(int(missed), 0);
}

void AbyssTests::coinJoinWidgetsPerPage()
{
    // OverviewPage::coinJoinStatus() kept its "already applied" state in
    // function-local statics, shared by every page in the process: a second
    // page -- another wallet, or a recreated window -- skipped its first update
    // and showed the advanced CoinJoin widgets with the advanced UI off. That
    // made the second window 78 px taller in initialWindowGeometry. Two windows
    // open at once must agree.
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    std::vector<std::unique_ptr<BitcoinGUI>> windows;
    const auto detach = interfaces::MakeHandler([&] {
        for (auto& window : windows) window->setClientModel(nullptr);
    });
    for (int i = 0; i < 2; ++i) {
        auto window = std::make_unique<BitcoinGUI>(m_node, style.get());
        interfaces::BlockAndHeaderTipInfo tip{};
        window->setClientModel(fixture.client.get(), &tip);
        window->addWallet(fixture.model.get());
        windows.push_back(std::move(window));
    }
    QVERIFY(!fixture.model->getOptionsModel()->getShowAdvancedCJUI());
    for (size_t i = 0; i < windows.size(); ++i) {
        auto* overview = windows[i]->findChild<OverviewPage*>();
        QVERIFY(overview);
        for (const char* name : {"labelCompletitionText", "coinJoinProgress", "labelSubmittedDenomText", "labelSubmittedDenom"}) {
            auto* widget = overview->findChild<QWidget*>(name);
            QVERIFY(widget);
            QVERIFY2(widget->isHidden(), qPrintable(QString("window %1 shows %2 without the advanced CoinJoin UI").arg(i).arg(name)));
        }
    }
}

void AbyssTests::quickControls()
{
    const bool high_dpi = QCoreApplication::testAttribute(Qt::AA_UseHighDpiPixmaps);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    const auto restore_dpi = interfaces::MakeHandler([high_dpi] { QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps, high_dpi); });
    if (!GUIUtil::fontsLoaded()) QSKIP("Quick-control geometry requires minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name); // Keep this test's isolated QSettings scope.
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.resize(1280, 850);
    window.show(); Settle();
    auto* row = window.findChild<QWidget*>("abyssQuickControls");
    auto* lock = window.findChild<QToolButton*>("walletLockButton");
    auto* selector = window.findChild<QWidget*>("walletSelector");
    QVERIFY(row && lock && selector);
    QVERIFY(row->isVisible());
    QVERIFY(!lock->isEnabled()); // No wallet: visible state, no operation.
    const QString no_wallet = BitcoinGUI::tr("No wallet loaded.");
    QCOMPARE(lock->toolTip(), no_wallet);
    QCOMPARE(lock->accessibleName(), no_wallet);
    window.addWallet(fixture.model.get()); Settle();
    QVERIFY(selector->isHidden()); // One wallet does not need a selector.
    QVERIFY(lock->isVisible()); // The action remains available nevertheless.
    QVERIFY(lock->isEnabled());
    QCOMPARE(lock->toolTip(), BitcoinGUI::tr("Wallet is <b>unencrypted</b>. Click to encrypt it."));
    QCOMPARE(lock->accessibleName(), window.findChild<QAction*>("encryptWalletAction")->text().remove('&'));
    QCOMPARE(lock->parentWidget(), row);
    // Keep the four controls in the window's top-right corner on every page,
    // without overlapping the menus or consuming a sidebar navigation slot.
    auto* navigation = window.findChild<QToolBar*>("navigationToolBar");
    auto* top_bar = window.findChild<QToolBar*>("abyssQuickControlsBar");
    QVERIFY(navigation);
    QVERIFY(!navigation->isAncestorOf(row));
    QVERIFY(row->minimumSizeHint().width() <= 238);
    const auto verify_position = [&] {
        const QRect position = OnPage(window, row);
        QVERIFY(position.right() >= window.width() - 16);
        QVERIFY(position.bottom() < OnPage(window, window.centralWidget()).top());
        if (top_bar) {
            QVERIFY(top_bar->isVisible());
        } else {
            QCOMPARE(window.menuBar()->cornerWidget(Qt::TopRightCorner), row);
            for (auto* action : window.menuBar()->actions()) {
                QVERIFY(!row->geometry().intersects(window.menuBar()->actionGeometry(action)));
            }
        }
        int previous = -1;
        for (const char* name : {"abyssOptionsButton", "abyssPrivacyButton", "walletLockButton", "abyssConsoleButton"}) {
            const auto* button = row->findChild<QToolButton*>(name);
            QVERIFY(button && button->isVisible());
            QVERIFY(button->x() > previous);
            previous = button->geometry().right();
        }
    };
    for (int width : {958, 1280, 1920}) {
        window.resize(width, 850); Settle();
        window.gotoOverviewPage(); Settle(); verify_position();
        window.gotoSendCoinsPage(); Settle(); verify_position();
        window.gotoReceiveCoinsPage(); Settle(); verify_position();
    }
    window.gotoOverviewPage(); window.resize(1280, 850); Settle();
    qInfo() << "QUICK_LAYOUT" << window.size() << row->size() << "rowMin" << row->minimumSizeHint()
            << "overviewMin" << window.findChild<OverviewPage*>()->minimumWidth();
    for (const char* name : {"abyssOptionsButton", "abyssPrivacyButton", "walletLockButton", "abyssConsoleButton"}) {
        auto* button = row->findChild<QToolButton*>(name);
        QVERIFY(button);
        QVERIFY(button->width() >= 40 && button->height() >= 40);
        QCOMPARE(button->focusPolicy(), Qt::StrongFocus);
        QVERIFY(!button->accessibleName().isEmpty());
        QVERIFY(row->rect().contains(button->geometry()));
    }
    auto* privacy = row->findChild<QToolButton*>("abyssPrivacyButton");
    auto* privacy_action = window.findChild<QAction*>("m_mask_values_action");
    QVERIFY(privacy_action);
    QSignalSpy privacy_signal(&window, &BitcoinGUI::setPrivacy);
    const bool initial = privacy_action->isChecked();
    privacy->click();
    QCOMPARE(privacy_action->isChecked(), !initial);
    QCOMPARE(privacy->isChecked(), !initial);
    QCOMPARE(privacy_signal.count(), 1);
    privacy->setFocus();
    QTest::keyClick(privacy, Qt::Key_Space);
    QCOMPARE(privacy_action->isChecked(), initial);
    QCOMPARE(privacy_signal.count(), 2);
    // Disconnect only operation slots on this disposable window: prove dispatch
    // to existing QActions without opening dialogs or encrypting even a mock wallet.
    for (const char* name : {"optionsAction", "openRPCConsoleAction", "encryptWalletAction", "lockWalletAction", "unlockWalletAction"}) {
        auto* action = window.findChild<QAction*>(name);
        QVERIFY(action);
        QObject::disconnect(action, SIGNAL(triggered(bool)), nullptr, nullptr);
    }
    for (const auto& pair : {std::make_pair("abyssOptionsButton", "optionsAction"), std::make_pair("abyssConsoleButton", "openRPCConsoleAction")}) {
        auto* button = row->findChild<QToolButton*>(pair.first);
        auto* action = window.findChild<QAction*>(pair.second);
        QSignalSpy triggered(action, &QAction::triggered);
        action->setEnabled(false); QVERIFY(!button->isEnabled());
        action->setEnabled(true); QVERIFY(button->isEnabled());
        action->setIcon(QIcon()); QVERIFY(!button->icon().isNull()); // ActionChanged cannot erase artwork.
        button->click(); QCOMPARE(triggered.count(), 1);
    }
    const std::vector<std::pair<int, const char*>> states{
        {WalletModel::Unencrypted, "encryptWalletAction"}, {WalletModel::Locked, "unlockWalletAction"},
        {WalletModel::Unlocked, "lockWalletAction"}, {WalletModel::UnlockedForMixingOnly, "lockWalletAction"}};
    for (const auto& state : states) {
        window.setEncryptionStatus(state.first);
        const char* glyph = state.first == WalletModel::Locked ? "lock" : "lock-open";
        const GUIUtil::ThemedColor color = state.first == WalletModel::Locked ? GUIUtil::ThemedColor::GREEN :
            state.first == WalletModel::UnlockedForMixingOnly ? GUIUtil::ThemedColor::ORANGE : GUIUtil::ThemedColor::RED;
        const QPixmap expected = GUIUtil::getTintedSvgPixmap(QString(":/icons/tabler/") + glyph + ".svg",
            lock->iconSize(), GUIUtil::getThemedQColor(color));
        QCOMPARE(lock->icon().pixmap(window.windowHandle(), lock->iconSize()).toImage(), expected.toImage());
        const auto* status = window.findChild<QLabel*>("labelWalletEncryptionIcon");
        QVERIFY(status);
        QCOMPARE(status->pixmap(Qt::ReturnByValue).toImage(), GUIUtil::getTintedSvgPixmap(QString(":/icons/tabler/") + glyph + ".svg",
            QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), GUIUtil::getThemedQColor(color)).toImage());
        auto* action = window.findChild<QAction*>(state.second);
        action->setEnabled(true);
        QSignalSpy triggered(action, &QAction::triggered);
        QVERIFY(lock->isEnabled());
        lock->click(); QCOMPARE(triggered.count(), 1);
        action->setEnabled(false); QVERIFY(!lock->isEnabled());
    }
    window.setEncryptionStatus(fixture.model->getEncryptionStatus());
    window.setStakingStatus();
    auto* staking = window.findChild<QLabel*>("labelStakingIcon");
    QVERIFY(staking);
    const qint64 cache_key = staking->pixmap(Qt::ReturnByValue).cacheKey();
    window.setStakingStatus();
    QCOMPARE(staking->pixmap(Qt::ReturnByValue).cacheKey(), cache_key);
    auto* proxy = window.findChild<QLabel*>("labelProxyIcon");
    QVERIFY(proxy);
    proxy->clear();
    window.setProxyIcon(false, QString());
    QVERIFY(proxy->isHidden());
    window.setProxyIcon(true, "127.0.0.1:9050");
    QVERIFY(proxy->isVisible()); // First enable in Abyss must show the new artwork.
    const QString proxy_tooltip = proxy->toolTip();
    window.setProxyIcon(false, QString());
    QVERIFY(proxy->isHidden());
    Theme("Light"); Settle();
    QVERIFY(proxy->isHidden()); // Theme redraw must retain cached hidden state.
    window.setProxyIcon(true, "127.0.0.1:9050");
    QVERIFY(proxy->isVisible());
    QCOMPARE(proxy->toolTip(), proxy_tooltip);
    QCOMPARE(proxy->pixmap(Qt::ReturnByValue).toImage(),
        GUIUtil::getIcon("proxy", GUIUtil::ThemedColor::GREEN).pixmap(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE).toImage());
    Theme("Abyss"); Settle();
    window.setProxyIcon(false, QString()); // Restore fixture's actual no-proxy presentation.
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) {
        QVERIFY(QDir().mkpath(output));
        QVERIFY(row->grab().save(QDir(output).filePath("Abyss-quick-controls.png")));
        // Hide only the disposable fixture's sync overlay for this design
        // capture. Production warnings and synchronization logic are unchanged.
        auto* overlay = window.findChild<ModalOverlay*>();
        QVERIFY(overlay);
        overlay->hide(); Settle();
        QVERIFY(window.grab().save(QDir(output).filePath("Abyss-test-wallet-window.png")));
    }
    for (const char* classic : {"Light", "Dark", "Traditional"}) {
        Theme(classic); Settle();
        QVERIFY(row->isHidden());
        if (top_bar) {
            QVERIFY(top_bar->isHidden());
        } else {
            QCOMPARE(window.menuBar()->cornerWidget(Qt::TopRightCorner), window.findChild<QToolButton*>("consoleButton"));
        }
        QCOMPARE(lock->parentWidget(), selector);
        QCOMPARE(lock->focusPolicy(), Qt::NoFocus);
        QCOMPARE(lock->accessibleName(), QString());
        auto* encrypt_action = window.findChild<QAction*>("encryptWalletAction");
        encrypt_action->setEnabled(false);
        // The hidden one-wallet selector can disable its descendants. The
        // button itself must keep the classic explicit-enabled policy.
        QVERIFY(!lock->testAttribute(Qt::WA_ForceDisabled));
        encrypt_action->setEnabled(true);
        QCOMPARE(lock->icon().pixmap(window.windowHandle(), lock->iconSize()).toImage(),
            GUIUtil::getIcon("lock_open", GUIUtil::ThemedColor::RED).pixmap(window.windowHandle(), lock->iconSize()).toImage());
        const auto* status = window.findChild<QLabel*>("labelWalletEncryptionIcon");
        QCOMPARE(status->pixmap(Qt::ReturnByValue).toImage(),
            GUIUtil::getIcon("lock_open", GUIUtil::ThemedColor::RED).pixmap(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE).toImage());
#ifndef Q_OS_MAC
        QVERIFY(window.findChild<QToolButton*>("consoleButton")->isVisible());
#endif
        Theme("Abyss"); Settle();
        QVERIFY(row->isVisible());
        verify_position();
        QCOMPARE(lock->parentWidget(), row);
#ifndef Q_OS_MAC
        QVERIFY(window.findChild<QToolButton*>("consoleButton")->isHidden());
#endif
    }
    window.removeWallet(fixture.model.get()); Settle();
    QVERIFY(!lock->isEnabled()); // A closed wallet leaves no operable stale lock.
    QCOMPARE(lock->toolTip(), no_wallet);
    QCOMPARE(lock->accessibleName(), no_wallet);
    Theme("Light"); Settle();
    QCOMPARE(lock->toolTip(), BitcoinGUI::tr("Wallet is <b>unencrypted</b>. Click to encrypt it."));
    QCOMPARE(lock->accessibleName(), QString());
    Theme("Abyss"); Settle();
    QCOMPARE(lock->toolTip(), no_wallet);
    QCOMPARE(lock->accessibleName(), no_wallet);
    QVERIFY(!lock->isEnabled());
}

void AbyssTests::pairCellLabels()
{
    // A cell given a short text of its own (U3-E): it shows that text, is
    // measured by it and answers to its mnemonic; the action keeps its text,
    // which stays the cell's accessible name and shows as its tooltip.
    RestoreAppearance restore;
    Theme("Abyss");
    QWidget host;
    host.setGeometry(0, 0, 240, 300);
    host.show();
    QApplication::setActiveWindow(&host);
    Settle();
    QMenu menu(&host), plain(&host);
    QAction a("&Al"), b("&Bravo bravo bravo"), c("&Ch");
    const auto cells = AbyssMenus::pairCells(AbyssMenus::addPair(&menu, &a, &b, nullptr, QString(), "&Zu"));
    const auto plain_cells = AbyssMenus::pairCells(AbyssMenus::addPair(&plain, &c, &b));
    QCOMPARE(cells.size(), 2);
    QVERIFY(!cells[0]->hasOwnLabel() && cells[1]->hasOwnLabel());
    QCOMPARE(cells[0]->label(), QString("&Al"));
    QCOMPARE(cells[1]->label(), QString("&Zu"));
    QCOMPARE(b.text(), QString("&Bravo bravo bravo"));
    QCOMPARE(cells[1]->accessibleName(), QString("Bravo bravo bravo"));
    QCOMPARE(plain_cells[1]->label(), QString("&Bravo bravo bravo"));
    QVERIFY2(cells[1]->sizeHint().width() < plain_cells[1]->sizeHint().width(),
             qPrintable(QString("%1 and %2").arg(cells[1]->sizeHint().width()).arg(plain_cells[1]->sizeHint().width())));
    QSignalSpy bravo(&b, &QAction::triggered);
    const auto open = [&] {
        CloseMenus();
        PointAt(&host, host.mapToGlobal(QPoint(230, 290)));
        menu.popup(host.mapToGlobal(QPoint(0, 0)));
        Settle();
        return menu.isVisible();
    };
    // The action's own mnemonic no longer reaches the cell; the label's does.
    QVERIFY(open());
    QTest::keyClick(&menu, Qt::Key_B);
    Settle();
    QCOMPARE(bravo.count(), 0);
    CloseMenus();
    QVERIFY(open());
    QTest::keyClick(&menu, Qt::Key_Z);
    Settle();
    QCOMPARE(bravo.count(), 1);
    QVERIFY(!menu.isVisible());
    // A resting pointer on the labelled cell shows the action's full text.
    QVERIFY(open());
    QToolTip::hideText();
    const QPoint at = cells[1]->mapTo(&menu, cells[1]->rect().center());
    QHelpEvent help(QEvent::ToolTip, at, menu.mapToGlobal(at));
    QApplication::sendEvent(&menu, &help);
    QTRY_COMPARE(QToolTip::text(), QString("Bravo bravo bravo"));
    QToolTip::hideText();
    CloseMenus();
}

void AbyssTests::topMenus_data()
{
    QTest::addColumn<bool>("multisig");
    QTest::newRow("without-multisig") << false;
    QTest::newRow("with-multisig") << true;
}

void AbyssTests::topMenus()
{
    QFETCH(bool, multisig);
    RestoreAppearance restore;
    QSettings().setValue("fShowMultisigTab", multisig);
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    // Start in a classic theme: the new presentation must not change it.
    Theme("Light");
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.resize(1280, 850); window.show(); Settle();
    auto* row = window.findChild<QWidget*>("abyssMenuControls");
    auto* wallet = window.findChild<QMenu*>("abyssWalletMenu");
    auto* tools = window.findChild<QMenu*>("abyssToolsMenu");
    QVERIFY(row && wallet && tools);
    // U3-E: no Security or Staking submenu in the Abyss Wallet menu.
    QVERIFY(!window.findChild<QMenu*>("abyssSecurityMenu"));
    QVERIFY(row->isHidden());
    QCOMPARE(window.classicMenus.size(), 4);
    const auto original_menus = window.classicMenus;
    QMap<QMenu*, QList<QAction*>> original_actions;
    for (QMenu* menu : original_menus) original_actions.insert(menu, menu->actions());
    // Every old operation is still reachable. Options/privacy move to the
    // existing direct controls; all others must be present in the new menus.
    const auto contains = [](QMenu* menu, QAction* target) {
        std::function<bool(QMenu*)> find = [&](QMenu* current) {
            for (QAction* action : current->actions()) {
                if (action == target || (action->menu() && find(action->menu()))) return true;
                // A paired row reaches both of its actions (U3-B).
                for (const auto* cell : AbyssMenus::pairCells(action)) {
                    if (cell->action() == target) return true;
                }
            }
            return false;
        };
        return find(menu);
    };
    // U3-E: Open URI, encrypting, unlocking, locking and staking are left out
    // of the Abyss menus on purpose: the padlock beside the wallet selector and
    // the Overview's staking card do those (both checked below), and a payment
    // link from a browser comes through the system's link handler. The
    // classic menus keep them.
    const QList<QAction*> elsewhere{window.openAction, window.encryptWalletAction, window.unlockWalletAction,
                                    window.lockWalletAction, window.toggleStakingAction};
    for (QMenu* menu : original_menus) {
        for (QAction* action : menu->actions()) {
            if (action->isSeparator() || action == window.optionsAction || action == window.m_mask_values_action) continue;
            if (elsewhere.contains(action)) {
                QVERIFY2(!contains(wallet, action) && !contains(tools, action), qPrintable(action->text()));
                continue;
            }
            QVERIFY2(contains(wallet, action) || contains(tools, action) || contains(original_menus.last(), action), qPrintable(action->text()));
        }
    }
    QVERIFY(contains(wallet, window.changePassphraseAction));
    QCOMPARE(contains(tools, window.multisigAction), multisig);
    if (multisig && !window.nativeMenuBar()) {
        // With the Multisig tab: "Multisig | Wallet config file" on one row,
        // the right cell with a short text of its own (U3-E).
        const QList<QAction*> tool_actions = tools->actions();
        const auto multisig_row = std::find_if(tool_actions.begin(), tool_actions.end(), [&](QAction* action) {
            const auto cells = AbyssMenus::pairCells(action);
            return cells.size() == 2 && cells[0]->action() == window.multisigAction;
        });
        QVERIFY(multisig_row != tool_actions.end());
        const auto cells = AbyssMenus::pairCells(*multisig_row);
        QCOMPARE(cells[1]->action(), window.openConfEditorAction);
        QVERIFY(!cells[0]->hasOwnLabel());
        QCOMPARE(cells[1]->label(), QString("Wallet &config file"));
        QCOMPARE(cells[1]->accessibleName(), QString("Open Wallet Configuration File"));
        QVERIFY(!tools->actions().contains(window.openConfEditorAction));
    }
    auto* privacy = window.findChild<QToolButton*>("abyssPrivacyButton");
    QVERIFY(privacy);
    const bool enabled = window.encryptWalletAction->isEnabled();
    const bool checked = window.m_mask_values_action->isChecked();
    const auto shortcut = window.m_mask_values_action->shortcut();
    Theme("Abyss"); Settle();
    QCOMPARE(window.encryptWalletAction->isEnabled(), enabled);
    QCOMPARE(window.m_mask_values_action->isChecked(), checked);
    QCOMPARE(window.m_mask_values_action->shortcut(), shortcut);
    window.addWallet(fixture.model.get()); Settle();
    // What the menus leave to other controls is there: the padlock (it
    // encrypts, unlocks or locks, by the wallet's state) and the staking card.
    auto* padlock = window.findChild<QToolButton*>("walletLockButton");
    QVERIFY(padlock);
    QVERIFY(window.findChild<OverviewPage*>() && window.findChild<OverviewPage*>()->findChild<QAbstractButton*>("stakingButton"));
    for (int state : {WalletModel::Unencrypted, WalletModel::Locked, WalletModel::Unlocked, WalletModel::UnlockedForMixingOnly}) {
        window.setEncryptionStatus(state);
        for (QAction* action : {window.encryptWalletAction, window.changePassphraseAction, window.unlockWalletAction, window.lockWalletAction}) {
            const bool was_enabled = action->isEnabled();
            const bool was_visible = action->isVisible();
            // A full theme change refreshes from the real fixture wallet,
            // which is unencrypted. For injected encryption states, test only
            // menu presentation; real-wallet theme round trips follow below.
            window.updateAbyssMenus();
            QCOMPARE(action->isEnabled(), was_enabled);
            QCOMPARE(action->isVisible(), was_visible);
        }
    }
    window.setEncryptionStatus(fixture.model->getEncryptionStatus());
    if (!window.appMenuBar->isNativeMenuBar()) {
        QVERIFY(row->isVisible());
        QCOMPARE(window.appMenuBar->cornerWidget(Qt::TopLeftCorner), row);
        for (int width : {958, 1280}) {
            window.resize(width, 850); Settle();
            QVERIFY(window.appMenuBar->rect().contains(row->geometry()));
            auto* quick = window.findChild<QWidget*>("abyssQuickControls");
            QVERIFY(quick && !row->geometry().intersects(quick->geometry()));
        }
        for (const char* name : {"abyssWalletMenuButton", "abyssToolsMenuButton", "abyssHelpMenuButton"}) {
            auto* button = row->findChild<QToolButton*>(name);
            QVERIFY(button && button->isVisible() && button->menu());
            QCOMPARE(button->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
            // Reached with Tab; a click leaves no focus behind (U17).
            QCOMPARE(button->focusPolicy(), Qt::TabFocus);
            QVERIFY(!button->icon().isNull());
            QVERIFY(!button->accessibleName().isEmpty());
            bool keyboard_opened{false};
            button->setFocus();
            QTimer::singleShot(0, &window, [&] {
                keyboard_opened = button->menu()->isVisible();
                if (keyboard_opened) QTest::keyClick(button->menu(), Qt::Key_Escape);
            });
            QTest::keyClick(button, Qt::Key_Space);
            QVERIFY(keyboard_opened);
            QVERIFY(!button->menu()->isVisible());
        }
        const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
        if (!output.isEmpty() && !multisig) {
            QVERIFY(QDir().mkpath(output));
            QVERIFY(window.appMenuBar->grab().save(QDir(output).filePath("Abyss-top-menus.png")));
            wallet->popup(row->mapToGlobal(QPoint(0, row->height()))); Settle();
            QVERIFY(wallet->grab().save(QDir(output).filePath("Abyss-wallet-menu.png")));
            wallet->close();
            tools->popup(row->mapToGlobal(QPoint(0, row->height()))); Settle();
            QVERIFY(tools->grab().save(QDir(output).filePath("Abyss-tools-menu.png")));
            tools->close();
        }
    }
    for (const char* theme : {"Light", "Dark", "Traditional"}) {
        Theme(theme); Settle();
        QVERIFY(row->isHidden());
        QVERIFY(!wallet->menuAction()->isVisible());
        QVERIFY(!tools->menuAction()->isVisible());
        for (QMenu* menu : original_menus) {
            QVERIFY(menu->menuAction()->isVisible());
            QCOMPARE(menu->actions(), original_actions.value(menu));
        }
        Theme("Abyss"); Settle();
    }
    window.removeWallet(fixture.model.get()); Settle();
    QVERIFY(!window.encryptWalletAction->isEnabled());
    QVERIFY(!window.backupWalletAction->isEnabled());
}

void AbyssTests::menuPairs()
{
    // AbyssMenus::addPair on a menu of its own: two actions side by side in
    // one row, each a cell that highlights and triggers alone (U3-B). Short
    // texts, so that the menu and its list fit minimal's 240x320 screen.
    RestoreAppearance restore;
    Theme("Abyss");
    QWidget host;
    host.setGeometry(0, 0, 240, 300);
    host.show();
    QApplication::setActiveWindow(&host);
    Settle();
    QMenu menu(&host);
    QMenu list(&host);
    QAction before("&Be"), a("&Al"), b("&Bo"), c("&Ch"), d("De"), after("&Zu"), e("&Ec"), f("Fo"), l1("L1"), l2("L2");
    a.setStatusTip("alpha tip");
    b.setStatusTip("bravo tip");
    list.addAction(&l1);
    list.addAction(&l2);
    menu.addAction(&before);
    QWidgetAction* r1 = AbyssMenus::addPair(&menu, &a, &b);
    menu.addSeparator();
    QWidgetAction* r2 = AbyssMenus::addPair(&menu, &c, &d, &list);
    menu.addAction(&after);
    QWidgetAction* r3 = AbyssMenus::addPair(&menu, &e, &f);
    f.setEnabled(false);
    std::map<QAction*, std::unique_ptr<QSignalSpy>> spies;
    for (QAction* action : {&before, &a, &b, &c, &d, &after, &e, &f, &l1}) {
        spies[action] = std::make_unique<QSignalSpy>(action, &QAction::triggered);
    }
    const auto counts = [&] {
        std::map<QAction*, int> now;
        for (const auto& [action, spy] : spies) now[action] = spy->count();
        return now;
    };
    // Exactly `only` fired since `was` (none with nullptr).
    const auto fired = [&](const std::map<QAction*, int>& was, QAction* only) {
        for (const auto& [action, count] : counts()) {
            if (count != was.at(action) + (action == only ? 1 : 0)) return false;
        }
        return true;
    };
    const auto open = [&] {
        CloseMenus();
        // Away from where the menu opens: QMenu takes a move as a move only
        // once the pointer has left where it was when the menu opened.
        PointAt(&host, host.mapToGlobal(QPoint(230, 290)));
        menu.popup(host.mapToGlobal(QPoint(0, 0)));
        Settle();
        return menu.isVisible();
    };
    // The entry on display: a plain action, a row's current cell, or nothing.
    const auto current = [&]() -> QAction* {
        QAction* active = menu.activeAction();
        const auto cells = AbyssMenus::pairCells(active);
        if (cells.isEmpty()) return active;
        for (const auto* cell : cells) {
            if (cell->isSelected()) return cell->action();
        }
        return nullptr;
    };
    const auto local = [&](QWidget* widget) { return menu.windowHandle()->mapFromGlobal(Centre(widget)); };
    const auto move = [&](QWidget* widget) { PointAt(&menu, Centre(widget)); };
    const auto click = [&](QWidget* widget) { QTest::mouseClick(menu.windowHandle(), Qt::LeftButton, {}, local(widget)); };
    const auto key = [&](QWidget* target, Qt::Key k) { QTest::keyClick(target, k); };

    // Layout: one line per row, equal halves, cells of all rows lined up.
    QVERIFY(open());
    const auto cells1 = AbyssMenus::pairCells(r1);
    const auto cells2 = AbyssMenus::pairCells(r2);
    const auto cells3 = AbyssMenus::pairCells(r3);
    QCOMPARE(cells1.size(), 2);
    QCOMPARE(cells2.size(), 2);
    QCOMPARE(cells3.size(), 2);
    QVERIFY(AbyssMenus::pairCells(&before).isEmpty());
    const auto on_menu = [&](QWidget* widget) { return QRect(widget->mapTo(&menu, QPoint()), widget->size()); };
    for (const auto& cells : {cells1, cells2, cells3}) {
        QCOMPARE(on_menu(cells[0]).top(), on_menu(cells[1]).top());
        QCOMPARE(cells[0]->height(), cells[1]->height());
        QVERIFY(on_menu(cells[0]).right() < on_menu(cells[1]).left());
        QVERIFY(std::abs(cells[0]->width() - cells[1]->width()) <= 1);
        for (auto* cell : cells) {
            QVERIFY(cell->width() >= cell->sizeHint().width());
            QVERIFY(menu.rect().contains(on_menu(cell)));
        }
    }
    QCOMPARE(on_menu(cells1[1]).left(), on_menu(cells2[1]).left());
    QCOMPARE(cells1[0]->accessibleName(), QString("Al"));
    QCOMPARE(cells1[1]->accessibleName(), QString("Bo"));
    QCOMPARE(cells2[1]->accessibleName(), QString("De"));
    QCOMPARE(cells1[0]->accessibleDescription(), QString("alpha tip"));
    QVERIFY(!cells1[0]->hasSubmenu() && !cells2[0]->hasSubmenu() && cells2[1]->hasSubmenu());
    // The row stands for its actions; they are not in the menu themselves.
    for (QAction* shared : {&a, &b, &c, &d, &e, &f}) QVERIFY(!menu.actions().contains(shared));
    QVERIFY(r1->isEnabled() && r2->isEnabled() && r3->isEnabled());

    // Keyboard: up/down between rows, left/right between cells; a disabled
    // cell is passed over; the list's cell opens nothing until asked.
    QList<QAction*> seen;
    const auto press = [&](Qt::Key k) {
        key(&menu, k);
        seen << current();
    };
    for (Qt::Key k : {Qt::Key_Down, Qt::Key_Down, Qt::Key_Right, Qt::Key_Left, Qt::Key_Right, Qt::Key_Right, Qt::Key_Down, Qt::Key_Right}) press(k);
    QVERIFY(!list.isVisible());
    for (Qt::Key k : {Qt::Key_Down, Qt::Key_Down, Qt::Key_Right}) press(k);
    QCOMPARE(seen, (QList<QAction*>{&before, &a, &b, &a, &b, &b, &c, &d, &after, &e, &e}));
    QVERIFY(menu.isVisible());
    QVERIFY(fired({{&before, 0}, {&a, 0}, {&b, 0}, {&c, 0}, {&d, 0}, {&after, 0}, {&e, 0}, {&f, 0}, {&l1, 0}}, nullptr));

    // Enter triggers the current cell's action, only that one, once, and closes the menu.
    struct Route {
        std::vector<Qt::Key> keys;
        QAction* target;
    };
    for (const Route& route : {Route{{Qt::Key_Down, Qt::Key_Down}, &a}, Route{{Qt::Key_Down, Qt::Key_Down, Qt::Key_Right}, &b},
                               Route{{Qt::Key_Down, Qt::Key_Down, Qt::Key_Down}, &c},
                               Route{{Qt::Key_Down, Qt::Key_Down, Qt::Key_Down, Qt::Key_Down, Qt::Key_Down}, &e}}) {
        QVERIFY(open());
        for (Qt::Key k : route.keys) key(&menu, k);
        QCOMPARE(current(), route.target);
        const auto was = counts();
        key(&menu, Qt::Key_Return);
        QVERIFY2(fired(was, route.target), qPrintable(route.target->text()));
        QVERIFY(!menu.isVisible());
    }

    // The list's cell: Right opens the list with its first entry active, Left
    // in the list comes back to the cell, Enter opens it and triggers nothing.
    QVERIFY(open());
    for (Qt::Key k : {Qt::Key_Down, Qt::Key_Down, Qt::Key_Down, Qt::Key_Right}) key(&menu, k);
    QCOMPARE(current(), &d);
    QVERIFY(!list.isVisible());
    key(&menu, Qt::Key_Right);
    QVERIFY(list.isVisible());
    QCOMPARE(list.activeAction(), &l1);
    key(&list, Qt::Key_Left);
    QVERIFY(!list.isVisible() && menu.isVisible());
    QCOMPARE(current(), &d);
    key(&menu, Qt::Key_Left);
    QCOMPARE(current(), &c);
    QCOMPARE(r2->menu(), nullptr); // the list hangs on the row only while its cell is current
    key(&menu, Qt::Key_Right);
    {
        const auto was = counts();
        key(&menu, Qt::Key_Return);
        QVERIFY(list.isVisible());
        QVERIFY(fired(was, nullptr));
    }
    key(&list, Qt::Key_Escape);
    QVERIFY(!list.isVisible() && menu.isVisible());
    key(&menu, Qt::Key_Escape);
    QVERIFY(!menu.isVisible());

    // Mouse: the cell under the pointer is current, with its text and status
    // tip on the row; a click triggers it; a disabled cell does nothing.
    QVERIFY(open());
    QVERIFY2(menu.hasMouseTracking(), qPrintable(QString("menu without mouse tracking; style %1, hint %2")
                                                     .arg(menu.style()->metaObject()->className())
                                                     .arg(menu.style()->styleHint(QStyle::SH_Menu_MouseTracking, nullptr, &menu))));
    move(cells1[0]);
    QCOMPARE(menu.activeAction(), r1);
    QCOMPARE(current(), &a);
    QCOMPARE(r1->text(), QString("Al"));
    QCOMPARE(r1->statusTip(), QString("alpha tip"));
    move(cells1[1]);
    QCOMPARE(current(), &b);
    QCOMPARE(r1->text(), QString("Bo"));
    QCOMPARE(r1->statusTip(), QString("bravo tip"));
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) {
        QVERIFY(QDir().mkpath(output));
        QVERIFY(menu.grab().save(QDir(output).filePath("Abyss-menu-pairs.png")));
    }
    {
        const auto was = counts();
        click(cells1[1]);
        QVERIFY(fired(was, &b));
        QVERIFY(!menu.isVisible());
    }
    QVERIFY(open());
    move(cells3[1]);
    QCOMPARE(menu.activeAction(), r3);
    QCOMPARE(current(), nullptr);
    {
        const auto was = counts();
        click(cells3[1]);
        QVERIFY(menu.isVisible());
        QVERIFY(fired(was, nullptr));
    }
    // The list opens on hover over its cell, closes when the pointer moves to
    // the other cell (that move reaches the menu through the open list), and
    // a click on the other cell with the list open triggers that cell.
    move(cells2[1]);
    QCOMPARE(current(), &d);
    QTRY_VERIFY(list.isVisible());
    move(cells2[0]);
    QVERIFY(!list.isVisible());
    QCOMPARE(current(), &c);
    QCOMPARE(r2->menu(), nullptr);
    move(cells2[1]);
    QTRY_VERIFY(list.isVisible());
    if (!output.isEmpty()) QVERIFY(list.grab().save(QDir(output).filePath("Abyss-menu-pairs-list.png")));
    {
        const auto was = counts();
        click(cells2[0]);
        QVERIFY(fired(was, &c));
        QVERIFY(!menu.isVisible() && !list.isVisible());
    }
    // A press on the list's cell opens the list; the release keeps it.
    QVERIFY(open());
    QTest::mousePress(menu.windowHandle(), Qt::LeftButton, {}, local(cells2[1]));
    QTRY_VERIFY(list.isVisible());
    QTest::mouseRelease(menu.windowHandle(), Qt::LeftButton, {}, local(cells2[1]));
    QVERIFY(list.isVisible() && menu.isVisible());
    QCOMPARE(spies[&d]->count(), 0);

    // Mnemonics: a letter that is one cell's triggers it; a plain entry's
    // stays QMenu's; "B" is two entries' (Be, and the cell Bo): each press
    // visits the next, nothing fires.
    struct Letter {
        Qt::Key key;
        QAction* fires;
    };
    for (const Letter& letter : {Letter{Qt::Key_A, &a}, Letter{Qt::Key_C, &c}, Letter{Qt::Key_E, &e}, Letter{Qt::Key_Z, &after}}) {
        QVERIFY(open());
        const auto was = counts();
        key(&menu, letter.key);
        QVERIFY2(fired(was, letter.fires), qPrintable(letter.fires->text()));
        QVERIFY(!menu.isVisible());
    }
    QVERIFY(open());
    {
        const auto was = counts();
        key(&menu, Qt::Key_B);
        QCOMPARE(current(), &before);
        key(&menu, Qt::Key_B);
        QCOMPARE(current(), &b);
        key(&menu, Qt::Key_B);
        QCOMPARE(current(), &before);
        QVERIFY(menu.isVisible());
        QVERIFY(fired(was, nullptr));
    }
    // Only enabled entries match (Astra r1 R1: with every wallet closed,
    // Wallet's "B" met the disabled "Backup Wallet…" first and never reached
    // "Show Automatic Backups"). A disabled first match, the reverse order,
    // and a cell against a plain entry: the one enabled match acts.
    struct Disabled {
        QAction* off;
        QAction* fires;
    };
    a.setText("&Qa");
    b.setText("&Qb");
    before.setText("&Qe");
    for (const Disabled& combo : {Disabled{&a, &b}, Disabled{&b, &a}}) {
        before.setEnabled(false);
        combo.off->setEnabled(false);
        QVERIFY(open());
        const auto was = counts();
        key(&menu, Qt::Key_Q);
        QVERIFY2(fired(was, combo.fires), qPrintable(combo.fires->text()));
        QVERIFY(!menu.isVisible());
        combo.off->setEnabled(true);
        before.setEnabled(true);
    }
    // The cell disabled, the plain entry enabled: the plain entry is the one match.
    b.setText("&Bo");
    a.setEnabled(false);
    QVERIFY(open());
    {
        const auto was = counts();
        key(&menu, Qt::Key_Q);
        QVERIFY(fired(was, &before));
        QVERIFY(!menu.isVisible());
    }
    // The plain entry disabled, the cell enabled: the cell is the one match.
    a.setEnabled(true);
    before.setEnabled(false);
    QVERIFY(open());
    {
        const auto was = counts();
        key(&menu, Qt::Key_Q);
        QVERIFY(fired(was, &a));
        QVERIFY(!menu.isVisible());
    }
    before.setEnabled(true);
    a.setText("&Al");
    before.setText("&Be");

    // The cells follow their actions: enabled, text.
    f.setEnabled(true);
    QVERIFY(open());
    for (Qt::Key k : {Qt::Key_Down, Qt::Key_Down, Qt::Key_Down, Qt::Key_Down, Qt::Key_Down, Qt::Key_Right}) key(&menu, k);
    QCOMPARE(current(), &f);
    {
        const auto was = counts();
        key(&menu, Qt::Key_Return);
        QVERIFY(fired(was, &f));
    }
    a.setEnabled(false);
    QVERIFY(open());
    key(&menu, Qt::Key_Down);
    key(&menu, Qt::Key_Down);
    QCOMPARE(current(), &b);
    key(&menu, Qt::Key_Left);
    QCOMPARE(current(), &b);
    b.setEnabled(false);
    QVERIFY(!r1->isEnabled());
    QVERIFY(open());
    key(&menu, Qt::Key_Down);
    key(&menu, Qt::Key_Down);
    if (menu.style()->styleHint(QStyle::SH_Menu_AllowActiveAndDisabled, nullptr, &menu)) {
        QCOMPARE(menu.activeAction(), r1);
        QCOMPARE(current(), nullptr);
    } else {
        QCOMPARE(current(), &c);
    }
    a.setEnabled(true);
    b.setEnabled(true);
    QVERIFY(r1->isEnabled());
    a.setText("&Alpha");
    QCOMPARE(cells1[0]->accessibleName(), QString("Alpha"));

    // The cells paint in their menu's font, as QMenu paints its own entries,
    // also when that is not the cells' own font: where a desktop gives menus a
    // font of their own (Windows, macOS, KDE), a cell's own font is the
    // application's (the native trial found the cells larger, the right one
    // cut off). The same text in a plain entry and in a cell leaves the same ink.
    CloseMenus();
    {
        QMenu font_menu(&host);
        const QFont app_font = QApplication::font();
        QFont menu_font = app_font;
        QFont cell_font = app_font;
        cell_font.setFamily(app_font.family());
        if (app_font.pointSizeF() > 0) {
            menu_font.setPointSizeF(app_font.pointSizeF() / 2);
            cell_font.setPointSizeF(app_font.pointSizeF());
        } else {
            menu_font.setPixelSize(std::max(4, app_font.pixelSize() / 2));
            cell_font.setPixelSize(app_font.pixelSize());
        }
        font_menu.setFont(menu_font);
        QAction plain("WWW"), left("WWW"), right("Ww");
        font_menu.addAction(&plain);
        const auto font_cells = AbyssMenus::pairCells(AbyssMenus::addPair(&font_menu, &left, &right));
        QCOMPARE(font_cells.size(), 2);
        for (auto* cell : font_cells) cell->setFont(cell_font);
        PointAt(&host, host.mapToGlobal(QPoint(230, 290)));
        font_menu.popup(host.mapToGlobal(QPoint(0, 0)));
        Settle();
        QVERIFY(font_menu.isVisible());
        const QImage image = font_menu.grab().toImage();
        // The width of what is drawn in a rectangle of the menu: the columns
        // holding a pixel unlike the rectangle's right end, where no text is.
        const auto ink = [&](const QRect& logical) {
            const qreal dpr = image.devicePixelRatio();
            const QRect r = QRectF(logical.x() * dpr, logical.y() * dpr, logical.width() * dpr, logical.height() * dpr).toAlignedRect() & image.rect();
            const QRgb ground = image.pixel(r.right() - 1, r.center().y());
            int first = -1, last = -1;
            for (int x = r.left(); x <= r.right(); ++x) {
                for (int y = r.top(); y <= r.bottom(); ++y) {
                    const QRgb pixel = image.pixel(x, y);
                    if (std::abs(qRed(pixel) - qRed(ground)) + std::abs(qGreen(pixel) - qGreen(ground)) + std::abs(qBlue(pixel) - qBlue(ground)) > 96) {
                        if (first < 0) first = x;
                        last = x;
                        break;
                    }
                }
            }
            return first < 0 ? 0 : last - first + 1;
        };
        const int plain_ink = ink(font_menu.actionGeometry(&plain));
        const int cell_ink = ink(QRect(font_cells[0]->mapTo(&font_menu, QPoint()), font_cells[0]->size()));
        // The font-less minimal run draws no text at all: there the ink says nothing.
        if (GUIUtil::fontsLoaded() || plain_ink > 0) {
            QVERIFY2(plain_ink > 0 && std::abs(cell_ink - plain_ink) <= 2, qPrintable(QString("ink: plain %1, cell %2").arg(plain_ink).arg(cell_ink)));
        }
        font_menu.hide();
    }
    CloseMenus();
}

void AbyssTests::menuColors()
{
    // Abyss menu entries: #e6edf7 text, a #12375b highlight with white text,
    // #526780 text and no highlight when disabled. dark.css loads underneath
    // with QMenu::item rules that used to outrank these (the highlight stayed
    // grey). A paired row's cells are drawn as entries and follow. Dark keeps
    // its own colours.
    RestoreAppearance restore;
    QWidget host;
    host.setGeometry(0, 0, 240, 300);
    host.show();
    QApplication::setActiveWindow(&host);
    Settle();
    const QString shots = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    int pass = 0;
    for (const char* theme : {"Abyss", "Dark", "Abyss"}) {
        Theme(theme);
        ++pass;
        const bool abyss = qstrcmp(theme, "Abyss") == 0;
        const QColor menu_ground = abyss ? QColor("#0b1727") : QColor("#39393b");
        const QColor highlight = abyss ? QColor("#12375b") : QColor("#585858");
        const QColor text = abyss ? QColor("#e6edf7") : QColor("#c7c7c7");
        const QColor selected_text = abyss ? QColor("#ffffff") : QColor("#c7c7c7");
        const QColor disabled_text = abyss ? QColor("#526780") : QColor("#585858");
        // Few, short entries per menu (the paired row in a menu of its own):
        // each menu fits minimal's 240x320 screen also at a device pixel ratio
        // of 2 (the pictures' run), where the screen is 120x160.
        StateMenu menu(&host), rows(&host);
        QAction plain("HHH"), chosen("HHH"), off("HHH"), left("HHH"), right("HHH");
        off.setEnabled(false);
        menu.addAction(&plain);
        menu.addAction(&chosen);
        menu.addAction(&off);
        // Rows are Abyss's own (the classic menus have none).
        QWidgetAction* row = abyss ? AbyssMenus::addPair(&rows, &left, &right) : nullptr;
        const auto open = [&](QMenu& m) {
            CloseMenus();
            PointAt(&host, host.mapToGlobal(QPoint(230, 290)));
            m.popup(host.mapToGlobal(QPoint(0, 0)));
            Settle();
            return m.isVisible();
        };
        // Down to `target`; whether Down stops on a disabled entry is the style's choice.
        const auto down_to = [&](QMenu& m, QAction* target) {
            for (int i = 0; i < 6 && m.activeAction() != target; ++i) QTest::keyClick(&m, Qt::Key_Down);
            Settle();
            return m.activeAction() == target;
        };
        QVERIFY(open(menu));
        // Empty when the entry at `entry` of `image` has the ground and the text wanted.
        const auto check = [&](const QImage& image, const QRect& entry, const QColor& want_ground, const QColor& want_text, const QString& what) {
            const QColor actual = Ground(image, entry);
            if (actual != want_ground) return QString("%1 pass %2, %3: ground %4, want %5").arg(theme).arg(pass).arg(what, actual.name(), want_ground.name());
            if (GUIUtil::fontsLoaded() && !Inked(image, entry, want_text)) return QString("%1 pass %2, %3: no %4 text").arg(theme).arg(pass).arg(what, want_text.name());
            return QString();
        };
        QString failure;
        QVERIFY(down_to(menu, &chosen));
        QImage image = menu.grab().toImage();
        if (!shots.isEmpty()) QVERIFY(image.save(QDir(shots).filePath(QString("menu-colors-%1-%2.png").arg(pass).arg(theme))));
        failure = check(image, menu.actionGeometry(&chosen), highlight, selected_text, "selected entry");
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        failure = check(image, menu.actionGeometry(&plain), menu_ground, text, "plain entry");
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        failure = check(image, menu.actionGeometry(&off), menu_ground, disabled_text, "disabled entry");
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        // Painted with the selected state: an enabled entry is highlighted, a
        // disabled one (under the pointer on Windows) is not.
        const QImage painted_on = menu.paintedEntry(&chosen, true, menu_ground);
        failure = check(painted_on, Logical(painted_on), highlight, selected_text, "entry painted selected");
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const QImage painted_off = menu.paintedEntry(&off, true, menu_ground);
        failure = check(painted_off, Logical(painted_off), menu_ground, disabled_text, "disabled entry painted selected");
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        menu.hide();
        if (row) {
            QVERIFY(open(rows));
            QVERIFY(down_to(rows, row));
            const auto cells = AbyssMenus::pairCells(row);
            QCOMPARE(cells.size(), 2);
            const auto on_menu = [&](QWidget* cell) { return QRect(cell->mapTo(&rows, QPoint()), cell->size()); };
            for (int current : {0, 1}) {
                if (current == 1) QTest::keyClick(&rows, Qt::Key_Right);
                Settle();
                QVERIFY(cells[current]->isSelected() && !cells[1 - current]->isSelected());
                image = rows.grab().toImage();
                if (!shots.isEmpty()) QVERIFY(image.save(QDir(shots).filePath(QString("menu-colors-%1-%2-cell%3.png").arg(pass).arg(theme).arg(current))));
                failure = check(image, on_menu(cells[current]), highlight, selected_text, QString("cell %1, current").arg(current));
                QVERIFY2(failure.isEmpty(), qPrintable(failure));
                failure = check(image, on_menu(cells[1 - current]), menu_ground, text, QString("cell %1").arg(1 - current));
                QVERIFY2(failure.isEmpty(), qPrintable(failure));
            }
            rows.hide();
        }
    }
    CloseMenus();
}

void AbyssTests::darkStateRules()
{
    // Abyss loads general.css and dark.css under defcon-dark.css. Where one of
    // those has a stronger rule for a state, Abyss names that state too, so its
    // own look stays (the menus: menuColors). A focused button has its own
    // frame; an input keeps its 1px border and its padding when pointed at or
    // focused (the text does not move); an open combo box takes the focus
    // look, also one that takes no focus; the combo and spin box arrows stay
    // Abyss's when pointed at or pressed, dimmed when disabled; a
    // pointed header section takes an Abyss hover; scroll bars have no step
    // buttons. Dark keeps its own look, and its values show that each state is
    // really reached.
    RestoreAppearance restore;
    const QString shots = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto shot = [&](const QString& name, const QImage& image) {
        return shots.isEmpty() || image.save(QDir(shots).filePath(name + ".png"));
    };
    // The pixel at a logical point of a widget's picture.
    const auto at = [](const QImage& image, qreal x, qreal y) {
        const qreal dpr = image.devicePixelRatio();
        return image.pixelColor(int(x * dpr), int(y * dpr));
    };
    // The first column (in logical pixels, inside the border) holding text: a
    // pixel far from the ground.
    const auto text_left = [](const QImage& image) {
        const qreal dpr = image.devicePixelRatio();
        const QRect inner = image.rect().adjusted(int(3 * dpr), int(3 * dpr), -int(3 * dpr), -int(3 * dpr));
        const QRgb ground = Ground(image, QRect(QPoint(), image.size() / dpr)).rgb();
        for (int x = inner.left(); x <= inner.right(); ++x) {
            for (int y = inner.top(); y <= inner.bottom(); ++y) {
                const QRgb p = image.pixel(x, y);
                if (std::abs(qRed(p) - qRed(ground)) + std::abs(qGreen(p) - qGreen(ground)) + std::abs(qBlue(p) - qBlue(ground)) > 96) return x / dpr;
            }
        }
        return -1.0;
    };
    QString failure;
    for (const char* theme : {"Abyss", "Dark"}) {
        Theme(theme);
        const bool abyss = qstrcmp(theme, "Abyss") == 0;
        const auto want = [&](const char* abyss_value, const char* dark_value) { return QColor(abyss ? abyss_value : dark_value); };
        const auto name = [&](const char* part) { return QString("dark-states-%1-%2").arg(theme, part); };
        QDialog page;
        // An open list is closed also when a check returns early, before its
        // combo box goes (a list left open upset the next case natively).
        struct ClosePopups { ~ClosePopups() { CloseMenus(); } } close_popups;
        auto* layout = new QVBoxLayout(&page);
        auto* button = new QPushButton("HHH", &page);
        auto* plain_edit = new QLineEdit("HHH", &page);
        auto* focus_edit = new QLineEdit("HHH", &page);
        auto* combo = new QComboBox(&page);
        auto* arrows = new StateCombo(&page);
        auto* spin = new StateSpin(&page);
        auto* header = new StateHeader(&page);
        auto* vertical = new StateScroll(Qt::Vertical, &page);
        auto* horizontal = new StateScroll(Qt::Horizontal, &page);
        plain_edit->setFixedWidth(200);
        focus_edit->setFixedWidth(200);
        combo->setFocusPolicy(Qt::NoFocus);
        combo->addItems({"HHH", "HHH", "HHH"});
        arrows->addItem("HHH");
        spin->setRange(0, 100);
        spin->setValue(50);
        vertical->setRange(0, 100);
        vertical->setFixedSize(10, 200);
        horizontal->setRange(0, 100);
        horizontal->setFixedSize(200, 10);
        for (QWidget* w : std::initializer_list<QWidget*>{button, plain_edit, focus_edit, combo, arrows, spin, header, vertical, horizontal}) layout->addWidget(w);
        page.resize(240, 300);
        page.show();
        QApplication::setActiveWindow(&page);
        Settle();

        // A focused button has a frame (general.css: border: none): in Abyss
        // a white one, which shows on the blue button (U11-A); in Dark one in
        // its text colour (U12-A; before, the button's own blue: no frame).
        button->setFocus(Qt::OtherFocusReason);
        Settle();
        QVERIFY(button->hasFocus());
        QImage image = button->grab().toImage();
        QVERIFY(shot(name("button-focus"), image));
        QVERIFY2(at(image, button->width() / 2.0, 0.5) == want("#ffffff", "#c7c7c7"),
                 qPrintable(QString("%1 focused button top: %2").arg(theme, at(image, button->width() / 2.0, 0.5).name())));

        // Inputs: 1px border and the same text position plain, pointed at and
        // focused (general.css: 2px and its own padding). Dark has the 2px.
        const QImage plain_image = plain_edit->grab().toImage();
        plain_edit->setAttribute(Qt::WA_UnderMouse, true);
        QEvent enter(QEvent::Enter);
        QApplication::sendEvent(plain_edit, &enter);
        plain_edit->update();
        focus_edit->setFocus(Qt::OtherFocusReason);
        Settle();
        QVERIFY(focus_edit->hasFocus() && !plain_edit->hasFocus());
        const QImage hover_image = plain_edit->grab().toImage();
        const QImage focus_image = focus_edit->grab().toImage();
        QVERIFY(shot(name("edit-hover"), hover_image) && shot(name("edit-focus"), focus_image));
        struct Edge { const char* what; const QImage& image; QColor border; QColor inside; };
        for (const Edge& edge : {Edge{"pointed input", hover_image, want("#3a5e82", "#27507a"), want("#0d1c2e", "#27507a")},
                                 Edge{"focused input", focus_image, want("#1297ff", "#27507a"), want("#102137", "#27507a")}}) {
            const qreal x = edge.image.width() / edge.image.devicePixelRatio() / 2;
            const QColor border = at(edge.image, x, 0.5), inside = at(edge.image, x, 1.5);
            QVERIFY2(border == edge.border && inside == edge.inside, qPrintable(QString("%1 %2: rows %3 %4, want %5 %6")
                .arg(theme, edge.what, border.name(), inside.name(), edge.border.name(), edge.inside.name())));
        }
        if (abyss && GUIUtil::fontsLoaded()) {
            const qreal plain_left = text_left(plain_image), hover_left = text_left(hover_image), focus_left = text_left(focus_image);
            QVERIFY2(plain_left > 0 && hover_left == plain_left && focus_left == plain_left,
                     qPrintable(QString("text starts at %1 plain, %2 pointed, %3 focused").arg(plain_left).arg(hover_left).arg(focus_left)));
        }

        // An open combo box without focus (dark.css: QComboBox:checked grey).
        // Windows slides the list open (UI_AnimateCombo): wait for it.
        combo->showPopup();
        QTRY_VERIFY(combo->view()->isVisible());
        Settle();
        QVERIFY(!combo->hasFocus());
        image = combo->grab().toImage();
        QVERIFY(shot(name("combo-open"), image));
        QVERIFY2(Ground(image, combo->rect()) == want("#102137", "#39393b"), qPrintable(QString("%1 open combo: %2").arg(theme, Ground(image, combo->rect()).name())));
        combo->hidePopup();
        QTRY_VERIFY(!combo->view()->isVisible());
        Settle();

        // Arrows in each state. Dark's own images: light grey, blue when
        // pointed at, a darker grey when disabled (F369: they were a dark
        // blue, 1.7:1, that showed less than the disabled grey).
        struct ArrowState { const char* what; QStyle::State extra; bool enabled; QColor ink; };
        const std::vector<ArrowState> states{
            {"plain", QStyle::State_None, true, want("#e6edf7", "#d7d7d7")},
            {"pointed", QStyle::State_MouseOver, true, want("#e6edf7", "#008de4")},
            {"pressed", QStyle::State_Sunken, true, want("#e6edf7", "#d7d7d7")},
            {"disabled", QStyle::State_None, false, want("#526780", "#787878")}};
        for (const ArrowState& state : states) {
            QRect part;
            const QImage combo_arrow = arrows->paintedArrow(state.extra, state.enabled, part);
            QVERIFY(shot(name(qPrintable(QString("combo-arrow-%1").arg(state.what))), combo_arrow));
            QVERIFY2(Inked(combo_arrow, part.adjusted(-2, -2, 2, 2), state.ink), qPrintable(QString("%1 %2 combo arrow: no %3").arg(theme, state.what, state.ink.name())));
            for (QStyle::SubControl button_part : {QStyle::SC_SpinBoxUp, QStyle::SC_SpinBoxDown}) {
                const QImage spin_arrow = spin->paintedArrow(button_part, state.extra, state.enabled, part);
                QVERIFY(shot(name(qPrintable(QString("spin-%1-%2").arg(button_part == QStyle::SC_SpinBoxUp ? "up" : "down", state.what))), spin_arrow));
                QVERIFY2(Inked(spin_arrow, part, state.ink), qPrintable(QString("%1 %2 spin %3 arrow: no %4").arg(theme, state.what)
                    .arg(button_part == QStyle::SC_SpinBoxUp ? "up" : "down", state.ink.name())));
            }
        }

        // A header section, plain and pointed at.
        for (const bool hover : {false, true}) {
            const QImage section = header->paintedSection("HHH", hover);
            QVERIFY(shot(name(hover ? "header-hover" : "header"), section));
            const QRect all = Logical(section);
            const QColor ground = hover ? want("#10263e", "#27507a") : want("#0d1c2e", "#00599a");
            const QColor ink = hover ? want("#e6edf7", "#c7c7c7") : want("#91a5bc", "#c7c7c7");
            QVERIFY2(Ground(section, all) == ground, qPrintable(QString("%1 header hover=%2: ground %3").arg(theme).arg(hover).arg(Ground(section, all).name())));
            if (GUIUtil::fontsLoaded()) QVERIFY2(Inked(section, all, ink), qPrintable(QString("%1 header hover=%2: no %3 text").arg(theme).arg(hover).arg(ink.name())));
        }

        // Scroll bars: no step buttons in Abyss; general.css's are 18px.
        for (StateScroll* bar : {vertical, horizontal}) {
            for (QStyle::SubControl step : {QStyle::SC_ScrollBarAddLine, QStyle::SC_ScrollBarSubLine}) {
                const QRect r = bar->part(step);
                QVERIFY2(abyss ? r.isEmpty() : !r.isEmpty(), qPrintable(QString("%1 %2 scroll bar step %3: %4x%5").arg(theme)
                    .arg(bar == vertical ? "vertical" : "horizontal").arg(step == QStyle::SC_ScrollBarAddLine ? "add" : "sub").arg(r.width()).arg(r.height())));
            }
        }

        // MultisigPage's own buttons: keyboard focus shows as the dark
        // buttons' accent frame (U11-A; before, their normal frame stayed and
        // the focus did not show).
        if (abyss) {
            MultisigPage multisig;
            multisig.resize(480, 360);
            multisig.show();
            QApplication::setActiveWindow(&multisig);
            Settle();
            QPushButton* own = nullptr;
            for (auto* candidate : multisig.findChildren<QPushButton*>(QString(), Qt::FindDirectChildrenOnly)) {
                if (candidate->objectName().isEmpty() && candidate->isEnabled() && candidate->isVisible()) {
                    own = candidate;
                    break;
                }
            }
            QVERIFY(own);
            own->setFocus(Qt::OtherFocusReason);
            Settle();
            QVERIFY(own->hasFocus());
            image = own->grab().toImage();
            QVERIFY(shot(name("multisig-button-focus"), image));
            QVERIFY2(at(image, own->width() / 2.0, 0.5) == QColor("#1297ff"), qPrintable(QString("multisig focused button top: %1").arg(at(image, own->width() / 2.0, 0.5).name())));
        }
    }
}

void AbyssTests::waveBackdrop()
{
    // The Abyss backdrop is one still picture beside the sidebar, computed once
    // for a size and a pixel ratio. A classic theme has none.
    RestoreAppearance restore;
    const QString shots = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto shot = [&](const QString& name, const QImage& image) {
        return shots.isEmpty() || image.save(QDir(shots).filePath(name + ".png"));
    };
    const auto close_to = [](QRgb a, QRgb b, int by) {
        return std::abs(qRed(a) - qRed(b)) <= by && std::abs(qGreen(a) - qGreen(b)) <= by && std::abs(qBlue(a) - qBlue(b)) <= by;
    };

    // The picture: the same for the same size, a near-black navy ground,
    // layered waves in night blue and sapphire, a faint highlight, no glow.
    const QSize size(1365, 830);
    const QImage picture = WaveBackdrop::render(size, 1.0);
    QCOMPARE(picture.size(), size);
    QCOMPARE(picture.format(), QImage::Format_RGB32);
    QVERIFY(picture == WaveBackdrop::render(size, 1.0));
    QVERIFY(shot("wave-backdrop-1365x830", picture));
    QVERIFY(WaveBackdrop::render(QSize(0, 830), 1.0).isNull());
    QVERIFY(WaveBackdrop::render(QSize(1365, 0), 1.0).isNull());
    const QColor ground = picture.pixelColor(68, 83);
    QVERIFY2(ground.red() < 12 && ground.green() < 16 && ground.blue() < 28 && ground.blue() > ground.red(), qPrintable(ground.name()));
    QPoint brightest;
    int most = -1;
    for (int y = 0; y < picture.height(); ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(picture.constScanLine(y));
        for (int x = 0; x < picture.width(); ++x) {
            const QRgb p = row[x];
            QVERIFY2(qBlue(p) >= qGreen(p) && qGreen(p) >= qRed(p), qPrintable(QString("not blue at %1,%2: %3").arg(x).arg(y).arg(QColor(p).name())));
            const int sum = qRed(p) + qGreen(p) + qBlue(p);
            if (sum > most) {
                most = sum;
                brightest = QPoint(x, y);
            }
        }
    }
    // The brightest point is the sapphire wave's highlight, a restrained blue
    // and nowhere near white: no neon.
    const QColor highlight = picture.pixelColor(brightest);
    QVERIFY2(highlight.blue() >= 100 && highlight.blue() <= 160 && highlight.red() < 60 && highlight.green() < highlight.blue(),
             qPrintable(highlight.name()));
    QVERIFY2(brightest.x() > size.width() * 0.55 && brightest.x() < size.width() * 0.75 &&
             brightest.y() > size.height() * 0.55 && brightest.y() < size.height() * 0.75,
             qPrintable(QString("highlight at %1,%2").arg(brightest.x()).arg(brightest.y())));
    // Layered: the waves low in the picture are well lighter than the ground
    // above them, and the arc lifts the upper right a little.
    const QColor upper_left = picture.pixelColor(int(0.05 * size.width()), int(0.10 * size.height()));
    const QColor low_left = picture.pixelColor(int(0.30 * size.width()), int(0.95 * size.height()));
    const QColor arc = picture.pixelColor(int(0.92 * size.width()), int(0.25 * size.height()));
    QVERIFY2(low_left.blue() >= upper_left.blue() + 25, qPrintable(upper_left.name() + " above " + low_left.name()));
    QVERIFY2(arc.blue() > upper_left.blue(), qPrintable(upper_left.name() + " and the arc " + arc.name()));
    // The same composition at twice the pixels; away from the edges the colours agree.
    const QImage twice = WaveBackdrop::render(size * 2, 2.0);
    QCOMPARE(twice.size(), size * 2);
    QCOMPARE(twice.devicePixelRatio(), 2.0);
    for (const QPointF& at : {QPointF(0.05, 0.10), QPointF(0.90, 0.90), QPointF(0.30, 0.95), QPointF(0.70, 0.20), QPointF(0.68, 0.80)}) {
        const QRgb one = picture.pixel(int(at.x() * size.width()), int(at.y() * size.height()));
        const QRgb two = twice.pixel(int(at.x() * size.width() * 2), int(at.y() * size.height() * 2));
        QVERIFY2(close_to(one, two, 3), qPrintable(QString("%1,%2: %3 and %4").arg(at.x()).arg(at.y()).arg(QColor(one).name(), QColor(two).name())));
    }
    // A low area keeps a highlight one can see.
    const QImage low = WaveBackdrop::render(QSize(900, 160), 1.0);
    int low_blue = 0;
    for (int y = 0; y < low.height(); ++y) {
        for (int x = 0; x < low.width(); ++x) low_blue = std::max(low_blue, qBlue(low.pixel(x, y)));
    }
    QVERIFY2(low_blue >= 90, qPrintable(QString::number(low_blue)));

    Theme("Abyss");
    {
        // The widget: the picture beside the sidebar.
        StarfieldWidget backdrop;
        backdrop.setObjectName("walletContainer");
        auto* bar = new QToolBar(&backdrop);
        bar->setObjectName("navigationToolBar");
        bar->setOrientation(Qt::Vertical);
        backdrop.resize(900, 600);
        bar->setGeometry(0, 0, 238, 600);
        backdrop.setBackdrop(StarfieldWidget::Backdrop::WAVES);
        backdrop.show();
        QApplication::setActiveWindow(&backdrop);
        Settle();
        QVERIFY(backdrop.backdrop() == StarfieldWidget::Backdrop::WAVES);
        QCOMPARE(backdrop.waveArea(), QRect(238, 0, 662, 600));
        const qreal dpr = backdrop.devicePixelRatioF();
        const auto compare = [&](const QRect& area) {
            const QImage grabbed = backdrop.grab().toImage();
            const QSize pixels(static_cast<int>(std::ceil(area.width() * dpr)), static_cast<int>(std::ceil(area.height() * dpr)));
            const QImage expected = WaveBackdrop::render(pixels, dpr);
            const QPoint origin(qRound(area.left() * dpr), qRound(area.top() * dpr));
            int checked = 0;
            for (int y = 3; y < expected.height() - 3; y += 7) {
                for (int x = 3; x < expected.width() - 3; x += 7) {
                    const QRgb got = grabbed.pixel(origin.x() + x, origin.y() + y);
                    if (!close_to(got, expected.pixel(x, y), 2)) {
                        return QString("%1,%2: %3, the picture has %4").arg(x).arg(y).arg(QColor(got).name(), QColor(expected.pixel(x, y)).name());
                    }
                    ++checked;
                }
            }
            return checked > 1000 ? QString() : QString("only %1 points").arg(checked);
        };
        QVERIFY(shot("wave-backdrop-widget", backdrop.grab().toImage()));
        QString wrong = compare(QRect(238, 0, 662, 600));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
        QCOMPARE(backdrop.m_wave_redraws, 1);
        // Nothing is computed again for the same size.
        backdrop.update(); Settle();
        wrong = compare(QRect(238, 0, 662, 600));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
        QCOMPARE(backdrop.m_wave_redraws, 1);
        // A new size is a new picture; without the sidebar it takes the whole
        // widget, with the sidebar on the right the left part.
        backdrop.resize(1000, 700);
        bar->setGeometry(0, 0, 238, 700);
        Settle();
        wrong = compare(QRect(238, 0, 762, 700));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
        QCOMPARE(backdrop.m_wave_redraws, 2);
        bar->hide();
        Settle();
        QCOMPARE(backdrop.waveArea(), backdrop.rect());
        wrong = compare(backdrop.rect());
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
        bar->show();
        bar->setGeometry(762, 0, 238, 700);
        Settle();
        QCOMPARE(backdrop.waveArea(), QRect(0, 0, 762, 700));
        // Not visible (a classic theme): no picture.
        bar->hide();
        backdrop.setBackdrop(StarfieldWidget::Backdrop::NONE);
        Settle();
        QVERIFY(backdrop.m_wave.isNull());
        const QImage plain = backdrop.grab().toImage();
        for (int y = 0; y < plain.height(); y += 5) {
            for (int x = 0; x < plain.width(); x += 5) QVERIFY2(qBlue(plain.pixel(x, y)) < 60, qPrintable(QColor(plain.pixel(x, y)).name()));
        }
    }
    if (GUIUtil::fontsLoaded()) {
        // What the settings say about the old sky's movement is left alone (the
        // widget needs a font-capable platform, as appearanceFonts does).
        const QVariant stored = QSettings().value("fAnimateNightSky");
        {
            AppearanceWidget appearance;
        }
        QCOMPARE(QSettings().value("fAnimateNightSky"), stored);
    }
}

//! The least contrast (WCAG) of any colour that the pages of the present theme write in, on any pixel of a picture that is seen through a page card
static double LeastOnCard(const QImage& picture, const QList<QColor>& colours)
{
    std::unordered_set<QRgb> grounds; // each once
    for (int y = 0; y < picture.height(); ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(picture.constScanLine(y));
        for (int x = 0; x < picture.width(); ++x) grounds.insert(line[x] & 0xffffff);
    }
    double least = grounds.empty() ? 0 : 21;
    for (const QRgb under : grounds) {
        const auto over = [](int fill, int below) { return qRound((fill * 89 + below * (255 - 89)) / 255.0); }; // the card's own colour, #0b1727 at 0.35
        const QColor card(over(11, qRed(under)), over(23, qGreen(under)), over(39, qBlue(under)));
        for (const QColor& colour : colours) least = std::min(least, Contrast(colour, card));
    }
    return least;
}

static QList<QColor> TextColours()
{
    using GUIUtil::ThemedColor;
    QList<QColor> colours{QColor("#91a5bc")}; // the labels', of the stylesheet
    for (const ThemedColor colour : {ThemedColor::DEFAULT, ThemedColor::UNCONFIRMED, ThemedColor::BAREADDRESS, ThemedColor::BLUE, ThemedColor::ORANGE, ThemedColor::RED,
                                     ThemedColor::GREEN, ThemedColor::TX_STATUS_OPENUNTILDATE}) colours << GUIUtil::getThemedQColor(colour);
    return colours;
}

void AbyssTests::translucentCards()
{
    // In Abyss the page cards are clear glass: they cover 35 % of the waves
    // under them. A card's own fill is #0b1727 at 0.35 (Qt keeps
    // int(0.35 * 255) = 89): painted alone with its children onto a
    // transparent image, a good share of the card's inside is that colour at
    // that alpha; an opaque card has none. The controls on a
    // card keep their opaque fill; the Receive request history lets its card
    // show through. In the window, a card's pixel is its fill over the waves'
    // own picture there, without their light edges behind text; that is not
    // flat, and the muted text keeps its contrast on it. A classic theme has no
    // such card.
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name); // Keep this test's isolated QSettings scope.
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.gotoOverviewPage();
    window.show(); Settle();
    // Shown, the window is held to the test platform's 240x320 screen; resized
    // after that it keeps a desktop size (as overviewBreakpoint does).
    window.resize(1280, 900); Settle();
    // The disposable fixture's sync overlay covers the window, not a page.
    if (auto* overlay = window.findChild<ModalOverlay*>()) overlay->hide();
    auto* overview = window.findChild<OverviewPage*>();
    QVERIFY(overview);
    // Every card of the Overview on show: the staking card waits for the
    // window's first staking tick, the CoinJoin card for a synced chain.
    for (const char* object : {"frameStaking", "frameCoinJoin"}) {
        auto* card = overview->findChild<QFrame*>(object);
        QVERIFY(card);
        card->setVisible(true);
    }
    Settle();

    constexpr int fill_alpha{89};
    const QColor fill(11, 23, 39);
    const auto is_fill = [&](QRgb pixel) {
        return std::abs(qAlpha(pixel) - fill_alpha) <= 2 && std::abs(qRed(pixel) - fill.red()) <= 2 &&
               std::abs(qGreen(pixel) - fill.green()) <= 2 && std::abs(qBlue(pixel) - fill.blue()) <= 2;
    };
    // A card painted alone with its children onto a transparent image. Not
    // grab(): a widget drawn as the root (DrawWindowBackground) gets the
    // palette's Window brush under it, copied in opaque (qwidget.cpp,
    // QWidgetPrivate::paintBackground); without it the stylesheet's
    // background is the card's own, alpha and all.
    const auto alone_image = [](QWidget* card) {
        const qreal dpr = card->devicePixelRatioF();
        QImage image(card->size() * dpr, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        card->render(&image, QPoint(), QRegion(), QWidget::DrawChildren);
        return image.convertToFormat(QImage::Format_ARGB32);
    };
    // The share of a widget's area (logical, inside `card`) that is the fill, the card painted alone.
    const auto fill_share = [&](QWidget* card, const QRect& logical) {
        const QImage image = alone_image(card);
        const qreal dpr = image.devicePixelRatio();
        const QRect area = QRect(QPoint(qRound(logical.left() * dpr), qRound(logical.top() * dpr)),
                                 QPoint(qRound(logical.right() * dpr), qRound(logical.bottom() * dpr))) & image.rect();
        int found = 0;
        for (int y = area.top(); y <= area.bottom(); ++y) {
            for (int x = area.left(); x <= area.right(); ++x) found += is_fill(image.pixel(x, y)) ? 1 : 0;
        }
        return area.isEmpty() ? 0.0 : double(found) / (area.width() * area.height());
    };
    QStringList problems;
    int checked = 0;
    const auto check_card = [&](QWidget* page, const char* object) {
        auto* card = page->findChild<QFrame*>(object);
        if (card == nullptr || !card->isVisible()) {
            problems << QString("%1 not on show").arg(object);
            return;
        }
        ++checked;
        // Clear of the border and its rounded corners.
        const double share = fill_share(card, card->rect().adjusted(12, 12, -12, -12));
        const QImage image = alone_image(card);
        const QRgb centre = image.pixel(image.width() / 2, image.height() / 2);
        qInfo("TRANSLUCENT_CARD %s: %d %% fill, centre ARGB %d,%d,%d,%d", object, int(share * 100),
              qAlpha(centre), qRed(centre), qGreen(centre), qBlue(centre));
        if (share < 0.15) problems << QString("%1: %2 % of it is the 0.35 fill").arg(object).arg(int(share * 100));
    };
    // The commonest pixels of an image (ARGB), for a failure message.
    const auto commonest = [](const QImage& image) {
        QHash<QRgb, int> counts;
        for (int y = 0; y < image.height(); y += 3) {
            for (int x = 0; x < image.width(); x += 3) ++counts[image.pixel(x, y)];
        }
        QList<QPair<int, QRgb>> ranked;
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) ranked.append({it.value(), it.key()});
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        QStringList out;
        for (int i = 0; i < std::min<int>(3, ranked.size()); ++i) {
            const QRgb p = ranked.at(i).second;
            out << QString("%1x ARGB %2,%3,%4,%5").arg(ranked.at(i).first).arg(qAlpha(p)).arg(qRed(p)).arg(qGreen(p)).arg(qBlue(p));
        }
        return out.join("; ");
    };

    // The Overview's cards.
    for (const char* object : {"networkCard", "frame", "frameStaking", "frameCoinJoin", "frame_2"}) check_card(overview, object);

    // In the window the waves show through the Recent transactions card: its
    // fill over the picture's pixel, wherever the card alone shows its
    // fill, and the picture there not one flat colour. A point may be a few
    // levels off (rounding of the two blends) and, at a fractional scale, a few
    // points fall on glyph edges the card painted alone and in place a pixel
    // apart: at most 1 %.
    {
        auto* recent = overview->findChild<QFrame*>("frame_2");
        QVERIFY(recent);
        // The card in view in the page's scroll area: below the breakpoint
        // (without the fonts at this size) it stands under the other cards.
        for (QWidget* up = recent->parentWidget(); up; up = up->parentWidget()) {
            if (auto* area = qobject_cast<QScrollArea*>(up)) area->ensureWidgetVisible(recent, 0, 0);
        }
        Settle();
        auto* central = qobject_cast<StarfieldWidget*>(window.centralWidget());
        QVERIFY(central && central->backdrop() == StarfieldWidget::Backdrop::WAVES);
        const QImage shown = window.grab().toImage().convertToFormat(QImage::Format_ARGB32);
        const QImage alone = alone_image(recent);
        const qreal dpr = alone.devicePixelRatio();
        const QImage backdrop = WaveBackdrop::render(central->m_wave.size(), dpr), calm = WaveBackdrop::render(central->m_wave.size(), dpr, /*highlights=*/false);
        const QPoint area = central->mapTo(&window, central->waveArea().topLeft());
        const QPoint origin = recent->mapTo(&window, QPoint(0, 0));
        // Only where the card is on show (the scroll area may cut it off; review r1, R2).
        const QRegion visible = recent->visibleRegion();
        int points = 0, off = 0, darkest = 255, lightest = 0, filled = 0, outside = 0;
        double least_contrast = 21;
        QString first_off;
        // Each point's backdrop and finished picture, as the sum of R, G and B.
        std::vector<std::pair<int, int>> samples;
        for (int y = 12; y < recent->height() - 12; y += 5) {
            for (int x = 12; x < recent->width() - 12; x += 5) {
                if (!visible.contains(QPoint(x, y))) continue;
                if (!is_fill(alone.pixel(qRound(x * dpr), qRound(y * dpr)))) continue;
                ++filled;
                const QPoint at(qRound((origin.x() + x) * dpr), qRound((origin.y() + y) * dpr));
                const QPoint behind_it = at - QPoint(qRound(area.x() * dpr), qRound(area.y() * dpr));
                if (!backdrop.rect().contains(behind_it)) {
                    ++outside;
                    continue;
                }
                const QRgb under = backdrop.pixel(behind_it), over = shown.pixel(at);
                const auto blend = [&](int card, int behind) { return (card * fill_alpha + behind * (255 - fill_alpha)) / 255; };
                const auto on = [&](QRgb behind) {
                    return std::abs(qRed(over) - blend(fill.red(), qRed(behind))) <= 6 && std::abs(qGreen(over) - blend(fill.green(), qGreen(behind))) <= 6 &&
                           std::abs(qBlue(over) - blend(fill.blue(), qBlue(behind))) <= 6;
                };
                const bool close = on(under) || on(calm.pixel(behind_it));
                ++points;
                if (!close && off++ == 0) first_off = QString("at %1,%2 %3 over %4").arg(x).arg(y).arg(QColor(over).name(), QColor(under).name());
                darkest = std::min(darkest, qBlue(under));
                lightest = std::max(lightest, qBlue(under));
                samples.emplace_back(qRed(under) + qGreen(under) + qBlue(under), qRed(over) + qGreen(over) + qBlue(over));
                least_contrast = std::min(least_contrast, Contrast(QColor("#91a5bc"), QColor(over)));
            }
        }
        QVERIFY2(points >= 100, qPrintable(QString("%1 points (%2 filled, %3 outside); window %4x%5 visible %6, grabbed %7x%8 and %9x%10, "
                                                   "card at %11,%12 size %13x%14; the card alone (%15x%16 at DPR %17): %18; %19")
                                               .arg(points).arg(filled).arg(outside).arg(window.width()).arg(window.height()).arg(window.isVisible())
                                               .arg(backdrop.width()).arg(backdrop.height()).arg(shown.width()).arg(shown.height())
                                               .arg(origin.x()).arg(origin.y()).arg(recent->width()).arg(recent->height())
                                               .arg(alone.width()).arg(alone.height()).arg(dpr).arg(commonest(alone), problems.join("; "))));
        qInfo("TRANSLUCENT_WINDOW %d of %d points not the fill over the backdrop; first %s", off, points, qPrintable(first_off));
        QVERIFY2(off * 100 <= points, qPrintable(QString("%1 of %2 points are not the fill over the backdrop; first %3").arg(off).arg(points).arg(first_off)));
        QVERIFY2(lightest - darkest >= 8, qPrintable(QString("the backdrop under the card is flat: blue %1 to %2").arg(darkest).arg(lightest)));
        // The muted text on it, also where the waves are lightest (WCAG AA: 4.5)
        qInfo("TRANSLUCENT_CONTRAST %.1f", least_contrast);
        QVERIFY2(least_contrast >= 4.5, qPrintable(QString::number(least_contrast)));
        // The finished picture follows the backdrop (review r1 and r2, R3):
        // over the lighter half of the backdrop the points are lighter in the
        // window too, by the card's (255 - 89) / 255 of the difference, at
        // least half of it; a flat cover over the card shows none of it.
        std::sort(samples.begin(), samples.end());
        const size_t half = samples.size() / 2;
        double under_dark = 0, under_light = 0, over_dark = 0, over_light = 0;
        for (size_t i = 0; i < samples.size(); ++i) {
            (i < half ? under_dark : under_light) += samples[i].first;
            (i < half ? over_dark : over_light) += samples[i].second;
        }
        under_dark /= half;
        over_dark /= half;
        under_light /= samples.size() - half;
        over_light /= samples.size() - half;
        const double through = (under_light - under_dark) * (255 - fill_alpha) / 255.0;
        qInfo("TRANSLUCENT_THROUGH backdrop halves %.1f / %.1f, window %.1f / %.1f: %.1f through, %.1f expected",
              under_dark, under_light, over_dark, over_light, over_light - over_dark, through);
        QVERIFY2(through >= 3, qPrintable(QString("the backdrop's halves differ too little to tell: %1").arg(through)));
        QVERIFY2(over_light - over_dark >= through / 2,
                 qPrintable(QString("the window shows %1 of the backdrop's difference through the card, expected about %2").arg(over_light - over_dark).arg(through)));
    }

    // The Send page's recipient card and its summary (the wallet has two
    // SendCoinsDialogs, Send and CoinJoin: the one on show).
    window.gotoSendCoinsPage(); Settle();
    SendCoinsDialog* send = nullptr;
    for (auto* page : window.findChildren<SendCoinsDialog*>()) {
        if (page->isVisible()) send = page;
    }
    QVERIFY(send);
    check_card(send, "SendCoins");
    check_card(send, "abyssSendSummary");
    // No fee card: Abyss pays the recommended fee and hides the fee section.

    // The Receive page's address card, its request form, and its history:
    // with requests, the table lets the card show through.
    window.gotoReceiveCoinsPage(); Settle();
    auto* receive = window.findChild<ReceiveCoinsDialog*>();
    QVERIFY(receive);
    auto* toggle = receive->findChild<QPushButton*>("abyssReceiveRequestToggle");
    QVERIFY(toggle);
    if (!toggle->isChecked()) toggle->click();
    RecentRequestsTableModel* requests = fixture.model->getRecentRequestsTableModel();
    auto* address_label = receive->findChild<QLabel*>("abyssReceiveAddress");
    QVERIFY(address_label);
    const QString address = address_label->text();
    for (int i = 0; i < 6; ++i) requests->addNewRequest(SendCoinsRecipient(address, QString("Request %1").arg(i), (i + 1) * COIN, QString()));
    Settle();
    check_card(receive, "abyssReceiveCard");
    check_card(receive, "frame2");
    check_card(receive, "frame");
    auto* history = receive->findChild<QFrame*>("frame");
    auto* table = receive->findChild<QTableView*>("recentRequestsView");
    QVERIFY(history && table && table->isVisible());
    const QRect viewport(table->viewport()->mapTo(history, QPoint(0, 0)), table->viewport()->size());
    const double table_share = fill_share(history, viewport);
    if (table_share < 0.3) problems << QString("recentRequestsView: %1 % of it is the card's 0.35 fill").arg(int(table_share * 100));
    // A plain and a striped row (review r2, R5), each away from its text (the
    // label column stretches; its right end is empty), nothing selected: the
    // plain one is the card's fill, the striped one the stripe's tint over it,
    // as a painter composes the two colours.
    table->clearSelection();
    // The pointer off the table (a hovered row has an opaque fill of its own;
    // review r3, R8): on the window's top left corner, above the pages.
    PointAt(&window, window.mapToGlobal(QPoint(2, 2)));
    Settle();
    QVERIFY(!table->viewport()->underMouse());
    const QImage history_alone = alone_image(history);
    const auto composed = [](const QList<QColor>& layers) {
        QImage one(1, 1, QImage::Format_ARGB32_Premultiplied);
        one.fill(Qt::transparent);
        QPainter painter(&one);
        for (const QColor& layer : layers) painter.fillRect(0, 0, 1, 1, layer);
        painter.end();
        return one.convertToFormat(QImage::Format_ARGB32).pixel(0, 0);
    };
    const auto row_pixel = [&](int row) {
        const QRect cell = table->visualRect(table->model()->index(row, RecentRequestsTableModel::Label));
        const QPoint at = table->viewport()->mapTo(history, QPoint(cell.right() - 6, cell.center().y()));
        const qreal hdpr = history_alone.devicePixelRatio();
        return history_alone.pixel(qRound(at.x() * hdpr), qRound(at.y() * hdpr));
    };
    const auto argb = [](QRgb p) { return QString("%1,%2,%3,%4").arg(qAlpha(p)).arg(qRed(p)).arg(qGreen(p)).arg(qBlue(p)); };
    // (Not "near": the Windows headers define it as a macro.)
    const auto alike = [](QRgb a, QRgb b) {
        return std::abs(qAlpha(a) - qAlpha(b)) <= 2 && std::abs(qRed(a) - qRed(b)) <= 2 &&
               std::abs(qGreen(a) - qGreen(b)) <= 2 && std::abs(qBlue(a) - qBlue(b)) <= 2;
    };
    const QColor card_fill(fill.red(), fill.green(), fill.blue(), fill_alpha);
    const QColor stripe(120, 170, 230, int(0.05 * 255)); // as Qt's stylesheet parser keeps rgba(120, 170, 230, 0.05)
    const QRgb plain = row_pixel(0), striped = row_pixel(1);
    if (!alike(plain, composed({card_fill}))) problems << QString("plain row %1, not the card's fill %2").arg(argb(plain), argb(composed({card_fill})));
    if (!alike(striped, composed({card_fill, stripe}))) problems << QString("striped row %1, not the stripe over the card %2").arg(argb(striped), argb(composed({card_fill, stripe})));
    QVERIFY2(problems.isEmpty(), qPrintable(problems.join("; ")));
    QCOMPARE(checked, 10);

    // A classic theme: no card there is the Abyss fill.
    Theme("Light"); Settle();
    window.gotoOverviewPage(); Settle();
    for (const char* object : {"frame", "frame_2"}) {
        auto* card = overview->findChild<QFrame*>(object);
        QVERIFY(card && card->isVisible());
        QCOMPARE(fill_share(card, card->rect().adjusted(12, 12, -12, -12)), 0.0);
    }
}

void AbyssTests::clearCards()
{
    // The waves show through a page card as they are, and behind text without
    // their light edges: there every colour that a page writes in keeps its
    // contrast on every pixel, in small and large windows. What is behind text
    // follows the text, and each picture is worked out once for a size.
    RestoreAppearance restore;
    Theme("Abyss");
    for (const auto& [size, scale] : {std::pair{QSize(662, 600), 1.0}, {QSize(480, 900), 1.0}, {QSize(1245, 916), 1.0}, {QSize(1920, 1440), 1.0}, {QSize(3600, 2060), 1.0}, {QSize(2179, 1603), 1.75}}) {
        const double least = LeastOnCard(WaveBackdrop::render(size, scale, /*highlights=*/false), TextColours());
        qInfo("CARD_CONTRAST %dx%d at %.2f: %.2f", size.width(), size.height(), scale, least);
        QVERIFY2(least >= 4.5, qPrintable(QString::number(least)));
    }
    // What Qt itself asks the backdrop to paint: a picture that is grabbed is painted anew as a whole.
    struct Painted : QObject {
        QRegion region;
        bool eventFilter(QObject*, QEvent* event) override
        {
            if (event->type() == QEvent::Paint) region += static_cast<QPaintEvent*>(event)->region();
            return false;
        }
    } painted;
    StarfieldWidget backdrop;
    backdrop.setObjectName("walletContainer");
    backdrop.resize(900, 600);
    backdrop.setBackdrop(StarfieldWidget::Backdrop::WAVES);
    auto* card = new QFrame(&backdrop);
    card->setStyleSheet("background: transparent; border: none; color: transparent;");
    card->setGeometry(100, 200, 700, 350);
    StarfieldWidget::addGlassCard(card);
    auto* text = new QLabel("words", card);
    text->setWordWrap(true); // takes its whole width and height
    text->hide();
    auto* list = new QListWidget(card);
    list->hide();
    for (const char* row : {"one", "two", "three", "four"}) {
        auto* item = new QListWidgetItem(row, list);
        item->setSizeHint(QSize(100, 30));
    }
    backdrop.show(); Settle();
    const qreal dpr = backdrop.devicePixelRatioF();
    QImage before = backdrop.grab().toImage().convertToFormat(QImage::Format_RGB32);
    backdrop.installEventFilter(&painted);
    // What is wrong by now, if `words` (in the backdrop) is where the text stands: with a pixel, or with one that is another than at the last look, and that
    // Qt has not asked the backdrop to paint since then.
    const auto wrong = [&](const QRect& words) -> QString {
        const QRegion asked = std::exchange(painted.region, QRegion());
        const QImage shown = backdrop.grab().toImage().convertToFormat(QImage::Format_RGB32);
        const QImage lit = WaveBackdrop::render(backdrop.m_wave.size(), dpr), calm = WaveBackdrop::render(backdrop.m_wave.size(), dpr, /*highlights=*/false);
        const bool same_size = before.size() == shown.size();
        int told_apart = 0;
        for (int y = 0; y < shown.height(); ++y) {
            for (int x = 0; x < shown.width(); ++x) {
                const QPointF at = QPointF(x + 0.5, y + 0.5) / dpr;
                const bool behind = QRectF(words).contains(at);
                const QRgb expected = (behind ? calm : lit).pixel(x, y);
                if (shown.pixel(x, y) != expected) return QString("%1,%2 (behind text: %3): %4, not %5").arg(x).arg(y).arg(behind).arg(QColor(shown.pixel(x, y)).name(), QColor(expected).name());
                if (same_size && before.pixel(x, y) != expected && !asked.contains(QPoint(static_cast<int>(at.x()), static_cast<int>(at.y())))) return QString("%1,%2 was not painted again").arg(x).arg(y);
                told_apart += behind && calm.pixel(x, y) != lit.pixel(x, y) ? 1 : 0;
            }
        }
        before = shown;
        painted.region = QRegion(); // of the picture above
        return words.isEmpty() || told_apart >= 50 ? QString() : QString("no light edge behind the text: %1 pixels").arg(told_apart);
    };
    QString problem = wrong(QRect());
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    QVERIFY(backdrop.m_calm_wave.isNull()); // not before a text needs it
    const QRect first(400, 330, 200, 120), second(560, 300, 200, 120); // the light edges cross both
    text->setGeometry(first.translated(-card->pos()));
    text->show(); Settle();
    QVERIFY(!painted.region.isEmpty() && !painted.region.contains(QPoint(150, 100))); // Qt asks for a part only
    problem = wrong(first);
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    text->move(second.topLeft() - card->pos()); Settle();
    problem = wrong(second);
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    text->hide(); Settle();
    problem = wrong(QRect());
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    // The rows of a list are text, too, but not the room below them.
    list->setGeometry(first.translated(-card->pos()).adjusted(0, 0, 0, 60));
    list->show(); Settle();
    for (const int rows : {4, 3}) {
        problem = wrong(QRect(first.topLeft(), QSize(first.width(), rows * 30)));
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        delete list->takeItem(rows - 1); Settle();
    }
    list->hide(); Settle();
    problem = wrong(QRect());
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    QCOMPARE(backdrop.m_wave_redraws, 1);
    text->show();
    backdrop.resize(1000, 700); Settle();
    problem = wrong(second);
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    QCOMPARE(backdrop.m_wave_redraws, 2);
}

void AbyssTests::starsOnSendPages()
{
    // The Send page has its cards in Abyss, and the stars behind them shine
    // through. The page that pays from mixed coins keeps the plain form there,
    // without cards: its stars are those of the open sky, or behind text.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    for (const bool mixed : {true, false}) {
        StarfieldWidget backdrop;
        backdrop.setObjectName("walletContainer");
        backdrop.resize(1200, 800);
        backdrop.setBackdrop(StarfieldWidget::Backdrop::NIGHT_SKY);
        auto* send = new SendCoinsDialog(mixed, &backdrop);
        send->setWindowFlags(Qt::Widget); // a page, as in the wallet's stack, not a window of its own
        send->setModel(fixture.model.get());
        send->setGeometry(backdrop.rect());
        backdrop.show(); Settle();
        send->findChild<QPushButton*>("addButton")->click(); Settle(); // a second recipient
        const auto recipients = send->findChildren<QFrame*>("SendCoins");
        QCOMPARE(recipients.size(), 2);
        QVERIFY(std::any_of(recipients.begin(), recipients.end(), [&](const QFrame* card) { return backdrop.isAncestorOf(card) && !card->visibleRegion().isEmpty(); })); // the page may scroll
        (void)backdrop.grab();
        QCOMPARE(backdrop.m_wave_redraws, 1);
        const auto on_card = [](NightSky::Place place) { return place == NightSky::Place::CARD; };
        QCOMPARE(std::any_of(backdrop.m_star_places.begin(), backdrop.m_star_places.end(), on_card), !mixed);
        // Also on a recipient's own card, as far as it is in view
        for (const QFrame* card : recipients) {
            const QRect shown = card->visibleRegion().boundingRect().translated(card->mapTo(&backdrop, QPoint(0, 0)));
            if (shown.height() < 60) continue;
            int stars = 0;
            for (size_t i = 0; i < backdrop.m_stars.size(); ++i) {
                if (shown.adjusted(1, 1, -1, -1).contains(backdrop.m_stars[i].at.toPoint())) stars += on_card(backdrop.m_star_places[i]);
            }
            QVERIFY2(mixed ? stars == 0 : stars > 0, qPrintable(QString("%1 stars").arg(stars)));
        }
    }
}

void AbyssTests::nightSky()
{
    // Q02: the night sky stands still and is the same on every start; a larger
    // area shows more of the same stars. A star is sharp everywhere, shines
    // through a card, and does not shine behind text, where each colour keeps
    // its contrast. Which one it is follows the cards and the labels as they are.
    using NightSky::Place;
    RestoreAppearance restore;
    Theme("Abyss");
    const std::vector<NightSky::Star> stars = NightSky::stars(QSize(1245, 916));
    QVERIFY2(stars.size() > 900 && stars.size() < 2500, qPrintable(QString::number(stars.size())));
    const std::vector<NightSky::Star> more = NightSky::stars(QSize(1920, 1080));
    QVERIFY(more.size() > stars.size());
    int glowing = 0;
    for (const NightSky::Star& star : stars) {
        QVERIFY(star.radius >= 0.5 && star.radius <= 1.6 && star.brightness > 0.17 && star.brightness <= 1);
        QVERIFY(star.tint.blue() >= 210 && star.tint.red() >= 200); // white, a little blue or a little warm
        // What the card's fill leaves of it: at least as much as of one that is no brighter there, and never all
        const double open = NightSky::shine(star, Place::OPEN).core, card = 0.65 * NightSky::shine(star, Place::CARD).core;
        QVERIFY2(open <= 1 && card <= 0.65 && card >= 0.65 * open, qPrintable(QString("%1 %2").arg(open).arg(card)));
        QVERIFY(0.65 * NightSky::shine(star, Place::CARD).glow <= NightSky::shine(star, Place::OPEN).glow);
        QVERIFY(NightSky::shine(star, Place::TEXT).core == 0 && NightSky::shine(star, Place::TEXT).glow == 0);
        glowing += star.glows ? 1 : 0;
    }
    QVERIFY2(glowing > 10 && glowing < static_cast<int>(stars.size()) / 10, qPrintable(QString::number(glowing)));
    QVERIFY(NightSky::renderGround(QSize(0, 10), 1).isNull());

    // Every colour of a text on the lightest point of a card on it, and the muted one of the open sky (WCAG AA: 4.5). The red of an outgoing amount has a
    // little less on the lightest part of the Milky Way, as before.
    const QImage ground = NightSky::renderGround(QSize(1245, 916), 1);
    QCOMPARE(ground.size(), QSize(1245, 916));
    QList<QColor> colours = TextColours();
    const QColor red = GUIUtil::getThemedQColor(GUIUtil::ThemedColor::RED);
    QCOMPARE(colours.removeAll(red), 1);
    const double on_card = LeastOnCard(ground, colours), red_on_card = LeastOnCard(ground, {red});
    double on_sky = 21;
    for (int y = 0; y < ground.height(); y += 2) {
        for (int x = 0; x < ground.width(); x += 2) on_sky = std::min(on_sky, Contrast(QColor("#91a5bc"), QColor(ground.pixel(x, y))));
    }
    qInfo("NIGHT_SKY_CONTRAST on the sky %.2f, on a card %.2f, the red there %.2f", on_sky, on_card, red_on_card);
    QVERIFY2(on_sky >= 4.5 && on_card >= 4.5 && red_on_card >= 4.3, qPrintable(QString("%1, %2 and %3").arg(on_sky).arg(on_card).arg(red_on_card)));

    StarfieldWidget backdrop;
    backdrop.setObjectName("walletContainer");
    backdrop.resize(900, 600);
    backdrop.setBackdrop(StarfieldWidget::Backdrop::NIGHT_SKY);
    auto* page = new QWidget(&backdrop);
    page->setStyleSheet("background: transparent; border: none;");
    page->setGeometry(0, 0, 900, 600);
    auto* card = new QFrame(page);
    card->setGeometry(100, 100, 500, 400);
    StarfieldWidget::addGlassCard(card);
    auto* text = new QLabel("words", card);
    text->setGeometry(20, 20, 300, 300);
    text->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    text->setWordWrap(true); // takes its whole width and height
    backdrop.show(); Settle();
    (void)backdrop.grab();
    const auto places = [&] {
        std::array<int, 4> found{};
        for (size_t i = 0; i < backdrop.m_stars.size(); ++i) {
            const QPoint at(static_cast<int>(backdrop.m_stars[i].at.x()), static_cast<int>(backdrop.m_stars[i].at.y()));
            if (!backdrop.rect().contains(at)) continue;
            const QRect on_page = card->isVisible() ? card->geometry() : QRect(), words = text->isVisible() ? QRect(text->mapTo(&backdrop, QPoint(0, 0)), text->size()) : QRect();
            const Place expected = words.contains(at) ? Place::TEXT : on_page.contains(at) ? Place::CARD : Place::OPEN;
            // The text's edge is a little wider than its words.
            if (backdrop.m_star_places[i] != expected && !(words.adjusted(-2, -2, 2, 2).contains(at) && !words.contains(at))) return std::array<int, 4>{};
            ++found[static_cast<int>(expected)];
        }
        return found;
    };
    std::array<int, 4> found = places();
    QVERIFY2(found[int(Place::OPEN)] > 100 && found[int(Place::CARD)] > 30 && found[int(Place::TEXT)] > 30, "the stars' places");
    QCOMPARE(backdrop.m_wave_redraws, 1);
    const QImage still = backdrop.grab().toImage();
    QVERIFY(still == backdrop.grab().toImage());
    // A small part that is painted again does not judge the stars beside it by itself, and the picture stays.
    const std::vector<Place> judged = backdrop.m_star_places;
    for (int y = 0; y < 600; y += 40) {
        for (int x = 0; x < 900; x += 50) backdrop.repaint(QRect(x, y, 30, 12));
    }
    QVERIFY(backdrop.m_star_places == judged);
    QVERIFY(still == backdrop.grab().toImage());
    // A star that would reach behind words, or behind those of a button, from beside them does not show. Where they go, only their own part is painted
    // again: that star is judged anew, too, and painted as a whole.
    const auto near_star = std::find_if(backdrop.m_stars.begin(), backdrop.m_stars.end(), [](const NightSky::Star& star) {
        return QRect(430, 120, 150, 360).contains(star.at.toPoint()) && star.at.x() + star.radius > std::floor(star.at.x()) + 1.3;
    });
    QVERIFY(near_star != backdrop.m_stars.end());
    const Place& its_place = backdrop.m_star_places[near_star - backdrop.m_stars.begin()];
    const QRect beside(static_cast<int>(near_star->at.x()) + 1, static_cast<int>(near_star->at.y()) - 15, 90, 30);
    const QImage without = backdrop.grab().toImage();
    auto* words = new QLabel("words", page);
    words->setWordWrap(true);
    for (QWidget* widget : std::initializer_list<QWidget*>{words, new QPushButton("words", page)}) {
        widget->setStyleSheet("color: transparent;");
        widget->setGeometry(beside);
        QVERIFY(its_place == Place::CARD);
        widget->show(); Settle();
        QVERIFY(its_place == Place::TEXT);
        const QImage shown = backdrop.grab(beside).toImage().convertToFormat(QImage::Format_RGB32);
        const qreal dpr = backdrop.devicePixelRatioF();
        QVERIFY(shown == NightSky::renderGround(backdrop.m_wave.size(), dpr).convertToFormat(QImage::Format_RGB32).copy(QRect(beside.topLeft() * dpr, beside.size() * dpr)));
        widget->hide(); Settle();
        QVERIFY(its_place == Place::CARD);
        QVERIFY(without == backdrop.grab().toImage());
        delete widget;
    }
    auto* box = new QCheckBox("a box", card); // its words count as text, too
    box->setGeometry(330, 20, 160, 300);
    box->show(); Settle();
    (void)backdrop.grab();
    int in_box = 0;
    for (size_t i = 0; i < backdrop.m_stars.size(); ++i) {
        const QPoint at(static_cast<int>(backdrop.m_stars[i].at.x()), static_cast<int>(backdrop.m_stars[i].at.y()));
        if (!QRect(430, 120, 160, 300).contains(at)) continue;
        QVERIFY(backdrop.m_star_places[i] == Place::TEXT);
        ++in_box;
    }
    QVERIFY2(in_box > 15, qPrintable(QString::number(in_box)));
    delete box; Settle();
    card->move(300, 150); Settle();
    (void)backdrop.grab();
    found = places();
    QVERIFY2(found[int(Place::TEXT)] > 30, "the stars' places after the card has moved");
    {
        // Behind the words there is the sky alone, no star, nor the glow of one beside them.
        text->setStyleSheet("color: transparent;");
        const QRect behind = QRect(text->mapTo(&backdrop, QPoint(0, 0)), text->size()) & backdrop.rect();
        const QImage shown = backdrop.grab(behind).toImage().convertToFormat(QImage::Format_RGB32);
        const qreal dpr = backdrop.devicePixelRatioF();
        QVERIFY(shown == NightSky::renderGround(backdrop.m_wave.size(), dpr).convertToFormat(QImage::Format_RGB32).copy(QRect(behind.topLeft() * dpr, behind.size() * dpr)));
        text->setStyleSheet(QString());
        Settle();
    }
    card->hide(); Settle();
    (void)backdrop.grab();
    found = places();
    QVERIFY2(found[int(Place::OPEN)] > 200 && found[int(Place::CARD)] == 0, "the stars' places without the card");
    QCOMPARE(backdrop.m_wave_redraws, 1); // the sky itself was not worked out again
    // The waves in its place have no star.
    backdrop.setBackdrop(StarfieldWidget::Backdrop::WAVES); Settle();
    (void)backdrop.grab();
    QVERIFY(backdrop.m_stars.empty());
}

void AbyssTests::nightSkyShootingStar()
{
    // Q02: a shooting star comes now and then, only over the night sky of an
    // active window, and leaves nothing behind. Between two of them one timer
    // waits, and nothing is drawn.
    struct Sky : StarfieldWidget {
        qint64 now{0};
        qint64 clockMilliseconds() const override { return now; }
    } sky;
    RestoreAppearance restore;
    Theme("Abyss");
    sky.setObjectName("walletContainer");
    sky.resize(900, 600);
    StarfieldWidget& widget = sky;
    widget.setBackdrop(StarfieldWidget::Backdrop::WAVES);
    QLabel text("words", &widget); // on the way of many of them
    text.setWordWrap(true); // it takes its whole width and height
    const QRect words(300, 60, 300, 250);
    text.setGeometry(words);
    widget.show();
    QApplication::setActiveWindow(&widget);
    Settle();
    QVERIFY(!widget.m_timer->isActive());
    widget.setBackdrop(StarfieldWidget::Backdrop::NIGHT_SKY); Settle();
    const auto waits = [&] { return widget.m_timer->isActive() && widget.m_timer->isSingleShot() && widget.m_timer->interval() >= 45000 && widget.m_timer->interval() <= 180000; };
    QVERIFY(waits());
    QVERIFY(widget.m_shooting_started < 0 && widget.flightRect(widget.flight()).isEmpty());
    const QImage before = widget.grab().toImage();
    int across{0};
    for (int n = 0; n < 40; ++n) {
        sky.now += 100000;
        widget.m_timer->stop();
        widget.onTimer();
        QCOMPARE(widget.m_shooting_started, sky.now);
        QVERIFY(widget.m_timer->isActive() && widget.m_timer->interval() < 50);
        QRect seen;
        for (int step = 0; step < 3; ++step) {
            sky.now += 250;
            widget.onTimer();
            const QImage shown = widget.grab().toImage();
            const QRect streak = widget.flightRect(widget.flight());
            QVERIFY(streak.intersects(words) || !(shown == before));
            const auto kept = [&] { return (QRegion(streak) - widget.m_shooting_drawn).isEmpty(); };
            QVERIFY(widget.rect().contains(streak) && !streak.isEmpty() && kept());
            // Nothing else has changed, and it does not show behind the words.
            const auto without_it = [&](QImage image) {
                QPainter painter(&image);
                for (const QRect& part : widget.m_shooting_drawn - words) painter.fillRect(part, Qt::black);
                return image;
            };
            QVERIFY(without_it(shown) == without_it(before));
            across += streak.intersects(words) ? 1 : 0;
            // Parts at its edge that are painted again a little later, when it has moved on, do not make the widget forget the rest.
            widget.m_timer->stop();
            Settle(); // what was asked for by now is painted
            sky.now += 40;
            const QRect first(streak.topLeft(), QSize(6, 6)), last(streak.bottomRight() - QPoint(5, 5), QSize(6, 6));
            widget.repaint(first);
            widget.repaint(last);
            QVERIFY((QRegion(streak) - first - last - widget.m_shooting_drawn).isEmpty());
            seen |= streak;
        }
        QVERIFY(seen.width() > 100);
        sky.now += 250;
        widget.onTimer();
        QCOMPARE(widget.m_shooting_started, qint64(-1));
        QVERIFY(waits());
        QVERIFY(widget.grab().toImage() == before);
    }
    QVERIFY2(across > 5, qPrintable(QString::number(across)));
    // One in flight goes with the window's being active, or with the sky.
    for (const bool other_window : {true, false}) {
        widget.m_timer->stop();
        widget.onTimer();
        QVERIFY(widget.m_shooting_started >= 0);
        if (other_window) {
            QApplication::setActiveWindow(nullptr); Settle();
        } else {
            widget.hide(); Settle();
        }
        widget.updateTimer();
        QVERIFY(!widget.m_timer->isActive() && widget.m_shooting_started < 0);
        widget.show();
        QApplication::setActiveWindow(&widget); Settle();
        widget.updateTimer();
        QVERIFY(waits());
        QVERIFY(widget.grab().toImage() == before);
    }
    widget.setBackdrop(StarfieldWidget::Backdrop::WAVES);
    QVERIFY(!widget.m_timer->isActive());
}

void AbyssTests::nightSkyOption()
{
    // Q02: the option is Abyss's alone, off until the user chooses it, and kept.
    // It takes effect at once, and cancelling the dialog takes it back.
    if (!GUIUtil::fontsLoaded()) QSKIP("The appearance page needs a font-capable platform; run minimal:enable_fonts");
    RestoreAppearance restore;
    const auto restore_sky = interfaces::MakeHandler([stored = QSettings().value("fNightSky")] {
        if (stored.isValid()) QSettings().setValue("fNightSky", stored); else QSettings().remove("fNightSky");
    });
    QSettings().remove("fNightSky");
    Theme("Light");
    {
        AppearanceWidget classic;
        QVERIFY(classic.findChild<QCheckBox*>("nightSky")->isHidden() && classic.findChild<QLabel*>("lblNightSky")->isHidden());
    }
    Theme("Abyss");
    for (const bool accept : {false, true}) {
        {
            AppearanceWidget appearance;
            auto* box = appearance.findChild<QCheckBox*>("nightSky");
            auto* label = appearance.findChild<QLabel*>("lblNightSky");
            QVERIFY(box && label && !box->isHidden() && !label->isHidden() && !box->isChecked());
            QVERIFY(label->buddy() == box);
            QSignalSpy changed(&appearance, &AppearanceWidget::appearanceChanged);
            box->click();
            QCOMPARE(changed.count(), 1);
            QVERIFY(QSettings().value("fNightSky").toBool());
            if (accept) appearance.accept();
        }
        QCOMPARE(QSettings().value("fNightSky").toBool(), accept);
        QCOMPARE(QSettings().contains("fNightSky"), accept);
    }
    {
        AppearanceWidget again;
        QVERIFY(again.findChild<QCheckBox*>("nightSky")->isChecked());
        again.accept();
    }
    // The dialog of the first start tells the window behind it, too, and once more after it was closed without saving.
    struct Window : QWidget {
        QList<bool> seen; // what the setting was when it was told
        void changeEvent(QEvent* event) override
        {
            if (event->type() == QEvent::StyleChange) seen << QSettings().value("fNightSky").toBool();
            QWidget::changeEvent(event);
        }
    } window;
    WalletFixture fixture(m_node);
    const auto restore_done = interfaces::MakeHandler([stored = QSettings().value("fAppearanceSetupDone")] {
        if (stored.isValid()) QSettings().setValue("fAppearanceSetupDone", stored); else QSettings().remove("fAppearanceSetupDone");
    });
    for (const bool save : {false, true}) {
        QSettings().remove("fNightSky");
        QSettings().remove("fAppearanceSetupDone");
        window.seen.clear();
        QList<bool> during;
        QTimer::singleShot(0, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (dialog == nullptr) return;
            if (auto* box = dialog->findChild<QCheckBox*>("nightSky")) box->click();
            during = window.seen;
            if (save) dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click(); else dialog->reject();
        });
        GUIUtil::setupAppearance(&window, fixture.options.get());
        QVERIFY(!during.isEmpty() && during.last());
        QCOMPARE(window.seen.last(), save);
        QCOMPARE(QSettings().value("fNightSky").toBool(), save);
    }
}

void AbyssTests::smallWindow()
{
    // The pages stand in a scroll area (Abyss): the window can be made much
    // smaller than the page it shows. The page then scrolls and keeps what it
    // needs, it is not squeezed; a page that fits does not scroll, whatever
    // the other pages need. The classic themes give the pages the frame's
    // size as before, never scroll here, and keep the window's minimum.
    if (!GUIUtil::fontsLoaded()) QSKIP("Window geometry requires minimal:enable_fonts or a native platform");
    const QString shots = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name); // Keep this test's isolated QSettings scope.
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.gotoOverviewPage();
    // Shown first: the first show holds a window under the screen, and the
    // test platform's screen is 240x320.
    window.show(); Settle();
    window.resize(1500, 1200); Settle();
    auto* frame = window.walletFrame;
    QVERIFY(frame);
    auto* scroll = frame->findChild<QScrollArea*>("abyssPageScroll");
    QVERIFY(scroll && scroll->widget());
    auto* overview = window.findChild<OverviewPage*>();
    auto* bar = window.findChild<QToolBar*>("navigationToolBar");
    QVERIFY(overview && bar);
    const auto state = [&] {
        return QString("window %1x%2 viewport %3x%4 stack %5x%6 page need %7x%8 scroll %9/%10")
            .arg(window.width()).arg(window.height()).arg(scroll->viewport()->width()).arg(scroll->viewport()->height())
            .arg(scroll->widget()->width()).arg(scroll->widget()->height()).arg(frame->pageMinimum().width()).arg(frame->pageMinimum().height())
            .arg(scroll->horizontalScrollBar()->maximum()).arg(scroll->verticalScrollBar()->maximum());
    };
    // Only the disposable fixture's sync overlay is hidden, so that the
    // pictures show the page; it covers the window, not a page, and stands in
    // no layout.
    const auto hide_overlay = [&] {
        if (auto* overlay = window.findChild<ModalOverlay*>()) overlay->hide();
        Settle();
    };
    hide_overlay();
    const auto shot = [&](const QString& name) {
        if (shots.isEmpty()) return true;
        hide_overlay();
        return QDir().mkpath(shots) && window.grab().save(QDir(shots).filePath(name + ".png"));
    };

    // With room: the page fills the viewport, nothing scrolls.
    const QSize need = overview->minimumSizeHint().expandedTo(overview->minimumSize());
    QVERIFY2(need.width() > 500 && need.height() > 400, qPrintable(state()));
    QCOMPARE(frame->pageMinimum(), need);
    QVERIFY2(scroll->viewport()->width() >= need.width() && scroll->viewport()->height() >= need.height(), qPrintable(state()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    QCOMPARE(scroll->widget()->size(), scroll->viewport()->size());
    QCOMPARE(overview->size(), scroll->viewport()->size());
    QVERIFY(shot("small-window-room"));
    // The frame's stack asks for the wallet on show, not for its other pages
    // (the "no wallet" page, another wallet's view): a hidden page that needs
    // more than the window gives changes nothing.
    auto* no_wallet = frame->findChild<QWidget*>("no_wallet_group");
    QVERIFY(no_wallet && !no_wallet->isVisible());
    const QSize no_wallet_minimum = no_wallet->minimumSize();
    no_wallet->setMinimumSize(scroll->viewport()->size() + QSize(200, 200)); Settle();
    // Compared with the Overview's need as it is now: its fonts may still be
    // settling (at a device pixel ratio of 2 its need was seen to change here).
    QCOMPARE(frame->pageMinimum(), overview->minimumSizeHint().expandedTo(overview->minimumSize()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    no_wallet->setMinimumSize(no_wallet_minimum); Settle();

    // The window modernWindowSize gives for the page whole -- what a new
    // window grows to (fitWalletPage) -- shows it whole: nothing scrolls, and
    // the viewport has the page's need. Everything around the page counts:
    // the frame's padding, the sidebar, the menu and status bars.
    const QSize whole = frame->pageWhole();
    const QSize need_now = frame->pageMinimum();
    QVERIFY2(whole.width() == need_now.width() && whole.height() >= need_now.height(), qPrintable(QString("whole %1x%2").arg(whole.width()).arg(whole.height())));
    window.resize(window.modernWindowSize(whole)); Settle();
    QVERIFY2(window.size() == window.modernWindowSize(whole), qPrintable(state()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    QVERIFY2(scroll->viewport()->width() >= frame->pageMinimum().width() && scroll->viewport()->height() >= frame->pageMinimum().height(), qPrintable(state()));
    window.resize(1500, 1200); Settle();

    // The window's layout no longer asks for the page: the least it keeps is
    // the sidebar with its buttons beside a small page area.
    const QSize least = window.modernWindowSize(QSize(480, 360));
    QVERIFY2(least.width() >= bar->sizeHint().width() + 480, qPrintable(QString("%1x%2").arg(least.width()).arg(least.height())));
    QVERIFY2(least.height() >= bar->sizeHint().height() && least.height() >= 360, qPrintable(QString("%1x%2").arg(least.width()).arg(least.height())));
    const QSize asked = window.layout()->minimumSize();
    QVERIFY2(asked.width() < bar->sizeHint().width() + need.width() && asked.height() < need.height(),
             qPrintable(QString("the layout asks for %1x%2; %3").arg(asked.width()).arg(asked.height()).arg(state())));
    QVERIFY2(least.width() < bar->sizeHint().width() + need.width(), qPrintable(state()));

    // Made that small, the page keeps what it needs and scrolls down; its
    // columns stand one under the other there (overviewBreakpoint), so it
    // scrolls across only where its widest row does not fit.
    // What it needs follows its width a little (the Total's font is fitted to
    // the width), so it is read again at this width.
    window.resize(least); Settle();
    QVERIFY2(window.size() == least, qPrintable(state()));
    // The page area beside the sidebar is the 480 x 360 asked for (taller
    // where the sidebar's buttons need more).
    QVERIFY2(scroll->width() == 480 && scroll->height() >= 360, qPrintable(state()));
    const QSize need_small = frame->pageMinimum();
    QCOMPARE(need_small, overview->minimumSizeHint().expandedTo(overview->minimumSize()));
    QVERIFY2(need_small.height() > scroll->viewport()->height(), qPrintable(state()));
    QVERIFY2(overview->width() >= need_small.width() && overview->height() >= need_small.height(), qPrintable(state()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() > 0 &&
             scroll->horizontalScrollBar()->maximum() == std::max(0, need_small.width() - scroll->viewport()->width()), qPrintable(state()));
    // At least: a page with wrapped text may ask for a few pixels more height
    // at its least width (heightForWidth), and the scroll area gives them.
    const QSize given = scroll->viewport()->size().expandedTo(need_small);
    QVERIFY2(scroll->widget()->width() == given.width() && scroll->widget()->height() >= given.height(), qPrintable(state()));
    QVERIFY(shot("small-window-least"));

    // A page that needs less does not scroll where the Overview would: what
    // is asked for is the page on show, not the most any page needs. Both
    // needs and the window around the viewport are read at the width used,
    // with room and so without scroll bars.
    window.resize(1500, 1200); Settle();
    QVERIFY2(scroll->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    const QSize need_wide = frame->pageMinimum();
    const int chrome_height = window.height() - scroll->viewport()->height();
    window.gotoHistoryPage(); Settle();
    const QSize history_need = frame->pageMinimum();
    QVERIFY2(history_need.height() + 4 < need_wide.height(),
             qPrintable(QString("Transactions needs %1 px, the Overview %2 px").arg(history_need.height()).arg(need_wide.height())));
    window.resize(1500, chrome_height + (history_need.height() + need_wide.height()) / 2); Settle();
    QVERIFY2(scroll->viewport()->height() >= history_need.height() && scroll->viewport()->height() < need_wide.height(), qPrintable(state()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() == 0, qPrintable(state()));
    window.gotoOverviewPage(); Settle();
    QCOMPARE(frame->pageMinimum(), overview->minimumSizeHint().expandedTo(overview->minimumSize()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() > 0, qPrintable(state()));

    // A classic theme, as before the change: the pages take the frame's size
    // and nothing scrolls, and the window keeps the minimum the bare stack
    // gave it, the most any page needs: it cannot be made shorter than that.
    Theme("Light"); Settle();
    auto* view = frame->currentWalletView();
    QVERIFY(view);
    window.resize(1000, 200); Settle();
    const QSize classic_need = view->minimumSizeHint(); // A classic theme: the most any of its pages needs.
    QVERIFY2(classic_need.height() > 200, qPrintable(QString("classic need %1x%2").arg(classic_need.width()).arg(classic_need.height())));
    QCOMPARE(frame->pageMinimum(), QSize(0, 0));
    QVERIFY2(window.height() > 200 && scroll->height() >= classic_need.height(),
             qPrintable(QString("classic need %1x%2; %3").arg(classic_need.width()).arg(classic_need.height()).arg(state())));
    QVERIFY2(scroll->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    QCOMPARE(scroll->widget()->size(), scroll->viewport()->size());
    QCOMPARE(scroll->viewport()->size(), scroll->size());
    QCOMPARE(scroll->geometry(), frame->contentsRect());
    QCOMPARE(view->size(), scroll->viewport()->size());
    QVERIFY(shot("small-window-classic"));
    // A page that comes to need more (a wallet loading, a second recipient)
    // raises the classic window's minimum, as the frame's layout did.
    const int overview_minimum = overview->minimumHeight();
    overview->setMinimumHeight(classic_need.height() + 150); Settle();
    window.resize(1000, 200); Settle();
    QVERIFY2(scroll->height() >= classic_need.height() + 150, qPrintable(state()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() == 0, qPrintable(state()));
    overview->setMinimumHeight(overview_minimum); Settle();

    // Back in Abyss the page scrolls again where the window is small.
    Theme("Abyss"); Settle();
    window.resize(least); Settle();
    QVERIFY2(scroll->verticalScrollBar()->maximum() > 0, qPrintable(state()));
    QVERIFY2(overview->height() >= frame->pageMinimum().height(), qPrintable(state()));

    // What used to widen the window to 1200 px keeps the size it was given:
    // updateWidth (a CoinJoin switch) and a hide and show (a restore from the
    // tray). Switched into Abyss from a classic theme, the window grows once
    // to show the page whole. Both need a desktop-sized screen (natively): on
    // minimal's 240x320 screen updateWidth holds the window to the screen.
    const QSize room = window.screen()->availableGeometry().size() - (window.frameGeometry().size() - window.size());
    if (room.width() >= 1300 && room.height() >= least.height() + 50) {
        QVERIFY2(least.width() < 1200, qPrintable(QString("the least window is %1 px wide: the check would not tell").arg(least.width())));
        QCOMPARE(window.size(), least);
        window.updateWidth(); Settle();
        QVERIFY2(window.size() == least, qPrintable("after updateWidth: " + state()));
        window.hide(); Settle();
        window.show(); Settle();
        QVERIFY2(window.size() == least, qPrintable("after a hide and show: " + state()));
        Theme("Light"); Settle();
        window.resize(1000, 200); Settle();
        Theme("Abyss"); Settle();
        const QSize page_whole = window.modernWindowSize(frame->pageWhole());
        QVERIFY2(window.width() >= std::min(page_whole.width(), room.width()) && window.height() >= std::min(page_whole.height(), room.height()),
                 qPrintable(QString("after the switch into Abyss, the page whole needs %1x%2; %3").arg(page_whole.width()).arg(page_whole.height()).arg(state())));
        // Where the screen has room for it, the page is seen whole.
        if (page_whole.width() <= room.width() && page_whole.height() <= room.height()) {
            QVERIFY2(scroll->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable("after the switch into Abyss: " + state()));
        }
        // A window the size of a full-HD screen's work area at 100 %: the
        // page keeps what it needs, and a picture.
        window.resize(QSize(1904, 1001).boundedTo(room)); Settle();
        QVERIFY2(overview->width() >= frame->pageMinimum().width() && overview->height() >= frame->pageMinimum().height(), qPrintable(state()));
        QVERIFY(shot("small-window-fhd"));
    } else {
        qInfo() << "smallWindow: the kept size and the switch into Abyss need a desktop-sized screen; this one has room for" << room;
    }
}

void AbyssTests::sendSummaryBelow()
{
    // Below the width the Send page's two columns need, the summary stands
    // under the recipients and a narrow window scrolls down only (U11-D/2a).
    // The width is the page's room in the wallet's scroll area, not the
    // window's: at the breakpoint and above it the page is as before. Stacked,
    // the recipients do not scroll on their own; the page does, and a new
    // recipient is brought into its view. A classic theme never stacks.
    if (!GUIUtil::fontsLoaded()) QSKIP("Window geometry requires minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name); // Keep this test's isolated QSettings scope.
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.gotoSendCoinsPage();
    window.show(); Settle();
    // Tall enough that no vertical bar takes from the page's room; shown, the
    // window is held to the test platform's screen, resized after it keeps the size.
    constexpr int tall{2000};
    window.resize(1500, tall); Settle();
    qInfo().noquote() << "SEND_BREAKPOINT DPR" << window.devicePixelRatioF();
    if (auto* overlay = window.findChild<ModalOverlay*>()) overlay->hide();
    Settle();
    // The wallet has two SendCoinsDialogs, Send and CoinJoin: the one on show.
    SendCoinsDialog* send = nullptr;
    for (auto* page : window.findChildren<SendCoinsDialog*>()) {
        if (page->isVisible()) send = page;
    }
    QVERIFY(send && window.walletFrame);
    auto* scroll = window.walletFrame->findChild<QScrollArea*>("abyssPageScroll");
    auto* fields = send->findChild<QScrollArea*>("abyssSendFieldsScroll");
    auto* summary = send->findChild<QFrame*>("abyssSendSummary");
    auto* body = summary && summary->parentWidget() ? qobject_cast<QBoxLayout*>(summary->parentWidget()->layout()) : nullptr;
    QVERIFY(scroll && fields && summary && body);
    const auto state = [&]() -> QString {
        return QString("window %1x%2 room %3 viewport %4x%5 page scroll %6/%7 at %23 breakpoint %8 stacked %9 fields %10,%11 %12x%13 scroll %14/%15 "
                       "widget %16x%17 minimum %18 summary %19,%20 %21x%22")
            .arg(window.width()).arg(window.height()).arg(scroll->maximumViewportSize().width())
            .arg(scroll->viewport()->width()).arg(scroll->viewport()->height())
            .arg(scroll->horizontalScrollBar()->maximum()).arg(scroll->verticalScrollBar()->maximum())
            .arg(send->bodyBreakpoint()).arg(send->m_body_stacked)
            .arg(fields->x()).arg(fields->y()).arg(fields->width()).arg(fields->height())
            .arg(fields->horizontalScrollBar()->maximum()).arg(fields->verticalScrollBar()->maximum())
            .arg(fields->widget()->width()).arg(fields->widget()->height()).arg(fields->widget()->minimumSizeHint().width())
            .arg(summary->x()).arg(summary->y()).arg(summary->width()).arg(summary->height())
            .arg(scroll->verticalScrollBar()->value());
    };
    // Side by side: the summary to the right of the recipients, level with
    // them. Stacked: under them, from the same left edge and as wide.
    const auto side_by_side = [&] {
        return body->direction() == QBoxLayout::LeftToRight && summary->x() > fields->geometry().right() && summary->y() == fields->y();
    };
    const auto stacked = [&] {
        return body->direction() == QBoxLayout::TopToBottom && summary->y() > fields->geometry().bottom() &&
               summary->x() == fields->x() && summary->width() == fields->width();
    };

    // With room: side by side, nothing scrolls.
    QVERIFY2(side_by_side(), qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && fields->horizontalScrollBar()->maximum() == 0 &&
                 scroll->verticalScrollBar()->maximum() == 0 && fields->verticalScrollBar()->maximum() == 0,
             qPrintable(state()));
    const int breakpoint = send->bodyBreakpoint();
    QVERIFY2(breakpoint > summary->minimumWidth(), qPrintable(state()));
    const int around = window.width() - scroll->maximumViewportSize().width();

    // At the breakpoint: still side by side, and in a short window too, where
    // vertical bars are on show, neither the page nor the recipients scroll across.
    window.resize(breakpoint + around, tall); Settle();
    QVERIFY2(scroll->maximumViewportSize().width() == breakpoint, qPrintable(state()));
    QVERIFY2(side_by_side() && scroll->horizontalScrollBar()->maximum() == 0 && fields->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    window.resize(breakpoint + around, 420); Settle();
    qInfo().noquote() << "SEND_BREAKPOINT short, side by side:" << state();
    QVERIFY2(side_by_side() && scroll->horizontalScrollBar()->maximum() == 0 && fields->horizontalScrollBar()->maximum() == 0, qPrintable(state()));

    // A pixel less: stacked, the summary as wide as the recipients; the
    // recipients take their height and do not scroll on their own.
    window.resize(breakpoint + around - 1, tall); Settle();
    QVERIFY2(stacked(), qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && fields->verticalScrollBar()->maximum() == 0 &&
                 fields->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    // Short: the page scrolls down, and only down.
    window.resize(breakpoint + around - 1, 420); Settle();
    qInfo().noquote() << "SEND_BREAKPOINT short, stacked:" << state();
    QVERIFY2(stacked() && scroll->verticalScrollBar()->maximum() > 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    QVERIFY2(fields->verticalScrollBar()->maximum() == 0 && fields->horizontalScrollBar()->maximum() == 0, qPrintable(state()));

    // A new recipient, stacked: brought into the page's view.
    for (int i = 0; i < 3; ++i) {
        SendCoinsEntry* entry = send->addEntry();
        Settle();
        QWidget* address = entry->addressField();
        QVERIFY2(address->visibleRegion() == QRegion(address->rect()),
                 qPrintable(QString("recipient %1 not in view: %2").arg(i + 2).arg(state())));
    }
    QVERIFY2(stacked() && fields->verticalScrollBar()->maximum() == 0, qPrintable(state()));

    // A payment request taken on the Send page on show, side by side in a short
    // window with recipients already there: its message is one word wider than
    // the recipients' column side by side (it fits the page stacked), so the
    // summary moves under them only after addEntry brought the empty card into
    // view. The card is in the page's view with the request's content.
    const QString request_address = QString::fromStdString(EncodeDestination(PKHash(fixture.chain.coinbaseKey.GetPubKey())));
    // First in the least window's height: side by side, the page and the
    // recipients both scroll down, and with both vertical bars on show neither
    // scrolls across (the breakpoint keeps room for both bars).
    window.resize(breakpoint + around, window.modernWindowSize(QSize(480, 360)).height()); Settle();
    QVERIFY2(side_by_side() && scroll->verticalScrollBar()->maximum() > 0 && fields->verticalScrollBar()->maximum() > 0, qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && fields->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    window.resize(breakpoint + around, 420); Settle();
    QVERIFY2(side_by_side() && fields->verticalScrollBar()->maximum() > 0, qPrintable(state()));
    const QFontMetrics message_metrics = send->findChild<SendCoinsEntry*>()->findChild<QLabel*>("messageTextLabel")->fontMetrics();
    SendCoinsRecipient wide_request;
    wide_request.address = request_address;
    while (message_metrics.horizontalAdvance(wide_request.message) < fields->width() + 60) wide_request.message += QLatin1Char('x');
    QVERIFY(window.handlePaymentRequest(wide_request));
    Settle();
    SendCoinsEntry* wide_entry = nullptr;
    for (auto* entry : send->findChildren<SendCoinsEntry*>()) {
        if (entry->findChild<QLabel*>("messageTextLabel")->text() == wide_request.message) wide_entry = entry;
    }
    QVERIFY(wide_entry);
    qInfo().noquote() << "SEND_BREAKPOINT payment request on show:" << state();
    QVERIFY2(stacked() && fields->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0 &&
                 fields->horizontalScrollBar()->maximum() == 0,
             qPrintable(state()));
    QWidget* wide_address = wide_entry->addressField();
    QVERIFY2(wide_address->visibleRegion() == QRegion(wide_address->rect()),
             qPrintable(QString("the requested recipient is not in view after the summary moved: %1").arg(state())));
    send->removeEntry(wide_entry);
    Settle();

    // The least window: stacked, and it scrolls down only.
    const QSize least = window.modernWindowSize(QSize(480, 360));
    window.resize(least); Settle();
    qInfo().noquote() << "SEND_BREAKPOINT least window:" << state();
    QVERIFY2(stacked() && scroll->verticalScrollBar()->maximum() > 0 && fields->verticalScrollBar()->maximum() == 0, qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && fields->horizontalScrollBar()->maximum() == 0, qPrintable(state()));

    // What the recipients hold makes neither the page nor the summary wider,
    // and the recipients do not scroll down on their own.
    const auto page_fits = [&] {
        return scroll->horizontalScrollBar()->maximum() == 0 && summary->width() <= scroll->viewport()->width() &&
               fields->verticalScrollBar()->maximum() == 0;
    };
    // A payment request taken on another page, with recipients already there:
    // BitcoinGUI hands it to the hidden Send page, then shows the page. The new
    // recipient is in view then, and its long message wraps in the card, whole,
    // so the recipients do not scroll sideways either.
    QString words;
    for (int i = 0; i < 40; ++i) words += QString("word%1 ").arg(i);
    SendCoinsRecipient request;
    request.address = request_address;
    request.message = words.trimmed();
    window.gotoHistoryPage(); Settle();
    QVERIFY(!send->isVisible());
    QVERIFY(window.handlePaymentRequest(request));
    Settle();
    QVERIFY(send->isVisible());
    SendCoinsEntry* requested = nullptr;
    for (auto* entry : send->findChildren<SendCoinsEntry*>()) {
        if (entry->findChild<QLabel*>("messageTextLabel")->text() == request.message) requested = entry;
    }
    QVERIFY(requested);
    auto* message = requested->findChild<QLabel*>("messageTextLabel");
    QWidget* requested_address = requested->addressField();
    qInfo().noquote() << "SEND_BREAKPOINT payment request:" << state();
    QVERIFY2(requested_address->visibleRegion() == QRegion(requested_address->rect()),
             qPrintable(QString("the requested recipient is not in view: %1").arg(state())));
    QVERIFY2(message->isVisible() && message->height() > 2 * message->fontMetrics().lineSpacing(),
             qPrintable(QString("message %1x%2: %3").arg(message->width()).arg(message->height()).arg(state())));
    QVERIFY2(stacked() && page_fits() && fields->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    // A moment in which the recipients' area is shorter than the recipients
    // (the page laying out) leaves no vertical bar behind once the area has
    // its height again, also when the wrapped message takes a line more at the
    // width such a bar leaves (natively at 175 % one stayed, U11-D/2a-1).
    // The message grows by one narrow letter or space at a time (a few pixels,
    // less than the bar), so its last line comes to end within the bar's width
    // of the edge whatever the platform's font metrics.
    const int vertical_bar = fields->verticalScrollBar()->sizeHint().width();
    const auto takes_a_line_more = [&] {
        return message->heightForWidth(message->width() - vertical_bar) > message->heightForWidth(message->width());
    };
    const QString narrow = QStringLiteral(" il ti li fi jr");
    SendCoinsRecipient longer = request;
    for (int i = 0; i < 300 && !takes_a_line_more(); ++i) {
        longer.message += narrow.at(i % narrow.size());
        message->setText(longer.message);
    }
    QVERIFY2(takes_a_line_more(), qPrintable(QString("no message found that takes a line more %1 px narrower: %2").arg(vertical_bar).arg(state())));
    requested->setValue(longer);
    Settle();
    QVERIFY2(takes_a_line_more() && stacked() && page_fits() && fields->viewport()->width() == fields->width(), qPrintable(state()));
    fields->resize(fields->width(), fields->height() - 50);
    body->invalidate();
    Settle();
    QVERIFY2(stacked() && page_fits() && fields->viewport()->width() == fields->width(),
             qPrintable(QString("a vertical bar stayed in the recipients' area: viewport %1: %2").arg(fields->viewport()->width()).arg(state())));
    // The room below the summary, to the page's end in the wallet's scroll area.
    const auto below_summary = [&] {
        return scroll->widget()->height() - summary->mapTo(scroll->widget(), QPoint(0, summary->height())).y();
    };
    const int below_wrapped = below_summary();
    // An unbroken word wider than the page (no label can break it; the base
    // scrolls the recipients sideways for it too): the recipients scroll
    // sideways in their own area, under their own bar; the page does not. The
    // card is lower than with the wrapped message: the page's height follows.
    SendCoinsRecipient unbroken = request;
    unbroken.message = QString(300, QLatin1Char('x'));
    requested->setValue(unbroken);
    Settle();
    qInfo().noquote() << "SEND_BREAKPOINT unbroken message:" << state();
    QVERIFY2(stacked() && page_fits() && fields->horizontalScrollBar()->maximum() > 0, qPrintable(state()));
    QVERIFY2(below_summary() == below_wrapped,
             qPrintable(QString("the page's height does not follow the summary: %1 below it, %2 with the wrapped message: %3")
                            .arg(below_summary()).arg(below_wrapped).arg(state())));
    requested->clear();
    Settle();
    // Coin control with a long address book label for the custom change
    // address (that label keeps one line, as in the base): the same.
    QVERIFY(QMetaObject::invokeMethod(send, "coinControlFeatureChanged", Q_ARG(bool, true)));
    auto* change = send->findChild<QCheckBox*>("checkBoxCoinControlChange");
    auto* change_label = send->findChild<QLabel*>("labelCoinControlChangeLabel");
    QVERIFY(change && change_label);
    change->setChecked(true);
    change_label->setText(words.trimmed());
    Settle();
    qInfo().noquote() << "SEND_BREAKPOINT long change label:" << state();
    QVERIFY2(change_label->isVisible() && stacked() && page_fits() && fields->horizontalScrollBar()->maximum() > 0, qPrintable(state()));
    change->setChecked(false);
    change_label->clear();
    QVERIFY(QMetaObject::invokeMethod(send, "coinControlFeatureChanged", Q_ARG(bool, false)));
    Settle();
    QVERIFY2(stacked() && page_fits() && fields->horizontalScrollBar()->maximum() == 0, qPrintable(state()));

    // A classic theme never stacks; back in Abyss the narrow window stacks again.
    Theme("Light"); Settle();
    QVERIFY2(!send->m_body_stacked && body->direction() == QBoxLayout::LeftToRight, qPrintable(state()));
    QCOMPARE(summary->maximumWidth(), 260);
    Theme("Abyss"); Settle();
    window.resize(least); Settle();
    QVERIFY2(stacked(), qPrintable(state()));

    // Wide again: as before, the summary at its own width beside the recipients.
    window.resize(1500, tall); Settle();
    QVERIFY2(side_by_side() && summary->maximumWidth() == 260 && !fields->sizePolicy().hasHeightForWidth() &&
                 fields->verticalScrollBarPolicy() == Qt::ScrollBarAsNeeded,
             qPrintable(state()));

    // A payment request into the one empty recipient, which takes it in its
    // own card: stacked, in a short window scrolled down to the summary, the
    // card stays the only one, holds the request's address and comes into the
    // page's view.
    auto* entries = send->findChild<QLayout*>("entries");
    QVERIFY(entries);
    send->clear(); Settle();
    QCOMPARE(entries->count(), 1);
    auto* only = qobject_cast<SendCoinsEntry*>(entries->itemAt(0)->widget());
    QVERIFY(only && only->isClear());
    window.resize(breakpoint + around - 1, 420); Settle();
    QVERIFY2(stacked() && scroll->verticalScrollBar()->maximum() > 0, qPrintable(state()));
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum()); Settle();
    auto* only_address = qobject_cast<QLineEdit*>(only->addressField());
    QVERIFY(only_address);
    QVERIFY2(only_address->visibleRegion() != QRegion(only_address->rect()),
             qPrintable(QString("the empty recipient is in view before the request: %1").arg(state())));
    SendCoinsRecipient into_empty;
    into_empty.address = request_address;
    QVERIFY(window.handlePaymentRequest(into_empty));
    Settle();
    QCOMPARE(entries->count(), 1);
    QCOMPARE(qobject_cast<SendCoinsEntry*>(entries->itemAt(0)->widget()), only);
    QCOMPARE(only_address->text(), request_address);
    QVERIFY2(stacked() && only_address->visibleRegion() == QRegion(only_address->rect()),
             qPrintable(QString("the request's recipient is not in view: %1").arg(state())));
}

void AbyssTests::focusScrollsIntoView()
{
    // Tab from field to field on the Abyss Send page in a short wallet window
    // keeps the focused field wholly in view: side by side, where the
    // recipients' own area scrolls inside the page's scroll area, and stacked,
    // where the page's scrolls (U11-D/2b).
    if (!GUIUtil::fontsLoaded()) QSKIP("Window geometry requires minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.gotoSendCoinsPage();
    window.show(); Settle();
    window.resize(1500, 2000); Settle();
    // The sync overlay keeps the focus on its close button while it is up:
    // closed as the user closes it. It slides out of the window then, and a
    // click before it is gone would land on it.
    if (auto* overlay = window.findChild<ModalOverlay*>()) {
        overlay->showHide(true, true);
        QTRY_VERIFY(!overlay->isVisible());
    }
    QApplication::setActiveWindow(&window);
    Settle();
    SendCoinsDialog* send = nullptr;
    for (auto* page : window.findChildren<SendCoinsDialog*>()) {
        if (page->isVisible()) send = page;
    }
    QVERIFY(send && window.walletFrame);
    auto* scroll = window.walletFrame->findChild<QScrollArea*>("abyssPageScroll");
    auto* fields = send->findChild<QScrollArea*>("abyssSendFieldsScroll");
    QVERIFY(scroll && fields);
    const int breakpoint = send->bodyBreakpoint();
    const int around = window.width() - scroll->maximumViewportSize().width();
    for (int i = 0; i < 4; ++i) send->addEntry();
    Settle();
    QList<SendCoinsEntry*> entries;
    for (auto* entry : send->findChildren<SendCoinsEntry*>()) {
        if (entry->isVisible()) entries << entry;
    }
    QCOMPARE(entries.size(), 5);
    for (const bool stacked : {false, true}) {
        window.resize(breakpoint + around - (stacked ? 1 : 0), 420); Settle();
        QCOMPARE(send->m_body_stacked, stacked);
        scroll->verticalScrollBar()->setValue(0);
        fields->verticalScrollBar()->setValue(0);
        Settle();
        // Forward from the first recipient's address, then backward from the
        // Send button (Shift+Tab comes into the recipients from below them).
        for (const bool forward : {true, false}) {
            QWidget* start = forward ? entries.first()->addressField() : static_cast<QWidget*>(send->findChild<QPushButton*>("sendButton"));
            QVERIFY(start);
            start->setFocus(Qt::OtherFocusReason);
            Settle();
            QVERIFY2(QApplication::focusWidget() == start,
                     qPrintable(QString("focus on %1").arg(QApplication::focusWidget() ? QApplication::focusWidget()->objectName() : "nothing")));
            QSet<QWidget*> checked_widgets;
            for (int step = 0; step < 120; ++step) {
                if (forward) {
                    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
                } else {
                    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Backtab, Qt::ShiftModifier);
                }
                Settle();
                QWidget* focused = QApplication::focusWidget();
                if (focused == nullptr || !send->isAncestorOf(focused)) break;
                if (!focused->isVisible() || focused->height() > scroll->viewport()->height()) continue;
                checked_widgets.insert(focused);
                QVERIFY2(focused->visibleRegion() == QRegion(focused->rect()),
                         qPrintable(QString("%1, %2 %3: %4 (%5) not wholly in view: visible %6 of %7x%8; page scroll %9/%10, recipients' scroll %11/%12")
                                        .arg(stacked ? "stacked" : "side by side").arg(forward ? "Tab" : "Shift+Tab").arg(step + 1)
                                        .arg(focused->metaObject()->className()).arg(focused->objectName())
                                        .arg(focused->visibleRegion().boundingRect().height()).arg(focused->width()).arg(focused->height())
                                        .arg(scroll->verticalScrollBar()->value()).arg(scroll->verticalScrollBar()->maximum())
                                        .arg(fields->verticalScrollBar()->value()).arg(fields->verticalScrollBar()->maximum())));
            }
            qInfo().noquote() << "FOCUS_VISIBLE" << (stacked ? "stacked" : "side by side") << (forward ? "Tab" : "Shift+Tab")
                              << "different fields checked:" << checked_widgets.size();
            QVERIFY2(checked_widgets.size() >= 10, qPrintable(QString("only %1 different fields reached").arg(checked_widgets.size())));
        }
        // The two steps that come into the recipients from outside them, each
        // from a scroll position that leaves its target out of view: Clear
        // (the header) to Add Recipient (under the recipients), and Shift+Tab
        // from Send (the summary) to the last recipient's last field.
        auto* clear_button = send->findChild<QPushButton*>("clearButton");
        auto* add_button = send->findChild<QPushButton*>("addButton");
        auto* send_button = send->findChild<QPushButton*>("sendButton");
        QVERIFY(clear_button && add_button && send_button);
        const auto wholly = [&](QWidget* widget, const char* what) {
            return QString("%1, %2: %3 (%4) visible %5 of %6; page scroll %7/%8, recipients' scroll %9/%10")
                                  .arg(stacked ? "stacked" : "side by side").arg(what).arg(widget ? widget->metaObject()->className() : "nothing")
                                  .arg(widget ? widget->objectName() : QString()).arg(widget ? widget->visibleRegion().boundingRect().height() : -1)
                                  .arg(widget ? widget->height() : -1)
                                  .arg(scroll->verticalScrollBar()->value()).arg(scroll->verticalScrollBar()->maximum())
                                  .arg(fields->verticalScrollBar()->value()).arg(fields->verticalScrollBar()->maximum());
        };
        // These buttons take the platform's focus policy (Qt::TabFocus without
        // Qt::ClickFocus in some native styles): the steps below set their own;
        // Tab reaches a button only where Tab goes to every control.
        for (QPushButton* button : {clear_button, add_button, send_button}) button->setFocusPolicy(Qt::StrongFocus);
        if (QGuiApplication::styleHints()->tabFocusBehavior() == Qt::TabFocusAllControls) {
            clear_button->setFocus(Qt::OtherFocusReason);
            fields->verticalScrollBar()->setValue(0);
            Settle();
            QTest::keyClick(clear_button, Qt::Key_Tab);
            Settle();
            QVERIFY2(QApplication::focusWidget() == add_button && add_button->visibleRegion() == QRegion(add_button->rect()),
                     qPrintable(wholly(QApplication::focusWidget(), "Clear, Tab")));
        } else {
            qInfo() << "focusScrollsIntoView: Tab goes to text controls only here; Clear to Add Recipient not checked";
        }
        send_button->setFocus(Qt::OtherFocusReason);
        fields->verticalScrollBar()->setValue(0);
        Settle();
        QTest::keyClick(send_button, Qt::Key_Backtab, Qt::ShiftModifier);
        Settle();
        QWidget* last_field = QApplication::focusWidget();
        QVERIFY2(last_field && entries.last()->isAncestorOf(last_field) && last_field->visibleRegion() == QRegion(last_field->rect()),
                 qPrintable(wholly(last_field, "Send, Shift+Tab")));
        // Into the Send page from the window's controls, outside the wallet's
        // page scroll area, with the page scrolled away from the top: the
        // field the focus comes to is in view.
        QWidget* outside = nullptr;
        for (auto* button : window.findChildren<QAbstractButton*>()) {
            if (button->isVisible() && button->isEnabled() && (button->focusPolicy() & Qt::TabFocus) && !scroll->isAncestorOf(button)) {
                outside = button;
                break;
            }
        }
        QVERIFY(outside);
        outside->setFocus(Qt::OtherFocusReason);
        Settle();
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        fields->verticalScrollBar()->setValue(fields->verticalScrollBar()->maximum());
        Settle();
        // The first stop on the page is in view: wholly, or, taller than the
        // view (the recipients' scroll area is a stop of its own, as it always
        // was), across the view's whole height.
        QWidget* entered = nullptr;
        for (int step = 0; step < 80 && entered == nullptr; ++step) {
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
            Settle();
            QWidget* focused = QApplication::focusWidget();
            if (focused && send->isAncestorOf(focused)) entered = focused;
        }
        QVERIFY2(entered && entered->visibleRegion().boundingRect().height() == std::min(entered->height(), scroll->viewport()->height()) &&
                     (entered->height() > scroll->viewport()->height() || entered->visibleRegion() == QRegion(entered->rect())),
                 qPrintable(wholly(entered, "from the window's controls, Tab")));
        qInfo().noquote() << "FOCUS_VISIBLE" << (stacked ? "stacked" : "side by side") << "entered from" << outside->metaObject()->className()
                          << outside->objectName() << "at" << entered->metaObject()->className() << entered->objectName();
        // A failed check on Send brings the recipient it stops at into view
        // through both scroll areas (#516 Astra r4 R5; paymentPages checks a
        // standalone Send dialog, with no page scroll area around it). The
        // last recipient's address is wrong, the others are right, and the
        // scroll areas start where that field is out of view. After the click
        // the field is marked and wholly on show; the focus stays on Send, as
        // it always did.
        {
            const QString payee = QString::fromStdString(EncodeDestination(PKHash(fixture.chain.coinbaseKey.GetPubKey())));
            for (SendCoinsEntry* entry : entries) {
                entry->setAddress(entry == entries.last() ? QStringLiteral("not an address") : payee);
                entry->setAmount(COIN);
            }
            auto* bad_address = qobject_cast<QValidatedLineEdit*>(entries.last()->addressField());
            QVERIFY(bad_address && send_button->isEnabled());
            // Counted by a typed connection (a QSignalSpy warns about the
            // unregistered uint256; Astra r1, R3).
            int sent = 0;
            const QMetaObject::Connection counting = QObject::connect(send, &SendCoinsDialog::coinsSent, send, [&sent] { ++sent; });
            const auto stop_counting = interfaces::MakeHandler([&counting] { QObject::disconnect(counting); });
            int clicks = 0;
            for (const bool page_at_end : {false, true}) {
                send_button->setFocus(Qt::OtherFocusReason);
                scroll->verticalScrollBar()->setValue(page_at_end ? scroll->verticalScrollBar()->maximum() : 0);
                fields->verticalScrollBar()->setValue(0);
                Settle();
                const char* where = page_at_end ? "Send, the page scrolled to its end" : "Send, the page at its top";
                if (bad_address->visibleRegion() == QRegion(bad_address->rect())) {
                    qInfo().noquote() << "FOCUS_VISIBLE" << (stacked ? "stacked" : "side by side") << where << ": the field is in view already";
                    continue;
                }
                send_button->click(); Settle();
                ++clicks;
                QVERIFY2(sent == 0 && !bad_address->isValid() && QApplication::focusWidget() == send_button &&
                             bad_address->visibleRegion() == QRegion(bad_address->rect()),
                         qPrintable(wholly(bad_address, where) + QString("; sent %1, marked %2, focus on %3").arg(sent).arg(!bad_address->isValid())
                                                                     .arg(QApplication::focusWidget() ? QApplication::focusWidget()->objectName() : "nothing")));
            }
            QVERIFY2(clicks > 0, stacked ? "stacked: the field was in view from both starts" : "side by side: the field was in view from both starts");
            for (SendCoinsEntry* entry : entries) entry->clear();
            Settle();
        }
        if (stacked) continue;
        // A click on a button only partly in the recipients' view, with the
        // focus outside them: nothing moves while the button is down, so the
        // release lands on it (one click), at the same window point.
        QAbstractButton* balance = entries[2]->findChild<QAbstractButton*>("useAvailableBalanceButton");
        QVERIFY(balance);
        balance->setFocusPolicy(Qt::StrongFocus);
        send_button->setFocus(Qt::OtherFocusReason);
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        Settle();
        const int top = balance->mapTo(fields->widget(), QPoint(0, 0)).y();
        fields->verticalScrollBar()->setValue(top - fields->viewport()->height() + 6);
        Settle();
        const QPoint local(balance->width() / 2, 2);
        QVERIFY2(fields->viewport()->rect().contains(balance->mapTo(fields->viewport(), local)) &&
                     scroll->viewport()->rect().contains(balance->mapTo(scroll->viewport(), local)),
                 qPrintable(wholly(balance, "the click's point not on show")));
        const QPoint at = balance->mapTo(&window, local);
        const int recipients_scroll = fields->verticalScrollBar()->value();
        QSignalSpy clicked(balance, &QAbstractButton::clicked);
        // The release always follows the press (a failed check between them
        // would leave the button down for the cases after this one).
        QTest::mousePress(window.windowHandle(), Qt::LeftButton, Qt::NoModifier, at);
        const bool focus_on_press = QApplication::focusWidget() == balance;
        QTest::mouseRelease(window.windowHandle(), Qt::LeftButton, Qt::NoModifier, at);
        Settle();
        QVERIFY2(focus_on_press && clicked.count() == 1 && fields->verticalScrollBar()->value() == recipients_scroll,
                 qPrintable(QString("focus on the button at the press %1, clicks %2, recipients' scroll %3 then %4").arg(focus_on_press)
                                .arg(clicked.count()).arg(recipients_scroll).arg(fields->verticalScrollBar()->value())));
    }
}

void AbyssTests::overviewBreakpoint()
{
    // Below the width the Overview's columns need side by side, the Recent
    // transactions card stands under the cards and the page needs no more
    // than its widest row, so that a narrow window scrolls down only (U11-D).
    // The width is the page's room in the wallet's scroll area, not the
    // window's: at the breakpoint and above it the page is as before. A window
    // grown to show the page whole still gives it the room side by side, and
    // a classic theme never stacks.
    if (!GUIUtil::fontsLoaded()) QSKIP("Window geometry requires minimal:enable_fonts or a native platform");
    const QString shots = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name); // Keep this test's isolated QSettings scope.
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.gotoOverviewPage();
    window.show(); Settle();
    auto* overview = window.findChild<OverviewPage*>();
    auto* staking_icon = window.findChild<QLabel*>("labelStakingIcon");
    auto* staking_card = overview ? overview->findChild<QFrame*>("frameStaking") : nullptr;
    QVERIFY(overview && staking_icon && staking_card);
    // The figures below are compared across steps, and the left column's
    // staking card follows the window's 1.5 s tick, whose first one comes
    // only after the client model is set: the card is given its state once,
    // here, and the tick stopped, so that it holds still while the columns
    // are measured.
    const auto staking_said = [&] {
        return QString("state %1 card %2").arg(int(overview->stakingState())).arg(staking_card->sizeHint().height());
    };
    const QString staking_before = staking_said();
    for (QTimer* tick : staking_icon->findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) tick->stop();
    window.setStakingStatus(); Settle();
    qInfo("OVERVIEW_BREAKPOINT_STAKING before the first tick: %s; after it: %s", qPrintable(staking_before), qPrintable(staking_said()));
    // The network bar holds still too. The client model's poll redraws it
    // every MODEL_UPDATE_DELAY from the node's state as it is then (synced or
    // not, the progress, the counts, the tip's age off the clock), and what
    // the bar needs on one line counts for the breakpoint (U11-D/1b): a
    // redraw between a measure and the resize after it can move the figure
    // (QT-T1's one failure at the font step). The page lets its model go and
    // is fed one state, as in overviewLeastWidth.
    auto* network = overview->findChild<QFrame*>("networkCard");
    auto* network_block = network ? network->findChild<QWidget*>("networkBlock") : nullptr;
    auto* network_age = network ? network->findChild<QWidget*>("networkAge") : nullptr;
    auto* tip_value = network_block ? network_block->findChild<QLabel*>("networkValue") : nullptr;
    auto* age_text = network_age ? network_age->findChild<QLabel*>("networkText") : nullptr;
    QVERIFY(tip_value && age_text);
    // Every word on show, for the failure messages (QT-T1 Astra r1 R3); the
    // masternode and mempool words follow the room, the tip and its age the
    // state alone.
    const auto bar_words = [&] {
        QStringList words;
        for (auto* label : network->findChildren<QLabel*>()) {
            if (label->isVisible() && !label->text().isEmpty()) words << label->text();
        }
        return words.join(' ');
    };
    // A QString, not the QStringBuilder of its temporaries (QT_USE_QSTRINGBUILDER).
    const auto held = [&]() -> QString { return tip_value->text() + ", " + age_text->text(); };
    overview->setClientModel(nullptr);
    OverviewPage::NetworkStatus fed;
    fed.chain_synced = fed.data_synced = fed.chain_locked = true;
    fed.height = 165577;
    fed.block_age = 60;
    fed.peers = 8;
    fed.masternodes = 120;
    fed.mempool = 3;
    overview->setNetworkStatus(fed);
    // The labels take the state at once: read before any queued event comes
    // round (Astra r1, R1).
    const QString fed_held = held();
    // A poll after the page let its model go leaves the bar as fed; one is
    // made here rather than waited for.
    QVERIFY(QMetaObject::invokeMethod(fixture.client.get(), "mempoolSizeChanged", Qt::DirectConnection, Q_ARG(long, 7), Q_ARG(size_t, 0)));
    Settle();
    QVERIFY2(held() == fed_held, qPrintable(QString("after a poll: bar \"%1\", fed \"%2\"").arg(held(), fed_held)));
    // Tall enough that no vertical scroll bar takes from the viewport's width,
    // stacked or not: the breakpoint is read off the viewport.
    constexpr int tall{2000};
    window.resize(1500, tall); Settle();
    auto* frame = window.walletFrame;
    QVERIFY(frame);
    auto* scroll = frame->findChild<QScrollArea*>("abyssPageScroll");
    QVERIFY(scroll);
    auto* cards = overview->findChild<QFrame*>("frame");
    auto* recent = overview->findChild<QFrame*>("frame_2");
    auto* row = overview->findChild<QHBoxLayout*>("horizontalLayout");
    auto* transactions = overview->findChild<QListView*>("listTransactions");
    QVERIFY(cards && recent && row && transactions);
    // The disposable fixture's sync overlay covers the window, not a page.
    const auto hide_overlay = [&] {
        if (auto* overlay = window.findChild<ModalOverlay*>()) overlay->hide();
        Settle();
    };
    hide_overlay();
    const auto shot = [&](const QString& name) {
        if (shots.isEmpty()) return true;
        hide_overlay();
        return QDir().mkpath(shots) && window.grab().save(QDir(shots).filePath(name + ".png"));
    };
    // A QString, not the QStringBuilder of its temporaries (QT_USE_QSTRINGBUILDER).
    const auto state = [&]() -> QString {
        return QString("window %1x%2 viewport %3x%4 page %5x%6 page minimum %7 scroll %8/%9 cards %10,%11 %12x%13 recent %14,%15 %16x%17")
            .arg(window.width()).arg(window.height()).arg(scroll->viewport()->width()).arg(scroll->viewport()->height())
            .arg(overview->width()).arg(overview->height()).arg(overview->minimumWidth())
            .arg(scroll->horizontalScrollBar()->maximum()).arg(scroll->verticalScrollBar()->maximum())
            .arg(cards->x()).arg(cards->y()).arg(cards->width()).arg(cards->height())
            .arg(recent->x()).arg(recent->y()).arg(recent->width()).arg(recent->height()) +
            QString(" list minimum %1 bar %2 \"%3\"").arg(transactions->minimumHeight()).arg(network->width()).arg(bar_words());
    };
    // The page's rows and the left column's cards, each as tall as it stands
    // and its minimum, and the staking card's state.
    const auto rows = [&]() -> QString {
        QStringList parts;
        const auto add = [&](QLayout* layout) {
            for (int item = 0; item < layout->count(); ++item) {
                QLayoutItem* entry = layout->itemAt(item);
                const QString name = entry->widget() ? entry->widget()->objectName() : entry->layout() ? entry->layout()->objectName() : QString("spacer");
                parts << QString("%1 %2/%3").arg(name).arg(entry->geometry().height()).arg(entry->minimumSize().height());
            }
        };
        add(overview->layout());
        if (auto* left = overview->findChild<QVBoxLayout*>("verticalLayout_2")) add(left);
        return parts.join(", ") + "; staking " + staking_said();
    };
    // Side by side: the Recent transactions to the right of the cards, level
    // with them. Stacked: under them, from the same left edge.
    const auto side_by_side = [&] {
        return row->direction() == QBoxLayout::LeftToRight && recent->x() > cards->geometry().right() &&
               recent->y() < cards->geometry().bottom();
    };
    const auto stacked = [&] {
        return row->direction() == QBoxLayout::TopToBottom && recent->y() > cards->geometry().bottom() && recent->x() == cards->x();
    };

    // With room: side by side, nothing scrolls, and the page's minimum is the
    // breakpoint, what a window grown to show it whole gives it across.
    QVERIFY2(side_by_side(), qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && scroll->verticalScrollBar()->maximum() == 0, qPrintable(state()));
    const int breakpoint = overview->minimumWidth();
    QCOMPARE(frame->pageWhole().width(), breakpoint);
    const int around = window.width() - scroll->viewport()->width();

    // At the breakpoint: still side by side, nothing scrolls.
    window.resize(breakpoint + around, tall); Settle();
    QVERIFY2(scroll->viewport()->width() == breakpoint, qPrintable(state()));
    QVERIFY2(side_by_side() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    const QSize side_by_side_whole = frame->pageWhole();
    const QString side_by_side_rows = rows();
    QVERIFY(shot("overview-breakpoint-side"));

    // A pixel less: stacked; the page needs its widest row only, and fills the
    // viewport without scrolling across.
    window.resize(breakpoint + around - 1, tall); Settle();
    QVERIFY2(scroll->viewport()->width() == breakpoint - 1, qPrintable(state()));
    QVERIFY2(stacked(), qPrintable(state()));
    QVERIFY2(overview->minimumWidth() < breakpoint && overview->minimumWidth() == overview->layout()->minimumSize().width(), qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && overview->width() == scroll->viewport()->width(), qPrintable(state()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() == 0, qPrintable(state()));
    QVERIFY(shot("overview-breakpoint-stacked"));

    // A window grown to show the page whole gives it the room side by side:
    // measuring leaves the page stacked, and the figure is the one the page
    // had side by side at the breakpoint. That window is exactly as wide as
    // the columns need (as a screen as wide as the breakpoint would hold it)
    // and only as tall as they need, shorter than the stacked page, whose
    // own bar narrows the viewport under the breakpoint: the page measures
    // the columns there and turns. Grown from a stacked window that scrolls
    // down already (its bar laid out before the growth), side by side,
    // nothing scrolls.
    const int bar = scroll->verticalScrollBar()->sizeHint().width();
    const int chrome_height = window.height() - scroll->viewport()->height();
    const QSize whole = frame->pageWhole();
    QVERIFY2(stacked(), qPrintable(QString("whole %1x%2; %3").arg(whole.width()).arg(whole.height()).arg(state())));
    const int stacked_need = std::max(overview->minimumSizeHint().height(), overview->heightForWidth(scroll->viewport()->width()));
    QVERIFY2(whole.height() < stacked_need, qPrintable(QString("whole %1x%2, stacked %3; %4").arg(whole.width()).arg(whole.height()).arg(stacked_need).arg(state())));
    window.resize(breakpoint + around - 1, chrome_height + whole.height()); Settle();
    QVERIFY2(stacked() && scroll->verticalScrollBar()->maximum() > 0, qPrintable(state()));
    window.resize(window.modernWindowSize(frame->pageWhole())); Settle();
    QVERIFY2(side_by_side(), qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && scroll->verticalScrollBar()->maximum() == 0, qPrintable(state()));
    QCOMPARE(overview->minimumWidth(), breakpoint);
    // The figure: the one the page had side by side at the breakpoint.
    // QVERIFY2 keeps 1024 characters of its message: the rows go to the log.
    if (whole != side_by_side_whole) qInfo("OVERVIEW_BREAKPOINT_ROWS now: %s; at the breakpoint: %s", qPrintable(rows()), qPrintable(side_by_side_rows));
    QVERIFY2(whole == side_by_side_whole, qPrintable(QString("whole %1x%2, side by side %3x%4; %5").arg(whole.width()).arg(whole.height())
                                                    .arg(side_by_side_whole.width()).arg(side_by_side_whole.height()).arg(state())));
    // Shorter than that, the page scrolls down. With the breakpoint's room
    // and no more, the bar would take the columns' last pixels: stacked,
    // nothing scrolls across. With the bar's room as well, side by side,
    // nothing scrolls across.
    window.resize(breakpoint + around, chrome_height + whole.height() / 2); Settle();
    QVERIFY2(stacked() && scroll->verticalScrollBar()->maximum() > 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    QVERIFY2(scroll->width() - scroll->viewport()->width() == bar, qPrintable(QString("bar %1; %2").arg(bar).arg(state())));
    window.resize(breakpoint + around + bar, chrome_height + whole.height() / 2); Settle();
    QVERIFY2(side_by_side() && scroll->verticalScrollBar()->maximum() > 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));

    // Between the two, the columns are measured at their own width: with its
    // bar on show the scroll area lays the page out there, and takes the bar
    // away only if the page's height for that width fits. An alert that
    // wraps into one line less a bar's width wider than the breakpoint: from
    // a stacked window that scrolls down, behind its bar, a window tall
    // enough for the shorter alert only keeps the page stacked, scrolling
    // down and not across (side by side, the bar would stay on the columns'
    // own width, and the page would scroll both ways). Tall enough for the
    // longer one, the columns stand side by side, scrolling neither way.
    auto* alerts = overview->findChild<QLabel*>("labelAlerts");
    QVERIFY(alerts);
    const int extra = bar - 1;
    QVERIFY(extra > 0);
    // The page's own slot for the node's warnings.
    const auto set_alerts = [&](const QString& text) {
        return QMetaObject::invokeMethod(overview, "updateAlerts", Qt::DirectConnection, Q_ARG(QString, text));
    };
    QVERIFY(set_alerts("warn"));
    window.resize(breakpoint + around, tall); Settle();
    QVERIFY2(side_by_side() && scroll->viewport()->width() == breakpoint && alerts->isVisible(), qPrintable(state()));
    const auto need_at = [&](int width) { return std::max(overview->minimumSizeHint().height(), overview->heightForWidth(width)); };
    // The page's own heights at the two widths, half a line apart at least.
    QString alert;
    for (int words = 1; words < 300 && alert.isEmpty(); ++words) {
        for (int tail = 1; tail <= 60; ++tail) {
            const QString text = QStringLiteral("warn ").repeated(words) + QString(tail, QLatin1Char('i'));
            alerts->setText(text);
            if (need_at(breakpoint) - need_at(breakpoint + extra) >= alerts->fontMetrics().height() / 2) {
                alert = text;
                break;
            }
        }
    }
    QVERIFY2(!alert.isEmpty(), qPrintable(QString("alert width %1; %2").arg(alerts->width()).arg(state())));
    QVERIFY(set_alerts(alert)); Settle();
    QVERIFY2(side_by_side() && overview->minimumWidth() == breakpoint, qPrintable(state()));
    const int longer = need_at(breakpoint);
    window.resize(breakpoint + around + extra, tall); Settle();
    QVERIFY2(side_by_side() && scroll->viewport()->width() == breakpoint + extra, qPrintable(state()));
    const int shorter = need_at(breakpoint + extra);
    const QString needs = QString("need %1 at the breakpoint, %2 beyond; ").arg(longer).arg(shorter);
    QVERIFY2(shorter < longer, qPrintable(needs + state()));
    const int enough = shorter + (longer - shorter) / 2;
    window.resize(breakpoint + around + extra, chrome_height + enough / 2); Settle();
    QVERIFY2(stacked() && scroll->verticalScrollBar()->maximum() > 0 && scroll->viewport()->width() < breakpoint, qPrintable(needs + state()));
    window.resize(breakpoint + around + extra, chrome_height + enough); Settle();
    QVERIFY2(stacked() && scroll->verticalScrollBar()->maximum() > 0 && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(needs + state()));
    window.resize(breakpoint + around + extra, chrome_height + longer); Settle();
    QVERIFY2(side_by_side() && scroll->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0,
             qPrintable(needs + state()));
    QVERIFY(set_alerts(QString())); Settle();

    // The least window: stacked; it scrolls across only where its widest row
    // does not fit, and down.
    const QSize least = window.modernWindowSize(QSize(480, 360));
    window.resize(least); Settle();
    QVERIFY2(stacked(), qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == std::max(0, overview->minimumWidth() - scroll->viewport()->width()), qPrintable(state()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() > 0, qPrintable(state()));
    QVERIFY(shot("overview-breakpoint-least"));

    // A classic theme keeps the columns side by side.
    Theme("Light"); Settle();
    QVERIFY2(row->direction() == QBoxLayout::LeftToRight && recent->x() > cards->geometry().right(), qPrintable(state()));
    // Back in Abyss, the small window stacks them again.
    Theme("Abyss"); Settle();
    window.resize(least); Settle();
    QVERIFY2(stacked(), qPrintable(state()));

    // The bar still shows the state it was fed: the model's poll, had the
    // page kept it, would have redrawn it long before this.
    QVERIFY2(held() == fed_held, qPrintable(QString("bar \"%1\", fed \"%2\"").arg(held(), fed_held)));

    // The breakpoint is what the columns measure, not the form's 960 px: with
    // a larger font they need more, and the row turns a pixel under that.
    constexpr int taller{3000};
    int scaled_breakpoint = 0;
    for (int scale : {25, 50, 75, 100}) {
        GUIUtil::setFontScale(scale);
        window.resize(3000, taller); Settle();
        if (side_by_side() && overview->minimumWidth() > 961) {
            scaled_breakpoint = overview->minimumWidth();
            break;
        }
    }
    QVERIFY2(scaled_breakpoint > 961, qPrintable(state()));
    const int scaled_around = window.width() - scroll->viewport()->width();
    window.resize(scaled_breakpoint + scaled_around, taller); Settle();
    QVERIFY2(scroll->viewport()->width() == scaled_breakpoint && side_by_side(), qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    window.resize(scaled_breakpoint + scaled_around - 1, taller); Settle();
    QVERIFY2(stacked(), qPrintable(state()));

    // Measuring the columns for a grown window lays them out side by side
    // for a moment, and the page comes back as it was: an empty list whose
    // message wraps into more lines in the narrower side-by-side card keeps
    // its stacked minimum, and the page scrolls as before.
    auto* empty = overview->findChild<EmptyStateWidget*>("emptyState");
    auto* list = overview->findChild<QListView*>("listTransactions");
    auto* empty_title = empty ? empty->findChild<QLabel*>("emptyStateTitle") : nullptr;
    QVERIFY(empty && list && empty_title);
    QVERIFY2(empty->state() != EmptyStateWidget::State::Hidden && empty->isVisible(), qPrintable(state()));
    const QString empty_text = empty_title->text();
    const int title_width = empty_title->width();
    QString long_title = empty_text;
    while (empty_title->fontMetrics().horizontalAdvance(long_title) < title_width * 9 / 2) long_title += QStringLiteral(" synchronization");
    empty_title->setText(long_title);
    QVERIFY2(empty_title->heightForWidth(title_width / 2) > empty_title->heightForWidth(title_width), qPrintable(state()));
    // The stacked list fits the longer message first, as the list's resize does.
    window.resize(window.width(), taller + 1); Settle();
    window.resize(window.width(), taller); Settle();
    QVERIFY2(stacked(), qPrintable(state()));
    const int list_minimum = list->minimumHeight();
    const int scroll_down = scroll->verticalScrollBar()->maximum();
    frame->pageWhole(); Settle();
    QVERIFY2(stacked() && list->minimumHeight() == list_minimum && scroll->verticalScrollBar()->maximum() == scroll_down,
             qPrintable(QString("list minimum %1, was %2; %3").arg(list->minimumHeight()).arg(list_minimum).arg(state())));
    empty_title->setText(empty_text);
}

void AbyssTests::overviewLeastWidth()
{
    // Stacked, the Overview fits the least page area across (U11-D/1b): the
    // network bar stands in three lines where the page's room is less than it
    // needs on one, and the balances card has no floor of its own, so the
    // page scrolls down only. Side by side, and stacked with room for the bar
    // on one line, everything is as before; a window grown to show the page
    // whole still gets the columns' figure.
    if (!GUIUtil::fontsLoaded()) QSKIP("Window geometry requires minimal:enable_fonts or a native platform");
    const QString shots = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name); // Keep this test's isolated QSettings scope.
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.gotoOverviewPage();
    window.show(); Settle();
    auto* overview = window.findChild<OverviewPage*>();
    auto* staking_icon = window.findChild<QLabel*>("labelStakingIcon");
    QVERIFY(overview && staking_icon);
    // The staking card holds still while the figures are compared (overviewBreakpoint).
    for (QTimer* tick : staking_icon->findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) tick->stop();
    window.setStakingStatus(); Settle();
    constexpr int tall{2000};
    window.resize(1500, tall); Settle();
    auto* frame = window.walletFrame;
    QVERIFY(frame);
    auto* scroll = frame->findChild<QScrollArea*>("abyssPageScroll");
    auto* cards = overview->findChild<QFrame*>("frame");
    auto* bar = overview->findChild<QFrame*>("networkCard");
    auto* row = overview->findChild<QHBoxLayout*>("horizontalLayout");
    QVERIFY(scroll && cards && bar && row);
    auto* separator = bar->findChild<QFrame*>("networkSeparator");
    auto* progress = bar->findChild<QProgressBar*>("networkSyncProgress");
    QVERIFY(separator && progress);
    const auto entry = [&](const char* name) { return bar->findChild<QWidget*>(name); };
    QWidget* block = entry("networkBlock");
    QWidget* age = entry("networkAge");
    QWidget* peers = entry("networkPeers");
    QVERIFY(block && age && peers);
    std::vector<QWidget*> states;
    for (const char* name : {"networkSynced", "networkChainLocked", "networkSyncing"}) {
        QWidget* widget = entry(name);
        QVERIFY2(widget, name);
        states.push_back(widget);
    }
    states.push_back(progress);
    std::vector<QWidget*> company{peers, entry("networkMasternodes"), entry("networkMempool")};
    QVERIFY(company[1] && company[2]);
    // The bar's entries in the order they stand on one line.
    std::vector<QWidget*> line_order{block, age, separator};
    line_order.insert(line_order.end(), states.begin(), states.end());
    line_order.insert(line_order.end(), company.begin(), company.end());
    const auto hide_overlay = [&] {
        if (auto* overlay = window.findChild<ModalOverlay*>()) overlay->hide();
        Settle();
    };
    hide_overlay();
    const auto shot = [&](const QString& name) {
        if (shots.isEmpty()) return true;
        hide_overlay();
        return QDir().mkpath(shots) && window.grab().save(QDir(shots).filePath(name + ".png"));
    };
    // A QString, not the QStringBuilder of its temporaries (QT_USE_QSTRINGBUILDER).
    const auto state = [&]() -> QString {
        QStringList places;
        for (QWidget* widget : line_order) {
            if (widget->isVisible()) places << QString("%1 %2,%3 %4x%5").arg(widget->objectName()).arg(widget->x()).arg(widget->y()).arg(widget->width()).arg(widget->height());
        }
        return QString("window %1x%2 viewport %3x%4 page %5x%6 page minimum %7 scroll %8/%9 cards %10 (minimum %11) bar %12x%13 (minimum %14): ")
                   .arg(window.width()).arg(window.height()).arg(scroll->viewport()->width()).arg(scroll->viewport()->height())
                   .arg(overview->width()).arg(overview->height()).arg(overview->minimumWidth())
                   .arg(scroll->horizontalScrollBar()->maximum()).arg(scroll->verticalScrollBar()->maximum())
                   .arg(cards->width()).arg(cards->minimumWidth()).arg(bar->width()).arg(bar->height()).arg(bar->minimumSizeHint().width()) +
               places.join(", ");
    };
    // Each row of the page and of its columns, with its minimum width.
    const auto widths = [&]() -> QString {
        QStringList parts;
        for (const char* name : {"topLayout", "verticalLayout_2", "verticalLayout_3"}) {
            QLayout* layout = overview->findChild<QLayout*>(name);
            if (layout == nullptr) continue;
            for (int item = 0; item < layout->count(); ++item) {
                QLayoutItem* part = layout->itemAt(item);
                if (part->isEmpty()) continue;
                const QString what = part->widget() ? part->widget()->objectName() : part->layout() ? part->layout()->objectName() : QString("spacer");
                parts << QString("%1 %2").arg(what).arg(part->minimumSize().width());
            }
        }
        return parts.join(", ");
    };
    const auto shown = [](const std::vector<QWidget*>& widgets) {
        std::vector<QWidget*> on_show;
        for (QWidget* widget : widgets) {
            if (widget->isVisible()) on_show.push_back(widget);
        }
        return on_show;
    };
    // Level with another entry: that entry's middle row runs through it. A
    // line centres each entry in its height, to the pixel: the separator (20
    // px) and the track (6 px) stand a pixel higher than a 23 px entry's middle.
    const auto level = [](const QWidget* widget, const QWidget* with) {
        const int row = with->geometry().center().y();
        return widget->y() <= row && widget->geometry().bottom() >= row;
    };
    // One line: every entry on show level with the block.
    const auto one_line = [&] {
        if (!separator->isVisible()) return false;
        for (QWidget* widget : shown(line_order)) {
            if (!level(widget, block)) return false;
        }
        return true;
    };
    // Three lines: the tip and its age, under them the node's state, under
    // that its company, each line from the bar's left padding; no separator.
    const auto three_lines = [&] {
        const std::vector<QWidget*> state_on_show = shown(states);
        if (separator->isVisible() || state_on_show.empty() || !level(age, block)) return false;
        int state_bottom = 0;
        for (QWidget* widget : state_on_show) {
            if (!level(widget, state_on_show.front()) || widget->y() <= std::max(block->geometry().bottom(), age->geometry().bottom())) return false;
            state_bottom = std::max(state_bottom, widget->geometry().bottom());
        }
        for (QWidget* widget : shown(company)) {
            if (!level(widget, peers) || widget->y() <= state_bottom) return false;
        }
        return block->x() == state_on_show.front()->x() && block->x() == peers->x();
    };
    const auto stacked = [&] { return row->direction() == QBoxLayout::TopToBottom; };
    // Every amount on show on the balances card whole: its text fits its label.
    const auto amounts_whole = [&] {
        for (const char* name : {"labelBalance", "labelUnconfirmed", "labelImmature", "labelTotal", "labelWatchAvailable",
                                 "labelWatchPending", "labelWatchImmature", "labelWatchTotal"}) {
            auto* label = cards->findChild<QLabel*>(name);
            if (label == nullptr || (label->isVisible() && !AmountFits(label))) return QString(name);
        }
        return QString();
    };

    // Side by side: the bar on one line, the balances card at its floor.
    QVERIFY2(!stacked() && one_line(), qPrintable(state()));
    const int breakpoint = overview->minimumWidth();
    const int floor = cards->minimumWidth();
    // The floor is the active stylesheet's minimum for the card, its border
    // included (a frame of the same name on a page of the same name, polished
    // apart), or what its labels and amounts need beyond that.
    QWidget probe_page;
    probe_page.setObjectName("OverviewPage");
    auto* probe = new QFrame(&probe_page);
    probe->setObjectName("frame");
    probe->ensurePolished();
    const int stylesheet_floor = probe->minimumWidth();
    QVERIFY2(stylesheet_floor >= 490 && floor == std::max(stylesheet_floor, cards->layout()->minimumSize().width()),
             qPrintable(QString("the stylesheet's floor %1; %2").arg(stylesheet_floor).arg(state())));
    const int around = window.width() - scroll->viewport()->width();
    window.resize(breakpoint + around, tall); Settle();
    QVERIFY2(!stacked() && scroll->viewport()->width() == breakpoint, qPrintable(state()));
    const QSize side_by_side_whole = frame->pageWhole();
    // What the bar needs on one line, its words short: its layout's minimum,
    // and the sum of what the entries on show need, the bar's spacing between
    // them, its padding and the card's border.
    const QMargins border = bar->contentsMargins();
    int need = border.left() + border.right() + 16 + 16;
    int on_show = 0;
    for (QWidget* widget : line_order) {
        if (!widget->isVisible()) continue;
        need += QWidgetItem(widget).minimumSize().width();
        ++on_show;
    }
    need += (on_show - 1) * 18;
    QVERIFY2(bar->minimumSizeHint().width() == need, qPrintable(QString("need %1; %2").arg(need).arg(state())));

    // The least window: stacked, the bar in three lines, the balances card
    // under its floor with every amount whole; the page scrolls down only.
    const QSize least = window.modernWindowSize(QSize(480, 360));
    window.resize(least); Settle();
    qInfo().noquote() << "OVERVIEW_LEAST rows:" << widths();
    QVERIFY2(stacked() && three_lines(), qPrintable(state()));
    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && overview->minimumWidth() <= scroll->viewport()->width(), qPrintable(state()));
    QVERIFY2(scroll->verticalScrollBar()->maximum() > 0, qPrintable(state()));
    QVERIFY2(cards->width() < floor && amounts_whole().isEmpty(), qPrintable(amounts_whole() + " " + state()));
    for (QWidget* widget : shown(line_order)) {
        QVERIFY2(bar->contentsRect().contains(widget->geometry()), qPrintable(widget->objectName() + " " + state()));
    }
    QVERIFY(shot("overview-least-lines"));
    // A window grown to show the page whole gets the columns' figure, measured
    // with the bar on one line and the balances card at its floor, whichever
    // way they stand (compared below, with the figures from the two states at
    // the threshold); the page stays as it was.
    const QSize whole_least = frame->pageWhole();
    Settle();
    QVERIFY2(stacked() && three_lines() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));

    // Stacked, with exactly the room the bar needs on one line: one line; a
    // pixel less: three lines. Neither scrolls across.
    const QMargins page = overview->contentsMargins() + overview->layout()->contentsMargins();
    const int sides = page.left() + page.right();
    window.resize(need + sides + around, tall); Settle();
    QVERIFY2(scroll->viewport()->width() == need + sides && scroll->verticalScrollBar()->maximum() == 0, qPrintable(state()));
    QVERIFY2(stacked() && one_line() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    QVERIFY(shot("overview-least-one-line"));
    const QSize whole_one_line = frame->pageWhole();
    Settle();
    window.resize(need + sides + around - 1, tall); Settle();
    QVERIFY2(stacked() && three_lines() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    const QSize whole_lines = frame->pageWhole();
    Settle();
    QVERIFY2(stacked() && three_lines() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    QCOMPARE(whole_one_line, side_by_side_whole);
    QCOMPARE(whole_lines, side_by_side_whole);
    QCOMPARE(whole_least, side_by_side_whole);

    // Side by side again: one line, the card at its floor, the breakpoint as before.
    window.resize(1500, tall); Settle();
    QVERIFY2(!stacked() && one_line(), qPrintable(state()));
    QVERIFY2(cards->minimumWidth() == floor && overview->minimumWidth() == breakpoint, qPrintable(state()));

    // A classic theme has no bar and does not stack. Switched to it from the
    // least window, made that small there and switched back (a desktop grows
    // the window on the way, fitWalletPage), the least window stacks again;
    // widened, the balances card has its floor as before: the floor is what
    // the new stylesheet gives the card, read from the styled card by the
    // first width pass after the switch, not a minimum left from the stacked
    // columns. (The breakpoint is not
    // compared: the form's 960 px minimum, which held it above the 958 px the
    // columns need, is bounded by the screen in a classic theme, the test
    // platform's 240 px, and comes back as that; the base does the same.)
    window.resize(least); Settle();
    QVERIFY2(stacked() && three_lines(), qPrintable(state()));
    Theme("Light"); Settle();
    QVERIFY2(!bar->isVisible() && !stacked(), qPrintable(state()));
    window.resize(least); Settle();
    Theme("Abyss"); Settle();
    window.resize(least); Settle();
    QVERIFY2(stacked() && three_lines() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    window.resize(1500, tall); Settle();
    QVERIFY2(!stacked() && one_line() && cards->minimumWidth() == floor, qPrintable(state()));
    // The floor is read from the new stylesheet by the first width pass after
    // the page turns. Here the switch into Abyss runs without an event loop,
    // as a real one does, with the page's own turn held back and given by
    // hand after its children (the card) have the new stylesheet. Between the
    // turn and that first pass the columns stand side by side and then stack
    // (the scroll area resized at once, wide and narrow); then the pass, and
    // only it, is delivered. The card's minimum, lowered for the stacked
    // columns, is not what the pass reads as the floor. (While the page has
    // not turned yet, the window's own switch may already stack it; the card
    // gets the stylesheet's minimum back after that, as in a real switch.)
    struct HoldStyleChange : QObject {
        bool eventFilter(QObject*, QEvent* event) override { return event->type() == QEvent::StyleChange; }
    } hold;
    Theme("Light"); Settle();
    window.resize(least); Settle();
    overview->installEventFilter(&hold);
    QSettings().setValue("theme", "Abyss");
    GUIUtil::loadTheme(true);
    overview->removeEventFilter(&hold);
    QVERIFY2(!bar->isVisible(), qPrintable("the page turned before its event: " + state()));
    QEvent turn(QEvent::StyleChange);
    QApplication::sendEvent(overview, &turn);
    QVERIFY2(bar->isVisible(), qPrintable(state()));
    scroll->resize(1500, scroll->height());
    QVERIFY2(!stacked(), qPrintable(state()));
    scroll->resize(480, scroll->height());
    QVERIFY2(stacked(), qPrintable(state()));
    QCoreApplication::sendPostedEvents(overview, QEvent::MetaCall);
    Settle();
    window.resize(1500, tall); Settle();
    QVERIFY2(!stacked() && one_line() && cards->minimumWidth() == floor, qPrintable(state()));

    // In lines, what the bar needs on one line still counts for the
    // breakpoint: a state that makes it longer (ChainLocked shown) measures
    // again, though the lines and the card keep their size. The bar is fed here
    // (the page lets its model go); the ChainLocked words are made long, as a
    // long translation might be, but no wider than the bar's room for a line:
    // on one line the bar then needs more than the columns.
    const QMargins rows_margins = overview->layout()->contentsMargins();
    const auto one_line_need = [&] {
        // As above; the separator counts while hidden in lines too.
        int width = border.left() + border.right() + 16 + 16;
        int entries = 0;
        for (QWidget* widget : line_order) {
            if (widget != separator && !widget->isVisible()) continue;
            width += widget == separator ? separator->minimumWidth() : QWidgetItem(widget).minimumSize().width();
            ++entries;
        }
        return width + (entries - 1) * 18;
    };
    overview->setClientModel(nullptr);
    window.resize(least); Settle();
    OverviewPage::NetworkStatus fed;
    fed.chain_synced = fed.data_synced = true;
    fed.chain_locked = false;
    // Long values, though each line still fits the least window with a
    // desktop's font at DPR 1: there, a 59-minute age beside a nine-digit tip,
    // and five digits for each count beside the short words, made the first
    // and the third line each 5 px wider than the window's room, and the page
    // scrolled, as it should. The tip's eight digits go to seven further down,
    // and its line has to stay narrower than another one: there, 416 px
    // beside the counts' 427.
    fed.height = 99999999;
    fed.block_age = 60;
    fed.peers = 125;
    fed.masternodes = 9999;
    fed.mempool = 9999;
    overview->setNetworkStatus(fed); Settle();
    QVERIFY2(stacked() && three_lines() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    // In lines, the masternode and mempool words are chosen by their own
    // line's room: short in the least window, in words where the line has
    // room for them; either way the words fit their labels.
    auto* masternode_words = company[1]->findChild<QLabel*>("networkText");
    auto* mempool_words = company[2]->findChild<QLabel*>("networkText");
    QVERIFY(masternode_words && mempool_words && company[2]->isVisible());
    const auto words_fit = [&] {
        for (QLabel* label : {masternode_words, mempool_words}) {
            if (QFontMetrics(label->font()).horizontalAdvance(label->text()) > label->contentsRect().width()) return false;
        }
        return true;
    };
    QVERIFY2(masternode_words->text() == OverviewPage::tr("MN") && mempool_words->text() == OverviewPage::tr("tx") && words_fit(),
             qPrintable(masternode_words->text() + " / " + mempool_words->text() + ": " + state()));
    window.resize(700 + around, tall); Settle();
    QVERIFY2(stacked() && three_lines() && words_fit() && mempool_words->text() == OverviewPage::tr("in mempool") &&
                 masternode_words->text() == OverviewPage::tr("masternodes", "", *fed.masternodes),
             qPrintable(masternode_words->text() + " / " + mempool_words->text() + ": " + state()));
    window.resize(least); Settle();
    QVERIFY2(stacked() && three_lines() && masternode_words->text() == OverviewPage::tr("MN"), qPrintable(state()));
    QWidget* synced = entry("networkSynced");
    QWidget* locked = entry("networkChainLocked");
    auto* locked_words = locked ? locked->findChild<QLabel*>("networkText") : nullptr;
    QVERIFY(synced && locked && locked_words && synced->isVisible() && !locked->isVisible());
    const QString locked_text = locked_words->text();
    const int line_room = bar->contentsRect().width() - 16 - 16 - 14;
    QString long_words = locked_text;
    for (int i = 0; i < 200; ++i) {
        locked_words->setText(long_words + QStringLiteral(" locked"));
        if (synced->minimumSizeHint().width() + 18 + locked->minimumSizeHint().width() > line_room) break;
        long_words += QStringLiteral(" locked");
    }
    locked_words->setText(long_words);
    Settle();
    const int whole_unlocked = frame->pageWhole().width();
    fed.chain_locked = true;
    overview->setNetworkStatus(fed); Settle();
    QVERIFY2(stacked() && three_lines() && locked->isVisible() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    const int locked_need = one_line_need() + rows_margins.left() + rows_margins.right();
    QVERIFY2(locked_need > whole_unlocked, qPrintable(QString("one line %1, the page whole %2 wide; %3").arg(locked_need).arg(whole_unlocked).arg(state())));
    QCOMPARE(frame->pageWhole().width(), locked_need);
    // Then only the tip's digits change, ChainLocked staying on show: the
    // lines and the card keep their size (the tip's line is not the widest),
    // the bar still decides the breakpoint, and the breakpoint follows what it
    // now needs on one line.
    Settle();
    const int card_minimum = bar->minimumSizeHint().width();
    const QSize card_size = bar->size();
    fed.height = 9999999;
    overview->setNetworkStatus(fed); Settle();
    QVERIFY2(stacked() && three_lines() && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    QVERIFY2(bar->minimumSizeHint().width() == card_minimum && bar->size() == card_size, qPrintable(state()));
    const int shorter_need = one_line_need() + rows_margins.left() + rows_margins.right();
    QVERIFY2(shorter_need < locked_need && shorter_need > whole_unlocked, qPrintable(QString("one line %1, before %2; %3").arg(shorter_need).arg(locked_need).arg(state())));
    QCOMPARE(frame->pageWhole().width(), shorter_need);
    fed.height = 99999999;
    locked_words->setText(locked_text);
    fed.chain_locked = false;
    overview->setNetworkStatus(fed); Settle();
    QCOMPARE(frame->pageWhole().width(), whole_unlocked);

    // Where the balances card decides the breakpoint (long amounts with their
    // watch-only column, in the unit that writes them longest), the columns
    // turn at the same pixel whichever way the window is resized: stacked, the
    // card counts at its side-by-side floor, not at its own minimum, which
    // counts its border as well.
    const int unit_before = fixture.options->getDisplayUnit();
    interfaces::WalletBalances balances{};
    balances.balance = balances.watch_only_balance = 5082097599LL * COIN / 100;
    balances.unconfirmed_balance = balances.unconfirmed_watch_only_balance = 123456789;
    QVERIFY(QMetaObject::invokeMethod(overview, "updateWatchOnlyLabels", Q_ARG(bool, true)));
    // Wide enough for those amounts side by side with a desktop's font at DPR
    // 1 too (a 1500 px window stacked them there, at a 1245 px page area), and
    // within a 2560 px screen.
    window.resize(2400, tall); Settle();
    int widest_unit = unit_before;
    int widest_floor = 0;
    for (int unit : BitcoinUnits::availableUnits()) {
        QVERIFY(fixture.options->setData(fixture.options->index(OptionsModel::DisplayUnit), unit));
        overview->setBalance(balances); Settle();
        // Stacked, the card's minimum is 0 and the unit would never count.
        QVERIFY2(!stacked(), qPrintable(QString("unit %1: %2").arg(BitcoinUnits::name(unit)).arg(state())));
        if (cards->minimumWidth() > widest_floor) {
            widest_floor = cards->minimumWidth();
            widest_unit = unit;
        }
    }
    QVERIFY(fixture.options->setData(fixture.options->index(OptionsModel::DisplayUnit), widest_unit));
    overview->setBalance(balances); Settle();
    const int card_breakpoint = overview->minimumWidth();
    QVERIFY2(!stacked() && cards->minimumWidth() > floor && card_breakpoint > breakpoint && amounts_whole().isEmpty(),
             qPrintable(amounts_whole() + " " + state()));
    window.resize(card_breakpoint + around, tall); Settle();
    QVERIFY2(!stacked() && scroll->viewport()->width() == card_breakpoint && scroll->horizontalScrollBar()->maximum() == 0, qPrintable(state()));
    window.resize(card_breakpoint + around - 1, tall); Settle();
    QVERIFY2(stacked() && scroll->horizontalScrollBar()->maximum() == 0 && amounts_whole().isEmpty(), qPrintable(amounts_whole() + " " + state()));
    QCOMPARE(frame->pageWhole().width(), card_breakpoint);
    window.resize(card_breakpoint + around, tall); Settle();
    QVERIFY2(!stacked() && scroll->horizontalScrollBar()->maximum() == 0 && overview->minimumWidth() == card_breakpoint, qPrintable(state()));
    QVERIFY(QMetaObject::invokeMethod(overview, "updateWatchOnlyLabels", Q_ARG(bool, false)));
    QVERIFY(fixture.options->setData(fixture.options->index(OptionsModel::DisplayUnit), unit_before));
}

void AbyssTests::hoverMenus()
{
    // AbyssMenus::HoverMenus on buttons of its own, small enough for minimal's
    // 240x320 screen, so that every menu opens below its button, clear of the
    // others (on the real window there, the menus cover the bar: see
    // topMenusHover). Pointer moves take the window system's path.
    RestoreAppearance restore;
    Theme("Abyss");
    QWidget host;
    host.setGeometry(0, 0, 240, 300);
    auto* layout = new QHBoxLayout(&host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    layout->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    QAction a1("A1"), a2("A2"), b1("B1"), c1("C1"), s1("S1"), other_action("Ot");
    QMenu first(&host), second(&host), third(&host), sub(&host);
    sub.setTitle("Su");
    first.addAction(&a1);
    first.addMenu(&sub);
    first.addAction(&a2);
    second.addAction(&b1);
    third.addAction(&c1);
    sub.addAction(&s1);
    QList<QToolButton*> buttons;
    for (QMenu* menu : {&first, &second, &third}) {
        auto* button = new QToolButton(&host);
        button->setText(QString("M%1").arg(buttons.size() + 1));
        button->setPopupMode(QToolButton::InstantPopup);
        button->setFocusPolicy(Qt::StrongFocus);
        button->setMenu(menu);
        layout->addWidget(button);
        buttons << button;
    }
    // Not watched, as the quick buttons of the real window are not.
    auto* other = new QToolButton(&host);
    other->setDefaultAction(&other_action);
    layout->addWidget(other);
    QSignalSpy other_spy(&other_action, &QAction::triggered);
    AbyssMenus::HoverMenus hover(buttons, &host);
    QCOMPARE(hover.buttons(), buttons);
    host.show();
    QApplication::setActiveWindow(&host);
    Settle();
    QVERIFY(host.isActiveWindow());

    QElapsedTimer clock;
    clock.start();
    std::map<const QMenu*, std::vector<qint64>> shown, hidden;
    std::vector<int> levels;
    for (QMenu* menu : {&first, &second, &third, &sub}) {
        QObject::connect(menu, &QMenu::aboutToShow, [&, menu] {
            shown[menu].push_back(clock.elapsed());
            if (menu != &sub) levels.push_back(QThread::currentThread()->loopLevel());
        });
        QObject::connect(menu, &QMenu::aboutToHide, [&, menu] { hidden[menu].push_back(clock.elapsed()); });
    }
    const QPoint away = host.mapToGlobal(QPoint(200, 280));
    const QPoint away2 = host.mapToGlobal(QPoint(210, 270));
    const int open_delay = AbyssMenus::HoverMenus::OPEN_DELAY_MS;
    const int close_delay = AbyssMenus::HoverMenus::CLOSE_DELAY_MS;
    const auto local = [&](const QPoint& global) { return host.windowHandle()->mapFromGlobal(global); };
    // On minimal a closed popup leaves no active window at all
    // (QApplication::activeWindow() is null afterwards); a desktop keeps the
    // main window active. Hover opens only in an active window, so the steps
    // that hover-open after a close make the window active again.
    const auto activate = [&] { QApplication::setActiveWindow(&host); };
    const bool virtual_pointer = QGuiApplication::platformName() == QLatin1String("minimal") ||
                                 QGuiApplication::platformName() == QLatin1String("offscreen");
    // Clear of the buttons and of where the pointer goes.
    QWidget elsewhere;
    elsewhere.setGeometry(205, 5, 30, 30);
    QStringList problems;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) problems << what;
    };
    qint64 mark = 0;
    MenuScript script;
    script.describe([&]() -> QString {
        return PointerState(&host) + QString(" first: tracking %1 active %2 style %3 hint %4")
            .arg(first.hasMouseTracking())
            .arg(first.activeAction() ? first.activeAction()->text() : QString("none"))
            .arg(first.style()->metaObject()->className())
            .arg(first.style()->styleHint(QStyle::SH_Menu_MouseTracking, nullptr, &first));
    });
    // 1. A sweep across a button opens nothing; resting on it opens its menu
    //    after the delay; moving onto a neighbour switches at once, again and again.
    script.then("start away", [&] { PointAt(&host, away); });
    script.then("sweep across the first button", [&] {
        PointAt(&host, Centre(buttons[0]));
        PointAt(&host, away2);
    });
    script.pause("after the sweep", 3 * open_delay);
    script.then("rest on the first button", [&] {
        expect(shown[&first].empty(), "a sweep opened the menu");
        mark = clock.elapsed();
        PointAt(&host, Centre(buttons[0]));
    });
    script.until("first menu open", [&] { return first.isVisible(); });
    script.then("switch to the second", [&] {
        expect(!shown[&first].empty() && shown[&first].back() - mark >= open_delay * 9 / 10, "opened before its delay");
        expect(hover.openButton() == buttons[0] && hover.mouseSession(), "a hover-opened menu is not a mouse session");
        for (int i : {1, 2}) {
            expect(!first.frameGeometry().intersects(QRect(buttons[i]->mapToGlobal(QPoint()), buttons[i]->size())), "a menu covers a button");
        }
        // No move after this one: only the switch can open the second menu (an
        // Enter, and with it the hover delay, needs a move once a popup closed).
        PointAt(&host, Centre(buttons[1]));
        expect(!first.isVisible(), "the first menu stayed open on the switch");
    });
    script.until("second menu open", [&] { return second.isVisible(); });
    script.then("switch to the third", [&] { PointAt(&host, Centre(buttons[2])); });
    script.until("third menu open", [&] { return third.isVisible() && !second.isVisible(); });
    script.then("back to the first", [&] { PointAt(&host, Centre(buttons[0])); });
    script.until("first menu open again", [&] { return first.isVisible() && !third.isVisible(); });
    // 2. An open submenu keeps the menu open; leaving closes both after the delay.
    script.then("onto the submenu's entry", [&] { PointAt(&host, first.mapToGlobal(first.actionGeometry(sub.menuAction()).center())); });
    script.until("submenu open", [&] { return sub.isVisible(); });
    script.then("into the submenu", [&] { PointAt(&host, sub.mapToGlobal(sub.actionGeometry(&s1).center())); });
    script.pause("resting in the submenu", 3 * close_delay);
    script.then("leave", [&] {
        expect(first.isVisible() && sub.isVisible(), "the submenu did not keep the menu open");
        mark = clock.elapsed();
        PointAt(&host, away);
    });
    script.until("closed after the pointer left", [&] { return !first.isVisible() && !sub.isVisible(); });
    script.then("not before its delay", [&] {
        expect(!hidden[&first].empty() && hidden[&first].back() - mark >= close_delay * 9 / 10, "closed before its delay");
    });
    // 3. A click on the open menu's button closes it; it opens again on hover
    //    only after the pointer has left the button once.
    script.then("rest on the first button", [&] {
        activate();
        PointAt(&host, Centre(buttons[0]));
    });
    script.until("open", [&] { return first.isVisible(); });
    script.then("click its button", [&] { QTest::mouseClick(host.windowHandle(), Qt::LeftButton, {}, local(Centre(buttons[0]))); });
    script.until("closed by the click", [&] { return !first.isVisible(); });
    script.then("move on the button", [&] {
        activate();
        PointAt(&host, Centre(buttons[0]) + QPoint(1, 1));
    });
    script.pause("resting on it", 3 * open_delay);
    script.then("leave and come back", [&] {
        // Where the menu closed is QCursor::pos(): minimal's is the last
        // position its window system saw, these moves; a desktop's is the real
        // pointer (Windows: GetCursorPos), which they leave where it was.
        if (virtual_pointer) expect(!first.isVisible(), "the menu opened again under the pointer that closed it");
        PointAt(&host, away2);
        PointAt(&host, Centre(buttons[0]));
    });
    script.until("opens again", [&] { return first.isVisible(); });
    script.then("escape", [&] { QTest::keyClick(&first, Qt::Key_Escape); });
    script.until("closed by escape", [&] { return !first.isVisible(); });
    // 4. A click-opened menu is a mouse session; switching from it takes the
    //    queued path, twice over (Astra note R2).
    script.then("press on the second button", [&] {
        PointAt(&host, away);
        MenuScript::post([&] { QTest::mousePress(host.windowHandle(), Qt::LeftButton, {}, local(Centre(buttons[1]))); });
    });
    script.until("second open by the press", [&] { return second.isVisible(); });
    script.then("release; switch to the third", [&] {
        QTest::mouseRelease(host.windowHandle(), Qt::LeftButton, {}, local(Centre(buttons[1])));
        expect(second.isVisible(), "the release closed the click-opened menu");
        expect(hover.mouseSession(), "a click-opened menu is not a mouse session");
        PointAt(&host, Centre(buttons[2]));
    });
    script.until("third open", [&] { return third.isVisible() && !second.isVisible(); });
    script.then("switch to the first", [&] { PointAt(&host, Centre(buttons[0])); });
    script.until("first open", [&] { return first.isVisible() && !third.isVisible(); });
    script.then("leave", [&] { PointAt(&host, away2); });
    script.until("closed after leaving", [&] { return !first.isVisible(); });
    // 5. A keyboard-opened menu stays when the pointer leaves.
    script.then("open the first with Space", [&] {
        buttons[0]->setFocus();
        MenuScript::post([&] { QTest::keyClick(buttons[0], Qt::Key_Space); });
    });
    script.until("first open by the keyboard", [&] { return first.isVisible(); });
    script.then("pointer away", [&] {
        expect(!hover.mouseSession(), "a keyboard-opened menu is a mouse session");
        PointAt(&host, away);
    });
    script.pause("pointer away", 3 * close_delay);
    script.then("still open; escape", [&] {
        expect(first.isVisible(), "the pointer closed a keyboard-opened menu");
        QTest::keyClick(&first, Qt::Key_Escape);
    });
    script.until("closed", [&] { return !first.isVisible(); });
    // 6. A key pressed in a mouse session makes it a keyboard one (Astra note R1).
    script.then("rest on the first button again", [&] {
        activate();
        PointAt(&host, Centre(buttons[0]));
    });
    script.until("open on hover", [&] { return first.isVisible(); });
    script.then("leave, and press a key at once", [&] {
        expect(hover.mouseSession(), "a hover-opened menu is not a mouse session");
        PointAt(&host, away2);
        QTest::keyClick(&first, Qt::Key_Down);
        expect(!hover.mouseSession(), "a key press left it a mouse session");
    });
    script.pause("pointer away after the key", 3 * close_delay);
    script.then("still open after the key; escape", [&] {
        expect(first.isVisible(), "the pointer closed a menu in which a key was pressed");
        QTest::keyClick(&first, Qt::Key_Escape);
    });
    script.until("closed again", [&] { return !first.isVisible(); });
    // 7. The button that is not watched: resting on it opens and triggers nothing.
    script.then("rest on the other button", [&] { PointAt(&host, Centre(other)); });
    script.pause("resting on the other", 3 * open_delay);
    script.then("nothing from it", [&] {
        expect(!QApplication::activePopupWidget(), "a popup opened over the other button");
        expect(other_spy.isEmpty(), "the other button triggered");
    });
    // 8. Nothing opens on hover while the window is not active: another window
    //    is. (QApplication::setActiveWindow(nullptr) would do on minimal only;
    //    on a desktop QWidget::isActiveWindow() also asks the window system.)
    script.then("activate another window", [&] {
        elsewhere.show();
        elsewhere.activateWindow();
        QApplication::setActiveWindow(&elsewhere);
    });
    script.until("the window inactive", [&] { return !host.isActiveWindow(); });
    script.then("rest on the second button", [&] {
        PointAt(&host, away);
        PointAt(&host, Centre(buttons[1]));
    });
    script.pause("resting while inactive", 3 * open_delay);
    script.then("nothing while inactive", [&] {
        expect(!second.isVisible(), "a menu opened in an inactive window");
        elsewhere.hide();
        QApplication::setActiveWindow(&host);
    });
    const QString failure = script.run();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY2(problems.isEmpty(), qPrintable(problems.join("; ")));
    // Every menu opened at the same loop level: none inside another's exec() (Astra note R2).
    QVERIFY(levels.size() >= 8);
    QVERIFY2(std::all_of(levels.begin(), levels.end(), [&](int level) { return level == levels.front(); }),
             qPrintable(QString("loop levels %1").arg([&] { QStringList l; for (int v : levels) l << QString::number(v); return l.join(','); }())));
}

void AbyssTests::topMenuPairs()
{
    // The real Abyss Wallet and Tools menus: the pairs of the roadmap, the
    // wallet list of its own, the rows following their actions' state.
    RestoreAppearance restore;
    QSettings().setValue("fShowMultisigTab", false);
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    NodeContext& context = *m_node.context();
    const auto loader = interfaces::MakeWalletLoader(*context.chain, context.coinjoin_loader, *Assert(context.args));
    context.wallet_loader = loader.get();
    const auto forget = interfaces::MakeHandler([&] {
        context.wallet_loader = nullptr;
        RemoveWallet(fixture.wallet, std::nullopt);
    });
    Theme("Abyss");
    {
        BitcoinGUI window(m_node, style.get());
        interfaces::BlockAndHeaderTipInfo tip{};
        window.setClientModel(fixture.client.get(), &tip);
        WalletController controller(*fixture.client, nullptr);
        const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
        window.setWalletController(&controller);
        window.resize(1280, 850);
        window.show();
        Settle();
        if (window.nativeMenuBar()) QSKIP("A native menu bar keeps single rows");
        QMenu* wallet = window.abyssWalletMenu;
        QMenu* tools = window.abyssToolsMenu;
        QVERIFY(wallet && tools && window.abyssOpenWalletMenu);
        using Pair = std::pair<QAction*, QAction*>;
        const auto pair = [](QAction* row) {
            const auto cells = AbyssMenus::pairCells(row);
            return cells.size() == 2 ? Pair{cells[0]->action(), cells[1]->action()} : Pair{nullptr, nullptr};
        };
        // Wallet (U3-E): no Open URI, no Security or Staking submenu; Change
        // Passphrase… on a row of its own.
        const QList<QAction*> w = wallet->actions();
        QCOMPARE(w.size(), 7);
        QVERIFY(pair(w[0]) == Pair(window.m_create_wallet_action, window.m_open_wallet_action));
        QVERIFY(pair(w[1]) == Pair(window.m_close_wallet_action, window.m_close_all_wallets_action));
        QVERIFY(w[2]->isSeparator());
        QVERIFY(pair(w[3]) == Pair(window.backupWalletAction, window.showBackupsAction));
        QCOMPARE(w[4], window.changePassphraseAction);
        QVERIFY(w[5]->isSeparator());
        QCOMPARE(w[6], window.quitAction);
        for (QAction* action : w) QVERIFY(!action->menu() || action == w[0]);
        // Tools (U3-E): the two PSBT entries on one row, with short texts of
        // their own; without the Multisig tab the configuration file stays alone.
        const QList<QAction*> t = tools->actions();
        QVERIFY(pair(t[0]) == Pair(window.usedSendingAddressesAction, window.usedReceivingAddressesAction));
        QVERIFY(pair(t[1]) == Pair(window.signMessageAction, window.verifyMessageAction));
        QVERIFY(pair(t[2]) == Pair(window.m_load_psbt_action, window.m_load_psbt_clipboard_action));
        QCOMPARE(t[3], window.openConfEditorAction);
        QVERIFY(t[4]->isSeparator());
        const QList<QAction*> paired{window.m_create_wallet_action, window.m_open_wallet_action, window.m_close_wallet_action,
                                     window.m_close_all_wallets_action, window.backupWalletAction, window.showBackupsAction,
                                     window.usedSendingAddressesAction, window.usedReceivingAddressesAction,
                                     window.signMessageAction, window.verifyMessageAction,
                                     window.m_load_psbt_action, window.m_load_psbt_clipboard_action};
        for (QAction* shared : paired) {
            QVERIFY(!wallet->actions().contains(shared) && !tools->actions().contains(shared));
            QVERIFY(shared->isVisible());
            QVERIFY(std::any_of(window.classicMenus.begin(), window.classicMenus.end(), [&](QMenu* m) { return m->actions().contains(shared); }));
        }
        QCOMPARE(AbyssMenus::pairCells(w[3]).at(0)->accessibleName(), QString("Backup Wallet…"));
        QCOMPARE(AbyssMenus::pairCells(t[1]).at(0)->accessibleName(), QString("Sign message…"));
        // The short texts are the cells' own: the actions keep theirs, which
        // the classic menus show and which stay the cells' accessible names.
        const auto psbt = AbyssMenus::pairCells(t[2]);
        QCOMPARE(psbt.at(0)->label(), QString("&Load PSBT…"));
        QCOMPARE(psbt.at(1)->label(), QString("P&aste PSBT…"));
        QCOMPARE(window.m_load_psbt_action->text(), QString("&Load PSBT from file…"));
        QCOMPARE(window.m_load_psbt_clipboard_action->text(), QString("Load PSBT from clipboard…"));
        QCOMPARE(psbt.at(0)->accessibleName(), QString("Load PSBT from file…"));
        QCOMPARE(psbt.at(1)->accessibleName(), QString("Load PSBT from clipboard…"));
        QVERIFY(!AbyssMenus::pairCells(t[1]).at(0)->hasOwnLabel());
        // The new row does not widen the menu: the Tools menu as it was (the
        // PSBT entries and the configuration file on rows of their own, the
        // same two pairs above) is at least as wide.
        {
            QMenu before(&window);
            before.setObjectName("abyssToolsMenu");
            AbyssMenus::addPair(&before, window.usedSendingAddressesAction, window.usedReceivingAddressesAction);
            AbyssMenus::addPair(&before, window.signMessageAction, window.verifyMessageAction);
            for (QAction* action : tools->actions().mid(2)) {
                if (action == t[2]) {
                    before.addAction(window.m_load_psbt_action);
                    before.addAction(window.m_load_psbt_clipboard_action);
                } else {
                    before.addAction(action);
                }
            }
            before.ensurePolished();
            tools->ensurePolished();
            QVERIFY2(tools->sizeHint().width() <= before.sizeHint().width(),
                     qPrintable(QString("Tools is %1 px wide, it was %2").arg(tools->sizeHint().width()).arg(before.sizeHint().width())));
        }
        // A cell with a short text tells its action's full text on a resting
        // pointer.
        tools->popup(window.mapToGlobal(QPoint(0, 0)));
        Settle();
        QToolTip::hideText();
        const QPoint at = psbt.at(1)->mapTo(tools, psbt.at(1)->rect().center());
        QHelpEvent help(QEvent::ToolTip, at, tools->mapToGlobal(at));
        QApplication::sendEvent(tools, &help);
        QTRY_COMPARE(QToolTip::text(), QString("Load PSBT from clipboard…"));
        QToolTip::hideText();
        tools->close();
        Settle();
        const auto rows_follow = [&] {
            for (QAction* row : {w[0], w[1], w[3], t[0], t[1], t[2]}) {
                const Pair p = pair(row);
                if (row->isEnabled() != (p.first->isEnabled() || p.second->isEnabled())) return false;
            }
            return true;
        };
        QVERIFY(rows_follow());

        // The list cell has a menu of its own; the classic Open Wallet keeps
        // its own, and its menu stays its own (Astra note R3).
        const auto cells = AbyssMenus::pairCells(w[0]);
        QVERIFY(cells[1]->hasSubmenu());
        QVERIFY(window.abyssOpenWalletMenu != window.m_open_wallet_menu);
        const auto classic_intact = [&] {
            return window.m_open_wallet_action->menu() == window.m_open_wallet_menu &&
                   window.m_open_wallet_menu->menuAction() == window.m_open_wallet_action;
        };
        QVERIFY(classic_intact());
        QVERIFY(window.m_open_wallet_action->isEnabled() && window.m_create_wallet_action->isEnabled());
        wallet->popup(window.mapToGlobal(QPoint(0, 0)));
        Settle();
        QTest::keyClick(wallet, Qt::Key_Down);
        QCOMPARE(wallet->activeAction(), w[0]);
        QVERIFY(cells[0]->isSelected());
        QTest::keyClick(wallet, Qt::Key_Right);
        QVERIFY(cells[1]->isSelected());
        QVERIFY(classic_intact());
        QTest::keyClick(wallet, Qt::Key_Right);
        QTRY_VERIFY(window.abyssOpenWalletMenu->isVisible());
        QVERIFY(classic_intact());
        window.fillOpenWalletMenu(window.m_open_wallet_menu);
        const auto entries = [](QMenu* menu) {
            QStringList list;
            for (QAction* action : menu->actions()) list << action->text() + (action->isEnabled() ? "" : " (disabled)");
            return list;
        };
        QVERIFY(!entries(window.abyssOpenWalletMenu).isEmpty());
        QCOMPARE(entries(window.abyssOpenWalletMenu), entries(window.m_open_wallet_menu));
        const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
        if (!output.isEmpty()) {
            QVERIFY(QDir().mkpath(output));
            QVERIFY(wallet->grab().save(QDir(output).filePath("Abyss-wallet-menu-pairs.png")));
            QVERIFY(window.abyssOpenWalletMenu->grab().save(QDir(output).filePath("Abyss-wallet-open-list.png")));
        }
        QTest::keyClick(window.abyssOpenWalletMenu, Qt::Key_Left);
        QVERIFY(!window.abyssOpenWalletMenu->isVisible());
        QTest::keyClick(wallet, Qt::Key_Left);
        QVERIFY(cells[0]->isSelected());
        QCOMPARE(w[0]->menu(), nullptr);
        QTest::keyClick(wallet, Qt::Key_Escape);
        QVERIFY(!wallet->isVisible());
        QVERIFY(classic_intact());
        if (!output.isEmpty()) {
            tools->popup(window.mapToGlobal(QPoint(0, 0)));
            Settle();
            for (Qt::Key k : {Qt::Key_Down, Qt::Key_Down, Qt::Key_Right}) QTest::keyClick(tools, k);
            QVERIFY(AbyssMenus::pairCells(t[1]).at(1)->isSelected());
            QVERIFY(tools->grab().save(QDir(output).filePath("Abyss-tools-menu-pairs.png")));
            tools->close();
        }

        // The rows follow their actions as wallets come and go.
        const std::vector<WalletModel*> models = controller.getOpenWallets();
        QVERIFY(!models.empty());
        QVERIFY(window.backupWalletAction->isEnabled());
        for (WalletModel* model : models) Q_EMIT model->unload();
        Settle();
        QVERIFY(controller.getOpenWallets().empty());
        QVERIFY(!window.backupWalletAction->isEnabled());
        QVERIFY(rows_follow());
    }
}

void AbyssTests::topMenusHover()
{
    // The real window: the hover watcher has the three Abyss menu buttons and
    // none of the quick buttons; resting on Wallet opens its menu; the shared
    // classic Help menu, opened from the classic menu bar, is none of its own.
    // The finer paths (switch, close, sessions) are hoverMenus': on minimal's
    // 240x320 screen the real menus cover the bar.
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    Theme("Abyss");
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.show();
    Settle();
    // The window holds itself to minimal's screen when shown; widened again,
    // the quick buttons on the right are clear of the menu buttons (as in topMenus).
    window.resize(1280, 850);
    Settle();
    QApplication::setActiveWindow(&window);
    Settle();
    QVERIFY(window.isActiveWindow());
    if (window.nativeMenuBar()) QSKIP("A native menu bar belongs to the platform");
    auto* bar = window.findChild<QWidget*>("abyssMenuControls");
    QVERIFY(bar && bar->isVisible());
    QList<QToolButton*> buttons;
    for (const char* name : {"abyssWalletMenuButton", "abyssToolsMenuButton", "abyssHelpMenuButton"}) {
        buttons << bar->findChild<QToolButton*>(name);
        QVERIFY(buttons.last());
    }
    auto* quick_row = window.findChild<QWidget*>("abyssQuickControls");
    QVERIFY(quick_row);
    QVERIFY(!QRect(bar->mapToGlobal(QPoint()), bar->size()).intersects(QRect(quick_row->mapToGlobal(QPoint()), quick_row->size())));
    QCOMPARE(QApplication::widgetAt(Centre(buttons[0])), buttons[0]);
    QVERIFY(window.abyssMenuHover);
    QCOMPARE(window.abyssMenuHover->buttons(), buttons);
    for (const char* name : {"abyssOptionsButton", "abyssPrivacyButton", "walletLockButton", "abyssConsoleButton"}) {
        auto* quick = window.findChild<QToolButton*>(name);
        QVERIFY(quick);
        QVERIFY(!window.abyssMenuHover->buttons().contains(quick));
    }
    const QPoint away = window.mapToGlobal(QPoint(900, 700));
    QStringList problems;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) problems << what;
    };
    MenuScript script;
    script.describe([&]() -> QString {
        return PointerState(&window) + QString(" wallet button at %1,%2 %3x%4 under-mouse %5 enabled %6 open %7")
            .arg(Centre(buttons[0]).x()).arg(Centre(buttons[0]).y()).arg(buttons[0]->width()).arg(buttons[0]->height())
            .arg(buttons[0]->underMouse()).arg(buttons[0]->isEnabled())
            .arg(window.abyssMenuHover->openButton() ? window.abyssMenuHover->openButton()->objectName() : QString("none"));
    });
    script.then("away", [&] { PointAt(&window, away); });
    script.then("rest on Wallet", [&] { PointAt(&window, Centre(buttons[0])); });
    script.until("the Wallet menu opens", [&] { return window.abyssWalletMenu->isVisible(); });
    script.then("as a mouse session of the watcher's", [&] {
        expect(window.abyssMenuHover->openButton() == buttons[0], "the watcher does not have the Wallet menu");
        expect(window.abyssMenuHover->mouseSession(), "not a mouse session");
    });
    QString failure = script.run();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(!window.abyssWalletMenu->isVisible());

    // On a desktop-sized screen the real menus open below the bar: the walk on
    // the real window, and a hover-open after a close without making the window
    // active again (a desktop keeps it active; minimal does not, see hoverMenus).
    // The native Windows trial runs this part; minimal skips it.
    if (QGuiApplication::platformName() != QLatin1String("minimal")) {
        QMenu* help_menu = window.classicMenus.last();
        script.then("away first", [&] { PointAt(&window, away + QPoint(3, 3)); });
        script.then("rest on Wallet once more", [&] { PointAt(&window, Centre(buttons[0])); });
        script.until("Wallet open", [&] { return window.abyssWalletMenu->isVisible(); });
        script.then("onto Tools", [&] { PointAt(&window, Centre(buttons[1])); });
        script.until("Tools open", [&] { return window.abyssToolsMenu->isVisible() && !window.abyssWalletMenu->isVisible(); });
        script.then("onto Help", [&] { PointAt(&window, Centre(buttons[2])); });
        script.until("Help open", [&] { return help_menu->isVisible() && !window.abyssToolsMenu->isVisible(); });
        script.then("away from the menus", [&] { PointAt(&window, away); });
        script.until("closed after the pointer left", [&] { return !help_menu->isVisible(); });
        script.then("rest on Tools after the close", [&] {
            expect(window.isActiveWindow(), "the window is not active after a menu closed");
            PointAt(&window, Centre(buttons[1]));
        });
        script.until("Tools open again", [&] { return window.abyssToolsMenu->isVisible(); });
        failure = script.run();
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join("; ")));
    }

    Theme("Light");
    Settle();
    for (auto* button : buttons) QVERIFY(!button->isVisible());
    QMenu* help = window.classicMenus.last();
    QVERIFY(help->menuAction()->isVisible());
    script.then("away again", [&] { PointAt(&window, away + QPoint(5, 5)); });
    script.then("open Help from the menu bar", [&] {
        const QRect item = window.appMenuBar->actionGeometry(help->menuAction());
        QTest::mouseClick(window.windowHandle(), Qt::LeftButton, {}, window.windowHandle()->mapFromGlobal(window.appMenuBar->mapToGlobal(item.center())));
    });
    script.until("Help open", [&] { return help->isVisible(); });
    script.then("pointer away from it", [&] {
        expect(!window.abyssMenuHover->openButton(), "the watcher took the classic Help menu");
        PointAt(&window, away);
    });
    script.pause("pointer away", 3 * AbyssMenus::HoverMenus::CLOSE_DELAY_MS);
    script.then("still open", [&] { expect(help->isVisible(), "the classic Help menu closed when the pointer left"); });
    failure = script.run();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY2(problems.isEmpty(), qPrintable(problems.join("; ")));
}

void AbyssTests::overviewBackground()
{
    // Between its cards the Overview paints nothing of its own: the backdrop is
    // there as it is without the page.
    RestoreAppearance restore;
    Theme("Abyss");
    StarfieldWidget backdrop;
    backdrop.setObjectName("walletContainer");
    backdrop.resize(1280, 850);
    backdrop.setBackdrop(StarfieldWidget::Backdrop::WAVES);
    auto* layout = new QVBoxLayout(&backdrop);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* page = new OverviewPage(&backdrop);
    layout->addWidget(page);
    backdrop.show();
    Settle();
    auto* network = page->findChild<QFrame*>("networkCard");
    auto* balances = page->findChild<QFrame*>("frame");
    QVERIFY(network && balances);
    const QRect bar = OnPage(backdrop, network);
    const QRect card = OnPage(backdrop, balances);
    const QRect gap(20, bar.bottom() + 2, backdrop.width() - 40, card.top() - bar.bottom() - 3);
    QVERIFY2(gap.height() >= 4, "Expected an empty gap between network and balance cards");
    const QImage composed = backdrop.grab().toImage();
    page->hide();
    Settle();
    const QImage bare = backdrop.grab().toImage();
    const qreal dpr = composed.devicePixelRatioF();
    const QRect pixels(gap.topLeft() * dpr, gap.size() * dpr);
    QCOMPARE(composed.copy(pixels), bare.copy(pixels));
    std::set<QRgb> colours;
    for (int y = pixels.top(); y <= pixels.bottom(); ++y) {
        for (int x = pixels.left(); x <= pixels.right(); ++x) {
            colours.insert(bare.pixel(x, y));
        }
    }
    QVERIFY2(colours.size() > 1, "The tested gap must show the waves, not one flat colour");
}

void AbyssTests::coinJoinHelp()
{
    // The CoinJoin help came from the chain this one forked from: Dash coins, a
    // link to the Dash documentation, and a promise that masternodes never learn
    // who mixes. The text is the same in every theme; check it in each one and
    // save a picture of the dialog for review.
    RestoreAppearance restore;
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const QString participants = QString("at least %1 participants").arg(Params().PoolMinParticipants());
    QString first;
    for (const char* theme : {"Abyss", "Light", "Dark", "Traditional"}) {
        Theme(theme);
        HelpMessageDialog help(nullptr, HelpMessageDialog::pshelp);
        help.show();
        Settle();
        // The picture first, so a run on the old text still leaves one to compare.
        if (!output.isEmpty()) {
            QVERIFY(QDir().mkpath(output));
            QVERIFY(help.grab().save(QDir(output).filePath(QString("%1-coinjoin-help.png").arg(theme))));
        }
        auto* message = help.findChild<QLabel*>("aboutMessage");
        QVERIFY(message);
        const QString text = message->text();
        QCOMPARE(help.windowTitle(), QString("CoinJoin information"));
        QVERIFY2(!text.contains("dash", Qt::CaseInsensitive), qPrintable(text));
        QVERIFY2(!text.contains("href", Qt::CaseInsensitive), qPrintable(text));
        QVERIFY2(!text.contains("never know"), qPrintable(text));
        QVERIFY2(!text.contains("%1") && !text.contains("%2"), qPrintable(text));
        QVERIFY2(text.contains(participants), qPrintable(participants));
        for (const char* expected : {"<h3>CoinJoin basics</h3>", "slightly more than 0.001, 0.01, 0.1, 1 and 10 DFCN",
                                     "10.0001 DFCN", "do not earn staking rewards, whether they are mixed or not",
                                     "staking never combines them or the mixing collaterals with your other coins",
                                     "not guaranteed to be different people",
                                     "if the wallet is locked", "unlocks for mixing only", "automatic wallet backups"}) {
            QVERIFY2(text.contains(expected), expected);
        }
        if (first.isEmpty()) first = text; else QCOMPARE(text, first);
    }
}

namespace {
//! The staking states the card can be handed, by name.
OverviewPage::StakingStatus StakingCase(const char* name)
{
    OverviewPage::StakingStatus status;
    const QString which(name);
    status.enabled = which != "off";
    if (which == "locked") status.locked = true;
    if (which == "syncing") status.syncing = true;
    if (which == "ready") status.wallet_state = NOT_STAKING_BALANCE;
    if (which == "depth") status.wallet_state = NOT_STAKING_DEPTH;
    if (which == "staking") status.wallet_state = IS_STAKING;
    if (which == "keyless") { status.keyless = true; status.wallet_state = IS_STAKING; }
    if (which == "disabled") { status.minter = false; status.configured = false; }
    if (which == "stopped") status.minter = false;
    return status;
}
//! The color at the centre of the card's dot.
QRgb DotColor(const QLabel* icon)
{
    const QImage image = icon->pixmap(Qt::ReturnByValue).toImage();
    return image.pixelColor(image.width() / 2, image.height() / 2).rgb();
}
} // namespace

void AbyssTests::stakingCard()
{
    // One word for the state, one line about it, one button; the states in
    // the order the thread itself gives up, so the card never says "Staking"
    // about a wallet that cannot sign. On a locked wallet the word alone: the
    // banner says why and holds the unlock.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    OverviewPage page;
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    page.show(); Settle();
    auto* card = page.findChild<QFrame*>("frameStaking");
    auto* balances = page.findChild<QFrame*>("frame");
    auto* state = page.findChild<QLabel*>("stakingState");
    auto* detail = page.findChild<QLabel*>("stakingDetail");
    auto* button = page.findChild<QPushButton*>("stakingButton");
    auto* icon = page.findChild<QLabel*>("stakingIcon");
    auto* banner = page.findChild<QFrame*>("stakingBanner");
    QVERIFY(card && balances && state && detail && button && icon && banner);
    QVERIFY(card->isVisible());
    QVERIFY(OnPage(page, card).top() > OnPage(page, balances).bottom()); // Under the balances.
    QSignalSpy toggles(&page, &OverviewPage::stakingToggleRequested);
    QSignalSpy unlocks(&page, &OverviewPage::stakingUnlockRequested);
    using State = OverviewPage::StakingState;
    using Color = GUIUtil::ThemedColor;
    struct Case { const char* name; State state; const char* word; const char* button; Color color; };
    const std::vector<Case> cases{
        {"off", State::Off, "Off", "Start staking", Color::UNCONFIRMED},
        {"locked", State::Locked, "Paused: wallet locked", "", Color::ORANGE},
        {"syncing", State::Syncing, "Waiting for sync", "Pause staking", Color::ORANGE},
        {"ready", State::Ready, "Ready", "Pause staking", Color::BLUE},
        {"depth", State::Ready, "Ready", "Pause staking", Color::BLUE},
        {"staking", State::Staking, "Staking", "Pause staking", Color::GREEN},
        {"keyless", State::Unavailable, "Not available", "", Color::UNCONFIRMED},
        {"disabled", State::Disabled, "Off", "", Color::UNCONFIRMED},
        {"stopped", State::Disabled, "Off", "", Color::UNCONFIRMED},
    };
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    int widest = 0;
    for (const Case& which : cases) {
        page.setStakingStatus(StakingCase(which.name)); Settle();
        QVERIFY2(page.stakingState() == which.state, which.name);
        QVERIFY2(state->text() == QString(which.word), qPrintable(QString("%1: %2").arg(which.name, state->text())));
        QVERIFY2(detail->isHidden() == (which.state == State::Locked), which.name);
        QVERIFY2(detail->isHidden() == detail->text().isEmpty(), which.name);
        QVERIFY2(button->isHidden() == QString(which.button).isEmpty(), which.name);
        if (!button->isHidden()) {
            QCOMPARE(button->text(), QString(which.button));
            QCOMPARE(button->accessibleName(), button->text());
            QVERIFY2(button->height() >= 40, qPrintable(QString("%1: button %2 px").arg(which.name).arg(button->height())));
        }
        QVERIFY2(DotColor(icon) == GUIUtil::getThemedQColor(which.color).rgb(), which.name);
        QVERIFY2(banner->isVisible() == (which.state == State::Locked), which.name);
        // The thread's coarse reasons are not promised as waits that end by themselves,
        // and a thread that is down is not blamed on a setting it may not have.
        if (QString(which.name) == "depth") {
            QVERIFY2(!detail->text().contains("mature") && detail->text().contains("None of the coins"), qPrintable(detail->text()));
            QVERIFY2(detail->toolTip().contains("collateral") && detail->toolTip().contains("a CoinJoin amount"), qPrintable(detail->toolTip()));
        }
        // Staking that is off for the whole node, and a thread that is down: the line says
        // what is the matter and what to do, in the user's words; the option's name and
        // the log are the tooltip's.
        if (QString(which.name) == "disabled") {
            QVERIFY2(detail->text().contains("turned off") && detail->text().contains("restart"), qPrintable(detail->text()));
            QVERIFY2(detail->toolTip().contains("-staking=0"), qPrintable(detail->toolTip()));
        }
        if (QString(which.name) == "stopped") {
            QVERIFY2(detail->text().contains("retry") && detail->text().contains("restart the wallet"), qPrintable(detail->text()));
            QVERIFY2(detail->toolTip().contains("debug log file") && !detail->toolTip().contains("-staking"), qPrintable(detail->toolTip()));
        }
        // No state's line speaks of the node's insides, and only these three have more to say in a tooltip.
        for (const char* word : {"thread", "debug", "-staking", "node", ".log"}) {
            QVERIFY2(!detail->text().contains(word, Qt::CaseInsensitive), qPrintable(QString("%1: %2").arg(which.name, detail->text())));
        }
        const bool has_tip = QStringList{"depth", "disabled", "stopped"}.contains(which.name);
        QVERIFY2(detail->toolTip().isEmpty() != has_tip, qPrintable(QString("%1: %2").arg(which.name, detail->toolTip())));
        widest = std::max(widest, card->minimumSizeHint().width());
        if (!output.isEmpty()) {
            QVERIFY(QDir().mkpath(output));
            QVERIFY(page.grab().save(QDir(output).filePath(QString("Abyss-staking-%1.png").arg(which.name))));
        }
    }
    // The card asks for no more room than the balances card has anyway.
    QVERIFY2(widest <= balances->minimumSizeHint().width(), qPrintable(QString("card %1, balances %2").arg(widest).arg(balances->minimumSizeHint().width())));
    // The button: the switch, by mouse and by keyboard; the unlock is the banner's.
    page.setStakingStatus(StakingCase("off")); Settle();
    QVERIFY(button->focusPolicy() != Qt::NoFocus);
    button->click();
    QCOMPARE(toggles.count(), 1);
    QVERIFY(toggles.last().at(0).toBool()); // "Start staking" asks for on, never for a flip.
    QCOMPARE(unlocks.count(), 0);
    QTest::keyClick(button, Qt::Key_Space);
    QCOMPARE(toggles.count(), 2);
    QVERIFY(toggles.last().at(0).toBool());
    page.setStakingStatus(StakingCase("staking")); Settle();
    button->click();
    QCOMPARE(toggles.count(), 3);
    QVERIFY(!toggles.last().at(0).toBool()); // "Pause staking" asks for off.
    page.setStakingStatus(StakingCase("syncing")); Settle();
    button->click();
    QVERIFY(!toggles.last().at(0).toBool());
    page.setStakingStatus(StakingCase("locked")); Settle();
    QVERIFY(button->isHidden());
    banner->findChild<QPushButton*>("stakingBannerUnlock")->click();
    QCOMPARE(unlocks.count(), 1);
    QCOMPARE(toggles.count(), 4);
    // Discreet mode masks amounts, not states: the card and the banner stay.
    page.setPrivacy(true); Settle();
    QVERIFY(card->isVisible());
    QVERIFY(banner->isVisible());
    page.setPrivacy(false); Settle();
    // A classic theme has neither, whatever the state; Abyss brings them back as they were.
    Theme("Light"); Settle();
    QVERIFY(card->isHidden());
    QVERIFY(banner->isHidden());
    page.setStakingStatus(StakingCase("locked")); Settle();
    QVERIFY(banner->isHidden());
    Theme("Abyss"); Settle();
    QVERIFY(card->isVisible());
    QVERIFY(banner->isVisible());
    QCOMPARE(state->text(), QString("Paused: wallet locked"));
    QVERIFY(detail->isHidden());
    QVERIFY(button->isHidden());
    // Unlocked, the line and the button come back.
    page.setStakingStatus(StakingCase("ready")); Settle();
    QVERIFY(detail->isVisible());
    QVERIFY(button->isVisible());
}

void AbyssTests::stakingBanner()
{
    // Over the network bar, only while the wallet is locked, with its own way out.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    OverviewPage page;
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    page.show(); Settle();
    auto* banner = page.findChild<QFrame*>("stakingBanner");
    auto* text = page.findChild<QLabel*>("stakingBannerText");
    auto* unlock = page.findChild<QPushButton*>("stakingBannerUnlock");
    auto* bar = page.findChild<QFrame*>("networkCard");
    auto* header = page.findChild<QWidget*>("modernOverviewHeader");
    QVERIFY(banner && text && unlock && bar && header);
    QVERIFY(banner->isHidden());
    QSignalSpy unlocks(&page, &OverviewPage::stakingUnlockRequested);
    page.setStakingStatus(StakingCase("locked")); Settle();
    QVERIFY(banner->isVisible());
    QVERIFY(text->text().contains("locked"));
    QVERIFY(OnPage(page, banner).top() >= OnPage(page, header).bottom());
    QVERIFY(OnPage(page, banner).bottom() <= OnPage(page, bar).top());
    QVERIFY(unlock->height() >= 34);
    unlock->click();
    QCOMPARE(unlocks.count(), 1);
    // A wallet unlocked for mixing (and so for staking) is not locked for the banner.
    OverviewPage::StakingStatus mixing = StakingCase("ready");
    page.setStakingStatus(mixing); Settle();
    QVERIFY(banner->isHidden());
    // A wallet without keys has nothing to unlock for.
    OverviewPage::StakingStatus keyless = StakingCase("locked");
    keyless.keyless = true;
    page.setStakingStatus(keyless); Settle();
    QVERIFY(banner->isHidden());
    page.setStakingStatus(StakingCase("locked")); Settle();
    QVERIFY(banner->isVisible());
    page.setPrivacy(true); Settle();
    QVERIFY(banner->isVisible());
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) QVERIFY(page.grab().save(QDir(output).filePath("Abyss-staking-banner-discreet.png")));
    page.setPrivacy(false); Settle();
    page.setStakingStatus(StakingCase("off")); Settle();
    QVERIFY(banner->isHidden());
}

void AbyssTests::coinJoinCardConditional()
{
    // In Abyss the CoinJoin card stays out of the way until it has something
    // to say -- mixing, or CoinJoin coins -- and a one-line row with a link
    // stands in for it, since the card is where mixing is started. The
    // classic themes show the card whenever CoinJoin is on, as before.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    QVERIFY(fixture.client->coinJoinOptions().isEnabled());
    const auto open = [&](OverviewPage& page) {
        page.setClientModel(fixture.client.get());
        page.setWalletModel(fixture.model.get());
        page.resize(1280, 850);
        page.show(); Settle();
        page.coinJoinStatus(true); Settle();
    };
    OverviewPage page;
    open(page);
    auto* card = page.findChild<QFrame*>("frameCoinJoin");
    auto* row = page.findChild<QWidget*>("coinJoinRow");
    auto* show = page.findChild<QPushButton*>("coinJoinRowShow");
    auto* staking = page.findChild<QFrame*>("frameStaking");
    QVERIFY(card && row && show && staking);
    QVERIFY(card->isHidden());
    QVERIFY(row->isVisible());
    QVERIFY(OnPage(page, row).top() >= OnPage(page, staking).bottom()); // Where the card stood.
    QVERIFY(show->focusPolicy() != Qt::NoFocus);
    show->click(); Settle();
    QVERIFY(card->isVisible());
    QVERIFY(row->isHidden());
    QVERIFY(OnPage(page, card).top() >= OnPage(page, staking).bottom());
    page.coinJoinStatus(true); Settle(); // The timer's next pass keeps it open.
    QVERIFY(card->isVisible());
    // Mixed coins open it on a fresh page without the link.
    OverviewPage mixed;
    open(mixed);
    QVERIFY(mixed.findChild<QFrame*>("frameCoinJoin")->isHidden());
    interfaces::WalletBalances balances;
    balances.anonymized_balance = 5 * COIN;
    mixed.setBalance(balances); Settle();
    QVERIFY(mixed.findChild<QFrame*>("frameCoinJoin")->isVisible());
    QVERIFY(mixed.findChild<QWidget*>("coinJoinRow")->isHidden());
    balances.anonymized_balance = 0;
    mixed.setBalance(balances); Settle();
    QVERIFY(mixed.findChild<QFrame*>("frameCoinJoin")->isHidden());
    QVERIFY(mixed.findChild<QWidget*>("coinJoinRow")->isVisible());
    // So do coins that are still to be mixed, after a restart for example.
    balances.denominated_balance = 5 * COIN;
    mixed.setBalance(balances); Settle();
    QVERIFY(mixed.findChild<QFrame*>("frameCoinJoin")->isVisible());
    balances.denominated_balance = 0;
    balances.dfcn_scale_denominated_balance = (100 * COIN) + 100000; // 100.001 DFCN
    mixed.setBalance(balances); Settle();
    QVERIFY(mixed.findChild<QFrame*>("frameCoinJoin")->isVisible());
    balances.dfcn_scale_denominated_balance = 0;
    mixed.setBalance(balances); Settle();
    QVERIFY(mixed.findChild<QFrame*>("frameCoinJoin")->isHidden());
    // A classic theme: the card, never the row.
    Theme("Light"); Settle();
    OverviewPage classic;
    open(classic);
    QVERIFY(classic.findChild<QFrame*>("frameCoinJoin")->isVisible());
    QVERIFY(classic.findChild<QWidget*>("coinJoinRow")->isHidden());
    QVERIFY(classic.findChild<QFrame*>("frameStaking")->isHidden());
    // And the Abyss page that had the card hidden shows it in a classic theme too.
    QVERIFY(mixed.findChild<QFrame*>("frameCoinJoin")->isVisible());
    QVERIFY(mixed.findChild<QWidget*>("coinJoinRow")->isHidden());
    // Disabled by the node (automatic backups off): Abyss keeps the card behind
    // the link, where it explains itself; a classic page leaves it as it stands.
    const int backups = nWalletBackups;
    nWalletBackups = 0;
    const auto restore_backups = interfaces::MakeHandler([backups] { nWalletBackups = backups; });
    Theme("Abyss"); Settle();
    OverviewPage disabled;
    open(disabled);
    QVERIFY(disabled.findChild<QFrame*>("frameCoinJoin")->isHidden());
    QVERIFY(disabled.findChild<QWidget*>("coinJoinRow")->isVisible());
    disabled.findChild<QPushButton*>("coinJoinRowShow")->click(); Settle();
    QVERIFY(disabled.findChild<QFrame*>("frameCoinJoin")->isVisible());
    QVERIFY(!disabled.findChild<QFrame*>("frameCoinJoin")->isEnabled());
    QVERIFY(disabled.findChild<QPushButton*>("toggleCoinJoin")->text().contains("Disabled"));
    Theme("Light"); Settle();
    // The Abyss page whose link opened it: Light has it as the base would,
    // and the base never shows a card disabled from the start.
    QVERIFY(disabled.findChild<QFrame*>("frameCoinJoin")->isHidden());
    QVERIFY(disabled.findChild<QWidget*>("coinJoinRow")->isHidden());
    OverviewPage classic_disabled;
    open(classic_disabled);
    QVERIFY(classic_disabled.findChild<QFrame*>("frameCoinJoin")->isHidden()); // As before: never shown.
    QVERIFY(classic_disabled.findChild<QWidget*>("coinJoinRow")->isHidden());
    // The other way: a classic card that stood when the backups failed keeps
    // standing, through Abyss (behind the row there) and back.
    nWalletBackups = backups;
    OverviewPage stood;
    open(stood);
    auto* stood_card = stood.findChild<QFrame*>("frameCoinJoin");
    auto* stood_row = stood.findChild<QWidget*>("coinJoinRow");
    QVERIFY(stood_card->isVisible());
    // Nothing is mixed: these rows are hidden, and stay so.
    const auto rows_hidden = [&stood] {
        return stood.findChild<QWidget*>("labelAmountRounds")->isHidden() && stood.findChild<QWidget*>("coinJoinProgress")->isHidden() &&
               stood.findChild<QWidget*>("labelSubmittedDenom")->isHidden();
    };
    QVERIFY(rows_hidden());
    nWalletBackups = 0;
    stood.coinJoinStatus(true); Settle();
    QVERIFY(stood_card->isVisible());
    QVERIFY(!stood_card->isEnabled());
    Theme("Abyss"); Settle();
    QVERIFY(stood_card->isHidden());
    QVERIFY(stood_row->isVisible());
    Theme("Light"); Settle();
    QVERIFY(stood_card->isVisible());
    QVERIFY(stood_row->isHidden());
    QVERIFY(rows_hidden());
}

void AbyssTests::coinJoinButtonFollows()
{
    // The button says what a click on it does, whoever has started or stopped
    // the mixing: before, it said Stop only after a click on it, and Start
    // beside a mixing that a command or -coinjoinautostart had started.
    const auto restore_backups = interfaces::MakeHandler([backups = nWalletBackups.load()] { nWalletBackups = backups; });
    nWalletBackups = 10;
    RestoreAppearance restore;
    for (const char* theme : {"Abyss", "Light"}) {
        Theme(theme);
        WalletFixture fixture(m_node, /*dummy_database=*/true);
        fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
        OverviewPage page;
        page.setClientModel(fixture.client.get());
        page.setWalletModel(fixture.model.get());
        page.show(); Settle();
        auto* button = page.findChild<QPushButton*>("toggleCoinJoin");
        QVERIFY(button);
        auto& manager = *fixture.chain.m_node.cj_ctx->walletman;
        const auto start = [&manager] { manager.DoForClient("", [](CCoinJoinClientManager& client) { client.StartMixing(); }); };
        const auto stop = [&manager] { manager.DoForClient("", [](CCoinJoinClientManager& client) { client.StopMixing(); }); };
        QCOMPARE(button->text(), QString("Start CoinJoin"));
        // By itself, also while the node is not synced
        QVERIFY(!fixture.client->masternodeSync().isBlockchainSynced());
        start();
        QTRY_COMPARE_WITH_TIMEOUT(button->text(), QString("Stop CoinJoin"), 3000);
        stop();
        QTRY_COMPARE_WITH_TIMEOUT(button->text(), QString("Start CoinJoin"), 3000);
        // Without backups the card is turned off, and the button says that.
        nWalletBackups = 0;
        page.coinJoinStatus(true);
        QCOMPARE(button->text(), QString("(Disabled)"));
        QMetaObject::invokeMethod(&page, "updateCoinJoinButton");
        QCOMPARE(button->text(), QString("(Disabled)"));
        nWalletBackups = 10;
    }
}

void AbyssTests::releaseWarningShown()
{
    // A release signal of the project, "this version was withdrawn" for one: the node's warning is on the Overview as soon
    // as it is set, in every theme, and goes when it is taken back. Before the change it was never there.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    CBlockIndex tip;
    const auto take_back = interfaces::MakeHandler([] { SetReleaseWarning({}, nullptr); });
    for (const char* theme : {"Abyss", "Light"}) {
        Theme(theme);
        OverviewPage page;
        page.setClientModel(fixture.client.get());
        page.setWalletModel(fixture.model.get());
        page.show(); Settle();
        auto* line = page.findChild<QLabel*>("labelAlerts");
        QVERIFY(line);
        const QString before = line->text();
        SetReleaseWarning(Untranslated("this version was withdrawn"), &tip);
        uiInterface.NotifyAlertChanged();
        Settle();
        QVERIFY2(line->isVisible() && line->text().contains("this version was withdrawn"), qPrintable(line->text()));
        SetReleaseWarning({}, nullptr);
        uiInterface.NotifyAlertChanged();
        Settle();
        QCOMPARE(line->text(), before);
        QCOMPARE(line->isVisible(), !before.isEmpty());
    }
}

void AbyssTests::coinJoinCardAfterUnlock()
{
    // A wallet that is locked when its automatic backup is made turns the
    // backups off, and the card with them. Its unlock turns them on again:
    // the card follows. Before, it stayed off until the next start.
    const auto restore_backups = interfaces::MakeHandler([backups = nWalletBackups.load()] { nWalletBackups = backups; });
    nWalletBackups = 10;
    RestoreAppearance restore;
    for (const char* theme : {"Abyss", "Light"}) {
        Theme(theme);
        WalletFixture fixture(m_node, /*dummy_database=*/true);
        NodeContext& node = fixture.chain.m_node;
        QVERIFY(node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
        if (!fixture.client->masternodeSync().isBlockchainSynced()) node.mn_sync->SwitchToNextAsset();
        fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
        const SecureString passphrase{"coinjoin-test-passphrase"};
        QVERIFY(fixture.wallet->EncryptWallet(passphrase));
        QVERIFY(fixture.wallet->IsLocked());
        const auto open = [&fixture](OverviewPage& page) {
            page.setClientModel(fixture.client.get());
            page.setWalletModel(fixture.model.get());
            page.show(); Settle();
        };
        const auto off = [](OverviewPage& page) {
            return !page.findChild<QFrame*>("frameCoinJoin")->isEnabled() && page.findChild<QPushButton*>("toggleCoinJoin")->text() == "(Disabled)";
        };
        const auto on = [](OverviewPage& page) {
            return page.findChild<QFrame*>("frameCoinJoin")->isEnabled() && page.findChild<QPushButton*>("toggleCoinJoin")->text() == "Start CoinJoin";
        };
        OverviewPage before;
        open(before);
        QVERIFY(on(before));
        nWalletBackups = -2;
        before.coinJoinStatus(true);
        QVERIFY(off(before));
        QVERIFY(fixture.wallet->Unlock(passphrase));
        QVERIFY(nWalletBackups > 0);
        fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
        QTRY_VERIFY_WITH_TIMEOUT(on(before), 3000); // by itself
        // A backup that failed is not mended by an unlock.
        nWalletBackups = -1;
        before.coinJoinStatus(true);
        QVERIFY(off(before));
        QVERIFY(fixture.wallet->Lock() && fixture.wallet->Unlock(passphrase));
        QCOMPARE(nWalletBackups.load(), -1);
        before.coinJoinStatus(true);
        QVERIFY(off(before));
        nWalletBackups = 10;
    }
}

void AbyssTests::coinJoinDfcnScaleShown()
{
    // CJ4 (freeze list F05): the wallet takes coins of the three DFCN-scale
    // amounts as CoinJoin coins. The mixed balance that the Overview and the
    // CoinJoin Send page show counts the fully mixed ones too, the mixing
    // progress all that are mixed or will be, and a CoinJoin send's coin
    // control knows all eight amounts and lists them among its coins; a normal
    // send's keeps the five of v23.0.0. All themes.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    QVERIFY(fixture.client->coinJoinOptions().isEnabled());
    const CAmount old_mixed = 5 * COIN;
    const CAmount dfcn_mixed = (100 * COIN) + 100000; // 100.001 DFCN
    QVERIFY(fixture.client->coinJoinOptions().isKnownDenomination(dfcn_mixed));
    QVERIFY(!fixture.client->coinJoinOptions().isDenominated(dfcn_mixed));

    // The Overview: the mixed label reads the sum, as a page given the sum as
    // its mixed balance does; mixed DFCN-scale coins alone open the Abyss card.
    const auto overview_mixed = [&](CAmount anonymized, CAmount dfcn_scale, bool* card_shown) {
        OverviewPage page;
        page.setClientModel(fixture.client.get());
        page.setWalletModel(fixture.model.get());
        page.resize(1280, 850);
        page.show(); Settle();
        page.coinJoinStatus(true); Settle();
        interfaces::WalletBalances balances;
        balances.anonymized_balance = anonymized;
        balances.dfcn_scale_anonymized_balance = dfcn_scale;
        page.setBalance(balances); Settle();
        if (card_shown) *card_shown = page.findChild<QFrame*>("frameCoinJoin")->isVisible();
        return page.findChild<QLabel*>("labelAnonymized")->text();
    };
    bool card_shown{false};
    const QString both = overview_mixed(old_mixed, dfcn_mixed, nullptr);
    QCOMPARE(both, overview_mixed(old_mixed + dfcn_mixed, 0, nullptr));
    QVERIFY2(both != overview_mixed(old_mixed, 0, nullptr), qPrintable(both));
    overview_mixed(0, dfcn_mixed, &card_shown);
    QVERIFY(card_shown);

    // The CoinJoin Send page's balance: the fully mixed coins of all eight
    // amounts, which its "use available balance" spends (getAvailableBalance).
    const int unit = fixture.model->getOptionsModel()->getDisplayUnit();
    for (const char* theme : {"Abyss", "Light"}) {
        Theme(theme); Settle();
        SendCoinsDialog coinjoin(true);
        coinjoin.setModel(fixture.model.get());
        interfaces::WalletBalances balances;
        balances.balance = 2000 * COIN;
        balances.anonymized_balance = old_mixed;
        balances.dfcn_scale_anonymized_balance = dfcn_mixed;
        coinjoin.setBalance(balances); Settle();
        const QString sum = BitcoinUnits::formatWithUnit(unit, old_mixed + dfcn_mixed);
        // The CoinJoin Send page keeps the classic form in every theme (the
        // Abyss payment summary belongs to the normal Send page), so this
        // label is the one on show, in Abyss too (Astra r1, R3).
        auto* balance = coinjoin.findChild<QLabel*>("labelBalance");
        QVERIFY2(balance && !balance->isHidden() && !coinjoin.m_summary_balance, theme);
        QCOMPARE(balance->text(), sum);
    }

    // Coin control: confirmed coins of the wallet, ten blocks deep (the inputs
    // made up; nothing is broadcast): an ordinary amount, an old denomination
    // and a DFCN-scale one, none of them mixed, and a fully mixed DFCN-scale one.
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
    QVERIFY(tip && tip->nHeight > 20);
    {
        LOCK(fixture.wallet->cs_wallet);
        fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
    QVERIFY(deep);
    const auto coin = [&](CAmount amount, uint8_t seed) {
        CMutableTransaction fund;
        uint256 prevout;
        *prevout.begin() = seed;
        fund.vin.emplace_back(COutPoint(prevout, 0));
        fund.vout.emplace_back(amount, GetScriptForDestination(DecodeDestination(own.toStdString())));
        const CTransactionRef tx = MakeTransactionRef(std::move(fund));
        return fixture.wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)) ?
               QString::fromStdString(tx->GetHash().ToString()) : QString();
    };
    const QString ordinary = coin(10 * COIN, 1);
    const QString old_denomination = coin((10 * COIN) + 10000, 2); // 10.0001 DFCN
    const QString dfcn_scale = coin(dfcn_mixed, 3);
    QVERIFY(!ordinary.isEmpty() && !old_denomination.isEmpty() && !dfcn_scale.isEmpty());
    const COutPoint dfcn_outpoint(uint256S(dfcn_scale.toStdString()), 0);
    // The fully mixed one: mixes in a row from a coin of its own, each as the
    // wallet counts a round of a DFCN-scale coin (an own and a foreign input,
    // the own one with a signature of SIGHASH_ALL | SIGHASH_ANYONECANPAY, paid
    // to a new own and a foreign address, in BIP69 order), until the wallet
    // calls the coin fully mixed.
    uint8_t foreign{16};
    const auto mix = [&](const COutPoint& from, CAmount amount) {
        const QString to = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
        if (to.isEmpty()) return COutPoint();
        const CScript to_script = GetScriptForDestination(DecodeDestination(to.toStdString()));
        uint256 other;
        *other.begin() = ++foreign;
        CMutableTransaction mtx;
        mtx.vin.emplace_back(from);
        mtx.vin.emplace_back(COutPoint(other, 0));
        mtx.vout.emplace_back(amount, to_script);
        mtx.vout.emplace_back(amount, GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, foreign)))));
        std::sort(mtx.vin.begin(), mtx.vin.end(), CompareInputBIP69());
        std::sort(mtx.vout.begin(), mtx.vout.end(), CompareOutputBIP69());
        for (CTxIn& in : mtx.vin) {
            if (in.prevout == from) {
                in.scriptSig = CScript() << std::vector<unsigned char>(71, static_cast<unsigned char>(SIGHASH_ALL | SIGHASH_ANYONECANPAY))
                                         << std::vector<unsigned char>(33, static_cast<unsigned char>(2));
            }
        }
        const CTransactionRef tx = MakeTransactionRef(mtx);
        if (!fixture.wallet->AddToWallet(tx, CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1))) return COutPoint();
        return COutPoint(tx->GetHash(), tx->vout[0].scriptPubKey == to_script ? 0 : 1);
    };
    const auto mixed_coin = [&](CAmount amount, uint8_t seed) {
        const QString from = coin(amount, seed);
        if (from.isEmpty()) return COutPoint();
        COutPoint outpoint(uint256S(from.toStdString()), 0);
        for (int round = 0; round < 20 && !outpoint.IsNull() && !fixture.model->isFullyMixed(outpoint); ++round) {
            outpoint = mix(outpoint, amount);
        }
        return outpoint;
    };
    const COutPoint mixed_outpoint = mixed_coin(dfcn_mixed, 4);
    QVERIFY(!mixed_outpoint.IsNull() && fixture.model->isFullyMixed(mixed_outpoint));
    QVERIFY(!fixture.model->isFullyMixed(dfcn_outpoint));

    // The mixing progress counts the DFCN-scale coins beside the target: the
    // mixed one, and the other as long as the user has not locked it. Before,
    // it counted neither.
    {
        struct RestoreTarget {
            interfaces::Node& node;
            const int amount;
            ~RestoreTarget() { node.coinJoinOptions().setAmount(amount); }
        } restore_target{m_node, m_node.coinJoinOptions().getAmount()};
        m_node.coinJoinOptions().setAmount(1000); // more than the wallet has in ordinary and small coins
        QVERIFY(fixture.chain.m_node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
        if (!fixture.client->masternodeSync().isBlockchainSynced()) fixture.chain.m_node.mn_sync->SwitchToNextAsset();
        OverviewPage page;
        page.setClientModel(fixture.client.get());
        page.setWalletModel(fixture.model.get());
        Q_EMIT fixture.options->AdvancedCJUIChanged(true);
        auto* progress = page.findChild<QProgressBar*>("coinJoinProgress");
        QVERIFY(progress);
        const CAmount small{(10 * COIN) + 10000}, small_all{small + 10 * COIN}; // the denomination, and the ordinary coin with it
        const float rounds = m_node.coinJoinOptions().getRounds();
        for (const bool locked : {false, true}) {
            {
                LOCK(fixture.wallet->cs_wallet);
                if (locked) QVERIFY(fixture.wallet->LockCoin(dfcn_outpoint));
            }
            page.setBalance(fixture.model->wallet().getBalances()); Settle();
            const float all = small_all + (locked ? 1 : 2) * dfcn_mixed;
            const float denominated = (all - 10 * COIN) / all, mixed_part = dfcn_mixed / all;
            const float expected = 100 * (denominated + rounds * mixed_part + 2 * mixed_part) / (1 + rounds + 2);
            QVERIFY2(std::abs(progress->value() - expected) <= 1, qPrintable(QString("%1, not %2").arg(progress->value()).arg(expected)));
        }
        // Nothing for the target: the user has locked the ordinary and the small coin. The DFCN-scale coins alone count.
        const COutPoint ordinary_outpoint(uint256S(ordinary.toStdString()), 0), small_outpoint(uint256S(old_denomination.toStdString()), 0);
        {
            LOCK(fixture.wallet->cs_wallet);
            QVERIFY(fixture.wallet->UnlockCoin(dfcn_outpoint));
            QVERIFY(fixture.wallet->LockCoin(ordinary_outpoint) && fixture.wallet->LockCoin(small_outpoint));
        }
        page.setBalance(fixture.model->wallet().getBalances()); Settle();
        const float alone = 100 * (1 + (rounds + 2) / 2) / (1 + rounds + 2);
        QVERIFY2(std::abs(progress->value() - alone) <= 1, qPrintable(QString("%1, not %2").arg(progress->value()).arg(alone)));
        // The average is over all three coins, one of them mixed, with one decimal.
        QVERIFY2(progress->toolTip().contains(QString::number(rounds / 3, 'f', 1)), qPrintable(progress->toolTip()));
        LOCK(fixture.wallet->cs_wallet);
        QVERIFY(fixture.wallet->UnlockCoin(ordinary_outpoint) && fixture.wallet->UnlockCoin(small_outpoint));
    }

    // The shown mixed balance follows the CoinJoin switch and the number of
    // rounds, without a new block or transaction; before the change it stayed.
    // A change of the display unit shows the same balance, not a newer one.
    {
        SendCoinsDialog coinjoin(true);
        coinjoin.setModel(fixture.model.get());
        const auto shows = [&](CAmount amount) {
            return coinjoin.findChild<QLabel*>("labelBalance")->text() == BitcoinUnits::formatWithUnit(fixture.options->getDisplayUnit(), amount);
        };
        const auto poll = [&] {
            Settle();
            return QMetaObject::invokeMethod(fixture.model.get(), "pollBalanceChanged", Qt::DirectConnection);
        };
        QVERIFY(poll());
        QVERIFY(shows(dfcn_mixed));
        auto& options = fixture.client->coinJoinOptions();
        options.setEnabled(false);
        const int next_unit{unit == BitcoinUnits::mDASH ? int{BitcoinUnits::DASH} : int{BitcoinUnits::mDASH}};
        fixture.options->setDisplayUnit(next_unit);
        const bool other_unit = fixture.options->getDisplayUnit() != unit && shows(dfcn_mixed);
        fixture.options->setDisplayUnit(unit);
        const bool kept = other_unit && shows(dfcn_mixed);
        fixture.options->emitCoinJoinEnabledChanged();
        const bool off = poll() && shows(0);
        options.setEnabled(true);
        fixture.options->emitCoinJoinEnabledChanged();
        const bool on = poll() && shows(dfcn_mixed);
        const int rounds = options.getRounds();
        options.setRounds(16); // more than the coin has
        Q_EMIT fixture.options->coinJoinRoundsChanged();
        const bool more = poll() && shows(0);
        options.setRounds(rounds);
        fixture.wallet->MarkDirty(); // all that setcoinjoinrounds does after it set the number
        const bool fewer = poll() && shows(dfcn_mixed);
        QVERIFY(kept && off && on);
        QVERIFY(more && fewer);
    }

    const QString mixed = QString::fromStdString(mixed_outpoint.hash.GetHex());
    // The coins a dialog lists: each output row keeps its transaction's hash
    // (the address column's first user role, as the dialog's own lock reads it).
    const auto listed = [](CoinControlDialog& dialog) {
        QSet<QString> hashes;
        auto* tree = dialog.findChild<QTreeWidget*>("treeWidget");
        if (tree == nullptr) return hashes;
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            const QString hash = (*it)->data(3, Qt::UserRole).toString();
            if (hash.length() == 64) hashes.insert(hash);
        }
        return hashes;
    };
    const auto row = [](CoinControlDialog& dialog, const QString& hash) -> QTreeWidgetItem* {
        auto* tree = dialog.findChild<QTreeWidget*>("treeWidget");
        if (tree == nullptr) return nullptr;
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            if ((*it)->data(3, Qt::UserRole).toString() == hash) return *it;
        }
        return nullptr;
    };
    // A row's context menu, opened as a right click on the row opens it: the
    // entry of that text is chosen if it is enabled; the menu closes either way.
    const auto choose = [](CoinControlDialog& dialog, QTreeWidgetItem* item, const QString& entry) {
        auto* tree = dialog.findChild<QTreeWidget*>("treeWidget");
        bool chosen{false};
        QTimer opened;
        opened.setInterval(10);
        QObject::connect(&opened, &QTimer::timeout, &dialog, [&] {
            for (QMenu* menu : dialog.findChildren<QMenu*>()) {
                if (!menu->isVisible()) continue;
                opened.stop();
                for (QAction* action : menu->actions()) {
                    if (action->text() == entry && action->isEnabled()) {
                        action->trigger();
                        chosen = true;
                    }
                }
                menu->close();
            }
        });
        opened.start();
        tree->scrollToItem(item);
        Q_EMIT tree->customContextMenuRequested(tree->visualItemRect(item).center());
        opened.stop();
        return chosen;
    };
    const auto names = [](const QSet<QString>& hashes) { return QStringList(hashes.values()).join(", "); };
    for (const char* theme : {"Abyss", "Light"}) {
        Theme(theme); Settle();
        // A normal send, as v23.0.0: the five old amounts hidden by default,
        // the DFCN-scale coins listed (Astra r4, R1). Opened with nothing
        // selected, the coin is there; checked by hand, it is selected and
        // listed when the dialog opens again (r5, R11).
        CCoinControl normal;
        for (int opened = 1; opened <= 2; ++opened) {
            CoinControlDialog normal_dialog(normal, fixture.model.get());
            const QSet<QString> normal_listed = listed(normal_dialog);
            QVERIFY2(normal_listed.contains(ordinary) && !normal_listed.contains(old_denomination) && normal_listed.contains(dfcn_scale) &&
                         normal_listed.contains(mixed) && normal.IsSelected(dfcn_outpoint) == (opened == 2),
                     qPrintable(QString("%1, opened %2 time(s): normal send lists %3; the DFCN-scale coin selected: %4")
                                    .arg(theme).arg(opened).arg(names(normal_listed)).arg(normal.IsSelected(dfcn_outpoint))));
            if (opened == 1) {
                QTreeWidgetItem* item = row(normal_dialog, dfcn_scale);
                QVERIFY(item && !item->isDisabled());
                item->setCheckState(0, Qt::Checked);
                QVERIFY(normal.IsSelected(dfcn_outpoint));
            }
        }

        // A CoinJoin send; the unmixed DFCN-scale coin is locked before the
        // dialog lists it (r5, R1). The first view lists the coins the send
        // can spend: here the fully mixed DFCN-scale coin alone.
        CCoinControl mixing;
        mixing.UseCoinJoin(true);
        QVERIFY(fixture.model->wallet().lockCoin(dfcn_outpoint, /*write_to_db=*/false));
        CoinControlDialog mixing_dialog(mixing, fixture.model.get());
        mixing_dialog.show(); Settle();
        const QSet<QString> spendable_listed = listed(mixing_dialog);
        QVERIFY2(spendable_listed == QSet<QString>{mixed},
                 qPrintable(QString("%1: CoinJoin send lists as spendable %2").arg(theme, names(spendable_listed))));
        QTreeWidgetItem* spendable = row(mixing_dialog, mixed);
        QVERIFY(spendable && !spendable->isDisabled());
        spendable->setCheckState(0, Qt::Checked);
        QVERIFY(mixing.IsSelected(mixed_outpoint));
        // All its coins shown: the old denomination and both DFCN-scale coins,
        // not the ordinary one; the selected coin stays listed and selected.
        auto* hide = mixing_dialog.findChild<QPushButton*>("hideButton");
        QVERIFY(hide && !hide->isHidden()); // CoinJoin is on: the button is there
        hide->click(); Settle();
        const QSet<QString> mixing_listed = listed(mixing_dialog);
        QVERIFY2(!mixing_listed.contains(ordinary) && mixing_listed.contains(old_denomination) && mixing_listed.contains(dfcn_scale) &&
                     mixing_listed.contains(mixed) && mixing.IsSelected(mixed_outpoint),
                 qPrintable(QString("%1: CoinJoin send lists %2; the fully mixed coin selected: %3")
                                .arg(theme, names(mixing_listed)).arg(mixing.IsSelected(mixed_outpoint))));
        // The unmixed coin's row is disabled, and stays so when its context
        // menu unlocks the coin: the send could not spend it (r5, R1).
        QTreeWidgetItem* unmixed = row(mixing_dialog, dfcn_scale);
        QVERIFY(unmixed && unmixed->isDisabled());
        QVERIFY(choose(mixing_dialog, unmixed, CoinControlDialog::tr("&Unlock unspent")));
        QVERIFY(!fixture.model->wallet().isLockedCoin(dfcn_outpoint));
        QVERIFY2(unmixed->isDisabled(), theme);
        // The fully mixed coin, locked and unlocked the same way, can be selected again.
        spendable = row(mixing_dialog, mixed);
        QVERIFY(spendable && !spendable->isDisabled() && spendable->checkState(0) == Qt::Checked);
        QVERIFY(choose(mixing_dialog, spendable, CoinControlDialog::tr("L&ock unspent")));
        QVERIFY(fixture.model->wallet().isLockedCoin(mixed_outpoint) && spendable->isDisabled() && !mixing.IsSelected(mixed_outpoint));
        QVERIFY(choose(mixing_dialog, spendable, CoinControlDialog::tr("&Unlock unspent")));
        QVERIFY2(!fixture.model->wallet().isLockedCoin(mixed_outpoint) && !spendable->isDisabled(), theme);
        // "Select all" then takes the coin the send can spend, and no other.
        auto* select_all = mixing_dialog.findChild<QPushButton*>("pushButtonSelectAll");
        QVERIFY(select_all);
        select_all->click(); Settle();
        std::vector<COutPoint> selected;
        mixing.ListSelected(selected);
        QVERIFY2(selected == std::vector<COutPoint>{mixed_outpoint},
                 qPrintable(QString("%1: \"select all\" of a CoinJoin send selects %2 coin(s)").arg(theme).arg(selected.size())));
    }

    // Three fully mixed coins of 10000.1 more, and one of 0.00100001 that is not mixed. The progress does not say 100%, though
    // a float cannot tell the two sums apart; without that coin it does.
    std::vector<COutPoint> mixed_coins{mixed_outpoint};
    for (const uint8_t seed : {5, 6, 7}) {
        const COutPoint outpoint = mixed_coin((10000 * COIN) + 10000000, seed);
        QVERIFY(!outpoint.IsNull() && fixture.model->isFullyMixed(outpoint));
        mixed_coins.push_back(outpoint);
    }
    const QString smallest = coin(100001, 8);
    QVERIFY(!smallest.isEmpty());
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    Q_EMIT fixture.options->AdvancedCJUIChanged(true);
    auto* progress = page.findChild<QProgressBar*>("coinJoinProgress");
    QVERIFY(progress);
    const auto lock = [&](const QString& hash) {
        LOCK(fixture.wallet->cs_wallet);
        return fixture.wallet->LockCoin(COutPoint(uint256S(hash.toStdString()), 0));
    };
    QVERIFY(lock(ordinary) && lock(old_denomination) && lock(dfcn_scale));
    // The bar, and in its help the line of the whole and that of the fully mixed coins
    const auto says = [&](int value, const QString& overall, const QString& mixed_percent) {
        page.setBalance(fixture.model->wallet().getBalances()); Settle();
        const QString help = progress->toolTip();
        QVERIFY2(progress->value() == value && help.contains("Overall progress: " + overall + "%") && help.contains("Mixed: " + mixed_percent + "%"),
                 qPrintable(QString("%1: %2").arg(progress->value()).arg(help)));
    };
    says(99, "99.99", "99.99");
    QVERIFY(lock(smallest));
    says(100, "100", "100");

    // At 16 rounds, the coins so far left out: one of 100.001 that is fully mixed, and two of 0.0100001 that are not. The three
    // parts, rounded, add up to 99.99999, which the help would round up as well.
    struct RestoreRounds {
        interfaces::Node& node;
        const int rounds;
        ~RestoreRounds() { node.coinJoinOptions().setRounds(rounds); }
    } restore_rounds{m_node, m_node.coinJoinOptions().getRounds()};
    m_node.coinJoinOptions().setRounds(16);
    {
        LOCK(fixture.wallet->cs_wallet);
        for (const COutPoint& outpoint : mixed_coins) QVERIFY(fixture.wallet->LockCoin(outpoint));
    }
    const COutPoint sixteen = mixed_coin(dfcn_mixed, 9);
    QVERIFY(!sixteen.IsNull() && fixture.model->isFullyMixed(sixteen));
    for (const COutPoint& outpoint : mixed_coins) QVERIFY(!fixture.model->isFullyMixed(outpoint));
    QVERIFY(!coin(1000010, 10).isEmpty() && !coin(1000010, 11).isEmpty());
    says(99, "99.99", "99.98");
}

void AbyssTests::balanceBlankLine()
{
    // Under the total, a line that says nothing and keeps its height: the other
    // pages were fitted to the Overview's height with it. Not in discreet mode,
    // nor for a wallet without keys, nor in a classic theme.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    OverviewPage page;
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    page.show(); Settle();
    auto* line = page.findChild<QLabel*>("balanceBlankLine");
    auto* total = page.findChild<QLabel*>("labelTotal");
    QVERIFY(line && total);
    interfaces::WalletBalances balances;
    page.setBalance(balances); Settle();
    QVERIFY(line->isVisible());
    QVERIFY(line->text().trimmed().isEmpty() && line->toolTip().isEmpty());
    QVERIFY(line->height() >= QFontMetrics(line->font()).height());
    QVERIFY(OnPage(page, line).top() >= OnPage(page, total).bottom());
    // It takes the column's width and never sets it.
    QCOMPARE(line->minimumWidth(), 0);
    QCOMPARE(line->sizePolicy().horizontalPolicy(), QSizePolicy::Ignored);
    page.setPrivacy(true); Settle();
    QVERIFY(line->isHidden());
    page.setPrivacy(false); Settle();
    QVERIFY(line->isVisible());
    fixture.wallet->SetWalletFlag(WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    page.setBalance(balances); Settle();
    QVERIFY(line->isHidden());
    fixture.wallet->UnsetWalletFlag(WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    page.setBalance(balances); Settle();
    QVERIFY(line->isVisible());
    Theme("Light"); Settle();
    QVERIFY(line->isHidden());
    Theme("Abyss"); Settle();
    QVERIFY(line->isVisible());
}

void AbyssTests::stakingWindow()
{
    // The window's staking tick feeds the card: the node's part from the
    // thread's flags, the wallet's part from its own switch and lock; the
    // card's button works the real switch.
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    const std::string name = fixture.wallet->GetName();
    const bool minter_before = fMinterRunning;
    const bool try_before = fTryToSync;
    const bool staking_before = fIsStaking;
    const auto restore_flags = interfaces::MakeHandler([&] {
        if (IsWalletStaking(name)) ToggleWalletStaking(name);
        fMinterRunning = minter_before;
        fTryToSync = try_before;
        fIsStaking = staking_before;
        fixture.wallet->m_is_staking = NOT_STAKING;
    });
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.resize(1280, 850);
    window.show(); Settle();
    window.addWallet(fixture.model.get()); Settle();
    auto* page = window.findChild<OverviewPage*>();
    QVERIFY(page);
    auto* button = page->findChild<QPushButton*>("stakingButton");
    QVERIFY(button);
    // No thread in this process: the card says so and offers nothing.
    fMinterRunning = false;
    window.setStakingStatus(); Settle();
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Disabled);
    QVERIFY(button->isHidden());
    // With the thread: the node's own gates are the card's. This node never
    // finishes the masternode sync, so the card waits -- whatever the
    // thread's fTryToSync flag happens to say, which is not a state.
    fMinterRunning = true;
    window.setStakingStatus(); Settle();
    QCOMPARE(page->stakingStatus().configured, gArgs.GetBoolArg("-staking", DEFAULT_STAKING));
    QVERIFY(!m_node.masternodeSync().isSynced());
    QVERIFY(page->stakingStatus().syncing);
    fTryToSync = !try_before;
    window.setStakingStatus(); Settle();
    QVERIFY(page->stakingStatus().syncing);
    fTryToSync = try_before;
    QVERIFY(!page->stakingStatus().locked);
    QVERIFY(!page->stakingStatus().keyless);
    QVERIFY(!page->stakingStatus().enabled); // Not in the staking registry yet.
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
    // Register the wallet as the node does at start, then work the switch from the card.
    MultiwalletInitialize();
    QVERIFY(!IsWalletStaking(name));
    window.setStakingStatus(); Settle();
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
    QCOMPARE(button->text(), QString("Start staking"));
    button->click(); Settle();
    QVERIFY(IsWalletStaking(name));
    QVERIFY(page->stakingStatus().enabled); // At once, not at the next tick.
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Syncing);
    QCOMPARE(button->text(), QString("Pause staking"));
    // A stale "staking" word from the thread does not outrank the node's gates.
    fixture.wallet->m_is_staking = IS_STAKING;
    window.setStakingStatus(); Settle();
    QCOMPARE(page->stakingStatus().wallet_state, int(IS_STAKING));
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Syncing);
    // The status bar's icon shows staking while the thread searches and a wallet stakes, and not for a wallet that was
    // locked, ran out of balance or has no coin that can stake since: the thread's flag stays set then. In every theme.
    auto* icon = window.findChild<QLabel*>("labelStakingIcon");
    QVERIFY(icon);
    fTryToSync = false;
    for (const char* theme : {"Light", "Dark", "Abyss"}) {
        Theme(theme); Settle();
        for (const int reason : {NOT_STAKING_LOCKED, NOT_STAKING_BALANCE, NOT_STAKING_DEPTH}) {
            fIsStaking = true;
            fixture.wallet->m_is_staking = IS_STAKING;
            window.setStakingStatus();
            QCOMPARE(icon->toolTip(), QString("Staking on 1 wallet(s)")); // As written: no language is loaded.
            fixture.wallet->m_is_staking = reason;
            window.setStakingStatus();
            const bool shown_as_inactive{icon->toolTip() == QString("Staking is inactive")};
            QVERIFY(shown_as_inactive);
        }
        // Nor while the thread does not search (no block template, for one) or does not run, whatever it said of the
        // wallet last
        fixture.wallet->m_is_staking = IS_STAKING;
        fIsStaking = false;
        window.setStakingStatus();
        QCOMPARE(icon->toolTip(), QString("Staking is inactive"));
        fIsStaking = true;
        fMinterRunning = false;
        window.setStakingStatus();
        QCOMPARE(icon->toolTip(), QString("Staking is inactive"));
        fMinterRunning = true;
        if (qstrcmp(theme, "Abyss") == 0) continue;
        // F369: in Light and Dark each state has its own glyph (the pictures told the states apart by their colour
        // only), at 3:1 or more on the bar.
        const bool dark = qstrcmp(theme, "Dark") == 0;
        struct Shown { const char* glyph; bool searching, trying; QColor tint; };
        for (const Shown& shown : {
                 Shown{"leaf", true, false, dark ? QColor(83, 189, 92) : GUIUtil::getThemedQColor(GUIUtil::ThemedColor::GREEN)},
                 Shown{"clock-pause", false, true, GUIUtil::getThemedQColor(dark ? GUIUtil::ThemedColor::ORANGE : GUIUtil::ThemedColor::RED)},
                 Shown{"leaf-off", false, false, GUIUtil::getThemedQColor(GUIUtil::ThemedColor::UNCONFIRMED)}}) {
            fIsStaking = shown.searching;
            fTryToSync = shown.trying;
            window.setStakingStatus(); Settle();
            const QString what = QString("%1 %2").arg(theme, shown.glyph);
            const QPixmap expected = GUIUtil::getTintedSvgPixmap(QString(":/icons/tabler/%1.svg").arg(shown.glyph), QSize(STATUSBAR_ICONSIZE, STATUSBAR_ICONSIZE), shown.tint, icon->devicePixelRatioF());
            QVERIFY2(icon->pixmap(Qt::ReturnByValue).toImage() == expected.toImage(), qPrintable(what));
            const QImage bar = window.statusBar()->grab().toImage();
            const QColor ground = Ground(bar, Logical(bar));
            QVERIFY2(Contrast(shown.tint, ground) >= 3.0, qPrintable(QString("%1: %2 on %3").arg(what, shown.tint.name(), ground.name())));
        }
        fIsStaking = true;
        fTryToSync = false;
    }
    {
        // Under a translation the count takes the language's own words and plural form.
        class StakingWords : public QTranslator
        {
        public:
            using QTranslator::QTranslator;
            QString translate(const char* context, const char* source, const char* disambiguation, int n) const override
            {
                Q_UNUSED(disambiguation);
                if (qstrcmp(context, "BitcoinGUI") != 0 || qstrcmp(source, "Staking on %n wallet(s)") != 0) return QString();
                return n == 1 ? QString("Staking mit %n Wallet") : QString("Staking mit %n Wallets");
            }
            bool isEmpty() const override { return false; }
        } words;
        QVERIFY(QCoreApplication::installTranslator(&words));
        const auto restore_words = interfaces::MakeHandler([&words] { QCoreApplication::removeTranslator(&words); });
        fixture.wallet->m_is_staking = IS_STAKING;
        window.setStakingStatus();
        QCOMPARE(icon->toolTip(), QString("Staking mit 1 Wallet"));
    }
    window.setStakingStatus(); Settle();
    fTryToSync = try_before;
    fIsStaking = staking_before;
    fixture.wallet->m_is_staking = NOT_STAKING;
    button->click(); Settle();
    QVERIFY(!IsWalletStaking(name));
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
    // The button asks for the position it offered, not for a flip: the switch
    // moved under it (the menu, the RPC) and the card has not ticked yet.
    QCOMPARE(button->text(), QString("Start staking"));
    QVERIFY(ToggleWalletStaking(name)); // on, behind the card's back
    button->click(); Settle();           // the stale "Start staking"
    QVERIFY(IsWalletStaking(name));      // still on
    QCOMPARE(button->text(), QString("Pause staking"));
    QVERIFY(!ToggleWalletStaking(name)); // off, behind the card's back
    button->click(); Settle();           // the stale "Pause staking"
    QVERIFY(!IsWalletStaking(name));     // still off
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
    // The wallet's part follows the model's lock state: unencrypted is never locked.
    QCOMPARE(fixture.model->getEncryptionStatus(), WalletModel::Unencrypted);
    QVERIFY(!page->stakingStatus().locked);
    // A wallet without keys: the card says so, and the switch is not offered.
    fixture.wallet->SetWalletFlag(WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    window.setStakingStatus(); Settle();
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Unavailable);
    QVERIFY(button->isHidden());
    fixture.wallet->UnsetWalletFlag(WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    window.setStakingStatus(); Settle();
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
    // The lock's tooltips name staking in Abyss, whose card unlocks for it;
    // the classic themes keep their own text.
    auto* lock_icon = window.findChild<QLabel*>("labelWalletEncryptionIcon");
    auto* lock_button = window.findChild<QToolButton*>("walletLockButton");
    QVERIFY(lock_icon && lock_button);
    window.setEncryptionStatus(WalletModel::UnlockedForMixingOnly);
    QCOMPARE(lock_icon->toolTip(), QString("Wallet is <b>encrypted</b> and currently <b>unlocked</b> for mixing and staking only"));
    QCOMPARE(lock_button->toolTip(), QString("Wallet is <b>unlocked for mixing and staking only</b>. Click to lock it."));
    Theme("Light"); Settle();
    window.setEncryptionStatus(WalletModel::UnlockedForMixingOnly);
    QCOMPARE(lock_icon->toolTip(), QString("Wallet is <b>encrypted</b> and currently <b>unlocked</b> for mixing only"));
    QCOMPARE(lock_button->toolTip(), QString("Wallet is <b>unlocked for mixing only</b>. Click to lock it."));
    Theme("Abyss"); Settle();
    window.setEncryptionStatus(fixture.model->getEncryptionStatus());
    // The unlock dialog the card opens asks for the mixing-grade unlock under its own name.
    AskPassphraseDialog dialog(AskPassphraseDialog::UnlockStaking, nullptr);
    QCOMPARE(dialog.windowTitle(), QString("Unlock wallet for staking"));
    QVERIFY(dialog.findChild<QLabel*>("warningLabel")->text().contains("Sending stays locked"));
    QVERIFY(dialog.findChild<QLineEdit*>("passEdit2")->isHidden());
    QVERIFY(dialog.findChild<QLineEdit*>("passEdit3")->isHidden());
    // The tick reaches the card only while the window has its client model.
    // Without it -- before the node's start ends, and from the start of its
    // shutdown, which deletes the wallet models under the views -- the card
    // keeps its last state, and the tick asks the node nothing.
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
    detach->disconnect(); // setClientModel(nullptr), as the shutdown does first
    fMinterRunning = false;
    window.setStakingStatus(); Settle();
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
}

void AbyssTests::stakingSyncGates()
{
    // The card waits exactly where the thread does (pos/minter.cpp): the
    // peers and the initial download count on the main network only; the
    // proof-of-work end and the masternode data on every network.
    OverviewPage::StakingGates ready;
    ready.masternodes_synced = true;
    ready.peers = STAKING_MIN_PEERS_MAINNET;
    ready.height = 1000;
    ready.last_pow_block = 500;
    for (const bool mainnet : {false, true}) {
        const auto with = [&](const std::function<void(OverviewPage::StakingGates&)>& change) {
            OverviewPage::StakingGates gates = ready;
            gates.mainnet = mainnet;
            change(gates);
            return OverviewPage::stakingWaitsForSync(gates);
        };
        const char* net = mainnet ? "main" : "other";
        QVERIFY2(!with([](auto&) {}), net);
        QVERIFY2(with([](auto& g) { g.initial_download = true; }) == mainnet, net);
        QVERIFY2(with([](auto& g) { g.peers = STAKING_MIN_PEERS_MAINNET - 1; }) == mainnet, net);
        QVERIFY2(with([](auto& g) { g.peers = 0; }) == mainnet, net);
        QVERIFY2(with([](auto& g) { g.initial_download = true; g.peers = 0; }) == mainnet, net);
        QVERIFY2(with([](auto& g) { g.masternodes_synced = false; }), net);
        QVERIFY2(with([](auto& g) { g.height = g.last_pow_block - 1; }), net);
        QVERIFY2(!with([](auto& g) { g.height = g.last_pow_block; }), net); // The thread stakes from that height on.
        // A tip stamped ahead of the node's clock holds the thread on every network.
        QVERIFY2(with([](auto& g) { g.adjusted_time = 1000000; g.tip_time = 1000001; }), net);
        QVERIFY2(!with([](auto& g) { g.adjusted_time = 1000000; g.tip_time = 1000000; }), net);
    }
    // The thread's last word "staking" does not outrank that wait: after a tip
    // from the future, the card waits as the thread does, then stakes again.
    OverviewPage page;
    OverviewPage::StakingStatus status;
    status.enabled = true;
    status.wallet_state = IS_STAKING;
    OverviewPage::StakingGates ahead = ready;
    ahead.adjusted_time = 1000000;
    ahead.tip_time = ahead.adjusted_time + 30;
    status.syncing = OverviewPage::stakingWaitsForSync(ahead);
    page.setStakingStatus(status);
    QCOMPARE(page.stakingState(), OverviewPage::StakingState::Syncing);
    ahead.adjusted_time = ahead.tip_time;
    status.syncing = OverviewPage::stakingWaitsForSync(ahead);
    page.setStakingStatus(status);
    QCOMPARE(page.stakingState(), OverviewPage::StakingState::Staking);
    // Nor does it outrank the thread's own flag, which a pass that failed
    // before the search (no block template) drops.
    status.searching = false;
    page.setStakingStatus(status);
    QCOMPARE(page.stakingState(), OverviewPage::StakingState::Ready);
    QVERIFY(!page.findChild<QLabel*>("stakingDetail")->text().contains("A reward comes"));
}

void AbyssTests::stakingUnlockFlow()
{
    // The banner's unlock on an encrypted wallet, through the real dialog:
    // cancelled, nothing moves; the wrong passphrase, nothing moves; the right
    // one unlocks for mixing and staking only -- the wallet stakes and still
    // refuses to send -- and switches staking on; done again with the switch
    // already on, the switch stays on and nothing is said. The card offers no
    // second button for it.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node, /*dummy_database=*/true);
    const std::string name = fixture.wallet->GetName();
    const SecureString passphrase("staking-trial");
    QVERIFY(fixture.wallet->EncryptWallet(passphrase));
    QCOMPARE(fixture.model->getEncryptionStatus(), WalletModel::Locked);
    MultiwalletInitialize();
    const bool minter_before = fMinterRunning;
    const auto cleanup = interfaces::MakeHandler([&] {
        if (IsWalletStaking(name)) ToggleWalletStaking(name);
        fMinterRunning = minter_before;
    });
    WalletView view(nullptr);
    view.setClientModel(fixture.client.get());
    view.setWalletModel(fixture.model.get());
    view.resize(1280, 850);
    view.show(); Settle();
    auto* page = view.findChild<OverviewPage*>();
    QVERIFY(page);
    OverviewPage::StakingStatus node; // the thread up, the chain in
    view.setStakingStatus(node); Settle();
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Locked);
    auto* button = page->findChild<QPushButton*>("stakingButton");
    auto* banner = page->findChild<QFrame*>("stakingBanner");
    auto* banner_button = page->findChild<QPushButton*>("stakingBannerUnlock");
    QVERIFY(button && banner && banner_button);
    QVERIFY(banner->isVisible());
    QVERIFY(button->isHidden());
    QSignalSpy messages(&view, &WalletView::message);
    // The dialog the button opens is answered from the event loop, as the
    // send confirmation is in wallettests. Two timers, because a timer does
    // not fire again while its own slot is still running: the answerer types
    // and accepts (a failed unlock then runs its message box from inside that
    // slot), the closer closes any message box and then cancels a dialog that
    // was answered and stayed open for another try. No step can leave a modal
    // window waiting, so a failure is a failed check, never a hang.
    std::optional<std::pair<QString, bool>> pending;
    bool answered = false;
    QStringList seen_titles, seen_boxes;
    QTimer answerer;
    answerer.setInterval(20);
    QObject::connect(&answerer, &QTimer::timeout, [&] {
        if (!pending) return;
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            auto* dialog = qobject_cast<AskPassphraseDialog*>(widget);
            if (dialog == nullptr || !dialog->isVisible()) continue;
            const auto [text, accept] = *pending;
            pending.reset();
            answered = true;
            seen_titles << dialog->windowTitle();
            dialog->findChild<QLineEdit*>("passEdit1")->setText(text);
            if (accept) dialog->accept(); else dialog->reject();
            return;
        }
    });
    QTimer closer;
    closer.setInterval(20);
    QObject::connect(&closer, &QTimer::timeout, [&] {
        bool box_open = false;
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            auto* box = qobject_cast<QMessageBox*>(widget);
            if (box == nullptr || !box->isVisible()) continue;
            seen_boxes << box->windowTitle();
            box->close();
            box_open = true;
        }
        if (box_open || !answered) return;
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            auto* dialog = qobject_cast<AskPassphraseDialog*>(widget);
            if (dialog != nullptr && dialog->isVisible()) dialog->reject();
        }
    });
    answerer.start();
    closer.start();
    const auto step = [&](const QString& text, bool accept, QPushButton* via) {
        pending = std::make_pair(text, accept);
        answered = false;
        seen_titles.clear();
        seen_boxes.clear();
        via->click(); Settle();
        QVERIFY(!pending); // The dialog opened and was answered.
    };
    const QString right = QString::fromStdString(std::string(passphrase.begin(), passphrase.end()));
    // Cancelled.
    step(QString(), false, banner_button);
    QCOMPARE(seen_titles, QStringList{"Unlock wallet for staking"});
    QVERIFY(seen_boxes.isEmpty());
    QCOMPARE(fixture.model->getEncryptionStatus(), WalletModel::Locked);
    QVERIFY(!IsWalletStaking(name));
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Locked);
    QCOMPARE(messages.count(), 0);
    // The wrong passphrase: the dialog's own message, the dialog cancelled
    // after it, and still locked.
    step("not-the-passphrase", true, banner_button);
    seen_boxes.removeDuplicates();
    QCOMPARE(seen_boxes, QStringList{"Wallet unlock failed"});
    QCOMPARE(fixture.model->getEncryptionStatus(), WalletModel::Locked);
    QVERIFY(!IsWalletStaking(name));
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Locked);
    QCOMPARE(messages.count(), 0);
    // The right one: unlocked for mixing and staking, and staking is on.
    step(right, true, banner_button);
    QVERIFY2(seen_boxes.isEmpty(), qPrintable(seen_boxes.join(", ")));
    QCOMPARE(fixture.model->getEncryptionStatus(), WalletModel::UnlockedForMixingOnly);
    QVERIFY(fixture.model->wallet().isLocked());       // sending still refused
    QVERIFY(!fixture.model->wallet().isLocked(true));  // the keys stake
    QVERIFY(IsWalletStaking(name));
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Ready);
    QVERIFY(banner->isHidden());
    QVERIFY(!button->isHidden()); // the switch again
    QCOMPARE(messages.count(), 0);
    // Locked again with the switch on: the banner's button unlocks, the switch stays on, nothing is said.
    QVERIFY(fixture.model->setWalletLocked(true));
    view.setStakingStatus(node); Settle();
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Locked);
    QVERIFY(banner->isVisible());
    QVERIFY(button->isHidden());
    step(right, true, banner_button);
    QVERIFY2(seen_boxes.isEmpty(), qPrintable(seen_boxes.join(", ")));
    QCOMPARE(fixture.model->getEncryptionStatus(), WalletModel::UnlockedForMixingOnly);
    QVERIFY(IsWalletStaking(name));
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Ready);
    QCOMPARE(messages.count(), 0);
    QVERIFY(fixture.model->setWalletLocked(true));
    // A quit request while the dialog is open: BitcoinApplication turns it
    // into the shutdown in whatever loop runs, the dialog's too, and the
    // shutdown unsets the client model and then deletes the wallet model. The
    // dialog goes with its model, and the unlock reads nothing of it after.
    answerer.stop();
    closer.stop();
    view.setStakingStatus(node); Settle();
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Locked);
    bool dialog_seen = false, shut_down = false, checked = false, outlived = false;
    // Closes a dialog that outlived its model, so that is a failed check, not a hang.
    QTimer guard;
    guard.setSingleShot(true);
    guard.setInterval(300);
    QObject::connect(&guard, &QTimer::timeout, [&] {
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            auto* dialog = qobject_cast<AskPassphraseDialog*>(widget);
            if (dialog == nullptr || !dialog->isVisible()) continue;
            outlived = true;
            dialog->reject();
        }
        checked = true;
    });
    QTimer quit;
    quit.setInterval(20);
    QObject::connect(&quit, &QTimer::timeout, [&] {
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            auto* dialog = qobject_cast<AskPassphraseDialog*>(widget);
            if (dialog == nullptr || !dialog->isVisible()) continue;
            quit.stop();
            dialog_seen = true;
            view.setClientModel(nullptr); // the shutdown's order: the client model first,
            fixture.model.reset();        // then the wallet controller deletes its models
            shut_down = true;
            guard.start();
            return;
        }
    });
    quit.start();
    banner_button->click();
    QTRY_VERIFY_WITH_TIMEOUT(checked, 5000);
    QVERIFY(dialog_seen);
    QVERIFY(shut_down);
    QVERIFY(!outlived);
    QCOMPARE(messages.count(), 0);
}

void AbyssTests::stakingStartRefused()
{
    // "Start staking" on a wallet the staking thread has not listed yet (one
    // loaded a moment ago) is refused. The message says so, offers another
    // try first, and names the log last, as a file the user can open, not as
    // an instruction to read debug.log.
    RestoreAppearance restore;
    Theme("Abyss");
    // The list as the thread builds it with no wallet loaded: the wallet made next is not in it.
    MultiwalletInitialize();
    WalletFixture fixture(m_node);
    const std::string name = fixture.wallet->GetName();
    const auto cleanup = interfaces::MakeHandler([&] {
        if (IsWalletStaking(name)) ToggleWalletStaking(name);
    });
    WalletView view(nullptr);
    view.setClientModel(fixture.client.get());
    view.setWalletModel(fixture.model.get());
    view.resize(1280, 850);
    view.show(); Settle();
    auto* page = view.findChild<OverviewPage*>();
    QVERIFY(page);
    auto* button = page->findChild<QPushButton*>("stakingButton");
    QVERIFY(button);
    view.setStakingStatus(OverviewPage::StakingStatus{}); Settle(); // the thread up, the chain in
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
    QCOMPARE(button->text(), QString("Start staking"));
    QSignalSpy messages(&view, &WalletView::message);
    button->click(); Settle();
    QVERIFY(!IsWalletStaking(name));
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Off);
    QCOMPARE(messages.count(), 1);
    QCOMPARE(messages.last().at(0).toString(), QString("Staking"));
    const QString text = messages.last().at(1).toString();
    QVERIFY2(text.startsWith("Staking could not be started for this wallet."), qPrintable(text));
    const int retry_at = text.indexOf("try again"), log_at = text.indexOf("debug log file");
    QVERIFY2(retry_at > 0 && log_at > retry_at, qPrintable(text));
    QVERIFY2(!text.contains("debug.log"), qPrintable(text));
    QCOMPARE(messages.last().at(2).toUInt(), static_cast<unsigned int>(CClientUIInterface::MSG_WARNING));
    // Listed, as after the thread's next pass, the same button starts it and nothing is said.
    MultiwalletInitialize();
    button->click(); Settle();
    QVERIFY(IsWalletStaking(name));
    QCOMPARE(page->stakingState(), OverviewPage::StakingState::Ready);
    QCOMPARE(messages.count(), 1);
}

namespace {
//! A file to save that fails on its way. Short: the write takes half of what
//! it is given. And those that fail late, after every byte was taken (Linux
//! only): as a disk that fills or fails does, the open file's handle led
//! elsewhere under it. Unflushed, where what is buffered cannot be written
//! out, and Unsynced, where it can, but the system cannot put it on a disk.
struct FailingSaveFile : QFile {
    enum class How { Short, Unflushed, Unsynced };
    const How how;
    FailingSaveFile(const QString& name, How h) : QFile(name), how(h) {}
    qint64 writeData(const char* data, qint64 len) override
    {
        const qint64 written = QFile::writeData(data, how == How::Short ? len / 2 : len);
        if (how == How::Short) return written;
#ifdef Q_OS_LINUX
        // In place of the file's handle: the same file's, opened for reading
        // (nothing can be written to it), or /dev/null's (what is written
        // goes nowhere, and it cannot be synced).
        const int other = how == How::Unflushed ? ::open(QFile::encodeName(fileName()).constData(), O_RDONLY) : ::open("/dev/null", O_WRONLY);
        if (other != -1) {
            ::dup2(other, handle());
            ::close(other);
        }
#endif
        return written;
    }
};
QByteArray FileBytes(const QString& name)
{
    QFile file(name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("<no such file>");
}
} // namespace

void AbyssTests::saveFileWhole()
{
    // What the wallet saves for another signer (a PSBT, a multisig setup) is
    // said to be saved only when all of it is. The five places that save one
    // wrote the file and looked at nothing: a write that failed half way left
    // a part of the file under a message that it was saved.
    // GUIUtil::SaveFile writes into the file as they did, so that a file
    // that is there stays the same file, with its owner, its group and its
    // access list, and says whether every byte was taken, left the buffer,
    // reached the disk and the file closed. A save that fails leaves the file
    // as far as it got, as before, and removes nothing; it is said.
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir dir(directory.path());
    const QString name = dir.filePath("transaction.psbt");
    const QByteArray first("psbt\xff\x00 first", 12);
    const QByteArray second = QByteArray("psbt\xff", 5) + QByteArray(100000, 'x'); // more than a write buffer holds
    const auto listed = [&dir] { return dir.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name); };
    const auto save = [](const QString& file_name, const QByteArray& data) {
        QFile file(file_name);
        return GUIUtil::SaveFile(file, data);
    };

    // A new file, then a shorter and again a longer content under the same
    // name: each is all there, with nothing of the one before behind it, and
    // nothing is left beside it.
    QVERIFY(save(name, second));
    QCOMPARE(FileBytes(name), second);
    QVERIFY(save(name, first));
    QCOMPARE(FileBytes(name), first);
    QVERIFY(save(name, second));
    QCOMPARE(FileBytes(name), second);
    QCOMPARE(listed(), QStringList{"transaction.psbt"});

#ifdef Q_OS_UNIX
    // The file that is there keeps who may read it through a save: the same
    // owner, group and mode. (A file put in its place had the old file's
    // mode with a new file's group, and none of its access list.) It is
    // given a mode of its own, and a group other than a new file's here
    // where this user can give it one: another of the user's groups, or, for
    // root, the next number (not the one chown reads as "keep the group").
    // The mode is one a new file does not get here, whatever the umask.
    {
        const QByteArray native_name = QFile::encodeName(name);
        struct stat fresh;
        QVERIFY(::stat(native_name.constData(), &fresh) == 0);
        const int mode = (fresh.st_mode & 07777) == 0640 ? 0600 : 0640;
        QVERIFY(::chmod(native_name.constData(), mode) == 0);
        struct stat made;
        QVERIFY(::stat(native_name.constData(), &made) == 0);
        std::vector<gid_t> groups(std::max(0, ::getgroups(0, nullptr)));
        if (!groups.empty()) groups.resize(std::max(0, ::getgroups(static_cast<int>(groups.size()), groups.data())));
        groups.push_back(made.st_gid + 1);
        bool regrouped = false;
        for (const gid_t group : groups) {
            if (group != made.st_gid && group != static_cast<gid_t>(-1) && ::chown(native_name.constData(), static_cast<uid_t>(-1), group) == 0) {
                regrouped = true;
                break;
            }
        }
        if (!regrouped) qInfo("the saved file's group is that of a new file here: this user can give a file no other");
        struct stat before;
        QVERIFY(::stat(native_name.constData(), &before) == 0);
        QCOMPARE(regrouped, before.st_gid != made.st_gid);
        QVERIFY(save(name, first));
        struct stat after;
        QVERIFY(::stat(native_name.constData(), &after) == 0);
        QCOMPARE(static_cast<int>(after.st_mode & 07777), mode);
        QCOMPARE(static_cast<qulonglong>(after.st_gid), static_cast<qulonglong>(before.st_gid));
        QCOMPARE(static_cast<qulonglong>(after.st_uid), static_cast<qulonglong>(before.st_uid));
        QCOMPARE(FileBytes(name), first);
        QVERIFY(save(name, second));
    }
#endif

    // Failures: each is said, the file is closed when the call returns, and
    // nothing is made beside it or removed. Over a file that is there, which
    // is written in place, and under a new name: the file is under its name
    // and does not hold the whole new content (after the write that takes
    // half, it holds exactly that half). A write that takes less than the
    // whole; and the two that show only after the write was taken.
    std::vector<std::pair<FailingSaveFile::How, const char*>> failures{{FailingSaveFile::How::Short, "a write that takes half"}};
#ifdef Q_OS_LINUX
    failures.emplace_back(FailingSaveFile::How::Unflushed, "a buffer that cannot be written out");
    failures.emplace_back(FailingSaveFile::How::Unsynced, "a file that cannot be synced");
#endif
    for (const auto& [how, what] : failures) {
        const bool half = how == FailingSaveFile::How::Short;
        {
            FailingSaveFile file(name, how);
            QVERIFY2(!GUIUtil::SaveFile(file, first), what);
            QVERIFY2(!file.isOpen(), what);
        }
        QVERIFY2(FileBytes(name) != first, what);
        QVERIFY2(!half || FileBytes(name) == first.left(first.size() / 2), what);
        QVERIFY2(listed() == QStringList{"transaction.psbt"}, what);
        const QString new_name = dir.filePath("new.psbt");
        {
            FailingSaveFile file(new_name, how);
            QVERIFY2(!GUIUtil::SaveFile(file, first), what);
            QVERIFY2(!file.isOpen(), what);
        }
        QVERIFY2(listed() == (QStringList{"new.psbt", "transaction.psbt"}), what);
        QVERIFY2(FileBytes(new_name) != first, what);
        QVERIFY2(!half || FileBytes(new_name) == first.left(first.size() / 2), what);
        QVERIFY2(QFile::remove(new_name), what);
        QVERIFY2(save(name, second), what);
    }

#ifdef Q_OS_LINUX
    // A file that every byte reached but whose close fails (a network share
    // can report an error only there): not saved. The close is given one more
    // byte to flush, through a handle that cannot be written (the same file
    // opened for reading put in its place, as Unflushed does): its own flush
    // fails. No handle is closed twice.
    {
        struct UnclosedSaveFile : QFile {
            using QFile::QFile;
            void close() override
            {
                if (isOpen() && write("!", 1) == 1) {
                    const int other = ::open(QFile::encodeName(fileName()).constData(), O_RDONLY);
                    if (other != -1) {
                        ::dup2(other, handle());
                        ::close(other);
                    }
                }
                QFile::close();
            }
        };
        UnclosedSaveFile file(name);
        QVERIFY(!GUIUtil::SaveFile(file, first));
        QVERIFY(!file.isOpen());
    }
    QCOMPARE(listed(), QStringList{"transaction.psbt"});
    QVERIFY(save(name, second));
#endif

#if SIZE_MAX > UINT32_MAX
    // The length a place hands over reaches the write whole: a PSBT can be
    // longer than an int holds, and cut to an int, a part of it would be
    // saved as all of it. A file that only notes what it is asked to write:
    // no such length is read here.
    {
        struct NotingSaveFile : QFile {
            using QFile::QFile;
            qint64 asked{-1};
            qint64 writeData(const char*, qint64 len) override
            {
                asked = len;
                return len;
            }
        };
        const QString long_name = dir.filePath("long.psbt");
        const size_t longer_than_an_int = (size_t{1} << 32) + 1;
        {
            NotingSaveFile file(long_name);
            QVERIFY(GUIUtil::SaveFile(file, first.constData(), longer_than_an_int));
            QCOMPARE(file.asked, qint64{4294967297});
        }
        QVERIFY(QFile::remove(long_name));
        // A length no write can be asked for is refused before the file is touched.
        {
            QFile file(name);
            QVERIFY(!GUIUtil::SaveFile(file, first.constData(), std::numeric_limits<size_t>::max()));
            QVERIFY(!file.isOpen());
        }
        QCOMPARE(FileBytes(name), second);
        QCOMPARE(listed(), QStringList{"transaction.psbt"});
    }
#endif

    // A folder under the name, and a folder that is not there: not saved,
    // and nothing made or removed on the way.
    const QString blocked = dir.filePath("blocked.psbt");
    QVERIFY(QDir().mkdir(blocked));
    QVERIFY(!save(blocked, first));
    QVERIFY(QFileInfo(blocked).isDir());
    QVERIFY(!save(dir.filePath("missing/transaction.psbt"), first));
    QCOMPARE(listed(), (QStringList{"blocked.psbt", "transaction.psbt"}));
    QCOMPARE(FileBytes(name), second);
}

void AbyssTests::savedFilesReported()
{
    // The five places that save a file for another signer say that it is
    // saved only when all of it is: the PSBT dialog, the multisig spend
    // dialog, the Send page's unsigned transaction, and the multisig setup
    // from the Multisig page and from the dialog that creates one. A file
    // that cannot be written, or is written in part, is reported as an error
    // that names it, in a status line that shows the name as it is. The Send
    // page keeps its form for another try.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir dir(directory.path());

    CMutableTransaction mtx;
    mtx.vin.emplace_back(COutPoint(uint256S("0a00000000000000000000000000000000000000000000000000000000000000"), 0));
    mtx.vout.emplace_back(COIN, CScript() << OP_TRUE);
    const PartiallySignedTransaction psbtx(mtx);
    const auto bytes_of = [](const PartiallySignedTransaction& psbt) {
        CDataStream stream(SER_NETWORK, PROTOCOL_VERSION);
        stream << psbt;
        return stream.str();
    };
    MultisigUtil::Entry entry;
    entry.label = "Treasury 2-of-2";
    entry.address = "not looked at here";
    entry.required_sigs = 2;
    entry.pubkeys = QStringList{QString("02") + QString(64, 'a'), QString("03") + QString(64, 'b')};
    const QByteArray setup = MultisigUtil::EntryToSetupJson(entry);
    QVERIFY(setup.size() > 100);

    struct Report {
        QString text;
        bool error;
    };
    const auto is_error = [](const QLabel* status) { return status->styleSheet() == GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_ERROR); };
    // One place. A file in a folder that is not there. Then, over a file
    // that is there, a write that takes half: the file opens, which is all
    // the old code looked at where it looked at anything. Then a file that
    // can be written. `saved_text` is the place's message for a saved file,
    // with %1 where it names it.
    const auto check = [&](const QString& what, const QByteArray& expected, const QString& saved_text, const std::function<Report(QFile&)>& save) {
        const QString missing = dir.filePath("missing/" + what);
        {
            QFile file(missing);
            const Report failed = save(file);
            QVERIFY2(failed.error && failed.text == QString("Could not write file %1.").arg(missing),
                     qPrintable(QString("%1, a folder that is not there: \"%2\"").arg(what, failed.text)));
        }
        QVERIFY2(!QFileInfo::exists(missing), qPrintable(what));
        const QString name = dir.filePath(what);
        const QByteArray old("the file that was there");
        {
            QFile file(name);
            QVERIFY2(file.open(QIODevice::WriteOnly) && file.write(old) == old.size(), qPrintable(what));
        }
        {
            FailingSaveFile file(name, FailingSaveFile::How::Short);
            const Report failed = save(file);
            QVERIFY2(failed.error && failed.text == QString("Could not write file %1.").arg(name),
                     qPrintable(QString("%1, a write that takes half: \"%2\"").arg(what, failed.text)));
        }
        // Written in place: the file holds the half that was written, not the whole content.
        QVERIFY2(FileBytes(name) == expected.left(expected.size() / 2), qPrintable(QString("%1: the file after the write that takes half").arg(what)));
        {
            QFile file(name);
            const Report saved = save(file);
            QVERIFY2(!saved.error && saved.text == QString(saved_text).replace("%1", name),
                     qPrintable(QString("%1, a file that can be written: \"%2\"").arg(what, saved.text)));
        }
        QVERIFY2(FileBytes(name) == expected, qPrintable(what));
        // And under a name that the old Windows code pages do not hold
        // (Chinese and Cyrillic letters): the file's name goes to the system
        // as it is, no longer through the local 8-bit encoding.
        const QString wide = dir.filePath(QString::fromUtf8("\xe4\xb8\xad\xe6\x96\x87-\xd0\x96-") + what);
        {
            QFile file(wide);
            const Report saved = save(file);
            QVERIFY2(!saved.error && saved.text == QString(saved_text).replace("%1", wide),
                     qPrintable(QString("%1, a name outside the code pages: \"%2\"").arg(what, saved.text)));
        }
        QVERIFY2(FileBytes(wide) == expected, qPrintable(QString("%1, read back under the name outside the code pages").arg(what)));
    };
    const QString setup_saved = "Setup saved to %1. Share this file with your cosigners; it contains no private keys.";

    {
        PSBTOperationsDialog dialog(nullptr, fixture.model.get(), fixture.client.get());
        dialog.m_transaction_data = psbtx;
        auto* status = dialog.findChild<QLabel*>("statusBar");
        QVERIFY(status);
        QCOMPARE(status->textFormat(), Qt::PlainText);
        check("psbt-dialog.psbt", QByteArray::fromStdString(bytes_of(psbtx)), "PSBT saved to disk.", [&](QFile& file) {
            dialog.saveTransactionTo(file);
            return Report{status->text(), is_error(status)};
        });
        // A name too long for a line does not widen the dialog.
        dialog.show(); Settle();
        const int width = dialog.minimumSizeHint().width();
        QFile long_named(dir.filePath("missing/" + QString(300, 'n') + ".psbt"));
        dialog.saveTransactionTo(long_named);
        Settle();
        QVERIFY(is_error(status) && status->text().contains(QString(300, 'n')));
        QVERIFY(status->wordWrap());
        QVERIFY2(dialog.minimumSizeHint().width() == width,
                 qPrintable(QString("the dialog's least width %1 with the long name in its status line, %2 before").arg(dialog.minimumSizeHint().width()).arg(width)));
    }
    {
        MultisigSpendDialog dialog(nullptr, fixture.model.get(), fixture.client.get(), psbtx);
        QVERIFY(dialog.m_psbt);
        QCOMPARE(dialog.m_status_label->textFormat(), Qt::PlainText);
        check("multisig-spend.psbt", QByteArray::fromStdString(bytes_of(*dialog.m_psbt)), "PSBT saved to %1.", [&](QFile& file) {
            dialog.savePsbtTo(file);
            return Report{dialog.m_status_label->text(), is_error(dialog.m_status_label)};
        });
    }
    {
        // The Send page reports through its message signal, which the window
        // shows as plain text (BitcoinGUI::message).
        SendCoinsDialog send(false, nullptr);
        send.setModel(fixture.model.get());
        QSignalSpy messages(&send, &SendCoinsDialog::message);
        const std::string psbt = bytes_of(psbtx);
        std::vector<std::pair<bool, unsigned int>> results;
        check("unsigned.psbt", QByteArray::fromStdString(psbt), "PSBT saved to disk.", [&](QFile& file) {
            messages.clear();
            const bool saved = send.saveUnsignedTransaction(file, psbt.data(), psbt.size());
            if (messages.count() != 1) return Report{QString("%1 messages").arg(messages.count()), saved};
            results.emplace_back(saved, messages.first().at(2).toUInt());
            return Report{messages.first().at(1).toString(), !saved};
        });
        // What the page is told, and what the window is asked to show: two errors, then two notices.
        const std::vector<std::pair<bool, unsigned int>> expected{
            {false, CClientUIInterface::MSG_ERROR}, {false, CClientUIInterface::MSG_ERROR},
            {true, CClientUIInterface::MSG_INFORMATION}, {true, CClientUIInterface::MSG_INFORMATION}};
        QVERIFY(results == expected);

        // The end of such a send: a file that was not saved leaves the form
        // as it is, its recipient and its chosen coin; a saved one clears it.
        // The form's entry: the last one made (a cleared form makes a new one; the old is deleted later).
        const auto pay_to = [&send]() -> QLineEdit* {
            const QList<SendCoinsEntry*> entries = send.findChildren<SendCoinsEntry*>();
            return entries.isEmpty() ? nullptr : entries.last()->findChild<QLineEdit*>("payTo");
        };
        QVERIFY(pay_to());
        pay_to()->setText("a recipient typed in");
        // As the field holds it (it takes the spaces out of an address).
        const QString typed = pay_to()->text();
        QVERIFY(!typed.isEmpty());
        send.m_coin_control->Select(COutPoint(uint256S("0b00000000000000000000000000000000000000000000000000000000000000"), 0));
        const QString name = dir.filePath("unsigned-again.psbt");
        {
            FailingSaveFile file(name, FailingSaveFile::How::Short);
            send.concludeUnsigned(file, psbt.data(), psbt.size());
        }
        Settle();
        QCOMPARE(FileBytes(name), QByteArray::fromStdString(psbt).left(static_cast<int>(psbt.size() / 2)));
        QVERIFY(pay_to());
        QCOMPARE(pay_to()->text(), typed);
        QVERIFY(send.m_coin_control->HasSelected());
        {
            QFile file(name);
            send.concludeUnsigned(file, psbt.data(), psbt.size());
        }
        Settle();
        QCOMPARE(FileBytes(name), QByteArray::fromStdString(psbt));
        QVERIFY(pay_to());
        QVERIFY2(pay_to()->text().isEmpty(), qPrintable(pay_to()->text()));
        QVERIFY(!send.m_coin_control->HasSelected());
    }
    {
        MultisigPage page;
        QCOMPARE(page.m_status_label->textFormat(), Qt::PlainText);
        check("page-setup.json", setup, setup_saved, [&](QFile& file) {
            page.exportSetupTo(entry, file);
            return Report{page.m_status_label->text(), is_error(page.m_status_label)};
        });
    }
    {
        MultisigDialog dialog(nullptr, fixture.model.get(), fixture.client.get());
        dialog.m_last_entry = entry;
        QCOMPARE(dialog.m_status_label->textFormat(), Qt::PlainText);
        check("dialog-setup.json", setup, setup_saved, [&](QFile& file) {
            dialog.exportSetupTo(file);
            return Report{dialog.m_status_label->text(), is_error(dialog.m_status_label)};
        });
    }
}

void AbyssTests::multisigNamesAreText()
{
    // U13-D: the names in a multisig setup file come from a cosigner. The labels that show them show them as they are;
    // before, one with a tag was read as HTML. On the Multisig page, and in the window that signs and sends.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    std::vector<CPubKey> pubkeys;
    MultisigUtil::Entry entry;
    for (int i = 0; i < 2; ++i) {
        CKey key;
        key.MakeNewKey(true);
        pubkeys.push_back(key.GetPubKey());
        entry.pubkeys << QString::fromStdString(HexStr(pubkeys.back()));
    }
    const CScript redeem_script = GetScriptForMultisig(2, pubkeys);
    entry.label = "<b>Treasury</b> %1";
    entry.cosigner_labels = QStringList{"<b>First</b>", "<b>Second</b>"};
    entry.address = QString::fromStdString(EncodeDestination(ScriptHash(redeem_script)));
    entry.redeem_script_hex = QString::fromStdString(HexStr(redeem_script));
    entry.required_sigs = 2;
    const auto shows = [](const QLabel* label, const QStringList& names) {
        for (const QString& name : names) {
            if (!label->text().contains(name)) return false;
        }
        return label->textFormat() == Qt::PlainText;
    };
    {
        QVERIFY(MultisigUtil::AddEntry(QString(), entry));
        const auto forget = interfaces::MakeHandler([&entry] { MultisigUtil::RemoveEntry(QString(), entry.address); });
        MultisigPage page;
        page.refresh();
        page.m_table->selectRow(page.m_table->rowCount() - 1);
        page.updateDetailsPanel();
        QVERIFY2(shows(page.m_details_header, {entry.label}), qPrintable(page.m_details_header->text()));
        QVERIFY2(shows(page.m_details_cosigners, entry.cosigner_labels), qPrintable(page.m_details_cosigners->text()));
    }
    // A spend that neither has signed.
    CMutableTransaction fund;
    fund.vin.emplace_back(COutPoint(uint256S("0d00000000000000000000000000000000000000000000000000000000000000"), 0));
    fund.vout.emplace_back(10 * COIN, GetScriptForDestination(ScriptHash(redeem_script)));
    CMutableTransaction tx;
    tx.vin.emplace_back(COutPoint(fund.GetHash(), 0));
    tx.vout.emplace_back(9 * COIN, GetScriptForDestination(PKHash(pubkeys[0])));
    PartiallySignedTransaction psbtx(tx);
    psbtx.inputs[0].redeem_script = redeem_script;
    psbtx.inputs[0].non_witness_utxo = MakeTransactionRef(fund);
    MultisigSpendDialog dialog(nullptr, fixture.model.get(), fixture.client.get(), entry);
    dialog.setPsbt(psbtx);
    QVERIFY2(shows(dialog.m_progress_label, entry.cosigner_labels), qPrintable(dialog.m_progress_label->text()));
    // The checks name the cosigners whose key the wallet has.
    dialog.populateValidationPanel();
    QVERIFY(dialog.m_validation_layout && dialog.m_validation_layout->count() > 0);
    for (int i = 0; i < dialog.m_validation_layout->count(); ++i) {
        const auto* row = qobject_cast<QLabel*>(dialog.m_validation_layout->itemAt(i)->widget());
        QVERIFY(row);
        QVERIFY2(shows(row, {}), qPrintable(row->text()));
    }
}

void AbyssTests::multisigSignStatus()
{
    // Signing a 2-of-3 with the wallet's one key adds the first of the two
    // signatures. The Multisig window and the PSBT window say that it was
    // signed; both used to say that there was nothing the wallet could sign,
    // the Multisig window as an error. They say so when the wallet adds no
    // signature: it is there already, or the wallet has none of the keys. A
    // locked wallet is named as the reason, also when it can make the final
    // script of an input from signatures that were there.
    RestoreAppearance restore;
    WalletFixture fixture(m_node, /*dummy_database=*/true); // to be encrypted at the end
    std::vector<CKey> keys(4);
    std::vector<CPubKey> pubkeys;
    for (CKey& key : keys) {
        key.MakeNewKey(true);
        pubkeys.push_back(key.GetPubKey());
    }
    {
        LegacyScriptPubKeyMan* spk_man = fixture.wallet->GetLegacyScriptPubKeyMan();
        QVERIFY(spk_man);
        LOCK2(fixture.wallet->cs_wallet, spk_man->cs_KeyStore);
        QVERIFY(spk_man->AddKeyPubKey(keys[0], pubkeys[0]));
    }
    const std::vector<CPubKey> ours{pubkeys[0], pubkeys[1], pubkeys[2]}, theirs{pubkeys[1], pubkeys[2], pubkeys[3]};
    // An unsigned spend of a coin on the 2-of-3 of each of these sets of keys, of coins of its own each time.
    uint32_t coins{0};
    const auto spend = [&](const std::vector<std::vector<CPubKey>>& cosigners) {
        CMutableTransaction tx;
        std::vector<PSBTInput> inputs;
        for (const auto& set : cosigners) {
            PSBTInput& input = inputs.emplace_back();
            input.redeem_script = GetScriptForMultisig(2, set);
            CMutableTransaction fund;
            fund.vin.emplace_back(COutPoint(uint256S("0c00000000000000000000000000000000000000000000000000000000000000"), coins++));
            fund.vout.emplace_back(10 * COIN, GetScriptForDestination(ScriptHash(input.redeem_script)));
            input.non_witness_utxo = MakeTransactionRef(fund);
            tx.vin.emplace_back(COutPoint(fund.GetHash(), 0));
        }
        tx.vout.emplace_back(9 * COIN, GetScriptForDestination(PKHash(pubkeys[3])));
        PartiallySignedTransaction psbtx(tx);
        psbtx.inputs = inputs;
        return psbtx;
    };
    // The first input has the signatures of the second and the third key, enough for its final script, but not the coin it
    // spends (`coin`). The second input has none.
    const auto collected = [&](const std::vector<CPubKey>& first, const std::vector<CPubKey>& second, CTransactionRef& coin) {
        PartiallySignedTransaction psbtx = spend({first, second});
        FlatSigningProvider cosigners;
        for (const int i : {1, 2}) {
            cosigners.keys[pubkeys[i].GetID()] = keys[i];
            cosigners.pubkeys[pubkeys[i].GetID()] = pubkeys[i];
        }
        const PrecomputedTransactionData txdata = PrecomputePSBTData(psbtx);
        SignPSBTInput(cosigners, psbtx, 0, &txdata, SIGHASH_ALL, nullptr, /*finalize=*/false);
        coin = psbtx.inputs[0].non_witness_utxo;
        psbtx.inputs[0].non_witness_utxo = nullptr;
        return psbtx;
    };
    CTransactionRef our_coin, mixed_coin, their_coin;
    const PartiallySignedTransaction completed_by_us = collected(ours, theirs, our_coin);
    const PartiallySignedTransaction mixed = collected(theirs, ours, mixed_coin);
    const PartiallySignedTransaction completed_by_them = collected(theirs, ours, their_coin);
    for (const auto* psbtx : {&completed_by_us, &mixed, &completed_by_them}) {
        QCOMPARE(psbtx->inputs[0].partial_sigs.size(), size_t(2));
        QVERIFY(!PSBTInputSigned(psbtx->inputs[0]));
    }

    const QString no_key = MultisigSpendDialog::tr("This wallet holds none of the missing keys — pass the PSBT to a cosigner instead.");
    const auto is_error = [](const QLabel* status) { return status->styleSheet() == GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_ERROR); };
    // Signs, and checks the signatures of the last input and what the window says.
    const auto sign_multisig = [&](MultisigSpendDialog& dialog, size_t signatures, const QString& text, bool error) {
        dialog.signTransaction();
        QCOMPARE(dialog.m_psbt->inputs.back().partial_sigs.size(), signatures);
        QCOMPARE(dialog.m_status_label->text(), text);
        QCOMPARE(is_error(dialog.m_status_label), error);
    };
    const auto sign_psbt = [&](PSBTOperationsDialog& dialog, size_t signatures, const QString& text) {
        dialog.signTransaction();
        QCOMPARE(dialog.m_transaction_data.inputs.back().partial_sigs.size(), signatures);
        QCOMPARE(dialog.findChild<QLabel*>("statusBar")->text(), text);
    };
    const QString multisig_signed = "Signed with this wallet's key. Copy or save the PSBT and pass it to the next cosigner.";
    const QString psbt_signed = "Signed 1 inputs, but more signatures are still required.", psbt_none = "Could not sign any more inputs.";
    {
        MultisigSpendDialog dialog(nullptr, fixture.model.get(), fixture.client.get(), spend({ours}));
        QVERIFY(dialog.m_psbt && dialog.m_status_label);
        sign_multisig(dialog, 1, multisig_signed, false);
        sign_multisig(dialog, 1, no_key, true); // Nothing to add.
        MultisigSpendDialog other(nullptr, fixture.model.get(), fixture.client.get(), spend({theirs}));
        sign_multisig(other, 0, no_key, true);
        // The wallet learns of the first input's coin while the window is open: its signature goes into the final script.
        MultisigSpendDialog completing(nullptr, fixture.model.get(), fixture.client.get(), completed_by_us);
        QVERIFY(!PSBTInputSigned(completing.m_psbt->inputs[0]));
        fixture.wallet->AddToWallet(our_coin, {});
        sign_multisig(completing, 0, multisig_signed, false);
        QVERIFY(PSBTInputSigned(completing.m_psbt->inputs[0]));
    }
    {
        PSBTOperationsDialog dialog(nullptr, fixture.model.get(), fixture.client.get());
        QVERIFY(dialog.findChild<QLabel*>("statusBar"));
        dialog.m_transaction_data = spend({ours});
        sign_psbt(dialog, 1, psbt_signed);
        sign_psbt(dialog, 1, psbt_none);
        dialog.m_transaction_data = spend({theirs});
        sign_psbt(dialog, 0, psbt_none);
        dialog.m_transaction_data = completed_by_us;
        sign_psbt(dialog, 0, psbt_signed);
        QVERIFY(PSBTInputSigned(dialog.m_transaction_data.inputs[0]));
        // One input gets the wallet's signature, the other only its final script: not two.
        fixture.wallet->AddToWallet(mixed_coin, {});
        dialog.m_transaction_data = mixed;
        sign_psbt(dialog, 1, psbt_signed);
        QVERIFY(PSBTInputSigned(dialog.m_transaction_data.inputs[0]));
    }
    // Locked, and nobody answers the request to unlock.
    QVERIFY(fixture.wallet->EncryptWallet("multisig-sign-test"));
    QVERIFY(fixture.wallet->Lock());
    const QString multisig_locked = "Cannot sign inputs while the wallet is locked.", psbt_locked = "Cannot sign inputs while wallet is locked.";
    {
        MultisigSpendDialog dialog(nullptr, fixture.model.get(), fixture.client.get(), spend({ours}));
        sign_multisig(dialog, 0, multisig_locked, true);
        MultisigSpendDialog completing(nullptr, fixture.model.get(), fixture.client.get(), completed_by_them);
        QVERIFY(!PSBTInputSigned(completing.m_psbt->inputs[0]));
        fixture.wallet->AddToWallet(their_coin, {});
        sign_multisig(completing, 0, multisig_locked, true);
        QVERIFY(PSBTInputSigned(completing.m_psbt->inputs[0])); // Put together without a key.
        PSBTOperationsDialog psbt_dialog(nullptr, fixture.model.get(), fixture.client.get());
        psbt_dialog.m_transaction_data = spend({ours});
        sign_psbt(psbt_dialog, 0, psbt_locked);
        psbt_dialog.m_transaction_data = completed_by_them;
        sign_psbt(psbt_dialog, 0, psbt_locked);
    }
}

void AbyssTests::psbtMessagesTranslated()
{
    // The Send page of a wallet without private keys drafts a PSBT: a box says
    // that it is copied to the clipboard and offers to save it, and a saved
    // file is reported as saved. These are the page's words for translators,
    // as the PSBT dialog's are: under a translation they show translated,
    // without one as written. The box's title carries Bitcoin Core's
    // disambiguation ("PSBT copied"). Nothing is broadcast.
    class PsbtWords : public QTranslator
    {
    public:
        using QTranslator::QTranslator;
        QString translate(const char* context, const char* source, const char* disambiguation, int n) const override
        {
            Q_UNUSED(n);
            if (qstrcmp(context, "SendCoinsDialog") != 0) return QString();
            if (qstrcmp(source, "Unsigned Transaction") == 0 && qstrcmp(disambiguation, "PSBT copied") == 0) {
                return QString::fromUtf8("Unsignierte Transaktion");
            }
            if (qstrcmp(source, "The PSBT has been copied to the clipboard. You can also save it.") == 0) {
                return QString::fromUtf8("Die PSBT wurde in die Zwischenablage kopiert. Sie können sie auch speichern.");
            }
            if (qstrcmp(source, "PSBT saved to disk.") == 0) return QString::fromUtf8("PSBT auf dem Datenträger gespeichert.");
            return QString();
        }
        bool isEmpty() const override { return false; }
    };
    RestoreAppearance restore;
    WalletFixture fixture(m_node, /*dummy_database=*/false, WALLET_FLAG_DESCRIPTORS | WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    CKey key;
    key.MakeNewKey(true);
    const CPubKey pubkey = key.GetPubKey();
    {
        FlatSigningProvider provider;
        std::string error;
        std::unique_ptr<Descriptor> parsed = Parse("pkh(" + HexStr(pubkey) + ")", provider, error, /*require_checksum=*/false);
        QVERIFY2(parsed, error.c_str());
        WalletDescriptor descriptor(std::move(parsed), /*creation_time=*/1, /*range_start=*/0, /*range_end=*/0, /*next_index=*/0);
        QVERIFY(fixture.wallet->AddWalletDescriptor(descriptor, provider, "", /*internal=*/false));
    }
    QVERIFY(fixture.model->wallet().privateKeysDisabled());
    const CTxDestination watched = PKHash(pubkey);
    // A coin of its own, ten blocks deep (its input is made up; nothing checks it).
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
    QVERIFY(tip && tip->nHeight > 20);
    {
        LOCK(fixture.wallet->cs_wallet);
        fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
    QVERIFY(deep);
    CMutableTransaction fund;
    fund.vin.emplace_back(COutPoint(uint256S("0c00000000000000000000000000000000000000000000000000000000000000"), 0));
    fund.vout.emplace_back(10 * COIN, GetScriptForDestination(watched));
    QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(fund)), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));

    // The page starts from the saved fee choice and writes its own back when
    // it goes. A saved custom fee of 1 DFCN/kB (an earlier case's, a desktop's)
    // is over the wallet's maximum for this draft, which would fail before its
    // box: the recommended fee is chosen here, and the saved choice comes back
    // after the page is gone (declared before it, so destroyed after it).
    struct SavedFee {
        QVariant radio{QSettings().value("nFeeRadio")};
        QVariant fee{QSettings().value("nTransactionFee")};
        ~SavedFee()
        {
            if (radio.isValid()) QSettings().setValue("nFeeRadio", radio); else QSettings().remove("nFeeRadio");
            if (fee.isValid()) QSettings().setValue("nTransactionFee", fee); else QSettings().remove("nTransactionFee");
        }
    } saved_fee;
    QSettings().setValue("nTransactionFee", qint64(COIN));
    QSettings().setValue("nFeeRadio", 0);
    SendCoinsDialog send(false, nullptr);
    send.setModel(fixture.model.get());
    // The wallet has no key to make a change address from: the change goes back to the watched one.
    send.m_coin_control->destChange = watched;
    const QString payee = QString::fromStdString(EncodeDestination(PKHash(fixture.chain.coinbaseKey.GetPubKey())));
    // The confirmation is accepted; the box after it is noted and discarded.
    struct Box {
        QString text;
        QString informative;
        QMessageBox::StandardButtons buttons;
    };
    std::vector<Box> boxes;
    int confirmations = 0;
    QTimer closer;
    closer.setInterval(10);
    QObject::connect(&closer, &QTimer::timeout, &send, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box || !box->isVisible()) return;
        if (box->inherits("SendConfirmationDialog")) {
            ++confirmations;
            QAbstractButton* yes = box->button(QMessageBox::Yes);
            yes->setEnabled(true);
            yes->click();
            return;
        }
        boxes.push_back({box->text(), box->informativeText(), box->standardButtons()});
        box->done(QMessageBox::Discard);
    });
    // One draft from a filled form (a discarded draft clears it; the form's entry is the last one made).
    const auto draft = [&] {
        boxes.clear();
        confirmations = 0;
        const QList<SendCoinsEntry*> entries = send.findChildren<SendCoinsEntry*>();
        if (entries.isEmpty()) return false;
        auto* pay_to = entries.last()->findChild<QLineEdit*>("payTo");
        auto* amount = entries.last()->findChild<BitcoinAmountField*>("payAmount");
        if (!pay_to || !amount) return false;
        pay_to->setText(payee);
        amount->setValue(COIN);
        closer.start();
        const bool invoked = QMetaObject::invokeMethod(&send, "sendButtonClicked", Q_ARG(bool, false));
        closer.stop();
        Settle();
        return invoked;
    };
    const auto shown = [&] {
        QStringList parts;
        for (const Box& box : boxes) parts << box.text + " / " + box.informative;
        return QString("%1 confirmations, boxes: %2").arg(confirmations).arg(parts.join("; "));
    };

    // Without a translation: as written.
    QVERIFY(draft());
    QVERIFY2(confirmations == 1 && boxes.size() == 1, qPrintable(shown()));
    QCOMPARE(int(boxes.front().buttons), int(QMessageBox::Save | QMessageBox::Discard));
    QCOMPARE(boxes.front().text, QString("Unsigned Transaction"));
    QCOMPARE(boxes.front().informative, QString("The PSBT has been copied to the clipboard. You can also save it."));

    // Under a translation: the box and the saved file's notice translated.
    PsbtWords words;
    QVERIFY(qApp->installTranslator(&words));
    const auto remove = interfaces::MakeHandler([&words] { qApp->removeTranslator(&words); });
    QVERIFY(draft());
    QVERIFY2(confirmations == 1 && boxes.size() == 1, qPrintable(shown()));
    QCOMPARE(int(boxes.front().buttons), int(QMessageBox::Save | QMessageBox::Discard));
    QCOMPARE(boxes.front().text, QString::fromUtf8("Unsignierte Transaktion"));
    QCOMPARE(boxes.front().informative, QString::fromUtf8("Die PSBT wurde in die Zwischenablage kopiert. Sie können sie auch speichern."));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile file(QDir(directory.path()).filePath("unsigned.psbt"));
    const std::string psbt("not looked at here");
    QSignalSpy messages(&send, &SendCoinsDialog::message);
    QVERIFY(send.saveUnsignedTransaction(file, psbt.data(), psbt.size()));
    QCOMPARE(messages.count(), 1);
    QCOMPARE(messages.first().at(1).toString(), QString::fromUtf8("PSBT auf dem Datenträger gespeichert."));
    QCOMPARE(messages.first().at(2).toUInt(), static_cast<unsigned int>(CClientUIInterface::MSG_INFORMATION));
}

void AbyssTests::translationLink()
{
    // The Display tab's line for translators leads to DeFCoN's own Transifex
    // project, in every theme and in every language. The address is part of
    // the translated sentence, so no language's translation of the sentence
    // may carry Dash's address; a language that does not translate it shows
    // the form's own. The four translated languages the wallet keeps have
    // the sentence with the new address: a language file that came back with
    // the old sentence would lose it here.
    const QString project = "https://app.transifex.com/defcon/defcon/";
    const QString sentence = QString("Language missing or translation incomplete? Help contributing translations here:\n") + project;
    const QByteArray source = sentence.toUtf8();
    const QStringList languages = QDir(":/translations").entryList();
    QStringList translated;
    for (const QString& language : languages) {
        QTranslator translator;
        QVERIFY2(translator.load(language, ":/translations/"), qPrintable(language));
        const QString text = translator.translate("OptionsDialog", source.constData());
        if (text.isEmpty()) continue; // Not translated: the form's own sentence shows.
        QVERIFY2(text.contains(project), qPrintable(QString("%1: %2").arg(language, text)));
        QVERIFY2(!text.contains("transifex.com/dash"), qPrintable(QString("%1: %2").arg(language, text)));
        translated << language;
    }
    for (const char* language : {"de", "fr", "ru", "zh_CN"}) {
        QVERIFY2(languages.contains(language), language);
        QVERIFY2(translated.contains(language), language);
    }
    // The dialog's appearance page lists the loaded family's weights and
    // asserts without fonts (appearanceFonts skips for the same reason).
    if (!GUIUtil::fontsLoaded()) QSKIP("The options dialog needs the application fonts; the language files were checked.");
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    for (const char* theme : {"Abyss", "Light", "Dark", "Traditional"}) {
        Theme(theme);
        OptionsDialog options(nullptr, true);
        options.setModel(fixture.options.get());
        QVERIFY(QMetaObject::invokeMethod(&options, "showPage", Q_ARG(int, 4))); // Display
        options.show(); Settle();
        auto* label = options.findChild<QLabel*>("label_3");
        QVERIFY2(label && label->isVisible(), theme);
        QCOMPARE(label->text(), sentence);
        // The whole address is on the page, not cut at the label's edge.
        QVERIFY2(label->height() >= label->heightForWidth(label->width()), theme);
        if (!output.isEmpty()) {
            QVERIFY(QDir().mkpath(output));
            QVERIFY(options.grab().save(QDir(output).filePath(QString("%1-options-display.png").arg(theme))));
        }
    }
}

void AbyssTests::stakingTipTime()
{
    // The card's clock gate reads the active tip's time from every block
    // notice, also from one the GUI's throttling drops: in the initial
    // download a notice within 250 ms of the last one shown never reaches the
    // window, and nothing repeats it. Both ways: a later tip stamped earlier
    // after one ahead of the clock, and a tip ahead of the clock dropped.
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QVERIFY(style);
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    int shown = 0;
    QObject::connect(fixture.client.get(), &ClientModel::numBlocksChanged, [&] { ++shown; });
    const int height = fixture.client->getNumBlocks();
    // A new active tip as validation announces it while still in the initial download.
    const auto notice = [&](int64_t time, int at) {
        uint256 hash{};
        std::memcpy(hash.begin(), &time, sizeof(time));
        CBlockIndex index;
        index.nHeight = at;
        index.nTime = uint32_t(time);
        index.nChainTx = 1;
        index.phashBlock = &hash;
        uiInterface.NotifyBlockTip(SynchronizationState::INIT_DOWNLOAD, &index);
    };
    const int64_t now = GetAdjustedTime();
    QTest::qWait(300); // past the throttle window of any notice before
    shown = 0;
    notice(now + 120, height + 1);
    notice(now - 600, height + 2);
    Settle();
    QCOMPARE(shown, 1); // the second one was dropped
    QCOMPARE(window.stakingTipTime(), now - 600);
    QTest::qWait(300);
    shown = 0;
    notice(now - 600, height + 3);
    notice(now + 120, height + 4);
    Settle();
    QCOMPARE(shown, 1);
    QCOMPARE(window.stakingTipTime(), now + 120);
    // The first fills, before any notice: one that lands between the node's
    // answer and the store wins, for the height and the tip time alike. A
    // plain store would put the older value over it until the next block.
    QTest::qWait(300);
    fixture.client->m_cached_num_blocks = -1;
    fixture.client->m_cached_tip_time = -1;
    fixture.client->m_test_hook_fill = [&] { notice(now + 30, height + 7); };
    QCOMPARE(fixture.client->getNumBlocks(), height + 7);
    fixture.client->m_cached_tip_time = -1; // the notice set it too: fill it anew
    fixture.client->m_test_hook_fill = [&] { notice(now - 30, height + 8); };
    QCOMPARE(window.stakingTipTime(), now - 30);
    fixture.client->m_test_hook_fill = nullptr;
    Settle();
}

// The thread that loads a wallet has the lock of all wallets and waits for the GUI thread, so the staking clock's tick must not
// wait for that lock, nor for the staking thread that waits for it. Before, both stood still for good.
void AbyssTests::stakingTickWhileAWalletLoads()
{
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    interfaces::BlockAndHeaderTipInfo tip{};
    BitcoinGUI window(m_node, style.get());
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    Settle();

    // Has the lock of all wallets until it goes, for 20 seconds at most, and the staking thread's list is rebuilt meanwhile
    struct LoadingWallet {
        std::atomic<bool> held{false};
        std::atomic<bool> done{false};
        std::thread loading, staking;
        LoadingWallet() : loading([this] {
            LOCK(cs_wallets);
            held = true;
            for (int i = 0; i < 2000 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            held = false;
        })
        {
            for (int i = 0; i < 10000 && !held; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ~LoadingWallet()
        {
            done = true;
            loading.join();
            if (staking.joinable()) staking.join();
        }
    } other;
    QVERIFY(other.held);
    window.setStakingStatus();
    QVERIFY2(other.held, "the staking clock's tick waited for the wallet that is loaded");
    // The balloon about a transaction, which says the wallet's name if there are several
    window.incomingTransaction("date", BitcoinUnits::DASH, COIN, "type", "address", "label", "name");
    window.showIncomingTransactions();
    QVERIFY(window.incomingTransactions.empty());
    QVERIFY2(other.held, "the balloon about a transaction waited for the wallet that is loaded");
    // The view's part of the tick. (The window's own looks first whether the list is in use, and leaves the views out then.)
    other.staking = std::thread([] { MultiwalletMaintenance(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); // it waits for the wallets now
    window.walletFrame->setStakingStatus(OverviewPage::StakingStatus{});
    QVERIFY2(other.held, "the staking clock's tick waited for the staking thread");
}

void AbyssTests::stakingTickNoChainWait()
{
    // The staking clock's tick runs on the GUI thread every 1.5 s, so it asks
    // the node nothing behind the chain lock (nor does the CoinJoin clock's
    // tick, or the notice of a new transaction): while another thread holds
    // cs_main (a batch of headers during the synchronization, a flush,
    // verifychain) the tick returns at once and keeps the node's last answer
    // to the initial download question; with the lock free it takes the
    // node's answer. Until the node has answered once, the card waits. The
    // model's two caches the tick reads are filled when a window with a wallet
    // frame gets its model, not in a tick. One window in this case: on macOS a
    // second one would meet the first one's dock handler (see the next case).
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    // Another thread takes cs_main and keeps it until it is let go, for 20
    // seconds at most.
    struct ChainLockHolder {
        std::atomic<bool> held{false};
        std::atomic<bool> done{false};
        std::thread thread;
        ChainLockHolder() : thread([this] {
            LOCK(::cs_main);
            held = true;
            for (int i = 0; i < 2000 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            held = false;
        })
        {
            for (int i = 0; i < 10000 && !held; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ~ChainLockHolder()
        {
            done = true;
            thread.join();
        }
    };
    interfaces::BlockAndHeaderTipInfo tip{};
    BitcoinGUI window(m_node, style.get());
    QVERIFY(window.walletFrame != nullptr);
    fixture.client->m_cached_num_blocks = -1;
    fixture.client->m_cached_tip_time = -1;
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    QVERIFY(fixture.client->m_cached_num_blocks != -1);
    QVERIFY(fixture.client->m_cached_tip_time != -1);
    {
        // The window's first tick with its model, the lock held elsewhere:
        // back at once, and no answer yet, so the download counts as on.
        ChainLockHolder holder;
        QVERIFY(holder.held);
        QVERIFY(!m_node.tryIsInitialBlockDownload().has_value());
        window.setStakingStatus();
        QVERIFY2(holder.held, "the staking clock's first tick waited for the chain lock");
        QVERIFY2(fixture.client->m_cached_initial_download, "no answer yet: the initial download counts as on");
    }
    window.addWallet(fixture.model.get()); Settle(); // the wallet view's part of the tick runs too
    // The fixture's chain is past its initial download, and the lock is free:
    // the tick takes the node's answer over the starting value.
    QVERIFY2(!m_node.isInitialBlockDownload(), "the fixture's chain is past its initial download");
    QVERIFY(m_node.tryIsInitialBlockDownload() == std::optional<bool>(false));
    fixture.client->m_cached_initial_download = true;
    window.setStakingStatus();
    QVERIFY2(!fixture.client->m_cached_initial_download, "the tick did not take the node's answer");
    {
        // The lock held again: back at once, and the answer the node gave
        // stays. A busy lock must not bring the initial download back.
        ChainLockHolder holder;
        QVERIFY(holder.held);
        QVERIFY(!m_node.tryIsInitialBlockDownload().has_value());
        window.setStakingStatus();
        QVERIFY2(holder.held, "the staking clock's tick waited for the chain lock");
        QVERIFY2(!fixture.client->m_cached_initial_download, "a busy lock brought the initial download back");
    }
    window.setStakingStatus();
    QVERIFY(!fixture.client->m_cached_initial_download);

    // A payment to the wallet, and a height the CoinJoin clock has not seen
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    CMutableTransaction payment;
    payment.vin.emplace_back(COutPoint(uint256S("0700000000000000000000000000000000000000000000000000000000000000"), 0));
    payment.vout.emplace_back(COIN, GetScriptForDestination(DecodeDestination(own.toStdString())));
    QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(payment)), CWalletTx::Confirmation{}));
    Settle();
    QCOMPARE(fixture.model->getTransactionTableModel()->rowCount(QModelIndex()), 1);
    auto* view = window.findChild<WalletView*>();
    auto* overview = window.findChild<OverviewPage*>();
    QVERIFY(view && overview);
    int seen{0};
    fixture.model->withCoinJoin([&](auto& client) { client.setCachedBlocks(0); });
    struct RestoreTime {
        const std::chrono::seconds before{GetMockTime()};
        ~RestoreTime() { SetMockTime(before); }
    } restore_time;
    SetMockTime(GetTime<std::chrono::seconds>() + std::chrono::seconds{10}); // it works out the progress at most once in a second
    QSignalSpy notices(view, &WalletView::incomingTransaction);
    {
        ChainLockHolder holder;
        QVERIFY(holder.held);
        overview->coinJoinStatus(true);
        fixture.model->withCoinJoin([&](auto& client) { seen = client.getCachedBlocks(); });
        QVERIFY2(holder.held, "the CoinJoin clock's tick waited for the chain lock");
        QCOMPARE(seen, fixture.client->getNumBlocks());
        view->processNewTransaction(QModelIndex(), 0, 0);
        QVERIFY2(holder.held, "the notice of a new transaction waited for the chain lock");
        QCOMPARE(notices.count(), 1);
    }
    {
        // The download ended while the last answer is still from it, and the lock is busy: the notice comes once, late rather than never.
        fixture.client->m_cached_initial_download = true;
        std::atomic<bool> held{false};
        std::thread briefly([&] {
            LOCK(::cs_main);
            held = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        });
        for (int i{0}; i < 10000 && !held; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool was_held{held};
        view->processNewTransaction(QModelIndex(), 0, 0);
        briefly.join();
        QVERIFY(was_held);
        QCOMPARE(notices.count(), 2);
    }
}

void AbyssTests::stakingTickNoWalletFrame()
{
    // Without a wallet frame (-disablewallet) the staking clock feeds no card
    // and reads neither of the model's two caches, so such a window asks the
    // node nothing for it when it gets its model. A case of its own, with its
    // one window: on macOS a window's end deletes the dock handler that the
    // next window's model set-up would then reach.
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    WalletFixture fixture(m_node);
    gArgs.ForceSetArg("-disablewallet", "1"); // init() restores the arguments
    BitcoinGUI window(m_node, style.get());
    QVERIFY(window.walletFrame == nullptr);
    interfaces::BlockAndHeaderTipInfo tip{};
    fixture.client->m_cached_num_blocks = -1;
    fixture.client->m_cached_tip_time = -1;
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    QVERIFY2(fixture.client->m_cached_num_blocks == -1, "a window without a wallet frame asked the node for the height");
    QVERIFY2(fixture.client->m_cached_tip_time == -1, "a window without a wallet frame asked the node for the tip's time");
}

void AbyssTests::overviewColumnsAligned()
{
    // The two columns end on one line at every size: the left column's last
    // card shown stretches down to the right card's bottom, the CoinJoin row
    // stands under both, the stretched card keeps its content at the top, and
    // no card is squeezed below its natural height. Where the page is short,
    // its minimum grows instead, which the window follows (up to the screen);
    // the page is measured at its minimum too, as the window would hold it.
    if (!GUIUtil::fontsLoaded()) QSKIP("Card heights require a font-capable platform; run minimal:enable_fonts");
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    page.show(); Settle();
    page.coinJoinStatus(true); Settle();
    auto* balances = page.findChild<QFrame*>("frame");
    auto* staking = page.findChild<QFrame*>("frameStaking");
    auto* coinjoin = page.findChild<QFrame*>("frameCoinJoin");
    auto* right = page.findChild<QFrame*>("frame_2");
    auto* row = page.findChild<QWidget*>("coinJoinRow");
    auto* banner = page.findChild<QFrame*>("stakingBanner");
    auto* staking_button = page.findChild<QPushButton*>("stakingButton");
    auto* staking_word = page.findChild<QLabel*>("stakingState");
    auto* coinjoin_button = page.findChild<QPushButton*>("toggleCoinJoin");
    auto* show = page.findChild<QPushButton*>("coinJoinRowShow");
    QVERIFY(balances && staking && coinjoin && right && row && banner && staking_button && staking_word && coinjoin_button && show);
    QVERIFY(coinjoin->isHidden());
    QVERIFY(row->isVisible());
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    QStringList found;
    std::map<QString, int> minimum_height;
    const auto check = [&](const QString& state) {
        QWidget* last = coinjoin->isHidden() ? static_cast<QWidget*>(staking) : static_cast<QWidget*>(coinjoin);
        // The card's lowest content: a locked wallet's staking card has only its word.
        QWidget* content = last == staking ? (staking_button->isHidden() ? static_cast<QWidget*>(staking_word) : staking_button)
                                           : static_cast<QWidget*>(coinjoin_button);
        std::optional<int> content_offset;
        minimum_height[state] = page.minimumSizeHint().height();
        // No card of the column may be shrunk by its layout below its size hint
        // (no ShrinkFlag). On this platform the balances card's minimum equals
        // its size hint anyway; natively (the #378 trial at 175%) it was smaller,
        // and the window's minimum let the card go down to it.
        for (QWidget* card : {static_cast<QWidget*>(balances), static_cast<QWidget*>(staking), static_cast<QWidget*>(coinjoin)}) {
            if (card->isHidden()) continue;
            qInfo().noquote() << "OVERVIEW_COLUMNS_CARD" << state << card->objectName() << "hint" << card->sizeHint().height()
                              << "minimum" << card->minimumSizeHint().height() << "policy" << int(card->sizePolicy().verticalPolicy());
            if (card->sizePolicy().verticalPolicy() & QSizePolicy::ShrinkFlag) {
                found << QString("%1: %2 may be shrunk below its natural height (vertical policy %3)")
                             .arg(state, card->objectName()).arg(int(card->sizePolicy().verticalPolicy()));
            }
        }
        for (int width : {0, 1280, 1920, 2560}) {
            for (int height : {0, 850, 1100}) {
                page.resize(std::max(width, page.minimumWidth()), std::max(height, page.minimumSizeHint().height()));
                Settle();
                const QString at = QString("%1 at %2x%3").arg(state).arg(page.width()).arg(page.height());
                const int left_bottom = OnPage(page, last).bottom();
                const int right_bottom = OnPage(page, right).bottom();
                if (qAbs(left_bottom - right_bottom) > 1) {
                    found << QString("%1: the left column ends at %2, the right card at %3").arg(at).arg(left_bottom).arg(right_bottom);
                }
                // The last card may only grow; every other one keeps exactly its natural height,
                // which for a card with wrapping text (the staking card's line) is its height at
                // its width, not the size hint's guess at a narrower one.
                for (QWidget* card : {static_cast<QWidget*>(balances), static_cast<QWidget*>(staking), static_cast<QWidget*>(coinjoin)}) {
                    if (card->isHidden()) continue;
                    const int natural = card->hasHeightForWidth() ? card->heightForWidth(card->width()) : card->sizeHint().height();
                    if (card->height() < natural) {
                        found << QString("%1: %2 squeezed to %3 of %4").arg(at, card->objectName()).arg(card->height()).arg(natural);
                    } else if (card != last && card->height() != natural) {
                        found << QString("%1: %2 stretched to %3 of %4, not the last card").arg(at, card->objectName()).arg(card->height()).arg(natural);
                    }
                }
                if (row->isVisible() && OnPage(page, row).top() <= std::max(left_bottom, right_bottom)) {
                    found << QString("%1: the CoinJoin row at %2 is not under the columns (%3)").arg(at).arg(OnPage(page, row).top()).arg(right_bottom);
                }
                const int offset = content->mapTo(last, QPoint()).y();
                if (!content_offset) content_offset = offset;
                if (offset != *content_offset) {
                    found << QString("%1: %2 moved inside the stretched card, %3 not %4").arg(at, content->objectName()).arg(offset).arg(*content_offset);
                }
                if (!output.isEmpty() && (width == 1280 || width == 2560) && height != 1100) {
                    QVERIFY(QDir().mkpath(output));
                    QVERIFY(PageImage(page).save(QDir(output).filePath(QString("Abyss-columns-%1-%2x%3.png").arg(state).arg(width).arg(height ? height : 0))));
                }
            }
        }
    };
    page.setStakingStatus(StakingCase("off")); Settle();
    QVERIFY(banner->isHidden());
    check("staking-unlocked");
    page.setStakingStatus(StakingCase("locked")); Settle();
    QVERIFY(banner->isVisible());
    check("staking-locked");
    // The banner's room comes out of the staking card's line and button, not
    // out of the balances card: the locked page asks for no more height than
    // the unlocked one (overviewLockedFits has the window's side of it).
    if (minimum_height["staking-locked"] > minimum_height["staking-unlocked"]) {
        found << QString("the locked page's minimum %1 is above the unlocked one's %2")
                     .arg(minimum_height["staking-locked"]).arg(minimum_height["staking-unlocked"]);
    }
    show->click(); Settle();
    QVERIFY(coinjoin->isVisible());
    QVERIFY(row->isHidden());
    check("coinjoin-locked");
    page.setStakingStatus(StakingCase("off")); Settle();
    check("coinjoin-unlocked");
    for (const QString& line : found) qInfo().noquote() << "OVERVIEW_COLUMNS" << line;
    QCOMPARE(found.join("\n"), QString());
}

void AbyssTests::overviewLockedFits()
{
    // The window holds the page under the screen (applyModernWindowMinimum),
    // and a page given less than its minimum is squeezed, the biggest card
    // first: at 175% on a 2560x1600 display the locked page, banner and all,
    // asked for some 70 pixels more than the screen had, and the balances
    // card gave them. The banner's room now comes out of the staking card,
    // which keeps to its word on a locked wallet: held at the unlocked page's
    // minimum, as that window held it, the locked page squeezes no card. The
    // total's row follows its font both ways instead of keeping a size the
    // total once had. Also run at QT_SCALE_FACTOR=1.75; the family is the
    // one the native trial showed.
    if (!GUIUtil::fontsLoaded()) QSKIP("Card heights require a font-capable platform; run minimal:enable_fonts");
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    GUIUtil::setFontFamily(GUIUtil::FontFamily::Roboto);
    GUIUtil::setFontScale(0);
    // A child page, as in the wallet's stack: its own minimum height stays 0,
    // so the host can give it less than its layout asks for, as the window can.
    QWidget host;
    auto* page = new OverviewPage(&host);
    page->setClientModel(fixture.client.get());
    page->setWalletModel(fixture.model.get());
    const auto hold = [&](int width, int height) {
        width = std::max(width, page->minimumWidth());
        host.resize(width, height);
        page->setGeometry(0, 0, width, height);
        Settle();
    };
    hold(1280, 850);
    host.show(); Settle();
    page->coinJoinStatus(true); Settle();
    auto* balances = page->findChild<QFrame*>("frame");
    auto* staking = page->findChild<QFrame*>("frameStaking");
    auto* banner = page->findChild<QFrame*>("stakingBanner");
    auto* unlock = page->findChild<QPushButton*>("stakingBannerUnlock");
    auto* word = page->findChild<QLabel*>("stakingState");
    auto* detail = page->findChild<QLabel*>("stakingDetail");
    auto* button = page->findChild<QPushButton*>("stakingButton");
    auto* total = page->findChild<QLabel*>("labelTotal");
    auto* blank = page->findChild<QLabel*>("balanceBlankLine");
    QVERIFY(balances && staking && banner && unlock && word && detail && button && total && blank);
    QVERIFY(page->findChild<QFrame*>("frameCoinJoin")->isHidden());
    interfaces::WalletBalances zero{};
    interfaces::WalletBalances large{};
    large.balance = 50'820'975 * COIN + 99 * COIN / 100;
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    QStringList found;
    struct Case { const char* name; const interfaces::WalletBalances* balances; bool privacy; };
    const std::vector<Case> cases{{"zero", &zero, false}, {"large", &large, false}, {"discreet", &large, true}};
    for (const Case& which : cases) {
        page->setPrivacy(which.privacy);
        page->setBalance(*which.balances); Settle();
        for (int width : {0, 1280, 2560}) {
            page->setStakingStatus(StakingCase("off")); Settle();
            hold(width, page->minimumSizeHint().height());
            const int open_minimum = page->minimumSizeHint().height();
            page->setStakingStatus(StakingCase("locked")); Settle();
            const QString at = QString("%1 at width %2").arg(which.name).arg(page->width());
            if (banner->isHidden() || unlock->isHidden() || word->isHidden() || !detail->isHidden() || !button->isHidden()) {
                found << QString("%1: locked, the card is not the word alone under the banner (banner %2, unlock %3, word %4, line %5, button %6)")
                             .arg(at).arg(!banner->isHidden()).arg(!unlock->isHidden()).arg(!word->isHidden()).arg(!detail->isHidden()).arg(!button->isHidden());
            }
            const int locked_minimum = page->minimumSizeHint().height();
            qInfo().noquote() << "OVERVIEW_LOCKED_FITS" << at << "unlocked minimum" << open_minimum << "locked minimum" << locked_minimum
                              << "banner" << banner->height() << "DPR" << page->devicePixelRatioF();
            if (locked_minimum > open_minimum) {
                found << QString("%1: the locked page asks for %2, the unlocked one for %3").arg(at).arg(locked_minimum).arg(open_minimum);
            }
            // Held where the unlocked page stood, as the window under the screen holds it.
            hold(page->width(), open_minimum);
            for (QWidget* card : {static_cast<QWidget*>(balances), static_cast<QWidget*>(staking)}) {
                const int natural = card->hasHeightForWidth() ? card->heightForWidth(card->width()) : card->sizeHint().height();
                if (card->height() < natural) {
                    found << QString("%1: %2 squeezed to %3 of %4").arg(at, card->objectName()).arg(card->height()).arg(natural);
                }
            }
            // The whole amount, and the line under it, inside the card and apart.
            const QRect card_inside = balances->contentsRect().translated(balances->mapTo(page, QPoint()));
            for (QLabel* label : {total, blank}) {
                if (label->isHidden()) continue;
                if (OnPage(*page, label).bottom() > card_inside.bottom()) {
                    found << QString("%1: %2 ends at %3, under the card's inside (%4)").arg(at, label->objectName())
                                 .arg(OnPage(*page, label).bottom()).arg(card_inside.bottom());
                }
            }
            if (!blank->isHidden() && OnPage(*page, blank).top() <= OnPage(*page, total).bottom()) {
                found << QString("%1: the blank line at %2 is not under the total (%3)").arg(at).arg(OnPage(*page, blank).top()).arg(OnPage(*page, total).bottom());
            }
            // A line's box may round up from the font's height by one pixel either way.
            if (total->contentsRect().height() + 1 < total->fontMetrics().height()) {
                found << QString("%1: the total has %2 of %3 pixels").arg(at).arg(total->contentsRect().height()).arg(total->fontMetrics().height());
            }
            if (!output.isEmpty() && width == 1280) {
                QVERIFY(QDir().mkpath(output));
                QVERIFY(PageImage(*page).save(QDir(output).filePath(QString("Abyss-locked-fits-%1.png").arg(which.name))));
            }
        }
    }
    // The total's row: under a smaller font it comes down, and it goes back up with the hero size.
    page->setPrivacy(false);
    page->setStakingStatus(StakingCase("off"));
    page->setBalance(zero); Settle();
    hold(1280, 850);
    const qreal hero_font = total->font().pointSizeF();
    const int hero_row = total->minimumHeight();
    const int hero_card = balances->sizeHint().height();
    page->setBalance(large); Settle();
    const QString row = QString("hero %1 pt, row %2, card %3; large %4 pt, row %5, card %6")
                            .arg(hero_font).arg(hero_row).arg(hero_card)
                            .arg(total->font().pointSizeF()).arg(total->minimumHeight()).arg(balances->sizeHint().height());
    qInfo().noquote() << "OVERVIEW_TOTAL_ROW" << row;
    QVERIFY2(total->font().pointSizeF() < hero_font, qPrintable(row));
    if (total->minimumHeight() >= hero_row) found << "the total's row kept its hero height: " + row;
    if (balances->sizeHint().height() >= hero_card) found << "the balances card kept its hero height: " + row;
    // Its contents, inside the margins (general.css gives the total a negative bottom margin), hold the text.
    const QMargins margins = total->contentsMargins();
    if (total->minimumHeight() - margins.top() - margins.bottom() + 1 < total->fontMetrics().height()) {
        found << QString("the total's row is lower than its text (margins %1, %2): ").arg(margins.top()).arg(margins.bottom()) + row;
    }
    page->setBalance(zero); Settle();
    if (total->minimumHeight() != hero_row) found << QString("back at zero, the total's row is %1, not %2").arg(total->minimumHeight()).arg(hero_row);
    // The recent transactions list does not hold the row open in Abyss (the
    // locked page above relies on it); a classic theme keeps its room for
    // every row, and Abyss takes it back off after a switch. (The empty
    // list's message may raise the Abyss figure to what it needs.)
    auto* list = page->findChild<QListView*>("listTransactions");
    QVERIFY(list);
    const int abyss_list = list->minimumHeight();
    Theme("Light"); Settle();
    const int classic_list = list->minimumHeight();
    Theme("Abyss"); Settle();
    qInfo().noquote() << "OVERVIEW_LOCKED_FITS list minimum: Abyss" << abyss_list << "Light" << classic_list << "Abyss again" << list->minimumHeight();
    if (abyss_list >= classic_list || list->minimumHeight() >= classic_list) {
        found << QString("the list's minimum: Abyss %1, Light %2, Abyss again %3").arg(abyss_list).arg(classic_list).arg(list->minimumHeight());
    }
    for (const QString& line : found) qInfo().noquote() << "OVERVIEW_LOCKED_FITS" << line;
    QCOMPARE(found.join("\n"), QString());
}

namespace {
//! The wallet's receiving addresses, as its address list has them.
QStringList ReceivingAddresses(AddressTableModel* table)
{
    QStringList found;
    for (int row = 0; row < table->rowCount({}); ++row) {
        const QModelIndex address = table->index(row, AddressTableModel::Address, QModelIndex());
        if (address.data(AddressTableModel::TypeRole).toString() == AddressTableModel::Receive) {
            found << address.data(Qt::EditRole).toString();
        }
    }
    return found;
}
//! A payment of one coin (or `amount`) to `address` from nowhere in particular:
//! the wallet's transaction list names the address from then on. Unconfirmed,
//! so it does not count towards the balance yet.
bool PayTo(CWallet& wallet, const QString& address, uint32_t n, CAmount amount = COIN)
{
    CMutableTransaction payment;
    payment.vin.emplace_back(COutPoint(uint256S("0100000000000000000000000000000000000000000000000000000000000000"), n));
    payment.vout.emplace_back(amount, GetScriptForDestination(DecodeDestination(address.toStdString())));
    return wallet.AddToWallet(MakeTransactionRef(std::move(payment)), CWalletTx::Confirmation{}) != nullptr;
}
//! The "digits" setting for one test, put back afterwards.
struct Digits {
    QVariant before{QSettings().value("digits")};
    explicit Digits(int digits) { QSettings().setValue("digits", QString::number(digits)); }
    ~Digits()
    {
        if (before.isValid()) QSettings().setValue("digits", before); else QSettings().remove("digits");
    }
};
} // namespace

void AbyssTests::abyssUnitsFormat_data()
{
    QTest::addColumn<int>("unit");
    QTest::addColumn<qint64>("amount");
    QTest::addColumn<bool>("plus");
    QTest::addColumn<bool>("floor");
    QTest::addColumn<int>("digits");
    QTest::addColumn<QString>("number");
    const int D = BitcoinUnits::DASH, M = BitcoinUnits::mDASH, U = BitcoinUnits::uDASH, S = BitcoinUnits::duffs;
    const auto row = [](const char* name, int unit, qint64 amount, bool plus, bool floor, int digits, const char* number) {
        QTest::newRow(name) << unit << amount << plus << floor << digits << Thin(number);
    };
    row("zero", D, 0, false, true, 2, "0");
    row("half", D, COIN / 2, false, true, 2, "0.5");
    row("one", D, COIN, false, true, 2, "1");
    row("twelve point three", D, 1230000000, false, true, 2, "12.3");
    row("one and a duff, floored", D, COIN + 1, false, true, 2, "1");
    row("below the floor, exact", D, 300000, false, true, 2, "0.003");
    row("935 million", D, 935000000 * COIN, false, true, 2, "935 000 000");
    row("plus sign", D, COIN / 2, true, true, 2, "+0.5");
    row("negative", D, -COIN / 2, true, true, 2, "-0.5");
    row("negative below the floor", D, -300000, false, true, 2, "-0.003");
    row("cut, not rounded", D, 129900000, false, true, 2, "1.29");
    row("digits 8", D, COIN + 1, false, true, 8, "1.00000001");
    row("digits 8, half", D, COIN / 2, false, true, 8, "0.5");
    row("digits 0", D, 3 * COIN / 2, false, true, 0, "1");
    row("digits 0, below", D, COIN / 2, false, true, 0, "0.5");
    row("no floor", D, COIN + 1, false, false, 2, "1.00000001");
    row("no floor, whole", D, -COIN, false, false, 2, "-1");
    row("no floor, zero", D, 0, false, false, 2, "0");
    row("mDFCN", M, COIN, false, true, 2, "1 000");
    row("mDFCN, half", M, 150000, false, true, 2, "1.5");
    row("mDFCN, below the floor", M, 123, false, true, 2, "0.00123");
    row("uDFCN", U, 150, false, true, 2, "1.5");
    row("uDFCN, whole", U, 100, false, true, 2, "1");
    row("uDFCN, smallest", U, 1, false, true, 2, "0.01");
    row("duffs", S, 100, false, true, 2, "100");
    row("duffs, thousands", S, 1000, false, true, 2, "1 000");
    row("duffs, zero", S, 0, false, true, 2, "0");
}

void AbyssTests::abyssUnitsFormat()
{
    // Abyss's amounts (U3-C): no trailing zeros, no decimal point left alone,
    // cut to the "digits" setting where asked as BitcoinUnits::floorWithUnit
    // cuts, but a non-zero amount never cut to zero; the tooltip's text is
    // BitcoinUnits' own, every decimal.
    QFETCH(int, unit);
    QFETCH(qint64, amount);
    QFETCH(bool, plus);
    QFETCH(bool, floor);
    QFETCH(int, digits);
    QFETCH(QString, number);
    Digits setting(digits);
    QCOMPARE(AbyssUnits::number(unit, amount, plus, floor), number);
    QCOMPARE(AbyssUnits::format(unit, amount, plus, floor), number + QLatin1Char(' ') + BitcoinUnits::name(unit));
    QCOMPARE(AbyssUnits::exact(unit, amount, plus), BitcoinUnits::formatWithUnit(unit, amount, plus, BitcoinUnits::SeparatorStyle::ALWAYS));
    if (qstrcmp(QTest::currentDataTag(), "one and a duff, floored") == 0) {
        QCOMPARE(AbyssUnits::exact(unit, amount), QString("1.00000001 ") + BitcoinUnits::name(unit));
    }
}

void AbyssTests::overviewPlainAmounts()
{
    // The Overview's nine amounts in Abyss: no trailing zeros, cut to the
    // "digits" setting as before but never to zero; each tooltip has the exact
    // amount above the form's explanation (labelAnonymized has none). Discreet
    // mode masks as before and leaves only the explanation. A classic theme
    // shows exactly what it showed, text and tooltip, and a switch back to
    // Abyss formats both again.
    RestoreAppearance restore;
    Digits digits(2);
    Theme("Light");
    WalletFixture fixture(m_node);
    OverviewPage page;
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    page.show(); Settle();
    const int unit = fixture.options->getDisplayUnit();
    interfaces::WalletBalances balances;
    balances.balance = 935000000 * COIN;
    balances.unconfirmed_balance = COIN / 2;
    balances.immature_balance = COIN + 1;
    balances.anonymized_balance = 300000;
    balances.watch_only_balance = 2 * COIN;
    balances.unconfirmed_watch_only_balance = 0;
    balances.immature_watch_only_balance = COIN / 4;
    struct Amount { const char* label; CAmount amount; const char* abyss; };
    const std::vector<Amount> amounts{
        {"labelBalance", balances.balance, "935 000 000"},
        {"labelUnconfirmed", balances.unconfirmed_balance, "0.5"},
        {"labelImmature", balances.immature_balance, "1"},
        {"labelAnonymized", balances.anonymized_balance, "0.003"},
        {"labelTotal", balances.balance + balances.unconfirmed_balance + balances.immature_balance, "935 000 001.5"},
        {"labelWatchAvailable", balances.watch_only_balance, "2"},
        {"labelWatchPending", balances.unconfirmed_watch_only_balance, "0"},
        {"labelWatchImmature", balances.immature_watch_only_balance, "0.25"},
        {"labelWatchTotal", balances.watch_only_balance + balances.unconfirmed_watch_only_balance + balances.immature_watch_only_balance, "2.25"}};
    page.setBalance(balances); Settle();

    // The classic theme first: today's text, and the form's tooltip, which
    // the checks below compare against.
    std::map<QString, QString> form;
    const auto classic = [&](const QString& what) {
        for (const Amount& a : amounts) {
            auto* label = page.findChild<QLabel*>(a.label);
            QVERIFY2(label, a.label);
            QCOMPARE(label->text(), BitcoinUnits::floorHtmlWithPrivacy(unit, a.amount, BitcoinUnits::SeparatorStyle::ALWAYS, false));
            if (form.count(a.label)) QVERIFY2(label->toolTip() == form[a.label], qPrintable(what + ": " + a.label + " " + label->toolTip()));
            form[a.label] = label->toolTip();
        }
    };
    classic("Light");
    QCOMPARE(form["labelBalance"], QString("Your current spendable balance"));
    QVERIFY(form["labelAnonymized"].isEmpty());
    const auto abyss = [&](const QString& what) {
        for (const Amount& a : amounts) {
            auto* label = page.findChild<QLabel*>(a.label);
            QVERIFY2(label->text() == Thin(a.abyss) + QLatin1Char(' ') + BitcoinUnits::name(unit),
                     qPrintable(what + ": " + a.label + " reads " + label->text()));
            const QString exact = BitcoinUnits::formatWithUnit(unit, a.amount, false, BitcoinUnits::SeparatorStyle::ALWAYS);
            const QString tip = form[a.label].isEmpty() ? exact : exact + QLatin1Char('\n') + form[a.label];
            QVERIFY2(label->toolTip() == tip, qPrintable(what + ": " + a.label + " tooltip " + label->toolTip()));
        }
    };
    Theme("Abyss"); Settle();
    abyss("Abyss");
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) QVERIFY(QDir().mkpath(output) && page.grab().save(QDir(output).filePath("Abyss-overview-plain.png")));

    // Discreet mode: the mask as before, and the explanation alone.
    page.setPrivacy(true); Settle();
    for (const Amount& a : amounts) {
        auto* label = page.findChild<QLabel*>(a.label);
        QCOMPARE(label->text(), BitcoinUnits::floorWithPrivacy(unit, a.amount, BitcoinUnits::SeparatorStyle::ALWAYS, true));
        QCOMPARE(label->toolTip(), form[a.label]);
    }
    page.setPrivacy(false); Settle();
    abyss("discreet mode off");

    Theme("Light"); Settle();
    classic("back in Light");
    Theme("Abyss"); Settle();
    abyss("back in Abyss");
}

void AbyssTests::overviewRecentTooltip()
{
    // A recent-transactions row shows its amount cut to the "digits" setting.
    // In Abyss its tooltip is the model's own text with one more line, the
    // exact amount. Discreet mode hides the list. A classic theme shows the
    // model's tooltip alone.
    RestoreAppearance restore;
    Digits digits(2);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    QVERIFY(PayTo(*fixture.wallet, own, 0, COIN + 1));
    OverviewPage page;
    // The recent list is set up from the client model's CoinJoin state.
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    page.show(); Settle();
    auto* list = page.findChild<QListView*>("listTransactions");
    QVERIFY(list && list->isVisible());
    QVERIFY(list->model() && list->model()->rowCount() == 1);
    const QModelIndex row = list->model()->index(0, list->modelColumn());
    QCOMPARE(row.data(TransactionTableModel::AmountRole).toLongLong(), COIN + 1);
    const QString name = BitcoinUnits::name(fixture.options->getDisplayUnit());
    // What the row's tooltip says, read as soon as the view has handled the
    // help event: on minimal no window is active and there is no pointer, so
    // a tooltip may close again on the next pass of the event loop.
    const auto tip = [&] {
        QToolTip::hideText(); Settle();
        const QPoint at = list->visualRect(row).center();
        QHelpEvent help(QEvent::ToolTip, at, list->viewport()->mapToGlobal(at));
        QCoreApplication::sendEvent(list->viewport(), &help);
        const QString shown = QToolTip::text();
        QToolTip::hideText();
        return shown;
    };
    const auto own_tip = [&] { return row.data(Qt::ToolTipRole).toString(); };
    const auto says = [&](const QString& expected, const char* what) {
        const QString shown = tip();
        QVERIFY2(shown == expected, qPrintable(QString("%1: shown \"%2\", expected \"%3\"").arg(what, shown, expected)));
    };
    QVERIFY(!own_tip().isEmpty() && !own_tip().contains("Amount"));
    says(own_tip() + QString("\nAmount: +1.00000001 ") + name, "Abyss");
    if (QTest::currentTestFailed()) return;

    page.setPrivacy(true); Settle();
    QVERIFY(!list->isVisible());
    page.setPrivacy(false); Settle();
    QVERIFY(list->isVisible());

    Theme("Light"); Settle();
    says(own_tip(), "Light");
    Theme("Abyss"); Settle();
    says(own_tip() + QString("\nAmount: +1.00000001 ") + name, "back in Abyss");
    Settle();
}

void AbyssTests::transactionAmountBrackets()
{
    // An amount the balance does not count yet is in brackets in the
    // Transactions table, in every theme: a payment not yet in a block, a
    // stake and a block reward still maturing. A confirmed payment has none,
    // and neither has a masternode reward (the exception the code always
    // meant). What leaves the screen (copy, export) never has them.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    const CScript to_own = GetScriptForDestination(DecodeDestination(own.toStdString()));
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
    QVERIFY(tip && tip->nHeight > 20);
    {
        LOCK(fixture.wallet->cs_wallet);
        fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
    QVERIFY(deep);
    const CWalletTx::Confirmation in_tip(CWalletTx::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 1);
    const CWalletTx::Confirmation deep_down(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1);
    const auto add = [&](CMutableTransaction tx, const CWalletTx::Confirmation& confirmation) {
        return fixture.wallet->AddToWallet(MakeTransactionRef(std::move(tx)), confirmation) != nullptr;
    };
    // A payment from elsewhere, not yet in a block.
    CMutableTransaction pending;
    pending.vin.emplace_back(COutPoint(uint256S("0400000000000000000000000000000000000000000000000000000000000000"), 0));
    pending.vout.emplace_back(1 * COIN, to_own);
    QVERIFY(add(pending, CWalletTx::Confirmation{}));
    // A payment eleven blocks deep.
    CMutableTransaction settled;
    settled.vin.emplace_back(COutPoint(uint256S("0500000000000000000000000000000000000000000000000000000000000000"), 0));
    settled.vout.emplace_back(2 * COIN, to_own);
    QVERIFY(add(settled, deep_down));
    // A stake in the tip: its first output empty, the reward to the wallet.
    CMutableTransaction stake;
    stake.vin.emplace_back(COutPoint(uint256S("0600000000000000000000000000000000000000000000000000000000000000"), 0));
    // An empty output (a default CTxOut is a null one, value -1, not empty).
    stake.vout.emplace_back(0, CScript());
    stake.vout.emplace_back(3 * COIN, to_own);
    QVERIFY(CTransaction(stake).IsCoinStake());
    QVERIFY(add(stake, in_tip));
    // Two coinbases in the tip: one pays the wallet as a masternode (its
    // second output), the other the block reward (its first).
    CMutableTransaction masternode;
    masternode.vin.resize(1);
    masternode.vin[0].prevout.SetNull();
    masternode.vin[0].scriptSig = CScript() << tip->nHeight << OP_1;
    masternode.vout.emplace_back(0, CScript());
    masternode.vout.emplace_back(4 * COIN, to_own);
    QVERIFY(CTransaction(masternode).IsMasternodeReward());
    QVERIFY(add(masternode, in_tip));
    CMutableTransaction mined;
    mined.vin.resize(1);
    mined.vin[0].prevout.SetNull();
    mined.vin[0].scriptSig = CScript() << tip->nHeight << OP_2;
    mined.vout.emplace_back(5 * COIN, to_own);
    QVERIFY(CTransaction(mined).IsCoinBase());
    QVERIFY(add(mined, in_tip));
    Settle();

    struct Row { int coins; int type; int status; bool brackets; };
    const std::vector<Row> rows{
        {1, TransactionRecord::RecvWithAddress, TransactionStatus::Unconfirmed, true},
        {2, TransactionRecord::RecvWithAddress, TransactionStatus::Confirmed, false},
        {3, TransactionRecord::Staked, TransactionStatus::Immature, true},
        {4, TransactionRecord::MasternodeReward, TransactionStatus::Immature, false},
        {5, TransactionRecord::Generated, TransactionStatus::Immature, true}};
    TransactionTableModel* model = fixture.model->getTransactionTableModel();
    QCOMPARE(model->rowCount({}), int(rows.size()));
    const int unit = fixture.options->getDisplayUnit();
    const auto cell = [&](int coins) {
        for (int r = 0; r < model->rowCount({}); ++r) {
            const QModelIndex index = model->index(r, TransactionTableModel::Amount);
            if (index.data(TransactionTableModel::AmountRole).toLongLong() == coins * COIN) return index;
        }
        return QModelIndex();
    };
    TransactionView view;
    view.setModel(fixture.model.get());
    view.resize(1280, 420);
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    for (const char* theme : {"Light", "Dark", "Traditional", "Abyss"}) {
        Theme(theme);
        view.show(); Settle();
        const bool abyss = qstrcmp(theme, "Abyss") == 0;
        for (const Row& row : rows) {
            const QString what = QString("%1, %2 coins").arg(theme).arg(row.coins);
            const QModelIndex index = cell(row.coins);
            QVERIFY2(index.isValid(), qPrintable(what));
            // The case is what it says.
            QVERIFY2(index.data(TransactionTableModel::TypeRole).toInt() == row.type, qPrintable(what + ": type " + index.data(TransactionTableModel::TypeRole).toString()));
            QVERIFY2(index.data(TransactionTableModel::StatusRole).toInt() == row.status, qPrintable(what + ": status " + index.data(TransactionTableModel::StatusRole).toString()));
            const CAmount amount = row.coins * COIN;
            const QString number = abyss ? AbyssUnits::number(unit, amount) : BitcoinUnits::format(unit, amount, false, BitcoinUnits::SeparatorStyle::ALWAYS);
            const QString shown = index.data(Qt::DisplayRole).toString();
            QVERIFY2(shown == (row.brackets ? QLatin1Char('[') + number + QLatin1Char(']') : number), qPrintable(what + ": " + shown));
            // What leaves the screen has no brackets in any theme.
            QCOMPARE(index.data(TransactionTableModel::FormattedAmountRole).toString(), BitcoinUnits::format(unit, amount, false, BitcoinUnits::SeparatorStyle::NEVER));
            QVERIFY2(!index.data(TransactionTableModel::TxPlainTextRole).toString().contains(QLatin1Char('[')), qPrintable(what));
        }
        if (!output.isEmpty()) QVERIFY(QDir().mkpath(output) && PageImage(view).save(QDir(output).filePath(QString("%1-transactions-brackets.png").arg(theme))));
    }
}

void AbyssTests::transactionsPlainAmounts()
{
    // The Transactions table's Amount column in Abyss: every decimal the
    // amount has, without the trailing zeros, the brackets of an amount that
    // does not count yet kept, the exact text in the cell's tooltip. What
    // leaves the screen (copy, export, sorting, the amount filter) stays
    // exact. A classic theme shows all eight decimals; a theme switch changes
    // what the view shows without resetting the model.
    RestoreAppearance restore;
    Theme("Light");
    WalletFixture fixture(m_node);
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    struct Case { CAmount amount; const char* abyss; };
    const std::vector<Case> cases{{COIN + 1, "1.00000001"}, {2 * COIN, "2"}, {COIN / 2, "0.5"}, {1000 * COIN, "1 000"}};
    for (uint32_t n = 0; n < cases.size(); ++n) QVERIFY(PayTo(*fixture.wallet, own, n, cases[n].amount));
    Settle();
    TransactionTableModel* model = fixture.model->getTransactionTableModel();
    QCOMPARE(model->rowCount({}), int(cases.size()));
    const int unit = fixture.options->getDisplayUnit();
    TransactionView view;
    view.setModel(fixture.model.get());
    view.resize(1280, 700);
    view.show(); Settle();
    auto* table = view.findChild<QTableView*>("transactionView");
    QVERIFY(table && table->model());
    QSignalSpy reset(model, &QAbstractItemModel::modelReset);
    // A row of the view and of the model, by amount.
    const auto cell = [](QAbstractItemModel* m, CAmount amount) {
        for (int r = 0; r < m->rowCount({}); ++r) {
            const QModelIndex index = m->index(r, TransactionTableModel::Amount);
            if (index.data(TransactionTableModel::AmountRole).toLongLong() == amount) return index;
        }
        return QModelIndex();
    };
    // A text without the brackets of an amount that does not count yet (these
    // payments are in no block, so they have them), and the classic text
    // without the trailing zeros of its fraction, brackets kept: what Abyss
    // must show.
    const auto unbracketed = [](const QString& text) {
        return text.startsWith(QLatin1Char('[')) && text.endsWith(QLatin1Char(']')) ? text.mid(1, text.size() - 2) : text;
    };
    const auto trimmed = [&](const QString& classic_text) {
        QString number = unbracketed(classic_text);
        const bool bracketed = number.size() != classic_text.size();
        if (number.contains(QLatin1Char('.'))) {
            while (number.endsWith(QLatin1Char('0'))) number.chop(1);
            if (number.endsWith(QLatin1Char('.'))) number.chop(1);
        }
        return bracketed ? QLatin1Char('[') + number + QLatin1Char(']') : number;
    };
    std::map<CAmount, QString> classic_texts;
    const auto shows = [&](bool modern, const QString& what) {
        for (const Case& c : cases) {
            const QModelIndex index = cell(model, c.amount);
            const QModelIndex shown = cell(table->model(), c.amount);
            QVERIFY2(index.isValid() && shown.isValid(), qPrintable(what));
            const QString plain = BitcoinUnits::format(unit, c.amount, false, BitcoinUnits::SeparatorStyle::ALWAYS);
            const QString text = index.data(Qt::DisplayRole).toString();
            if (modern) {
                QVERIFY2(classic_texts.count(c.amount), qPrintable(what));
                QVERIFY2(text == trimmed(classic_texts[c.amount]) && unbracketed(text) == Thin(c.abyss), qPrintable(what + ": " + text));
            } else {
                QVERIFY2(unbracketed(text) == plain, qPrintable(what + ": " + text));
                classic_texts[c.amount] = text;
            }
            QCOMPARE(shown.data(Qt::DisplayRole).toString(), text);
            const QString row_tip = index.sibling(index.row(), TransactionTableModel::Date).data(Qt::ToolTipRole).toString();
            QVERIFY(!row_tip.isEmpty());
            const QString exact = BitcoinUnits::formatWithUnit(unit, c.amount, false, BitcoinUnits::SeparatorStyle::ALWAYS);
            QCOMPARE(index.data(Qt::ToolTipRole).toString(), modern ? exact : row_tip);
            QCOMPARE(shown.data(Qt::ToolTipRole).toString(), modern ? exact : row_tip);
            // What leaves the screen does not change with the theme.
            const QString unseparated = BitcoinUnits::format(unit, c.amount, false, BitcoinUnits::SeparatorStyle::NEVER);
            QCOMPARE(index.data(TransactionTableModel::FormattedAmountRole).toString(), unseparated);
            QVERIFY(index.data(TransactionTableModel::TxPlainTextRole).toString().contains(unseparated));
            QCOMPARE(index.data(TransactionTableModel::AmountRole).toLongLong(), qint64(c.amount));
            QCOMPARE(index.data(Qt::EditRole).toLongLong(), qint64(c.amount));
        }
    };
    shows(false, "Light");
    Theme("Abyss"); Settle();
    shows(true, "Abyss");
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) QVERIFY(QDir().mkpath(output) && view.grab().save(QDir(output).filePath("Abyss-transactions-plain.png")));
    Theme("Dark"); Settle();
    shows(false, "Dark");
    Theme("Abyss"); Settle();
    shows(true, "back in Abyss");
    QCOMPARE(reset.count(), 0);
}

//! A block reward paid to the wallet's address: a row of the type the table calls "Mined".
static bool MineTo(CWallet& wallet, const QString& address, CAmount amount)
{
    CMutableTransaction reward;
    reward.vin.resize(1);
    reward.vin[0].prevout.SetNull();
    reward.vin[0].scriptSig = CScript() << 1 << OP_0;
    reward.vout.emplace_back(amount, GetScriptForDestination(DecodeDestination(address.toStdString())));
    return wallet.AddToWallet(MakeTransactionRef(std::move(reward)), CWalletTx::Confirmation{}) != nullptr;
}

void AbyssTests::transactionTypeList()
{
    // The type filter has no "Mined": the coin is not mined. In every theme
    // each other choice keeps its name, its order and what it filtered (the
    // four after "Mined" stand a row higher: transactionTypeSaved), the
    // CoinJoin ones are still the ones that hide with CoinJoin off, and a
    // row of that type (a first block's reward) is listed under its own name
    // by the two choices that listed it before.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    QVERIFY(PayTo(*fixture.wallet, own, 0, 3 * COIN));
    QVERIFY(MineTo(*fixture.wallet, own, 7 * COIN));
    Settle();
    QCOMPARE(fixture.model->getTransactionTableModel()->rowCount({}), 2);
    using Proxy = TransactionFilterProxy;
    using Record = TransactionRecord;
    const QString coinjoin = QString::fromStdString(gCoinJoinName);
    struct Choice { QString text; quint32 types; bool coinjoin; };
    const std::vector<Choice> choices{
        {TransactionView::tr("All"), Proxy::ALL_TYPES, false},
        {TransactionView::tr("Most Common"), Proxy::COMMON_TYPES, false},
        {TransactionView::tr("Received with"), Proxy::TYPE(Record::RecvWithAddress) | Proxy::TYPE(Record::RecvFromOther), false},
        {TransactionView::tr("Sent to"), Proxy::TYPE(Record::SendToAddress) | Proxy::TYPE(Record::SendToOther), false},
        {TransactionView::tr("%1 Send").arg(coinjoin), Proxy::TYPE(Record::CoinJoinSend), true},
        {TransactionView::tr("%1 Make Collateral Inputs").arg(coinjoin), Proxy::TYPE(Record::CoinJoinMakeCollaterals), true},
        {TransactionView::tr("%1 Create Denominations").arg(coinjoin), Proxy::TYPE(Record::CoinJoinCreateDenominations), true},
        {TransactionView::tr("%1 Mixing").arg(coinjoin), Proxy::TYPE(Record::CoinJoinMixing), true},
        {TransactionView::tr("%1 Collateral Payment").arg(coinjoin), Proxy::TYPE(Record::CoinJoinCollateralPayment), true},
        {TransactionView::tr("To yourself"), Proxy::TYPE(Record::SendToSelf), false},
        {TransactionView::tr("Platform Transfer"), Proxy::TYPE(Record::PlatformTransfer), false},
        {TransactionView::tr("Masternode Reward"), Proxy::TYPE(Record::MasternodeReward), false},
        {TransactionView::tr("Other"), Proxy::TYPE(Record::Other), false},
        {TransactionView::tr("Staked"), Proxy::TYPE(Record::Staked), false}};
    const bool coinjoin_on = fixture.model->node().coinJoinOptions().isEnabled();
    const QVariant type_setting = QSettings().value("transactionType");
    for (const char* theme : {"Light", "Dark", "Traditional", "Abyss"}) {
        Theme(theme);
        TransactionView view;
        view.setModel(fixture.model.get());
        view.resize(1280, 420);
        view.show(); Settle();
        QComboBox* type = nullptr;
        for (QComboBox* combo : view.findChildren<QComboBox*>()) {
            if (combo->findText(TransactionView::tr("Most Common")) >= 0) type = combo;
        }
        auto* table = view.findChild<QTableView*>("transactionView");
        QVERIFY2(type && table, theme);
        auto* list = qobject_cast<QListView*>(type->view());
        QVERIFY2(list, theme);
        QStringList shown;
        for (int i = 0; i < type->count(); ++i) shown << type->itemText(i);
        QVERIFY2(type->count() == int(choices.size()), qPrintable(QString("%1: %2").arg(theme, shown.join(" | "))));
        QVERIFY2(!shown.contains(TransactionView::tr("Mined")), qPrintable(QString("%1: %2").arg(theme, shown.join(" | "))));
        const bool abyss = qstrcmp(theme, "Abyss") == 0;
        for (int i = 0; i < type->count(); ++i) {
            const QString what = QString("%1, choice %2 (%3)").arg(theme).arg(i).arg(type->itemText(i));
            QVERIFY2(type->itemText(i) == (i == 0 && abyss ? TransactionView::tr("Any type") : choices[i].text), qPrintable(what));
            QVERIFY2(type->itemData(i).toUInt() == choices[i].types, qPrintable(what));
            QVERIFY2(type->itemData(i).toUInt() != Proxy::TYPE(Record::Generated), qPrintable(what));
            QVERIFY2(list->isRowHidden(i) == (choices[i].coinjoin && !coinjoin_on), qPrintable(what));
            // What the choice lists: the payment and the reward by their types.
            type->setCurrentIndex(i);
            view.chooseType(i);
            Settle();
            QStringList rows;
            for (int row = 0; row < table->model()->rowCount(); ++row) rows << table->model()->index(row, TransactionTableModel::Type).data().toString();
            rows.sort();
            QStringList wanted;
            if (choices[i].types & Proxy::TYPE(Record::Generated)) wanted << TransactionTableModel::tr("Mined");
            if (choices[i].types & Proxy::TYPE(Record::RecvWithAddress)) wanted << TransactionTableModel::tr("Received with");
            wanted.sort();
            QVERIFY2(rows == wanted, qPrintable(QString("%1: lists %2").arg(what, rows.join(" | "))));
        }
        // The two that listed the reward before still do.
        QVERIFY2((choices[0].types & Proxy::TYPE(Record::Generated)) && (choices[1].types & Proxy::TYPE(Record::Generated)), theme);
    }
    if (type_setting.isValid()) QSettings().setValue("transactionType", type_setting); else QSettings().remove("transactionType");
}

//! The saved row of the Transactions type filter for one test, put back
//! afterwards.
struct SavedTypeRow {
    QVariant before{QSettings().value("transactionType")};
    ~SavedTypeRow()
    {
        if (before.isValid()) QSettings().setValue("transactionType", before); else QSettings().remove("transactionType");
    }
};
//! The type filter's box of a Transactions page.
static QComboBox* TypeFilter(const TransactionView& view)
{
    for (QComboBox* combo : view.findChildren<QComboBox*>()) {
        if (combo->findText(TransactionView::tr("Most Common")) >= 0) return combo;
    }
    return nullptr;
}
//! The rows of v23.0.0's type filter: one more than now, "Mined" the eleventh.
static constexpr int TYPE_ROWS_OF_V23_0_0{15};
//! What "transactionType" can hold: each row v23.0.0 saved, numbers that never
//! were a row, and values that are no number.
static QList<QVariant> SavedTypeRows()
{
    QList<QVariant> saved;
    for (int row = 0; row < TYPE_ROWS_OF_V23_0_0; ++row) saved << row;
    saved << -1 << TYPE_ROWS_OF_V23_0_0 << 99 << std::numeric_limits<int>::max() << std::numeric_limits<int>::min() << QString("Staked") << QString();
    return saved;
}

static QString WatchAddress(WalletFixture& fixture);

void AbyssTests::transactionTypeSaved()
{
    // The type filter saves the row of its choice ("transactionType"), and
    // the list lost a row: what v23.0.0 saved from 10 up names another row
    // here, and its 14 ("Staked") names none. A wallet's page does not open
    // on the saved row, though, in v23.0.0 either: opening it ends on "Most
    // Common" (there on "All" with CoinJoin on), and saves that. So whatever
    // was saved, the page opens on that choice with the wallet's payment listed:
    // an upgrade leaves no page without a transaction under an empty box.
    // Every theme: the filter is not the look's.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    QVERIFY(PayTo(*fixture.wallet, own, 0, 3 * COIN));
    Settle();
    QCOMPARE(fixture.model->getTransactionTableModel()->rowCount({}), 1);
    SavedTypeRow put_back;
    struct RestoreEnabled {
        interfaces::Node& node;
        const bool enabled;
        ~RestoreEnabled() { node.coinJoinOptions().setEnabled(enabled); }
    } restore_enabled{m_node, m_node.coinJoinOptions().isEnabled()};
    const int opens_on = 1;
    for (const char* theme : {"Light", "Dark", "Traditional", "Abyss"}) {
        Theme(theme);
        for (const QVariant& value : SavedTypeRows()) {
            const bool coinjoin = !m_node.coinJoinOptions().isEnabled(); // on and off in turn
            m_node.coinJoinOptions().setEnabled(coinjoin);
            const QString what = QString("%1, saved \"%2\", CoinJoin %3").arg(theme, value.toString(), coinjoin ? "on" : "off");
            QSettings().setValue("transactionType", value);
            // As WalletView opens it.
            TransactionView view;
            view.setModel(fixture.model.get());
            view.resize(1280, 420);
            view.show(); Settle();
            QComboBox* type = TypeFilter(view);
            auto* table = view.findChild<QTableView*>("transactionView");
            QVERIFY2(type && table && table->model(), qPrintable(what));
            QVERIFY2(type->count() == TYPE_ROWS_OF_V23_0_0 - 1, qPrintable(what));
            QVERIFY2(type->currentIndex() == opens_on, qPrintable(QString("%1: opens on row %2").arg(what).arg(type->currentIndex())));
            QVERIFY2(type->currentText() == TransactionView::tr("Most Common"), qPrintable(what + ": " + type->currentText()));
            QVERIFY2(!type->currentText().isEmpty(), qPrintable(what));
            QVERIFY2(table->model()->rowCount() == 1, qPrintable(QString("%1: lists %2 rows").arg(what).arg(table->model()->rowCount())));
            QVERIFY2(QSettings().value("transactionType").toInt() == opens_on,
                     qPrintable(QString("%1: saves \"%2\"").arg(what, QSettings().value("transactionType").toString())));
        }
    }

    // Where an address is only watched, a payment between two others can look
    // like a step of mixing. With CoinJoin on, such a wallet's page shows all,
    // also when the first address is watched while the page is open.
    m_node.coinJoinOptions().setEnabled(true);
    fixture.wallet->ConnectScriptPubKeyManNotifiers(); // as a wallet that the node opens
    TransactionView open;
    open.setModel(fixture.model.get());
    QComboBox* type = TypeFilter(open);
    QVERIFY(type != nullptr);
    QCOMPARE(type->currentIndex(), 1);
    QVERIFY(!WatchAddress(fixture).isEmpty());
    QTRY_COMPARE(type->currentIndex(), 0);
    QCOMPARE(QSettings().value("transactionType").toInt(), 0);
    // A choice by hand stays with the next address that is watched.
    type->setCurrentIndex(1);
    Q_EMIT type->activated(1);
    QVERIFY(!WatchAddress(fixture).isEmpty());
    Settle();
    QCOMPARE(type->currentIndex(), 1);
    // Also when the wallet has got the keys of all watched addresses before that.
    Q_EMIT fixture.model->notifyWatchonlyChanged(false);
    Q_EMIT fixture.model->notifyWatchonlyChanged(true);
    QCOMPARE(type->currentIndex(), 1);
    for (const bool coinjoin : {true, false}) {
        m_node.coinJoinOptions().setEnabled(coinjoin);
        TransactionView view;
        view.setModel(fixture.model.get());
        QVERIFY(TypeFilter(view) != nullptr);
        QCOMPARE(TypeFilter(view)->currentIndex(), coinjoin ? 0 : 1);
    }
}

void AbyssTests::transactionDateNoSuchRow()
{
    // F53: a saved date filter that the box does not have, as in settings changed by hand, is the first one, every date.
    // Before, the box was empty.
    QSettings settings;
    const QVariant old_date = settings.value("transactionDate");
    const auto restore_date = interfaces::MakeHandler([&] {
        if (old_date.isValid()) settings.setValue("transactionDate", old_date); else settings.remove("transactionDate");
    });
    for (const int saved : {-1, 0, 3, 7, 1000}) {
        settings.setValue("transactionDate", saved);
        TransactionView view;
        QComboBox* date = nullptr;
        for (auto* box : view.findChildren<QComboBox*>()) {
            if (box->findText(TransactionView::tr("This week")) >= 0) date = box;
        }
        QVERIFY(date);
        QCOMPARE(date->count(), 7);
        QCOMPARE(date->currentIndex(), saved == 3 ? 3 : 0);
    }
}

void AbyssTests::sendTabOrder()
{
    // F50: Tab goes through the Send page, from the first recipient's address to every control that takes the focus,
    // once, and back, and Shift+Tab the other way round. Before, it went round from the first amount to Add Recipient and back to the amount: the address
    // and the label before it were reached once, and some of the controls, as the coin control's, not at all.
    if (QGuiApplication::styleHints()->tabFocusBehavior() != Qt::TabFocusAllControls) QSKIP("Tab goes to the text fields only here");
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    for (const char* theme : {"Abyss", "Light", "Dark", "Traditional"}) {
        Theme(theme);
        for (const int recipients : {1, 2}) {
            SendCoinsDialog send(false);
            send.setModel(fixture.model.get());
            QVERIFY(QMetaObject::invokeMethod(&send, "coinControlFeatureChanged", Q_ARG(bool, true)));
            for (int i = 1; i < recipients; ++i) send.addEntry();
            send.show();
            QApplication::setActiveWindow(&send);
            Settle();
            const auto name = [](const QWidget* w) { return w->objectName().isEmpty() && w->parentWidget() ? w->parentWidget()->objectName() : w->objectName(); };
            QSet<QWidget*> controls;
            for (auto* w : send.findChildren<QWidget*>()) {
                if ((w->focusPolicy() & Qt::TabFocus) == Qt::TabFocus && !w->focusProxy() && w->isVisible() && w->isEnabled()) controls.insert(w);
            }
            const auto entries = send.findChildren<SendCoinsEntry*>();
            QCOMPARE(entries.size(), recipients);
            auto* inputs = send.findChild<QPushButton*>("pushButtonCoinControl");
            QVERIFY(inputs && controls.contains(inputs));
            QWidget* const first = entries.front()->addressField();
            first->setFocus(Qt::OtherFocusReason);
            Settle();
            QCOMPARE(QApplication::focusWidget(), first);
            QSet<QWidget*> reached;
            QStringList order;
            QList<QWidget*> path;
            for (QWidget* w = first; w && !reached.contains(w); w = QApplication::focusWidget()) {
                reached.insert(w);
                order << name(w);
                path << w;
                QTest::keyClick(w, Qt::Key_Tab);
                Settle();
            }
            const QString seen = QString("%1, %2 recipient(s): %3").arg(theme).arg(recipients).arg(order.join(", "));
            QVERIFY2(QApplication::focusWidget() == first, qPrintable(QString("%1; then %2").arg(seen, QApplication::focusWidget() ? name(QApplication::focusWidget()) : "nothing")));
            QStringList missed;
            for (const QWidget* w : controls - reached) missed << name(w);
            QVERIFY2(missed.isEmpty(), qPrintable(seen + "; not reached: " + missed.join(", ")));
            // Each recipient's address, label, amount and the two controls of its row, one recipient after the other, and
            // then the Send button.
            QList<QWidget*> in_order;
            for (auto* entry : entries) {
                auto* amount = entry->findChild<BitcoinAmountField*>("payAmount");
                QVERIFY(amount);
                in_order << entry->addressField() << entry->findChild<QLineEdit*>("addAsLabel") << amount->focusProxy();
                QWidget* subtract = entry->findChild<QCheckBox*>("checkboxSubtractFeeFromAmount");
                QWidget* available = entry->findChild<QPushButton*>("useAvailableBalanceButton");
                if (qstrcmp(theme, "Abyss") == 0) in_order << available << subtract; else in_order << subtract << available;
            }
            in_order << send.findChild<QPushButton*>("sendButton");
            for (int i = 0, at = -1; i < in_order.size(); ++i) {
                const int next = path.indexOf(in_order[i]);
                QVERIFY2(next > at, qPrintable(QString("%1; %2 is not after the one before it").arg(seen).arg(i)));
                at = next;
            }
            QList<QWidget*> back;
            do {
                QTest::keyClick(QApplication::focusWidget(), Qt::Key_Backtab, Qt::ShiftModifier);
                Settle();
                back.prepend(QApplication::focusWidget());
            } while (back.front() && back.front() != first && back.size() <= path.size());
            QVERIFY2(back == path, qPrintable(QString("%1; Shift+Tab goes another way, %2 steps").arg(seen).arg(back.size())));
        }
    }
}

void AbyssTests::transactionTypeNoSuchRow()
{
    // The data of a row the type filter's list does not have is a filter of
    // no type: no transaction at all, and a box set to such a row is empty.
    // Nothing but the page's opening hid that for a saved row past the end
    // (transactionTypeSaved). A row the list has not is "All": in the box
    // before the wallet is there, and asked for by its number, when that is
    // also what it saves. Every theme.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    QVERIFY(PayTo(*fixture.wallet, own, 0, 3 * COIN));
    Settle();
    QCOMPARE(fixture.model->getTransactionTableModel()->rowCount({}), 1);
    SavedTypeRow put_back;
    for (const char* theme : {"Light", "Dark", "Traditional", "Abyss"}) {
        Theme(theme);
        // Before the wallet is there: the saved row if the list has it, else the first.
        for (const QVariant& value : SavedTypeRows()) {
            const QString what = QString("%1, saved \"%2\"").arg(theme, value.toString());
            QSettings().setValue("transactionType", value);
            TransactionView view;
            QComboBox* type = TypeFilter(view);
            QVERIFY2(type, qPrintable(what));
            const int row = value.toInt();
            QVERIFY2(type->currentIndex() == (row >= 0 && row < type->count() ? row : 0),
                     qPrintable(QString("%1: row %2 before the wallet").arg(what).arg(type->currentIndex())));
            QVERIFY2(!type->currentText().isEmpty(), qPrintable(what));
        }
        // Asked for by its number, after a choice that lists nothing here
        // ("Sent to": the wallet's one payment is a received one).
        TransactionView view;
        view.setModel(fixture.model.get());
        view.resize(1280, 420);
        view.show(); Settle();
        QComboBox* type = TypeFilter(view);
        auto* table = view.findChild<QTableView*>("transactionView");
        QVERIFY2(type && table && table->model(), theme);
        const int sent_to = type->findText(TransactionView::tr("Sent to"));
        QVERIFY2(sent_to > 0, theme);
        for (int row : {-1, type->count(), 99, std::numeric_limits<int>::max(), std::numeric_limits<int>::min()}) {
            const QString what = QString("%1, asked for row %2").arg(theme).arg(row);
            view.chooseType(sent_to);
            Settle();
            QVERIFY2(table->model()->rowCount() == 0, qPrintable(what));
            QVERIFY2(QSettings().value("transactionType").toInt() == sent_to, qPrintable(what));
            view.chooseType(row);
            Settle();
            QVERIFY2(table->model()->rowCount() == 1, qPrintable(QString("%1: lists %2 rows").arg(what).arg(table->model()->rowCount())));
            QVERIFY2(QSettings().value("transactionType").toInt() == 0,
                     qPrintable(QString("%1: saves \"%2\"").arg(what, QSettings().value("transactionType").toString())));
        }
    }
}

//! The part of a combo box that holds its current choice (the eye and the
//! words), in the box's own coordinates: the style clips the words to it.
static QRect ComboField(const QComboBox* combo)
{
    QStyleOptionComboBox option;
    option.initFrom(combo);
    option.editable = false;
    option.frame = combo->hasFrame();
    option.subControls = QStyle::SC_All;
    option.iconSize = combo->iconSize();
    return combo->style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, combo);
}

//! Whether every pixel of a picture's part has the one colour.
static bool Plain(const QImage& image, const QRect& logical, const QColor& colour)
{
    const QRect r = Pixels(image, logical);
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x) {
            if (image.pixelColor(x, y) != colour) return false;
        }
    }
    return !r.isEmpty();
}

//! A key the wallet does not have, its address watched: the wallet lists the
//! address's payments and cannot spend them.
static QString WatchAddress(WalletFixture& fixture)
{
    CKey key;
    key.MakeNewKey(true);
    const CTxDestination destination = PKHash(key.GetPubKey());
    auto spk_man = fixture.wallet->GetOrCreateLegacyScriptPubKeyMan();
    LOCK2(fixture.wallet->cs_wallet, spk_man->cs_KeyStore);
    if (!spk_man->ImportScriptPubKeys({GetScriptForDestination(destination)}, /*have_solving_data=*/false, /*timestamp=*/1)) return QString();
    return QString::fromStdString(EncodeDestination(destination));
}

void AbyssTests::transactionWatchOnlyFilter()
{
    // Abyss: the filter row starts at the table's left edge, without a watched
    // address in the wallet and with one. With one, the watch-only filter
    // leads the row, as tall as the other filters: each choice has its words
    // and its eye, none is empty, and each lists what it listed. Where the row
    // is short of room the box gives way down to the eye and shortens its
    // words; the open list keeps them whole. The table's eye stands in the
    // middle of its cell, whatever the cell's width, and says what it is. The
    // classic themes keep the row and the table they had.
    RestoreAppearance restore;
    Theme("Light");
    WalletFixture fixture(m_node);
    fixture.wallet->ConnectScriptPubKeyManNotifiers();
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    QVERIFY(PayTo(*fixture.wallet, own, 0, 3 * COIN));
    QVERIFY(PayTo(*fixture.wallet, own, 1, 4 * COIN));
    Settle();
    TransactionView view;
    view.setModel(fixture.model.get());
    view.resize(1280, 420);
    view.show(); Settle();
    QComboBox* date = nullptr;
    QComboBox* type = nullptr;
    QComboBox* watch = nullptr;
    for (QComboBox* combo : view.findChildren<QComboBox*>()) {
        if (combo->findText(TransactionView::tr("Today")) >= 0) {
            date = combo;
        } else if (combo->findText(TransactionView::tr("Most Common")) >= 0) {
            type = combo;
        } else if (combo->count() == 3) {
            watch = combo;
        }
    }
    auto* amount = view.findChild<QLineEdit*>("amountWidget");
    auto* table = view.findChild<QTableView*>("transactionView");
    QVERIFY(date && type && watch && amount && table);
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto shot = [&](const QString& name, const QPixmap& picture) {
        return output.isEmpty() || (QDir().mkpath(output) && picture.save(QDir(output).filePath(name + ".png")));
    };
    // Without a focused field: the search field takes the first focus, and a text cursor blinks.
    const auto picture = [&] {
        if (QWidget* focused = QApplication::focusWidget()) focused->clearFocus();
        Settle();
        return view.grab().toImage();
    };
    const int classic_lead = TransactionView::STATUS_COLUMN_WIDTH - 2;
    const std::vector<QVariant> values{TransactionFilterProxy::WatchOnlyFilter_All, TransactionFilterProxy::WatchOnlyFilter_Yes,
                                       TransactionFilterProxy::WatchOnlyFilter_No};
    const QStringList words{TransactionView::tr("All addresses"), TransactionView::tr("Watch-only"), TransactionView::tr("Spendable only")};
    // What a choice lists: the payments by their whole amounts.
    const auto listed = [&](int choice) {
        watch->setCurrentIndex(choice);
        view.chooseWatchonly(choice);
        Settle();
        QStringList amounts;
        for (int row = 0; row < table->model()->rowCount(); ++row) {
            amounts << QString::number(table->model()->index(row, TransactionTableModel::Amount).data(TransactionTableModel::AmountRole).toLongLong() / COIN);
        }
        amounts.sort();
        return amounts.join(",");
    };
    const auto classic_row = [&](bool watched, const QString& what) {
        QVERIFY2(watch->isVisible() == watched, qPrintable(what));
        QVERIFY2(watch->width() == 24 && watch->minimumWidth() == 24 && watch->maximumWidth() == 24, qPrintable(what));
        QVERIFY2(watch->sizeAdjustPolicy() == QComboBox::AdjustToContentsOnFirstShow, qPrintable(what));
        QVERIFY2(watch->sizePolicy().horizontalPolicy() == QSizePolicy::Preferred, qPrintable(what));
        QVERIFY2(watch->toolTip().isEmpty(), qPrintable(what));
        for (int i = 0; i < 3; ++i) {
            QVERIFY2(watch->itemText(i).isEmpty() && watch->itemIcon(i).isNull() == (i == 0) && watch->itemData(i) == values[i],
                     qPrintable(QString("%1, choice %2").arg(what).arg(i)));
        }
        // The filters stand over their columns: the status column's width
        // before the first one.
        QVERIFY2((watched ? watch : date)->x() == classic_lead, qPrintable(QString("%1: the row starts at %2").arg(what).arg((watched ? watch : date)->x())));
        if (watched) QVERIFY2(date->x() == classic_lead + 24 + 1, qPrintable(QString("%1: the date filter at %2").arg(what).arg(date->x())));
        // The date and type filters keep their columns' fixed widths.
        QVERIFY2(date->width() == TransactionView::DATE_COLUMN_WIDTH && date->minimumWidth() == date->maximumWidth(), qPrintable(what));
        QVERIFY2(type->width() == TransactionView::TYPE_COLUMN_WIDTH - 1 && type->minimumWidth() == type->maximumWidth(), qPrintable(what));
    };
    const auto abyss_edges = [&](const QString& what) {
        QWidget* first = watch->isVisible() ? static_cast<QWidget*>(watch) : date;
        QVERIFY2(first->x() == table->x() && table->x() == 0, qPrintable(QString("%1: the row starts at %2, the table at %3").arg(what).arg(first->x()).arg(table->x())));
#ifndef Q_OS_MAC
        QVERIFY2(amount->x() + amount->width() == table->x() + table->width(),
                 qPrintable(QString("%1: the row ends at %2, the table at %3").arg(what).arg(amount->x() + amount->width()).arg(table->x() + table->width())));
#endif
    };

    // No watched address: the classic row, then Abyss's from the table's edge.
    classic_row(false, "Light, nothing watched");
    if (QTest::currentTestFailed()) return;
    Theme("Abyss"); Settle();
    for (int width : {958, 1280}) {
        view.resize(width, 420); Settle();
        QVERIFY(!watch->isVisible());
        abyss_edges(QString("Abyss, nothing watched, %1 px").arg(width));
        if (QTest::currentTestFailed()) return;
    }
    QVERIFY(shot("Abyss-transactions-filter-row", PageImage(view)));
    Theme("Light"); Settle();
    view.resize(1280, 420); Settle();
    classic_row(false, "back in Light, nothing watched");
    if (QTest::currentTestFailed()) return;

    // An address is watched: the filter and the table's column appear.
    const QString watched = WatchAddress(fixture);
    QVERIFY(!watched.isEmpty());
    QTRY_VERIFY(watch->isVisible());
    QVERIFY(PayTo(*fixture.wallet, watched, 2, 5 * COIN));
    QVERIFY(PayTo(*fixture.wallet, watched, 3, 6 * COIN));
    Settle();
    QVERIFY(!table->isColumnHidden(TransactionTableModel::Watchonly));
    classic_row(true, "Light, watched");
    if (QTest::currentTestFailed()) return;
    const QStringList classic_lists{listed(0), listed(1), listed(2)};
    QCOMPARE(classic_lists, (QStringList{"3,4,5,6", "5,6", "3,4"}));
    QCOMPARE(listed(0), classic_lists[0]);
    // A watched payment's row and one of the wallet's own, by amount.
    const auto cell = [&](int coins) {
        for (int row = 0; row < table->model()->rowCount(); ++row) {
            const QModelIndex index = table->model()->index(row, TransactionTableModel::Watchonly);
            if (index.data(TransactionTableModel::AmountRole).toLongLong() == coins * COIN) return index;
        }
        return QModelIndex();
    };
    QVERIFY(cell(5).isValid() && cell(3).isValid());
    const auto row_tip = [&](int coins) { return cell(coins).sibling(cell(coins).row(), TransactionTableModel::Date).data(Qt::ToolTipRole).toString(); };
    QVERIFY(!row_tip(5).isEmpty() && !row_tip(3).isEmpty());
    QCOMPARE(cell(5).data(Qt::ToolTipRole).toString(), row_tip(5));
    QCOMPARE(cell(3).data(Qt::ToolTipRole).toString(), row_tip(3));
    // The eye's column made wide: where the view put the eye in it (at the
    // cell's left), and where Abyss does (in the middle).
    const int column_width = table->columnWidth(TransactionTableModel::Watchonly);
    const auto eye_offset = [&](const QString& what, bool& found) {
        table->setColumnWidth(TransactionTableModel::Watchonly, 90); Settle();
        // Clear of the grid lines, also where a fractional scale rounds them inwards.
        const QRect place = table->visualRect(cell(5)).adjusted(3, 2, -3, -2);
        const QImage rows = table->viewport()->grab().toImage();
        const QRect r = Pixels(rows, place);
        const QColor ground = Ground(rows, place);
        int left = r.right() + 1, right = r.left() - 1;
        for (int y = r.top(); y <= r.bottom(); ++y) {
            for (int x = r.left(); x <= r.right(); ++x) {
                if (rows.pixelColor(x, y) != ground) { left = std::min(left, x); right = std::max(right, x); }
            }
        }
        table->setColumnWidth(TransactionTableModel::Watchonly, column_width); Settle();
        found = right >= left;
        Q_UNUSED(what);
        // How far the eye's middle is from the cell's, in logical pixels.
        return found ? ((left + right + 1) / 2.0 - (r.left() + r.right() + 1) / 2.0) / rows.devicePixelRatio() : 0.0;
    };
    bool eye_found = false;
    const double classic_eye = eye_offset("Light", eye_found);
    QVERIFY(eye_found);
    QVERIFY2(classic_eye < -20, qPrintable(QString("the classic eye's middle is %1 px from the cell's").arg(classic_eye)));
    const QImage classic_watched = picture();
    QVERIFY(shot("Light-transactions-watch-only", QPixmap::fromImage(classic_watched)));

    // Abyss, with room: the filter leads the row with its words.
    Theme("Abyss"); Settle();
    view.resize(1280, 420); Settle();
    abyss_edges("Abyss, watched, 1280 px");
    if (QTest::currentTestFailed()) return;
    QVERIFY2(date->x() == watch->x() + watch->width() + 1, qPrintable(QString("the date filter at %1, the watch-only filter ends at %2").arg(date->x()).arg(watch->x() + watch->width())));
    QVERIFY2(watch->y() == date->y() && watch->height() == date->height() && watch->height() == type->height(),
             qPrintable(QString("watch-only %1+%2, date %3+%4").arg(watch->y()).arg(watch->height()).arg(date->y()).arg(date->height())));
    QVERIFY(!watch->toolTip().isEmpty());
    QCOMPARE(watch->currentIndex(), 0);
    for (int i = 0; i < 3; ++i) {
        QVERIFY2(watch->itemText(i) == words[i] && !watch->itemIcon(i).isNull() && watch->itemData(i) == values[i], qPrintable(QString("Abyss, choice %1: %2").arg(i).arg(watch->itemText(i))));
        QCOMPARE(listed(i), classic_lists[i]);
    }
    QCOMPARE(listed(0), classic_lists[0]);
    const int worded = watch->sizeHint().width();
    const int least = watch->minimumSizeHint().width();
    QVERIFY2(least < worded && least >= watch->iconSize().width(), qPrintable(QString("the box needs %1 to %2").arg(least).arg(worded)));
    QCOMPARE(watch->width(), worded);
    // The type filter as wide as before; the date filter as wide as its
    // widest choice, never narrower than before.
    QCOMPARE(type->width(), int(TransactionView::TYPE_COLUMN_WIDTH) - 1);
    QVERIFY2(date->width() == date->sizeHint().width() && date->width() >= int(TransactionView::DATE_COLUMN_WIDTH),
             qPrintable(QString("the date filter is %1 px, it needs %2").arg(date->width()).arg(date->sizeHint().width())));
    // With a watched address the row needs no more room than it did: at the
    // least, the watch-only, date and type filters need no more than the
    // status column's gap, the 24 px box and the two fixed filters took (the
    // row's other parts are as they were). At the test font's size; a larger
    // font may widen the date filter, which before cut its words instead
    // (without the test fonts the fallback's text widths say nothing).
    if (GUIUtil::fontsLoaded()) {
        auto* row = qobject_cast<QBoxLayout*>(view.layout()->itemAt(0)->layout());
        QVERIFY(row && row->indexOf(watch) >= 0 && row->indexOf(date) >= 0 && row->indexOf(type) >= 0);
        const auto least_of = [&](QWidget* widget) { return row->itemAt(row->indexOf(widget))->minimumSize().width(); };
        const int now = least_of(watch) + least_of(date) + least_of(type);
        const int before = int(TransactionView::STATUS_COLUMN_WIDTH) - 2 + 24 + int(TransactionView::DATE_COLUMN_WIDTH) + int(TransactionView::TYPE_COLUMN_WIDTH) - 1;
        QVERIFY2(now <= before, qPrintable(QString("the three lists need %1 px at the least (%2, %3, %4); before %5")
            .arg(now).arg(least_of(watch)).arg(least_of(date)).arg(least_of(type)).arg(before)));
    }
    const QColor text_colour("#e6edf7");
    // The words' part of the box: the field, past the eye.
    const auto words_part = [&] {
        const QRect field = ComboField(watch);
        return QRect(field.left() + watch->iconSize().width() + 2, field.top(), field.width() - watch->iconSize().width() - 2, field.height());
    };
    // Each choice whole in the box: its words end before the field does, and
    // the box is the picture of a plain combo box with the same choice (one
    // that shortens nothing), at the same place in the same view.
    {
        QComboBox plain(&view);
        for (int i = 0; i < 3; ++i) plain.addItem(watch->itemIcon(i), watch->itemText(i));
        plain.setGeometry(watch->geometry().translated(0, 150));
        plain.show(); Settle();
        for (int i = 0; i < 3; ++i) {
            watch->setCurrentIndex(i);
            plain.setCurrentIndex(i);
            Settle();
            const QImage box = watch->grab().toImage();
            const QRect field = ComboField(watch);
            const QColor ground = Ground(box, field);
            QVERIFY2(Plain(box, QRect(field.right() - 1, field.top(), 2, field.height()), ground), qPrintable(QString("choice %1 reaches the field's end").arg(i)));
            if (GUIUtil::fontsLoaded()) QVERIFY2(Inked(box, words_part(), text_colour), qPrintable(QString("choice %1 shows no words").arg(i)));
            QVERIFY2(box == plain.grab().toImage(), qPrintable(QString("choice %1 is not whole in the box").arg(i)));
            QVERIFY(shot(QString("Abyss-watch-only-box-%1").arg(i), QPixmap::fromImage(box)));
        }
    }
    watch->setCurrentIndex(0); Settle();
    // The eye as the box at rest shows it, for the least width below.
    const auto eye_place = [&] { const QRect field = ComboField(watch); return QRect(field.topLeft(), QSize(watch->iconSize().width(), field.height())); };
    const QImage rest_box = watch->grab().toImage();
    const QImage eye_at_rest = rest_box.copy(Pixels(rest_box, eye_place()));
    QVERIFY(shot("Abyss-transactions-watch-only", PageImage(view)));
    // The open list: as wide as the box (the screen allowing: the test
    // platform's is 240 pixels wide, fewer logical ones when scaled).
    const int list_room = std::min(worded, view.screen()->availableGeometry().width());
    watch->showPopup();
    QTRY_VERIFY(watch->view()->isVisible());
    Settle();
    QVERIFY2(watch->view()->window()->width() >= list_room, qPrintable(QString("the list is %1 px wide, the box %2").arg(watch->view()->window()->width()).arg(worded)));
    QVERIFY(shot("Abyss-watch-only-list", watch->view()->window()->grab()));
    watch->hidePopup();
    QTRY_VERIFY(!watch->view()->isVisible());
    Settle();

    // The eye in the table: in the middle of its cell, named in its tooltip.
    const double abyss_eye = eye_offset("Abyss", eye_found);
    QVERIFY(eye_found);
    QVERIFY2(std::abs(abyss_eye) <= 1.0, qPrintable(QString("the eye's middle is %1 px from the cell's").arg(abyss_eye)));
    QCOMPARE(cell(5).data(Qt::ToolTipRole).toString(), TransactionTableModel::tr("Watch-only address"));
    QCOMPARE(cell(3).data(Qt::ToolTipRole).toString(), row_tip(3));

    // Short of room: the box gives way steadily, between its words' width and
    // the eye's, and what is left of its words ends inside the field, at every
    // width down to the row's least, where the eye stands alone. (Without the
    // test fonts sizes say nothing: the cases above are what is checked there.)
    if (GUIUtil::fontsLoaded()) {
    // A larger font: the date filter grows with its widest choice and shows
    // each choice whole, rather than keeping 120 px and cutting it.
    {
        const bool had_font = date->testAttribute(Qt::WA_SetFont);
        const QFont before = date->font();
        QFont larger = before;
        if (before.pointSizeF() > 0) larger.setPointSizeF(before.pointSizeF() * 1.6); else larger.setPixelSize(before.pixelSize() * 8 / 5);
        date->setFont(larger); Settle();
        QVERIFY2(date->width() == date->sizeHint().width() && date->width() > int(TransactionView::DATE_COLUMN_WIDTH),
                 qPrintable(QString("with a larger font the date filter is %1 px, it needs %2").arg(date->width()).arg(date->sizeHint().width())));
        abyss_edges("Abyss, watched, a larger date font");
        for (int i = 0; i < date->count(); ++i) {
            date->setCurrentIndex(i); Settle();
            const QImage box = date->grab().toImage();
            const QRect field = ComboField(date);
            QVERIFY2(Plain(box, QRect(field.right(), field.top(), 1, field.height()), Ground(box, field)),
                     qPrintable(QString("with a larger font the date choice %1 (%2) reaches the field's end").arg(i).arg(date->itemText(i))));
        }
        date->setCurrentIndex(0);
        if (had_font) date->setFont(before); else date->setFont(QFont());
        Settle();
        QVERIFY(date->width() == date->sizeHint().width());
    }
    // The type filter on its first choice: at the row's least it shows it whole.
    type->setCurrentIndex(0);
    view.chooseType(0);
    Settle();
    const int date_width = date->width();
    auto* search = view.findChild<QLineEdit*>("search_widget");
    auto* row = qobject_cast<QBoxLayout*>(view.layout()->itemAt(0)->layout());
    QVERIFY(search && row && row->indexOf(search) >= 0);
    const int search_least = row->itemAt(row->indexOf(search))->minimumSize().width();
    const int type_full = type->width();
    const int row_least = view.minimumSizeHint().width();
    int narrowest = worded;
    QImage shortened;
    for (int width = 1280; width >= row_least; width -= 4) {
        view.resize(width, 420); Settle();
        const QString what = QString("Abyss, watched, %1 px, the box %2 px").arg(width).arg(watch->width());
        QVERIFY2(view.width() == width, qPrintable(what));
        abyss_edges(what);
        if (QTest::currentTestFailed()) return;
        QVERIFY2(watch->width() >= least && watch->width() <= worded && watch->width() <= narrowest, qPrintable(what));
        narrowest = watch->width();
        const QImage box = watch->grab().toImage();
        const QRect field = ComboField(watch);
        QVERIFY2(field.width() >= watch->iconSize().width(), qPrintable(what));
        QVERIFY2(Plain(box, QRect(field.right(), field.top(), 1, field.height()), Ground(box, field)), qPrintable(what + ": the words are cut at the field's end"));
        if (narrowest < worded && narrowest > least + 40) shortened = box;
        // The date filter keeps its width; the type filter's words end inside its field.
        QVERIFY2(date->width() == date_width, qPrintable(what + QString(": the date filter is %1 px").arg(date->width())));
        // A list is shortened only once the search field has given way to its least.
        if (watch->width() < worded || type->width() < type_full) {
            QVERIFY2(search->width() == search_least, qPrintable(what + QString(": the type filter %1 of %2 px, the search field %3 px, its least %4")
                .arg(type->width()).arg(type_full).arg(search->width()).arg(search_least)));
        }
        const QImage type_box = type->grab().toImage();
        const QRect type_field = ComboField(type);
        QVERIFY2(Plain(type_box, QRect(type_field.right(), type_field.top(), 1, type_field.height()), Ground(type_box, type_field)),
                 qPrintable(what + QString(": the type filter's words are cut at its field's end (%1 px)").arg(type->width())));
    }
    view.resize(row_least, 420); Settle();
    QCOMPARE(view.width(), row_least);
    QCOMPARE(watch->width(), least);
    abyss_edges("Abyss, watched, the row's least width");
    if (QTest::currentTestFailed()) return;
    {
        const QImage box = watch->grab().toImage();
        const QRect field = ComboField(watch);
        // The eye whole, as at rest, and no word beside it.
        QVERIFY(field.width() >= watch->iconSize().width());
        QVERIFY(box.copy(Pixels(box, eye_place())) == eye_at_rest);
        QVERIFY(!Inked(box, words_part(), text_colour));
        QVERIFY(!shortened.isNull());
        // The type filter's first choice whole: the picture of a plain combo
        // box with that text alone, at the same size in the same view.
        QComboBox plain_type(&view);
        plain_type.addItem(type->itemText(0));
        plain_type.setGeometry(type->geometry().translated(0, 150));
        plain_type.show(); Settle();
        QVERIFY2(type->grab().toImage() == plain_type.grab().toImage(),
                 qPrintable(QString("at the least the type filter (%1 px) does not show \"%2\" whole").arg(type->width()).arg(type->itemText(0))));
        QVERIFY(shot("Abyss-watch-only-box-short", QPixmap::fromImage(shortened)));
        QVERIFY(shot("Abyss-watch-only-box-least", QPixmap::fromImage(box)));
        QVERIFY(shot("Abyss-transactions-watch-only-least", PageImage(view)));
    }
    // Its list is as wide as the words need there too.
    watch->showPopup();
    QTRY_VERIFY(watch->view()->isVisible());
    Settle();
    QVERIFY2(watch->view()->window()->width() >= list_room, qPrintable(QString("the list is %1 px wide, the words need %2").arg(watch->view()->window()->width()).arg(worded)));
    QVERIFY(shot("Abyss-watch-only-list-least", watch->view()->window()->grab()));
    watch->hidePopup();
    QTRY_VERIFY(!watch->view()->isVisible());
    Settle();
    }
    view.resize(1280, 420); Settle();
    QCOMPARE(watch->width(), worded);

    // The classic row and table again: what they were, to the pixel.
    Theme("Light"); Settle();
    view.resize(1280, 420); Settle();
    classic_row(true, "back in Light, watched");
    if (QTest::currentTestFailed()) return;
    QCOMPARE(table->columnWidth(TransactionTableModel::Watchonly), column_width);
    QCOMPARE(cell(5).data(Qt::ToolTipRole).toString(), row_tip(5));
    for (int i = 0; i < 3; ++i) QCOMPARE(listed(i), classic_lists[i]);
    QCOMPARE(listed(0), classic_lists[0]);
    QCOMPARE(eye_offset("back in Light", eye_found), classic_eye);
    QVERIFY(picture() == classic_watched);
}

void AbyssTests::transactionFiltersInWindow()
{
    // In the window, at its usual width and at the narrowest it is laid out
    // for: the Transactions page of a wallet with a watched address starts
    // its filter row at the table's left edge and does not scroll sideways.
    if (!GUIUtil::fontsLoaded()) QSKIP("Window geometry requires minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name); // Keep this test's isolated QSettings scope.
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    fixture.wallet->ConnectScriptPubKeyManNotifiers();
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    const QString watched = WatchAddress(fixture);
    QVERIFY(!own.isEmpty() && !watched.isEmpty());
    QVERIFY(PayTo(*fixture.wallet, own, 0, 3 * COIN));
    QVERIFY(PayTo(*fixture.wallet, watched, 1, 5 * COIN));
    Settle();
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.addWallet(fixture.model.get());
    window.gotoHistoryPage();
    // Shown first: the first show holds a window under the screen, and the
    // test platform's screen is 240x320.
    window.show(); Settle();
    auto* frame = window.walletFrame;
    QVERIFY(frame);
    auto* scroll = frame->findChild<QScrollArea*>("abyssPageScroll");
    auto* view = window.findChild<TransactionView*>();
    QVERIFY(scroll && view);
    QComboBox* watch = nullptr;
    for (QComboBox* combo : view->findChildren<QComboBox*>()) {
        if (combo->count() == 3 && combo->findText(TransactionView::tr("Watch-only")) >= 0) watch = combo;
    }
    auto* table = view->findChild<QTableView*>("transactionView");
    auto* amount = view->findChild<QLineEdit*>("amountWidget");
    QVERIFY(watch && table && amount);
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    for (int width : {1280, 958}) {
        window.resize(width, 850); Settle();
        if (auto* overlay = window.findChild<ModalOverlay*>()) overlay->hide();
        Settle();
        const QString state = QString("window %1 px: viewport %2, page needs %3, view %4, row needs %5, the box %6 of %7..%8, scroll %9")
            .arg(window.width()).arg(scroll->viewport()->width()).arg(frame->pageMinimum().width()).arg(view->width())
            .arg(view->minimumSizeHint().width()).arg(watch->width()).arg(watch->minimumSizeHint().width()).arg(watch->sizeHint().width())
            .arg(scroll->horizontalScrollBar()->maximum());
        qInfo().noquote() << state;
        QVERIFY2(window.width() == width, qPrintable(state));
        QVERIFY2(view->isVisible() && watch->isVisible(), qPrintable(state));
        QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0 && scroll->viewport()->width() >= frame->pageMinimum().width(), qPrintable(state));
        QVERIFY2(OnPage(window, watch).left() == OnPage(window, table).left(), qPrintable(state));
        QVERIFY2(OnPage(window, amount).right() == OnPage(window, table).right(), qPrintable(state));
        // At the usual width the box has room for its words.
        if (width == 1280) QVERIFY2(watch->width() == watch->sizeHint().width(), qPrintable(state));
        if (!output.isEmpty()) QVERIFY(QDir().mkpath(output) && window.grab().save(QDir(output).filePath(QString("Abyss-transactions-window-%1.png").arg(width))));
    }
}

void AbyssTests::receiveAddressFirst()
{
    // Abyss opens Receive on an address to give out: its QR, the address in
    // full on one line, Copy and New address, the label if it has one. It is
    // the one shown before while nothing has been paid to it; else one of the
    // wallet's own unlabeled, unused addresses; else a new one, which the
    // wallet gives without asking for anything. None of them becomes a
    // payment request. A classic theme shows its page as it was and makes no
    // address.
    RestoreAppearance restore;
    const int flash = QApplication::cursorFlashTime();
    QApplication::setCursorFlashTime(0);
    const auto restore_flash = interfaces::MakeHandler([flash] { QApplication::setCursorFlashTime(flash); });
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    WalletFixture fixture(m_node);
    // As a loaded wallet has them: taking a key from the pool signals, from inside the
    // request, that the wallet's addresses changed; the card hears it there and then.
    fixture.wallet->ConnectScriptPubKeyManNotifiers();
    AddressTableModel* table = fixture.model->getAddressTableModel();
    RecentRequestsTableModel* requests = fixture.model->getRecentRequestsTableModel();
    const auto own = [&](const QString& address) {
        const CTxDestination dest = DecodeDestination(address.toStdString());
        return IsValidDestination(dest) && fixture.model->wallet().isSpendable(dest);
    };

    Theme("Light");
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    receive.resize(1280, 850); receive.show(); Settle();
    // The pictures compared compare the layout, not where the focus was left.
    const auto unfocus = [&receive] {
        if (QWidget* focused = receive.focusWidget()) focused->clearFocus();
        Settle();
    };
    unfocus();
    const QImage classic = receive.grab().toImage();
    QCOMPARE(ReceivingAddresses(table), QStringList());

    Theme("Abyss"); Settle();
    auto* card = receive.findChild<QFrame*>("abyssReceiveCard");
    auto* text = receive.findChild<QLabel*>("abyssReceiveAddress");
    auto* label = receive.findChild<QLabel*>("abyssReceiveLabel");
    auto* qr = receive.findChild<QRImageWidget*>("abyssReceiveQR");
    auto* copy = receive.findChild<QPushButton*>("abyssReceiveCopy");
    auto* fresh = receive.findChild<QPushButton*>("abyssReceiveNewAddress");
    auto* edit = receive.findChild<QPushButton*>("abyssReceiveEditLabel");
    QVERIFY(card && text && label && qr && copy && fresh && edit);
    QVERIFY(card->isVisible() && copy->isVisible() && fresh->isVisible() && edit->isVisible());
    QVERIFY(fresh->isEnabled());
    const QString first = text->text();
    QVERIFY2(own(first), qPrintable(first));
    QCOMPARE(ReceivingAddresses(table), QStringList{first});
    QCOMPARE(requests->rowCount({}), 0);
    QVERIFY(!label->isVisible());
    // The whole address, on one line, inside the card.
    QVERIFY(AmountFits(text));
    QVERIFY(card->rect().contains(QRect(text->mapTo(card, QPoint()), text->size())));
#ifdef USE_QRCODE
    // The QR is the address's payment link, drawn as the request dialog draws one, at the card's size.
    QVERIFY(qr->isVisible() && GUIUtil::HasPixmap(qr));
    QRImageWidget reference;
    reference.setImageSize(ReceiveCoinsDialog::ADDRESS_QR_SIZE);
    QVERIFY(reference.setQR(GUIUtil::formatBitcoinURI(SendCoinsRecipient(first, QString(), 0, QString())), first));
    QCOMPARE(qr->exportImage(), reference.exportImage());
    QCOMPARE(qr->width(), ReceiveCoinsDialog::ADDRESS_QR_SIZE);
#endif
    if (!output.isEmpty()) {
        QVERIFY(QDir().mkpath(output));
        QVERIFY(receive.grab().save(QDir(output).filePath("Abyss-receive-address.png")));
    }

    // Shown again, or after a theme round trip, it is the same address, and nothing new is made.
    receive.hide(); Settle(); receive.show(); Settle();
    QCOMPARE(text->text(), first);
    Theme("Dark"); Theme("Abyss"); Settle();
    QCOMPARE(text->text(), first);
    QCOMPARE(ReceivingAddresses(table).size(), 1);

    QApplication::clipboard()->clear();
    copy->click(); Settle();
    QCOMPARE(QApplication::clipboard()->text(), first);

    // New address: another one; the first stays the wallet's.
    fresh->click(); Settle();
    const QString second = text->text();
    QVERIFY2(second != first, qPrintable(second));
    QVERIFY(own(second));
    const QStringList both = ReceivingAddresses(table);
    QCOMPARE(both.size(), 2);
    QVERIFY(both.contains(first) && both.contains(second));
    QCOMPARE(requests->rowCount({}), 0);
    copy->click(); Settle();
    QCOMPARE(QApplication::clipboard()->text(), second);

    // A label given elsewhere shows at once, and the card keeps its address.
    const int second_row = table->lookupAddress(second);
    QVERIFY(second_row >= 0);
    QVERIFY(table->setData(table->index(second_row, AddressTableModel::Label, QModelIndex()), QString("Savings"), Qt::EditRole));
    Settle();
    QVERIFY(label->isVisible());
    QCOMPARE(label->text(), QString("Savings"));
    QCOMPARE(text->text(), second);
    // Edit label opens the address book's own dialog on this address.
    edit->click(); Settle();
    QPointer<EditAddressDialog> dialog = receive.findChild<EditAddressDialog*>();
    QVERIFY(dialog && dialog->isVisible());
    QCOMPARE(dialog->findChild<QLineEdit*>("addressEdit")->text(), second);
    QCOMPARE(dialog->findChild<QLineEdit*>("labelEdit")->text(), QString("Savings"));
    dialog->reject(); Settle();
    QVERIFY(!dialog || !dialog->isVisible());

    // Two the card must never offer: an address given out with a label, and
    // one in the address book that the wallet cannot spend from.
    const QString alice = table->addRow(AddressTableModel::Receive, "Alice", "");
    QVERIFY(own(alice));
    CKey other_key;
    other_key.MakeNewKey(true);
    const QString foreign = QString::fromStdString(EncodeDestination(PKHash(other_key.GetPubKey())));
    fixture.wallet->SetAddressBook(PKHash(other_key.GetPubKey()), "", "receive");
    Settle();
    QVERIFY(ReceivingAddresses(table).contains(alice) && ReceivingAddresses(table).contains(foreign));
    QCOMPARE(text->text(), second);
    int count = ReceivingAddresses(table).size();

    // Paid, the address is done with: the card goes to the unlabeled first one,
    // and when that is paid too, to a new one.
    QVERIFY(PayTo(*fixture.wallet, second, 0));
    Settle();
    QCOMPARE(text->text(), first);
    QVERIFY(PayTo(*fixture.wallet, first, 1));
    Settle();
    const QString third = text->text();
    QVERIFY2(third != first && third != second && third != alice && third != foreign && own(third), qPrintable(third));
    QCOMPARE(ReceivingAddresses(table).size(), ++count);
    // Paid while the page is away: it moves on when it is shown again, not before.
    receive.hide(); Settle();
    QVERIFY(PayTo(*fixture.wallet, third, 2));
    Settle();
    QCOMPARE(ReceivingAddresses(table).size(), count);
    receive.show(); Settle();
    const QString fourth = text->text();
    QVERIFY2(fourth != third && fourth != alice && fourth != foreign && own(fourth), qPrintable(fourth));
    QCOMPARE(ReceivingAddresses(table).size(), ++count);
    QCOMPARE(requests->rowCount({}), 0);

    // The request form, opened from the card: a label and an amount, and no
    // message, not even one typed earlier where the field was shown.
    auto* toggle = receive.findChild<QPushButton*>("abyssReceiveRequestToggle");
    auto* form = receive.findChild<QFrame*>("frame2");
    auto* message = receive.findChild<QLineEdit*>("reqMessage");
    auto* request_label = receive.findChild<QLineEdit*>("reqLabel");
    auto* amount = receive.findChild<BitcoinAmountField*>("reqAmount");
    auto* create = receive.findChild<QPushButton*>("receiveButton");
    QVERIFY(toggle && form && message && request_label && amount && create);
    QVERIFY(!form->isVisible());
    toggle->click(); Settle();
    QVERIFY(form->isVisible() && request_label->isVisible() && amount->isVisible() && create->isVisible());
    QVERIFY(!message->isVisible());
    message->setText("typed in a classic theme");
    request_label->setText("Bob");
    amount->setValue(5 * COIN);
    create->click(); Settle();
    for (ReceiveRequestDialog* shown : receive.findChildren<ReceiveRequestDialog*>()) shown->close();
    QCOMPARE(requests->rowCount({}), 1);
    QCOMPARE(requests->entry(0).recipient.label, QString("Bob"));
    QCOMPARE(requests->entry(0).recipient.amount, 5 * COIN);
    QCOMPARE(requests->entry(0).recipient.message, QString());
    QCOMPARE(text->text(), fourth);
    QVERIFY(requests->removeRows(0, 1));
    toggle->click(); Settle();
    QVERIFY(!form->isVisible());

    // The classic page is the one it was before Abyss, card and all gone.
    Theme("Light"); Settle();
    QVERIFY(!card->isVisible());
    QVERIFY(form->isVisible() && message->isVisible());
    unfocus();
    QCOMPARE(receive.grab().toImage(), classic);
}

void AbyssTests::receiveUsedAddresses()
{
    // "Paid" is read from the wallet's own transactions, output by output. The
    // transaction list is not a record of them: a payment to self shows its
    // addresses joined on one line ("A, B"), and an outgoing payment does not
    // list what it pays to the wallet's own address. Both count, on the page
    // already open and on one opened afterwards.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    fixture.wallet->ConnectScriptPubKeyManNotifiers();
    AddressTableModel* table = fixture.model->getAddressTableModel();
    TransactionTableModel* list = fixture.model->getTransactionTableModel();
    const auto own = [&](const QString& address) {
        const CTxDestination dest = DecodeDestination(address.toStdString());
        return IsValidDestination(dest) && fixture.model->wallet().isSpendable(dest);
    };
    const auto script = [](const QString& address) { return GetScriptForDestination(DecodeDestination(address.toStdString())); };
    const auto listed = [&](const QString& address) {
        QStringList rows;
        for (int row = 0; row < list->rowCount({}); ++row) {
            const QString text = list->index(row, 0).data(TransactionTableModel::AddressRole).toString();
            if (text.contains(address)) rows << text;
        }
        return rows;
    };
    Theme("Abyss");
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    receive.resize(1280, 850); receive.show(); Settle();
    auto* text = receive.findChild<QLabel*>("abyssReceiveAddress");
    QVERIFY(text);
    const QString first = text->text();
    QVERIFY(own(first));
    // Two given out for something (labeled), so the card never offers them.
    const QString funding = table->addRow(AddressTableModel::Receive, "funding", "");
    const QString savings = table->addRow(AddressTableModel::Receive, "savings", "");
    Settle();
    QVERIFY(own(funding) && own(savings));
    QCOMPARE(text->text(), first);

    // Coins for the wallet to spend, from nowhere in particular.
    CMutableTransaction fund;
    fund.vin.emplace_back(COutPoint(uint256S("0200000000000000000000000000000000000000000000000000000000000000"), 0));
    fund.vout.emplace_back(10 * COIN, script(funding));
    const CTransactionRef fund_tx = MakeTransactionRef(std::move(fund));
    QVERIFY(fixture.wallet->AddToWallet(fund_tx, CWalletTx::Confirmation{}));
    Settle();
    QCOMPARE(text->text(), first);

    // The wallet pays itself, to the shown address and to "savings": one row names both.
    CMutableTransaction self;
    self.vin.emplace_back(COutPoint(fund_tx->GetHash(), 0));
    self.vout.emplace_back(4 * COIN, script(first));
    self.vout.emplace_back(5 * COIN, script(savings));
    const CTransactionRef self_tx = MakeTransactionRef(std::move(self));
    QVERIFY(fixture.wallet->AddToWallet(self_tx, CWalletTx::Confirmation{}));
    Settle();
    const QStringList joined = listed(first);
    QVERIFY2(joined.size() == 1 && joined.front() != first && joined.front().contains(savings), qPrintable(joined.join(" | ")));
    const QString second = text->text();
    QVERIFY2(second != first && second != funding && second != savings && own(second), qPrintable(second));

    // An outgoing payment that also pays the shown address: the list has no row for that part.
    CKey other_key;
    other_key.MakeNewKey(true);
    const QString elsewhere = QString::fromStdString(EncodeDestination(PKHash(other_key.GetPubKey())));
    CMutableTransaction out;
    out.vin.emplace_back(COutPoint(self_tx->GetHash(), 0));
    out.vout.emplace_back(1 * COIN, script(elsewhere));
    out.vout.emplace_back(2 * COIN, script(second));
    QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(out)), CWalletTx::Confirmation{}));
    Settle();
    QVERIFY2(listed(second).isEmpty(), qPrintable(listed(second).join(" | ")));
    QVERIFY(!listed(elsewhere).isEmpty());
    const QString third = text->text();
    QVERIFY2(third != first && third != second && third != funding && third != savings && own(third), qPrintable(third));

    // The address paid while it was somebody else's becomes the wallet's own: its key
    // imported, without a label, as importprivkey does with no rescan. It has been paid,
    // so when the shown one is paid too the card takes a new address, not that one.
    {
        auto spk_man = fixture.wallet->GetOrCreateLegacyScriptPubKeyMan();
        LOCK2(fixture.wallet->cs_wallet, spk_man->cs_KeyStore);
        QVERIFY(spk_man->AddKeyPubKey(other_key, other_key.GetPubKey()));
    }
    fixture.wallet->SetAddressBook(PKHash(other_key.GetPubKey()), "", "receive");
    Settle();
    QVERIFY(own(elsewhere) && ReceivingAddresses(table).contains(elsewhere));
    QCOMPARE(text->text(), third);
    CMutableTransaction pay_third;
    pay_third.vin.emplace_back(COutPoint(uint256S("0300000000000000000000000000000000000000000000000000000000000000"), 0));
    pay_third.vout.emplace_back(COIN, script(third));
    QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(pay_third)), CWalletTx::Confirmation{}));
    Settle();
    const QString fourth = text->text();
    QVERIFY2(fourth != elsewhere && fourth != third && fourth != second && fourth != first && own(fourth), qPrintable(fourth));

    // A page opened afterwards reads the same from the wallet: of the unlabeled
    // addresses only the fourth is unpaid.
    ReceiveCoinsDialog later;
    later.setModel(fixture.model.get());
    later.resize(1280, 850); later.show(); Settle();
    QCOMPARE(later.findChild<QLabel*>("abyssReceiveAddress")->text(), fourth);
}

void SetSessionStateForTest(CCoinJoinClientManager& clientman, PoolState state, int session_id, const CDeterministicMNCPtr& masternode)
{
    LOCK(clientman.cs_deqsessions);
    clientman.deqSessions.at(0).SetState(state);
    clientman.deqSessions.at(0).nSessionID = session_id;
    clientman.deqSessions.at(0).mixingMasternode = masternode;
}

void AbyssTests::coinJoinDoneMessage()
{
    // A message says that mixing is done for now, in every theme: once after
    // the wallet has mixed since the start, and has then found nothing to mix
    // at so many looks in a row. In discreet mode it waits.
    using interfaces::CoinJoin::Activity;
    const auto restore_settings = interfaces::MakeHandler([this, backups = nWalletBackups.load(), enabled = m_node.coinJoinOptions().isEnabled()] {
        nWalletBackups = backups;
        m_node.coinJoinOptions().setEnabled(enabled);
    });
    nWalletBackups = 10;
    m_node.coinJoinOptions().setEnabled(true);
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node, /*dummy_database=*/true);
    NodeContext& node = fixture.chain.m_node;
    QVERIFY(node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    if (!fixture.client->masternodeSync().isBlockchainSynced()) node.mn_sync->SwitchToNextAsset();
    fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    page.show(); Settle();
    // The window, as far as this is about it: it tells it unless it is in discreet mode.
    QStringList told;
    bool discreet{false};
    QObject::connect(&page, &OverviewPage::mixingDone, [&](const QString& title, const QString& message, bool& done) {
        if (discreet) return;
        told << title + "|" + message;
        done = true;
    });
    constexpr int enough{OverviewPage::LOOKS_WITHOUT_WORK};
    const auto look = [&page](int times) { // as the page's timer does each second
        for (int i = 0; i < times; ++i) QMetaObject::invokeMethod(&page, "tellMixingDone");
    };
    const auto mixing = [&](bool on) {
        node.cj_ctx->walletman->DoForClient("", [on](CCoinJoinClientManager& client) {
            if (on) client.StartMixing(); else client.StopMixing();
        });
        look(1);
    };
    // What the client says from now on, and a look that sees it: after another mix, that one only begins to count
    const auto client = [&](Activity activity, bool mixed = false) {
        fixture.wallet->m_mixing_activity = activity;
        if (mixed) fixture.wallet->m_no_mix_since += 100;
        look(1);
    };

    client(Activity::TARGET_REACHED, /*mixed=*/true);
    look(enough);
    QCOMPARE(told.count(), 0); // mixing is off
    mixing(true);
    client(Activity::TARGET_REACHED);
    look(enough);
    QCOMPARE(told.count(), 0); // there was no mix since the start
    client(Activity::TARGET_REACHED, /*mixed=*/true);
    look(enough - 1);
    QCOMPARE(told.count(), 0);
    look(1);
    QCOMPARE(told.count(), 1);
    QCOMPARE(told.at(0), "CoinJoin|" + OverviewPage::tr("Mixing is done for now. There is nothing to mix.")); // the wallet has no name
    look(enough);
    QCOMPARE(told.count(), 1);
    // After the next mix there is another one. Whatever else the client says meanwhile, the looks are counted anew.
    client(Activity::TARGET_REACHED, /*mixed=*/true);
    look(enough - 1);
    for (const Activity other : {Activity::NONE, Activity::LOCKED, Activity::WAITING, Activity::SEARCHING, Activity::MIXING, Activity::NO_FUNDS, Activity::NO_BACKUP}) {
        client(other);
        look(enough);
        client(Activity::TARGET_REACHED);
        look(enough - 2);
        QCOMPARE(told.count(), 1);
    }
    // While the wallet helps others the looks do not count, and those before that are not forgotten.
    client(Activity::HELPING);
    look(enough);
    QCOMPARE(told.count(), 1);
    client(Activity::TARGET_REACHED);
    QCOMPARE(told.count(), 2);
    client(Activity::TARGET_REACHED, /*mixed=*/true);
    look(1);
    client(Activity::HELPING);
    look(enough);
    client(Activity::TARGET_REACHED); // the second look that counts
    QCOMPARE(told.count(), 2);
    // The same where the client does not look for work.
    client(Activity::TARGET_REACHED, /*mixed=*/true);
    look(enough - 1);
    m_node.coinJoinOptions().setEnabled(false);
    look(enough);
    m_node.coinJoinOptions().setEnabled(true);
    look(enough - 1);
    QCOMPARE(told.count(), 2);
    look(1);
    QCOMPARE(told.count(), 3);
    // In discreet mode it waits, and stays out if it is no longer so by then.
    for (const bool still : {true, false}) {
        discreet = true;
        client(Activity::TARGET_REACHED, /*mixed=*/true);
        look(enough);
        QCOMPARE(told.count(), still ? 3 : 4);
        if (!still) client(Activity::SEARCHING);
        discreet = false;
        look(1);
        QCOMPARE(told.count(), 4);
    }
    // A stop forgets the mixes before it.
    client(Activity::TARGET_REACHED, /*mixed=*/true);
    look(enough - 1);
    mixing(false);
    mixing(true);
    client(Activity::TARGET_REACHED);
    look(enough);
    QCOMPARE(told.count(), 4);
    // In a classic theme it is told, too.
    Theme("Light"); Settle();
    client(Activity::TARGET_REACHED, /*mixed=*/true);
    look(enough);
    QCOMPARE(told.count(), 5);

    // The real window goes by its switch, also where a page has not learned of that yet.
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name); // Keep this test's isolated QSettings scope.
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    auto* const by_switch = window.findChild<QAction*>("m_mask_values_action");
    const auto restore_switch = interfaces::MakeHandler([by_switch, on = by_switch->isChecked()] { by_switch->setChecked(on); });
    window.addWallet(fixture.model.get());
    auto* const view = window.findChild<WalletView*>();
    QVERIFY(view);
    const auto tells = [view] {
        bool done{false};
        Q_EMIT view->mixingDone("CoinJoin", "", done);
        return done;
    };
    by_switch->setChecked(false);
    QVERIFY(tells());
    {
        const QSignalBlocker unaware(&window);
        by_switch->setChecked(true);
    }
    QVERIFY(!tells());
}

void AbyssTests::coinJoinStateLine()
{
    // Abyss's card says in one line what mixing does now, without the advanced
    // interface too: why nothing is mixed, or since when. Before, it only said
    // Enabled. The classic themes have no such line.
    const int backups = nWalletBackups;
    const auto restore_settings = interfaces::MakeHandler([backups] {
        nWalletBackups = backups;
        SetMockTime(0);
    });
    nWalletBackups = 10;
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node, /*dummy_database=*/true);
    NodeContext& node = fixture.chain.m_node;
    QVERIFY(node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    if (!fixture.client->masternodeSync().isBlockchainSynced()) node.mn_sync->SwitchToNextAsset();
    fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    page.show(); Settle();
    auto* line = page.findChild<QLabel*>("coinJoinState");
    auto* status = page.findChild<QLabel*>("labelCoinJoinEnabled");
    QVERIFY(line && status && line->wordWrap()); // a long line does not widen the page
    const auto manager = [&node](const std::function<void(CCoinJoinClientManager&)>& func) {
        node.cj_ctx->walletman->DoForClient("", [&func](CCoinJoinClientManager& manager) { func(manager); });
    };
    // the line's own words, without the dot before them and the reason under them
    const auto words = [&line] {
        QTextDocument shown;
        shown.setHtml(line->text());
        return shown.toPlainText().section('\n', 0, 0).mid(2);
    };
    const auto says = [&](const QString& text) {
        manager([](auto& mixing) { mixing.UpdateActivity(); }); // the scheduler's, each second
        QMetaObject::invokeMethod(&page, "updateCoinJoinState"); Settle();
        QVERIFY2(words() == text && line->isHidden() == text.isEmpty() && status->isHidden() != text.isEmpty(), qPrintable(line->text() + " / " + text));
    };
    const auto start = [&] { manager([](auto& mixing) { mixing.StartMixing(); }); };
    CBlockIndex tip;
    tip.nHeight = 100;
    manager([&tip](auto& mixing) { mixing.UpdatedBlockTip(&tip); });
    int64_t now{GetTime()};
    SetMockTime(now);

    says("");
    QCOMPARE(status->text(), QString("Disabled"));
    start();
    QMetaObject::invokeMethod(&page, "updateCoinJoinState"); Settle();
    QVERIFY2(line->isHidden(), qPrintable(line->text())); // the client has not said anything yet
    says("Mixing in progress…");
    page.coinJoinStatus(true); Settle();
    QCOMPARE(status->text(), QString("Enabled"));
    // The wallet has no money. What the session does at a masternode comes first.
    manager([&node](auto& mixing) { mixing.DoAutomaticDenominating(*node.chainman, *node.connman, *node.mempool); });
    says("Not enough funds to mix.");
    // One of its mixed coins helps others: set here, for the client has no such session.
    fixture.wallet->m_mixing_activity = interfaces::CoinJoin::Activity::HELPING;
    QMetaObject::invokeMethod(&page, "updateCoinJoinState"); Settle();
    QCOMPARE(words(), QString("Helping others to mix"));
    QVERIFY2(line->text().contains("one of your mixed coins") && line->text().contains(GUIUtil::getThemedQColor(GUIUtil::ThemedColor::GREEN).name()), qPrintable(line->text()));
    page.setPrivacy(true); // at once
    QCOMPARE(words(), QString("Nothing to mix now"));
    QVERIFY2(!line->text().contains("mixed coins"), qPrintable(line->text()));
    page.setPrivacy(false);
    QCOMPARE(words(), QString("Helping others to mix"));
    manager([](auto& mixing) { SetSessionStateForTest(mixing, POOL_STATE_QUEUE, 7, nullptr); });
    says("Waiting for other participants");
    QVERIFY(line->text().contains("several participants"));
    SetMockTime(now += 5 * 60 - 1);
    says("Waiting for other participants");
    SetMockTime(now += 1);
    says("No mix for " + GUIUtil::formatNiceTimeOffset(5 * 60));
    QVERIFY(line->text().contains("several participants"));
    manager([](auto& mixing) { SetSessionStateForTest(mixing, POOL_STATE_SIGNING, 7, nullptr); });
    says("Mixing in progress…");
    manager([](auto& mixing) { SetSessionStateForTest(mixing, POOL_STATE_IDLE, 0, nullptr); });
    says("Not enough funds to mix.");
    manager([](auto& mixing) { mixing.SetAttemptEnd(interfaces::CoinJoin::Activity::TARGET_REACHED); });
    says("Nothing to mix now");

    node.mn_sync->Reset(/*fForce=*/true, /*fNotifyReset=*/false);
    says("Waiting for sync");
    node.mn_sync->SwitchToNextAsset();
    says("Nothing to mix now");

    // A classic theme takes the line away at once, also when nothing else is updated.
    node.mn_sync->Reset(/*fForce=*/true, /*fNotifyReset=*/false);
    Theme("Dark"); Settle();
    QVERIFY(line->isHidden() && line->text().isEmpty() && !status->isHidden());
    Theme("Abyss"); Settle();
    QCOMPARE(words(), QString("Waiting for sync"));
    QCOMPARE(status->text(), QString("Enabled"));
    node.mn_sync->SwitchToNextAsset();

    const SecureString passphrase{"coinjoin-test-passphrase"};
    QVERIFY(fixture.wallet->EncryptWallet(passphrase) && fixture.wallet->Unlock(passphrase));
    fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
    start();
    says("Mixing in progress…");
    QVERIFY(fixture.wallet->Lock());
    says("Paused: wallet locked");
    QVERIFY(fixture.wallet->Unlock(passphrase));
    says("Mixing in progress…");
    // Whether the wallet has the backup by now that its last attempt missed, the page does not know: it says nothing of it.
    manager([](auto& mixing) { mixing.SetAttemptEnd(interfaces::CoinJoin::Activity::NO_BACKUP); });
    says("");
    SetMockTime(now += 5 * 60);
    says("No mix for " + GUIUtil::formatNiceTimeOffset(5 * 60));
    QVERIFY(!line->text().contains("several participants")); // and no reason that the page does not know

    // The line follows by itself, also on a page that was opened while no wallet could get a backup, whose other timer never starts. That of the
    // first page would stop mixing then.
    for (auto* timer : page.findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) timer->disconnect();
    nWalletBackups = 0;
    OverviewPage second;
    second.setClientModel(fixture.client.get());
    second.setWalletModel(fixture.model.get());
    start();
    manager([](auto& mixing) {
        mixing.SetAttemptEnd(interfaces::CoinJoin::Activity::TARGET_REACHED);
        mixing.UpdateActivity();
    });
    auto* its_line = second.findChild<QLabel*>("coinJoinState");
    QTRY_VERIFY_WITH_TIMEOUT(its_line->text().contains("Nothing to mix now"), 3000);
    manager([](auto& mixing) { mixing.StopMixing(); });
    QTRY_VERIFY_WITH_TIMEOUT(its_line->text().isEmpty() && its_line->isHidden(), 3000);
    // A backup that failed is said also when mixing is off for it.
    nWalletBackups = -1;
    says("ERROR! Failed to create automatic backup");
    QVERIFY(line->text().contains("see debug.log for details."));
    // Another wallet was locked when its backup was made: that is no backup that this one needs.
    nWalletBackups = -2;
    says("Automatic wallet backups are off");
    start();
    manager([](auto& mixing) { mixing.SetAttemptEnd(interfaces::CoinJoin::Activity::NO_BACKUP); });
    says("Automatic wallet backups are off");
    nWalletBackups = -1;
    says("ERROR! Failed to create automatic backup");
    // They are on again, and the client has not tried again yet: nothing is asked of the user.
    nWalletBackups = 10;
    says("");
}

void AbyssTests::coinJoinCardStays()
{
    // What the card shows, and how long. The goal and the rounds are there
    // before the start, and masked in discreet mode, also while the node
    // syncs. While mixing is on, so is the progress, without the advanced
    // interface too; the four lines of its help belong to that. In discreet
    // mode the progress is hidden: it would tell how much is mixed. In Abyss
    // the card stays, with the reason, when mixing stops by itself, and goes
    // when the user stops it and there are no CoinJoin coins. In the classic
    // themes the goal is there while mixing is on, and the progress only with
    // the advanced interface, as ever.
    const int backups = nWalletBackups;
    const QVariant has_mixed = QSettings().value("hasMixed");
    const auto restore_settings = interfaces::MakeHandler([backups, has_mixed] {
        nWalletBackups = backups;
        if (has_mixed.isValid()) QSettings().setValue("hasMixed", has_mixed); else QSettings().remove("hasMixed");
    });
    nWalletBackups = 10;
    QSettings().setValue("hasMixed", "hasMixed"); // no window at the button's first click
    RestoreAppearance restore;
    Theme("Abyss");
    const auto restore_target = interfaces::MakeHandler([this, amount = m_node.coinJoinOptions().getAmount()] { m_node.coinJoinOptions().setAmount(amount); });
    m_node.coinJoinOptions().setAmount(1000);
    WalletFixture fixture(m_node, /*dummy_database=*/true);
    NodeContext& node = fixture.chain.m_node;
    QVERIFY(node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    if (!fixture.client->masternodeSync().isBlockchainSynced()) node.mn_sync->SwitchToNextAsset();
    fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
    const auto mixing = [&node](bool on) {
        node.cj_ctx->walletman->DoForClient("", [on](CCoinJoinClientManager& manager) { if (on) manager.StartMixing(); else manager.StopMixing(); });
    };
    {
        // A page without a wallet yet
        OverviewPage bare;
        bare.setPrivacy(true);
        QVERIFY(bare.findChild<QLabel*>("labelAmountRounds")->text().contains("####"));
    }
    struct CardPage : public OverviewPage {
        explicit CardPage(WalletFixture& fixture)
        {
            setClientModel(fixture.client.get());
            setWalletModel(fixture.model.get());
            Q_EMIT fixture.options->AdvancedCJUIChanged(false);
            // The test calls what the page's timer does.
            for (auto* timer : findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) timer->disconnect();
            resize(1280, 850);
            show();
            tick();
        }
        void tick()
        {
            coinJoinStatus(true);
            QMetaObject::invokeMethod(this, "updateCoinJoinState");
            Settle();
        }
        QWidget* const card{findChild<QFrame*>("frameCoinJoin")};
        QWidget* const row{findChild<QWidget*>("coinJoinRow")};
        QProgressBar* const progress{findChild<QProgressBar*>("coinJoinProgress")};
        QLabel* const line{findChild<QLabel*>("labelAmountRounds")};
        QWidget* const goal{findChild<QWidget*>("coinJoinGoal")}; // the row that has it, and the field to type in while nothing is mixed (coinJoinGoalOnCard)
        QLabel* const denoms{findChild<QLabel*>("labelSubmittedDenom")};
        QLabel* const state{findChild<QLabel*>("coinJoinState")};
        QPushButton* const toggle{findChild<QPushButton*>("toggleCoinJoin")};
    };
    const auto synced = [&node](bool on) {
        if (on) node.mn_sync->SwitchToNextAsset(); else node.mn_sync->Reset(/*fForce=*/true, /*fNotifyReset=*/false);
    };
    const auto advanced = [&fixture](bool on) { Q_EMIT fixture.options->AdvancedCJUIChanged(on); Settle(); };
    {
        // Before the chain is in, the line says what the settings do, and nothing in discreet mode.
        synced(false);
        CardPage page(fixture);
        QVERIFY(page.card && page.row && page.progress && page.line && page.denoms && page.state && page.toggle);
        QVERIFY(page.card->isHidden() && page.row->isVisible());
        const QString rounds = OverviewPage::tr("%n Rounds", "", fixture.client->coinJoinOptions().getRounds());
        const QString from_settings = page.line->text();
        QVERIFY2(page.goal && !page.goal->isHidden() && from_settings.contains(rounds) && !from_settings.startsWith("0 "), qPrintable(from_settings));
        QVERIFY(page.progress->isHidden() && page.denoms->isHidden());
        interfaces::WalletBalances little;
        little.balance = little.anonymized_balance = 5 * COIN;
        page.setBalance(little); Settle();
        QCOMPARE(page.line->text(), from_settings);
        page.setPrivacy(true); Settle();
        QVERIFY2(page.line->text().contains("####") && page.line->toolTip().isEmpty(), qPrintable(page.line->text()));
        page.setPrivacy(false); Settle();
        QCOMPARE(page.line->text(), from_settings);
        m_node.coinJoinOptions().setAmount(AUTOMATIC_COINJOIN_AMOUNT); // which the wallet cannot choose yet
        page.setBalance(little); Settle();
        QVERIFY2(page.line->text().startsWith(OverviewPage::tr("Automatic") + " / "), qPrintable(page.line->text()));
        m_node.coinJoinOptions().setAmount(1000);

        // Once it is in, the next look at the status works it out: less money than the goal, so the line says how much there is.
        synced(true);
        page.tick();
        const QString said = page.line->text(), help = page.line->toolTip();
        QVERIFY2(said != from_settings && said.contains(rounds) && !help.isEmpty(), qPrintable(said));
        // It stays through a loss of the sync, and comes back after the discreet mode.
        const auto stays = [&page, &said, &help] { return page.line->text() == said && page.line->toolTip() == help; };
        page.setBalance(little); Settle(); // worked out for a classic theme, too
        QVERIFY2(stays(), qPrintable(page.line->text()));
        synced(false);
        page.setBalance(little); Settle();
        QVERIFY2(stays(), qPrintable(page.line->text()));
        page.setPrivacy(true); Settle();
        QVERIFY2(page.line->text().contains("####") && page.line->toolTip().isEmpty(), qPrintable(page.line->text()));
        page.setPrivacy(false); Settle();
        QVERIFY2(stays(), qPrintable(page.line->text()));
        Theme("Light"); Settle();
        QVERIFY2(stays(), qPrintable(page.line->text()));
        Theme("Abyss"); Settle();
        synced(true);
        page.tick();
        QVERIFY2(stays(), qPrintable(page.line->text()));

        // An automatic target tells how much the wallet has: a classic theme masks it in discreet mode while the node syncs, too, whatever was set since.
        m_node.coinJoinOptions().setAmount(AUTOMATIC_COINJOIN_AMOUNT);
        page.setBalance(little); Settle();
        synced(false);
        m_node.coinJoinOptions().setAmount(1000);
        page.setBalance(little); Settle();
        Theme("Light"); Settle();
        QVERIFY(!page.line->text().contains("####"));
        page.setPrivacy(true); Settle();
        QVERIFY2(page.line->text().contains("####") && page.line->toolTip().isEmpty(), qPrintable(page.line->text()));
        page.setPrivacy(false); Settle();
        Theme("Abyss"); Settle();
        synced(true);
        page.setBalance(interfaces::WalletBalances{}); Settle();
        page.tick();
        QCOMPARE(page.line->text(), from_settings);
        QVERIFY(page.card->isHidden());

        mixing(true);
        page.tick();
        QVERIFY(page.card->isVisible() && page.row->isHidden());
        QVERIFY(page.line->isVisible() && page.progress->isVisible() && page.denoms->isHidden());
        interfaces::WalletBalances balances;
        balances.balance = 2000 * COIN;
        balances.anonymized_balance = 5 * COIN;
        page.setBalance(balances); Settle();
        QVERIFY(page.progress->value() > 0 && page.progress->toolTip().isEmpty());
        page.setPrivacy(true); Settle();
        QVERIFY(page.card->isVisible() && page.progress->isHidden());
        QVERIFY2(page.line->isVisible() && page.line->text().contains("####"), qPrintable(page.line->text()));
        page.setPrivacy(false); Settle();
        QVERIFY(page.progress->isVisible());
        advanced(true);
        QVERIFY(page.progress->isVisible() && page.denoms->isVisible());
        QVERIFY2(page.progress->toolTip().contains(OverviewPage::tr("Overall progress")), qPrintable(page.progress->toolTip()));
        page.setBalance(balances); Settle(); // with the advanced interface for a classic theme, too
        const QString progress_help = page.progress->toolTip();
        QVERIFY2(progress_help.contains(OverviewPage::tr("Overall progress")), qPrintable(progress_help));
        // The help is that of the last look at the coins, also after the advanced interface was off while the node syncs, and in a classic theme then.
        synced(false);
        advanced(false);
        QVERIFY(page.progress->isVisible() && page.progress->toolTip().isEmpty() && page.denoms->isHidden());
        advanced(true);
        QCOMPARE(page.progress->toolTip(), progress_help);
        Theme("Light"); Settle();
        QCOMPARE(page.progress->toolTip(), progress_help);
        Theme("Abyss"); Settle();
        synced(true);
        advanced(false);

        // At the change of the theme, not a second later: the goal makes the column of a classic theme wider.
        mixing(false); page.tick();
        QVERIFY(!page.line->isHidden());
        Theme("Light"); Settle();
        QVERIFY(page.line->isHidden() && page.progress->isHidden() && page.denoms->isHidden());
        Theme("Abyss"); Settle();
        mixing(true); page.tick();
        QVERIFY(page.line->isVisible() && page.progress->isVisible());
        Theme("Light"); Settle();
        QVERIFY(page.line->isVisible() && page.progress->isHidden() && page.denoms->isHidden());
        page.tick();
        QVERIFY(page.card->isVisible() && page.line->isVisible() && page.progress->isHidden() && page.denoms->isHidden());
        advanced(true); page.tick();
        QVERIFY(page.progress->isVisible() && page.denoms->isVisible());
        advanced(false); page.tick();
        QVERIFY(page.progress->isHidden() && page.denoms->isHidden());
        mixing(false); page.tick();
        QVERIFY(page.card->isVisible() && page.line->isHidden());
        mixing(true); page.tick();
        QVERIFY(page.line->isVisible());
        Theme("Abyss"); Settle(); page.tick();
        QVERIFY(page.line->isVisible() && page.progress->isVisible());

        // The user's own stop: the progress goes at once, also while the node syncs, and so does the card, for want of CoinJoin coins.
        page.setBalance(interfaces::WalletBalances{}); Settle();
        synced(false);
        page.toggle->click(); Settle();
        QVERIFY(page.progress->isHidden() && page.card->isHidden());
        synced(true);
        page.tick();
        QVERIFY(page.card->isHidden() && page.row->isVisible());
        QVERIFY(!page.goal->isHidden() && page.progress->isHidden());

        // Stopped, and not with the button: the card stays, and mixing can be started again there.
        mixing(true);
        page.tick();
        QVERIFY(page.card->isVisible());
        mixing(false);
        page.tick(); page.tick();
        QVERIFY(page.card->isVisible() && page.card->isEnabled() && page.row->isHidden());
        QVERIFY(page.progress->isHidden());
        // It stays when the button starts mixing again, also while the node syncs, and goes when the button stops it. The rows of the mixing itself come
        // when they are read and worked out: until then they are of the mixing before.
        interfaces::WalletBalances money;
        money.balance = 2000 * COIN; // less than the button asks for
        page.setBalance(money); Settle();
        advanced(true);
        synced(false);
        page.setPrivacy(true); Settle();
        page.toggle->click(); Settle();
        QVERIFY(page.card->isVisible() && page.row->isHidden());
        QVERIFY(page.progress->isHidden() && page.denoms->isHidden());
        page.tick();
        QVERIFY(page.progress->isHidden() && page.denoms->isVisible());
        QCOMPARE(page.denoms->text(), QString("####"));
        page.setPrivacy(false); Settle();
        QVERIFY(page.progress->isHidden()); // it is not worked out while the node syncs
        advanced(false);
        page.toggle->click(); Settle();
        QVERIFY(page.card->isHidden() && page.row->isVisible());
        synced(true);
        page.tick();
        QVERIFY(page.card->isHidden() && page.row->isVisible());

        // What the page has not worked out while nothing was mixed is there as the button starts it.
        page.setBalance(interfaces::WalletBalances{}); Settle();
        mixing(true); page.tick();
        QCOMPARE(page.progress->value(), 0);
        mixing(false); page.tick();
        page.setBalance(balances); Settle();
        page.toggle->click(); Settle();
        page.tick();
        QVERIFY(page.progress->isVisible() && page.progress->value() > 0);
        page.toggle->click(); Settle();
        page.setBalance(interfaces::WalletBalances{}); Settle();
        page.tick();
    }
    {
        // What Abyss works out on its own stays out of a classic theme, which shows what was worked out for it: here nothing, so the form's words.
        const QString from_form = OverviewPage().findChild<QLabel*>("labelAmountRounds")->text();
        interfaces::WalletBalances little;
        little.balance = little.anonymized_balance = 5 * COIN;
        synced(false);
        CardPage page(fixture);
        const QString from_settings = page.line->text();
        page.setBalance(little);
        mixing(true); page.tick();
        QVERIFY(page.progress->isHidden());
        synced(true);
        page.tick();
        QVERIFY2(page.line->text() != from_settings && page.line->text() != from_form, qPrintable(page.line->text()));
        QVERIFY(page.progress->isVisible() && page.progress->value() > 0);
        synced(false);
        page.setPrivacy(true); Settle();
        Theme("Light"); Settle();
        QVERIFY2(page.line->text() == from_form && page.line->toolTip().isEmpty(), qPrintable(page.line->text()));
        advanced(true);
        QVERIFY(page.progress->isVisible() && page.progress->value() == 0 && page.progress->toolTip().isEmpty());
        advanced(false);
        Theme("Abyss"); Settle();
        // The progress of a mixing that began while the node was behind comes once the chain is in, also if the status was looked at in between.
        mixing(false); page.tick();
        page.setPrivacy(false); Settle();
        mixing(true); page.tick(); page.tick();
        QVERIFY(page.progress->isHidden());
        synced(true);
        page.tick();
        QVERIFY(page.progress->isVisible() && page.progress->value() > 0);
        // What came in in discreet mode is worked out after it, once the chain is in: until then the bar says nothing old.
        page.setPrivacy(true); Settle();
        interfaces::WalletBalances none_mixed;
        none_mixed.balance = 2000 * COIN;
        page.setBalance(none_mixed); Settle();
        synced(false);
        page.setPrivacy(false); Settle();
        QVERIFY(page.progress->isHidden());
        synced(true);
        page.tick();
        QVERIFY(page.progress->isVisible());
        QCOMPARE(page.progress->value(), 0);
        // Stopped by somebody else and started again with the button, before the page looked: the rows are of the new mixing, not of the old one.
        advanced(true);
        QVERIFY(page.progress->isVisible() && page.denoms->isVisible());
        mixing(false);
        page.toggle->click(); Settle();
        QVERIFY(page.progress->isHidden() && page.denoms->isHidden());
        page.tick();
        QVERIFY(page.progress->isVisible() && page.denoms->isVisible());
        advanced(false);
        // Discreet mode masks the denominations that were read, also after a failed backup, when nothing reads them again.
        advanced(true); page.tick();
        QVERIFY(page.denoms->isVisible() && page.denoms->text() != "####");
        Theme("Light"); Settle(); page.tick();
        nWalletBackups = -1;
        page.tick();
        QVERIFY(page.denoms->isVisible());
        page.setPrivacy(true); Settle();
        QCOMPARE(page.denoms->text(), QString("####"));
        page.setPrivacy(false); Settle();
        QVERIFY(page.denoms->text() != "####");
        nWalletBackups = 10;
        Theme("Abyss"); Settle();
        advanced(false);
    }
    {
        // A backup that failed: the card stays and says so. In discreet mode, too, the progress is gone.
        CardPage page(fixture);
        QVERIFY(page.card->isHidden());
        mixing(true);
        page.tick();
        QVERIFY(page.card->isVisible() && page.progress->isVisible());
        nWalletBackups = -1;
        page.tick(); page.tick();
        QVERIFY(page.card->isVisible() && !page.card->isEnabled() && page.row->isHidden());
        QVERIFY(page.progress->isHidden());
        QVERIFY2(page.state->text().contains("ERROR! Failed to create automatic backup"), qPrintable(page.state->text()));
        // until CoinJoin is turned off in the options
        fixture.client->coinJoinOptions().setEnabled(false);
        page.tick();
        const bool hidden = page.card->isHidden();
        fixture.client->coinJoinOptions().setEnabled(true);
        page.tick();
        QVERIFY(hidden && page.card->isVisible());
    }
}

void AbyssTests::coinJoinCardLayout()
{
    // Abyss's order of the card's rows: how much is mixed, how far it is, the
    // goal, what mixing does. The state has a dot in its colour and its reason
    // under it, the button starts at the left, and there are links to the help
    // and, with mixed coins, to the page that pays from them. The classic
    // themes keep the form's order, its short bar, and have no links.
    const int backups = nWalletBackups;
    const auto restore_backups = interfaces::MakeHandler([backups] {
        nWalletBackups = backups;
        SetMockTime(0);
    });
    nWalletBackups = 10;
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node, /*dummy_database=*/true);
    NodeContext& node = fixture.chain.m_node;
    QVERIFY(node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    if (!fixture.client->masternodeSync().isBlockchainSynced()) node.mn_sync->SwitchToNextAsset();
    fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    Q_EMIT fixture.options->AdvancedCJUIChanged(false);
    page.resize(1280, 850);
    page.show(); Settle();
    auto* form = page.findChild<QFormLayout*>("coinJoinFormLayout");
    auto* card = page.findChild<QFrame*>("frameCoinJoin");
    auto* state = page.findChild<QLabel*>("coinJoinState");
    auto* row = page.findChild<QLabel*>("labelCoinJoinEnabled");
    auto* progress = page.findChild<QProgressBar*>("coinJoinProgress");
    auto* toggle = page.findChild<QPushButton*>("toggleCoinJoin");
    auto* help = page.findChild<QPushButton*>("coinJoinHelp");
    auto* send = page.findChild<QPushButton*>("coinJoinSend");
    QVERIFY(form && card && state && row && progress && toggle && help && send);
    const auto order = [&] {
        QStringList names;
        for (int row = 0; row < form->rowCount(); ++row) {
            for (const auto role : {QFormLayout::LabelRole, QFormLayout::FieldRole}) {
                QLayoutItem* item = form->itemAt(row, role);
                const QString name{item != nullptr && item->widget() != nullptr ? item->widget()->objectName() : QString()};
                names << (name.isEmpty() ? QString("-") : name);
            }
        }
        return names.join(' ');
    };
    const QString status{"labelCoinJoinEnabledText labelCoinJoinEnabled"}, completion{"labelCompletitionText coinJoinProgress"},
        balance{"labelAnonymizedText labelAnonymized"}, goal{"labelAmountAndRoundsText labelAmountRounds"}, submitted{"labelSubmittedDenomText labelSubmittedDenom"},
        goal_row{"labelAmountAndRoundsText coinJoinGoal"};
    const QString last{"labelLastMixText -"}; // the field has no name
    const QString abyss{QStringList{balance, completion, goal_row, status, last, submitted}.join(' ')};
    const QString classic{QStringList{status, completion, balance, goal, submitted}.join(' ')};
    const auto manager = [&node](const std::function<void(CCoinJoinClientManager&)>& func) {
        node.cj_ctx->walletman->DoForClient("", [&func](CCoinJoinClientManager& manager) { func(manager); });
    };
    CBlockIndex tip;
    tip.nHeight = 100;
    const int64_t began{GetTime()};
    manager([&tip](auto& mixing) {
        mixing.UpdatedBlockTip(&tip);
        mixing.StartMixing();
    });
    SetMockTime(began + 10 * 60 + 5); // and no mix since
    const auto tick = [&page, &manager] { // the client's timer and the page's two
        manager([](auto& mixing) { mixing.UpdateActivity(); });
        page.coinJoinStatus(true);
        QMetaObject::invokeMethod(&page, "updateCoinJoinState");
        Settle();
    };
    tick();
    QVERIFY(card->isVisible());
    QCOMPARE(order(), abyss);
    QVERIFY(row->isHidden());
    QCOMPARE(state->toolTip(), row->toolTip());
    QVERIFY2(state->text().contains(GUIUtil::getThemedQColor(GUIUtil::ThemedColor::ORANGE).name()) && state->text().contains("several participants"), qPrintable(state->text()));
    QCOMPARE(toggle->mapTo(card, QPoint()).x(), page.findChild<QLabel*>("labelAnonymizedText")->mapTo(card, QPoint()).x());
    QVERIFY(progress->isVisible() && progress->width() > 154);
    QVERIFY(send->isHidden());
    // The help's link is in the title's row where there is room for it, and leaves the note that the node is behind alone.
    auto* title = page.findChild<QHBoxLayout*>("horizontalLayout_5");
    auto* name = page.findChild<QLabel*>("labelCoinJoinHeader");
    auto* behind = page.findChild<QLabel*>("labelCoinJoinSyncStatus");
    QVERIFY(title && name && behind);
    const auto room = [&] {
        int needed = help->sizeHint().width() + 40;
        for (const QLabel* label : {name, behind}) {
            if (!label->isHidden()) needed += std::max(label->minimumWidth(), label->sizeHint().width()) + title->spacing();
        }
        return needed <= title->geometry().width();
    };
    page.showOutOfSyncWarning(false); Settle();
    QCOMPARE(help->isVisible(), room());
    const int card_width = card->width();
    const QString note = behind->text();
    behind->setText(QString(150, 'n'));
    page.showOutOfSyncWarning(true); Settle();
    QVERIFY(help->isHidden() && !room());
    QCOMPARE(card->width(), card_width);
    behind->setText(note);
    page.showOutOfSyncWarning(false); Settle();
    QCOMPARE(help->isVisible(), room());
    // Its text, short enough for any title's row, for what follows.
    help->setText("?");
    page.showOutOfSyncWarning(false); Settle();
    QVERIFY(help->isVisible());

    // With mixed coins their link comes, but not in discreet mode, where it would tell that some are mixed.
    interfaces::WalletBalances balances;
    balances.balance = 2000 * COIN;
    balances.dfcn_scale_anonymized_balance = (100 * COIN) + 100000; // 100.001 DFCN
    page.setBalance(balances); Settle();
    QVERIFY(send->isVisible());
    page.setPrivacy(true); Settle();
    QVERIFY(send->isHidden() && progress->isHidden());
    page.setPrivacy(false); Settle();
    QSignalSpy clicked(&page, &OverviewPage::sendMixedClicked);
    send->click();
    QCOMPARE(clicked.count(), 1);
    bool shown{false};
    QTimer::singleShot(0, &page, [&shown] {
        for (QWidget* window : QApplication::topLevelWidgets()) {
            if (auto* dialog = qobject_cast<HelpMessageDialog*>(window)) { shown = true; dialog->reject(); }
        }
    });
    help->click();
    QVERIFY(shown);

    Theme("Light"); Settle();
    tick();
    QCOMPARE(order(), classic);
    QCOMPARE(progress->maximumWidth(), 154);
    const auto* below = page.findChild<QVBoxLayout*>("VerticalLayout_PS");
    QVERIFY(below != nullptr && below->itemAt(below->count() - 1)->sizeHint().height() == 40);
    QVERIFY(help->isHidden() && send->isHidden());
    QVERIFY(state->isHidden() && row->isVisible());
    QCOMPARE(row->text(), QString("Enabled"));
    Theme("Abyss"); Settle();
    tick();
    QCOMPARE(order(), abyss);
    QVERIFY(help->isVisible() && send->isVisible());

    // A card that the node has disabled has no links that do nothing.
    nWalletBackups = -1;
    tick();
    QVERIFY(card->isVisible() && !card->isEnabled());
    QVERIFY(help->isHidden() && send->isHidden());
    QVERIFY2(state->text().contains(GUIUtil::getThemedQColor(GUIUtil::ThemedColor::RED).name()) && state->text().contains("ERROR! Failed to create automatic backup"), qPrintable(state->text()));
}

void AbyssTests::coinJoinCardFits()
{
    // With real letters: the mixed balance is larger than the card's other
    // amounts, and as small as it takes to show all of it, also after the fonts
    // were drawn anew; the note that the node is behind is never cut for the
    // help's link, which is there where it has the room.
    if (!GUIUtil::fontsLoaded()) QSKIP("Text widths require minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    const Digits digits(8);
    Theme("Abyss");
    WalletFixture fixture(m_node, /*dummy_database=*/true);
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    QScrollArea area; // as in the window: the columns stand under each other where it is narrow
    area.setWidgetResizable(true);
    area.setWidget(&page);
    const auto release = interfaces::MakeHandler([&area] { area.takeWidget(); }); // the page is not the area's to delete
    area.resize(1280, 850);
    area.show(); Settle();
    auto* card = page.findChild<QFrame*>("frameCoinJoin");
    auto* mixed = page.findChild<QLabel*>("labelAnonymized");
    auto* other = page.findChild<QLabel*>("labelAmountRounds");
    auto* behind = page.findChild<QLabel*>("labelCoinJoinSyncStatus");
    auto* help = page.findChild<QPushButton*>("coinJoinHelp");
    auto* goal = page.findChild<QSpinBox*>("coinJoinGoalBox");
    QVERIFY(card && mixed && other && behind && help && goal);
    interfaces::WalletBalances balances;
    balances.balance = balances.anonymized_balance = 5 * COIN;
    page.setBalance(balances); page.coinJoinStatus(true); Settle();
    page.showOutOfSyncWarning(false); Settle();
    QVERIFY(card->isVisible() && help->isVisible());
    const auto points = [](const QLabel* label) { return GUIUtil::internal::EffectivePointSize(label->font(), label->logicalDpiY()).value_or(0); };
    QVERIFY2(points(mixed) > points(other) && DrawsWeight(mixed->font(), GUIUtil::getFontWeightBold()), qPrintable(mixed->font().toString() + " / " + other->font().toString()));
    // at longer texts and narrower cards, and with larger letters of the settings
    QStringList seen;
    int plain{0};
    const auto check = [&](CAmount amount, int width, int scale, CAmount balance) {
        balances.balance = balance;
        balances.anonymized_balance = amount;
        area.resize(width, 850);
        page.setBalance(balances); Settle();
        for (const bool again : {false, true}) {
            if (again) { GUIUtil::updateFonts(); Settle(); } // as when the help opens
            const double as_the_others{QFontMetricsF(other->font()).horizontalAdvance(mixed->text())};
            const QString at = QString("%1 on a card of %2 px, scale %3, again %4: %5 pt, text %6, as the others %7, in %8").arg(mixed->text()).arg(card->width()).arg(scale)
                                   .arg(again).arg(points(mixed)).arg(QFontMetricsF(mixed->font()).horizontalAdvance(mixed->text())).arg(as_the_others).arg(mixed->contentsRect().width());
            // where the letters of the other amounts fit, all of it is shown
            if (as_the_others + 2 <= mixed->contentsRect().width()) {
                QVERIFY2(AmountFits(mixed), qPrintable(at));
                if (mixed->font() == other->font()) ++plain;
            }
            QVERIFY2(mixed->height() >= QFontMetrics(mixed->font()).height(), qPrintable(at));
            seen << at;
        }
    };
    const QString its_help{help->text()};
    const std::vector<std::pair<QString, QString>> words{{"out of sync", its_help}, {QString::fromUtf8("несинхронизировано"), QString::fromUtf8("Информация о CoinJoin")}};
    for (const int scale : {0, 25}) {
        GUIUtil::setFontScale(scale);
        GUIUtil::updateFonts();
        for (const int width : {1280, 1000, 760, 520, 420}) {
            for (const CAmount amount : {100 * COIN + 1000100, 20999999 * COIN + 99999999}) {
                check(amount, width, scale, amount);
                if (QTest::currentTestFailed()) return;
            }
            QVERIFY2(goal->isVisible() && goal->width() >= goal->sizeHint().width() && goal->sizeHint().width() > QFontMetrics(goal->font()).horizontalAdvance("1000000 DFCN"),
                     qPrintable(QString("the target's field on a card of %1 px, scale %2: %3 px").arg(card->width()).arg(scale).arg(goal->width())));
            for (const auto& [note, link] : words) {
                behind->setText(note);
                help->setText(link);
                page.showOutOfSyncWarning(true); Settle();
                QVERIFY2(help->isHidden() || (behind->width() >= behind->sizeHint().width() && help->width() >= help->sizeHint().width()),
                         qPrintable(QString("%1, %2 on a card of %3 px").arg(note, link).arg(card->width())));
                page.showOutOfSyncWarning(false); Settle();
            }
            help->setText(its_help);
        }
    }
    // Between the widths of the bold letters and of the plain ones, the amount has the plain ones, and keeps them. The page is no narrower than the
    // balances over the card need, so these are small here.
    for (int width{640}; width >= 380; width -= 4) {
        check(1000010 * COIN + 100001, width, 25, COIN);
        if (QTest::currentTestFailed()) return;
    }
    QVERIFY2(plain > 0, qPrintable("the last: " + seen.last()));
    GUIUtil::setFontScale(0);
    GUIUtil::updateFonts();
    area.resize(1280, 850); Settle();
    QVERIFY(help->isVisible());
}

void AbyssTests::coinJoinCardLastMix()
{
    // When the last mix was: from the wallet's list as it is, from a mix that
    // comes in, and from one that is taken out again, with a link to the list
    // of the mixes.
    const int backups = nWalletBackups;
    const QVariant type = QSettings().value("transactionType"), date = QSettings().value("transactionDate");
    const auto restore_state = interfaces::MakeHandler([backups, type, date] {
        nWalletBackups = backups;
        SetMockTime(0);
        QSettings().setValue("transactionType", type);
        QSettings().setValue("transactionDate", date);
    });
    nWalletBackups = 10;
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    NodeContext& node = fixture.chain.m_node;
    QVERIFY(node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    if (!fixture.client->masternodeSync().isBlockchainSynced()) node.mn_sync->SwitchToNextAsset();
    fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
    const int64_t start{GetTime()};
    SetMockTime(start);

    // a mix of the wallet: a coin of a CoinJoin amount and one of another wallet, made into two of the same amount
    const CAmount amount{(100 * COIN) + 100000}; // 100.001 DFCN
    const auto own = [&] { return GetScriptForDestination(DecodeDestination(fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "").toStdString())); };
    const auto made_up = [number = uint8_t{0}]() mutable {
        uint256 hash;
        *hash.begin() = ++number;
        return COutPoint(hash, 0);
    };
    const auto add = [&](const CMutableTransaction& tx) {
        const CTransactionRef added{MakeTransactionRef(tx)};
        return fixture.wallet->AddToWallet(added, {}) != nullptr ? COutPoint(added->GetHash(), 0) : COutPoint();
    };
    auto next_made_up = made_up;
    const auto mix = [&] {
        CMutableTransaction coin, mixed;
        coin.vin.emplace_back(next_made_up());
        coin.vout.emplace_back(amount, own());
        mixed.vin.emplace_back(add(coin));
        mixed.vin.emplace_back(next_made_up());
        mixed.vout.emplace_back(amount, own());
        mixed.vout.emplace_back(amount, GetScriptForDestination(PKHash(uint160(std::vector<unsigned char>(20, 7)))));
        return add(mixed).hash;
    };
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    page.show(); Settle();
    auto* words = page.findChild<QLabel*>("labelLastMixText");
    auto* age = page.findChild<QLabel*>("labelLastMix");
    auto* mixes = page.findChild<QPushButton*>("coinJoinMixes");
    QVERIFY(words && age && mixes);
    QSignalSpy clicked(&page, &OverviewPage::mixesClicked);
    const auto look = [&page] { QMetaObject::invokeMethod(&page, "updateCoinJoinState"); Settle(); }; // the timer of the state line
    const auto minutes = [](int n) { return OverviewPage::tr("%1 ago").arg(OverviewPage::tr("%n minutes", "", n)); };
    page.coinJoinStatus(true); Settle();
    look();
    QVERIFY(words->isHidden() && mixes->parentWidget()->isHidden());

    SetMockTime(start + 60);
    const uint256 first{mix()};
    QVERIFY(!first.IsNull());
    Settle();
    // Coins of the wallet's own wait for an hour, and it only helped this mix: the client's time does not count that. The line of the state counts from the
    // mix that the row is of, too.
    auto* line = page.findChild<QLabel*>("coinJoinState");
    QVERIFY(line);
    node.cj_ctx->walletman->DoForClient("", [](CCoinJoinClientManager& manager) { manager.StartMixing(); });
    fixture.wallet->m_mixing_activity = interfaces::CoinJoin::Activity::WAITING;
    fixture.wallet->m_no_mix_since = start - 60 * 60;
    SetMockTime(start + 2 * 60);
    look();
    QVERIFY2(line->text().contains("Waiting for other participants"), qPrintable(line->text()));
    SetMockTime(start + 60 + 5 * 60);
    look(); // the row comes with it, and moves on with it alone
    QVERIFY(!words->isHidden() && !mixes->parentWidget()->isHidden() && !mixes->isHidden());
    QCOMPARE(age->text(), minutes(5));
    SetMockTime(start + 60 + 10 * 60);
    look();
    QCOMPARE(age->text(), minutes(10));
    QVERIFY2(line->text().contains("No mix for " + GUIUtil::formatNiceTimeOffset(10 * 60)), qPrintable(line->text()));
    page.setPrivacy(true); // hides the row, and with it when that mix was
    QVERIFY2(line->text().contains("No mix for " + GUIUtil::formatNiceTimeOffset(71 * 60)), qPrintable(line->text()));
    page.setPrivacy(false);
    QVERIFY2(line->text().contains("No mix for " + GUIUtil::formatNiceTimeOffset(10 * 60)), qPrintable(line->text()));
    node.cj_ctx->walletman->DoForClient("", [](CCoinJoinClientManager& manager) { manager.StopMixing(); });
    page.setPrivacy(true);
    QVERIFY(words->isHidden() && age->parentWidget()->isHidden());
    page.setPrivacy(false);
    QVERIFY(!words->isHidden() && !age->parentWidget()->isHidden());
    mixes->click();
    QCOMPARE(clicked.count(), 1);

    // A page made later reads it from the list. The classic themes do not have the row.
    OverviewPage later;
    later.setClientModel(fixture.client.get());
    later.setWalletModel(fixture.model.get());
    later.coinJoinStatus(true); Settle();
    QCOMPARE(later.findChild<QLabel*>("labelLastMix")->text(), minutes(10));
    Theme("Light"); Settle();
    look();
    QVERIFY(words->isHidden() && page.findChild<QFormLayout*>("coinJoinFormLayout")->indexOf(words) < 0);
    Theme("Abyss"); Settle();
    look();
    QVERIFY(!words->isHidden());

    // The link's list: the mixes, whatever was chosen before
    const uint256 second{mix()};
    Settle();
    look();
    QVERIFY(age->text() != minutes(10));
    TransactionView list(nullptr);
    list.setModel(fixture.model.get());
    list.chooseType(0);
    auto* table = list.findChild<QTableView*>("transactionView");
    QVERIFY(table && table->model()->rowCount() > 2);
    list.showMixes(); Settle();
    QCOMPARE(table->model()->rowCount(), 2);

    // One that is abandoned stays in the list of transactions, but it was no mix: the first one was the last, also for a page that is opened then.
    QVERIFY(fixture.wallet->AbandonTransaction(second));
    Settle();
    look();
    QCOMPARE(table->model()->rowCount(), 2);
    QCOMPARE(age->text(), minutes(10));
    {
        OverviewPage reopened;
        reopened.setClientModel(fixture.client.get());
        reopened.setWalletModel(fixture.model.get());
        reopened.coinJoinStatus(true); Settle();
        QCOMPARE(reopened.findChild<QLabel*>("labelLastMix")->text(), minutes(10));
    }
    {
        // While another thread holds the chain's lock (verifychain, a flush) the page does not wait for it here.
        std::promise<void> held, done;
        std::thread holder([&held, over = done.get_future()]() mutable {
            LOCK(::cs_main);
            held.set_value();
            over.wait_for(std::chrono::seconds(20));
        });
        held.get_future().wait();
        const auto asked = std::chrono::steady_clock::now();
        const std::optional<qint64> time{fixture.model->getTransactionTableModel()->lastMixTime()};
        const bool waited{std::chrono::steady_clock::now() - asked > std::chrono::seconds(10)};
        done.set_value();
        holder.join();
        QVERIFY(!waited && time && *time > 0);
    }
    // A later one counts again.
    SetMockTime(start + 60 + 11 * 60);
    const uint256 third{mix()};
    SetMockTime(start + 60 + 14 * 60);
    Settle();
    look();
    QCOMPARE(age->text(), minutes(3));

    // Without the later one it is the first one again, and without that there is no row
    const auto take_out = [&](const uint256& hash) {
        fixture.model->getTransactionTableModel()->updateTransaction(QString::fromStdString(hash.ToString()), CT_DELETED, true);
        look();
    };
    take_out(second);
    QCOMPARE(age->text(), minutes(3));
    take_out(third);
    QCOMPARE(age->text(), minutes(14));
    take_out(first);
    QVERIFY(words->isHidden() && mixes->parentWidget()->isHidden());
}

void AbyssTests::coinJoinProgressWithoutInputs()
{
    // The mixing progress follows the mixed balance of the five small amounts,
    // what can be mixed into them, and the wallet's own DFCN-scale coins (this
    // one has none, whatever balance the page is given for them). When nothing
    // of these is left, the progress, its line and their help go back to what a
    // wallet without a balance shows; before the change they kept what they
    // showed last.
    RestoreAppearance restore;
    Theme("Abyss");
    struct RestoreTarget {
        interfaces::Node& node;
        const int amount;
        ~RestoreTarget() { node.coinJoinOptions().setAmount(amount); }
    } restore_target{m_node, m_node.coinJoinOptions().getAmount()};
    m_node.coinJoinOptions().setAmount(1000); // more than what is mixed below
    for (const uint64_t flags : {uint64_t{0}, uint64_t{WALLET_FLAG_DESCRIPTORS}}) {
        WalletFixture fixture(m_node, /*dummy_database=*/false, flags);
        QCOMPARE(fixture.model->wallet().isLegacy(), flags == 0);
        QVERIFY(fixture.chain.m_node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
        if (!fixture.client->masternodeSync().isBlockchainSynced()) fixture.chain.m_node.mn_sync->SwitchToNextAsset();
        QVERIFY(fixture.client->masternodeSync().isBlockchainSynced());
        OverviewPage page;
        page.setClientModel(fixture.client.get());
        page.setWalletModel(fixture.model.get());
        Q_EMIT fixture.options->AdvancedCJUIChanged(true);
        auto* progress = page.findChild<QProgressBar*>("coinJoinProgress");
        auto* line = page.findChild<QLabel*>("labelAmountRounds");
        auto* mixed = page.findChild<QLabel*>("labelAnonymized");
        QVERIFY(progress && line && mixed);

        interfaces::WalletBalances balances;
        page.setBalance(balances);
        const QString no_line = line->text();
        const QString no_inputs = OverviewPage::tr("No inputs detected");
        QCOMPARE(progress->value(), 0);
        QCOMPARE(progress->toolTip(), no_inputs);
        QCOMPARE(line->toolTip(), no_inputs);

        balances.balance = 2000 * COIN;
        balances.anonymized_balance = 5 * COIN;
        page.setBalance(balances);
        const int value = progress->value();
        const QString help = progress->toolTip(), some_line = line->text(), some_mixed = mixed->text();
        QVERIFY(value > 0);
        QVERIFY(help != no_inputs && some_line != no_line && line->toolTip() != no_inputs);

        balances.dfcn_scale_anonymized_balance = (100 * COIN) + 100000; // 100.001 DFCN
        page.setBalance(balances);
        QVERIFY(mixed->text() != some_mixed);
        QCOMPARE(progress->value(), value);
        QCOMPARE(progress->toolTip(), help);
        QCOMPARE(line->text(), some_line);

        balances.anonymized_balance = 0;
        page.setBalance(balances);
        QCOMPARE(progress->value(), 0);
        QCOMPARE(progress->toolTip(), no_inputs);
        QCOMPARE(line->text(), no_line);
        QCOMPARE(line->toolTip(), no_inputs);
    }
}

void AbyssTests::coinJoinTargetWithLargeCoins()
{
    // Where the wallet makes coins of 100.001, 1000.01 and 10000.1, they
    // count toward the target: fifteen of 100.001 and fifty of 10.0001 are a
    // target of 2000, and the line says that there is enough for it. Before
    // the change it compared the target with the small coins alone, which is
    // right where the network has not opened the large amounts. Coins that the
    // user has locked are not mixed, and are not enough for it.
    RestoreAppearance restore;
    Theme("Abyss");
    struct PutBack {
        interfaces::Node& node;
        const int amount{node.coinJoinOptions().getAmount()};
        const bool enabled{node.coinJoinOptions().isEnabled()};
        ~PutBack()
        {
            node.coinJoinOptions().setAmount(amount);
            node.coinJoinOptions().setEnabled(enabled);
        }
    } put_back{m_node};
    m_node.coinJoinOptions().setAmount(2000);
    m_node.coinJoinOptions().setEnabled(true);

    WalletFixture fixture(m_node);
    struct PutBackHeights { // after the fixture, which makes the parameters of the network anew
        Consensus::Params& consensus;
        const int height{consensus.nV231ActivationHeight};
        const std::optional<int> mixing_height{consensus.nDfcnScaleMixingHeightOverride};
        ~PutBackHeights()
        {
            consensus.nV231ActivationHeight = height;
            consensus.nDfcnScaleMixingHeightOverride = mixing_height;
        }
    } heights{const_cast<Consensus::Params&>(Params().GetConsensus())};
    QVERIFY(fixture.chain.m_node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    if (!fixture.client->masternodeSync().isBlockchainSynced()) fixture.chain.m_node.mn_sync->SwitchToNextAsset();
    QVERIFY(fixture.client->masternodeSync().isBlockchainSynced());
    const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!own.isEmpty());
    const CScript script = GetScriptForDestination(DecodeDestination(own.toStdString()));
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
    const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
    CMutableTransaction pay;
    pay.vin.emplace_back(COutPoint(uint256S("0100000000000000000000000000000000000000000000000000000000000000"), 0));
    for (int i = 0; i < 15; ++i) pay.vout.emplace_back((100 * COIN) + 100000, script);
    for (int i = 0; i < 50; ++i) pay.vout.emplace_back((10 * COIN) + 10000, script);
    const uint256 paid{pay.GetHash()};
    {
        LOCK(fixture.wallet->cs_wallet);
        fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
        QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(pay)), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));
    }
    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    auto* line = page.findChild<QLabel*>("labelAmountRounds");
    QVERIFY(line);
    heights.consensus.nV231ActivationHeight = 1;
    for (const bool open : {true, false}) {
        heights.consensus.nDfcnScaleMixingHeightOverride = open ? 1 : std::numeric_limits<int>::max();
        page.setBalance(fixture.model->wallet().getBalances()); Settle();
        const QString help = line->toolTip();
        QVERIFY2(help.startsWith(open ? "Found enough compatible inputs to mix" : "Not enough compatible inputs to mix"), qPrintable(help));
    }
    heights.consensus.nDfcnScaleMixingHeightOverride = 1;
    {
        LOCK(fixture.wallet->cs_wallet);
        for (int i = 0; i < 15; ++i) QVERIFY(fixture.wallet->LockCoin(COutPoint(paid, i)));
    }
    page.setBalance(fixture.model->wallet().getBalances()); Settle();
    QVERIFY2(line->toolTip().startsWith("Not enough compatible inputs to mix"), qPrintable(line->toolTip()));
}

void AbyssTests::coinJoinAsksForStakes()
{
    // The wallet's one coin of 10500 can stake on the main network. For a
    // target of 1000 it is split, and what is left of it cannot: the Start
    // button asks first, and Cancel starts nothing. With a coin of 50000 the
    // mixing starts at once. Before the change it always did.
    RestoreAppearance restore;
    Theme("Abyss");
    struct PutBack {
        interfaces::Node& node;
        const int amount{node.coinJoinOptions().getAmount()};
        const bool enabled{node.coinJoinOptions().isEnabled()};
        const QVariant has_mixed{QSettings().value("hasMixed")};
        ~PutBack()
        {
            node.coinJoinOptions().setAmount(amount);
            node.coinJoinOptions().setEnabled(enabled);
            if (has_mixed.isValid()) QSettings().setValue("hasMixed", has_mixed); else QSettings().remove("hasMixed");
        }
    } put_back{m_node};
    m_node.coinJoinOptions().setAmount(1000);
    m_node.coinJoinOptions().setEnabled(true);
    QSettings().setValue("hasMixed", "hasMixed"); // no words on the first start

    for (const CAmount amount : {10500 * COIN, 50000 * COIN}) {
        WalletFixture fixture(m_node);
        struct PutBackStake { // after the fixture, which makes the parameters of the network anew
            CAmount& smallest;
            const CAmount before{smallest};
            ~PutBackStake() { smallest = before; }
        } stake{const_cast<Consensus::Params&>(Params().GetConsensus()).stakeValueRange[0]};
        stake.smallest = 10000 * COIN;
        const QString own = fixture.model->getAddressTableModel()->addRow(AddressTableModel::Receive, "", "");
        QVERIFY(!own.isEmpty());
        const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
        const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
        CMutableTransaction pay;
        pay.vin.emplace_back(COutPoint(uint256S("0100000000000000000000000000000000000000000000000000000000000000"), 0));
        pay.vout.emplace_back(amount, GetScriptForDestination(DecodeDestination(own.toStdString())));
        {
            LOCK(fixture.wallet->cs_wallet);
            fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
            QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(pay)), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));
        }
        OverviewPage page;
        page.setClientModel(fixture.client.get());
        page.setWalletModel(fixture.model.get());
        page.setBalance(fixture.model->wallet().getBalances());
        for (const QMessageBox::StandardButton answer : {QMessageBox::Cancel, QMessageBox::Yes}) {
            QString asked;
            QTimer answers;
            answers.setInterval(20);
            QObject::connect(&answers, &QTimer::timeout, [&asked, answer] {
                for (QWidget* window : QApplication::topLevelWidgets()) {
                    auto* box = qobject_cast<QMessageBox*>(window);
                    if (!box || !box->isVisible()) continue;
                    asked = box->text();
                    if (auto* button = box->button(answer)) button->click(); else box->accept();
                }
            });
            answers.start();
            QVERIFY(QMetaObject::invokeMethod(&page, "toggleCoinJoin", Qt::DirectConnection));
            answers.stop();
            bool mixing{false};
            QVERIFY(fixture.model->withCoinJoin([&](auto& client) { mixing = client.isMixing(); }));
            if (amount == 10500 * COIN) {
                QVERIFY2(asked.contains("takes about 100% of your staking money out of staking"), qPrintable(asked));
                QCOMPARE(mixing, answer == QMessageBox::Yes);
            } else {
                QVERIFY2(asked.isEmpty(), qPrintable(asked));
                QCOMPARE(mixing, answer == QMessageBox::Cancel); // the second press stops it
            }
        }
        fixture.model->withCoinJoin([](auto& client) { client.stopMixing(); });
        if (amount != 10500 * COIN) continue;
        bool start_meanwhile{true}; // as a command can, while the question is open
        QTimer meanwhile;
        meanwhile.setInterval(20);
        QObject::connect(&meanwhile, &QTimer::timeout, [&start_meanwhile, model = fixture.model.get()] {
            for (QWidget* window : QApplication::topLevelWidgets()) {
                auto* box = qobject_cast<QMessageBox*>(window);
                if (!box || !box->isVisible()) continue;
                model->withCoinJoin([](auto& client) { client.startMixing(); });
                start_meanwhile = false;
                box->button(QMessageBox::Yes)->click();
            }
        });
        meanwhile.start();
        QVERIFY(QMetaObject::invokeMethod(&page, "toggleCoinJoin", Qt::DirectConnection));
        meanwhile.stop();
        bool mixing{false};
        QVERIFY(fixture.model->withCoinJoin([&](auto& client) { mixing = client.isMixing(); }));
        QVERIFY(!start_meanwhile && mixing);
        fixture.model->withCoinJoin([](auto& client) { client.stopMixing(); });
    }
}

void AbyssTests::coinJoinAsksForTarget()
{
    // With an automatic target the wallet chooses how much it mixes: up to
    // 100000 DFCN, where it was 1000 before. The Start button says how much, and
    // asks, once for that much: Cancel starts nothing and the next press asks
    // again, Yes starts, and later starts ask only for a larger target. The
    // target of 1000, and one that the user has set, start at once.
    RestoreAppearance restore;
    Theme("Abyss");
    const QString key{"nCoinJoinAutomaticConfirmed"};
    struct PutBack {
        interfaces::Node& node;
        const QString& key;
        const int amount{node.coinJoinOptions().getAmount()};
        const bool enabled{node.coinJoinOptions().isEnabled()};
        const QVariant saved{QSettings().value(key)};
        ~PutBack()
        {
            node.coinJoinOptions().setAmount(amount);
            node.coinJoinOptions().setEnabled(enabled);
            if (saved.isValid()) QSettings().setValue(key, saved); else QSettings().remove(key);
        }
    } put_back{m_node, key};
    m_node.coinJoinOptions().setEnabled(true);
    QSettings().remove(key);

    // A wallet with one confirmed coin, and its page. (The dummy database: the mock one cannot be written anew, as when a wallet is encrypted.)
    struct Asked {
        WalletFixture fixture;
        OverviewPage page;
        CKey own;
        uint32_t payments{0};
        bool mixing{false};
        std::function<void(int)> meanwhile; // is called with the number of the question that is open, before it is answered
        Asked(interfaces::Node& node, CAmount coin) : fixture(node, /*dummy_database=*/true)
        {
            own.MakeNewKey(true);
            {
                LegacyScriptPubKeyMan* spk_man = fixture.wallet->GetLegacyScriptPubKeyMan();
                LOCK2(fixture.wallet->cs_wallet, spk_man->cs_KeyStore);
                assert(spk_man->AddKeyPubKey(own, own.GetPubKey()));
            }
            receive(coin);
            page.setClientModel(fixture.client.get());
            page.setWalletModel(fixture.model.get());
            page.setBalance(fixture.model->wallet().getBalances());
        }
        void receive(CAmount amount)
        {
            const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
            const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
            CMutableTransaction pay;
            pay.vin.emplace_back(COutPoint(uint256S("0100000000000000000000000000000000000000000000000000000000000000"), payments++));
            pay.vout.emplace_back(amount, GetScriptForDestination(PKHash(own.GetPubKey())));
            LOCK(fixture.wallet->cs_wallet);
            fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
            assert(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(pay)), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));
        }
        void command(bool start) { fixture.model->withCoinJoin([&](auto& client) { if (start) client.startMixing(); else client.stopMixing(); }); }
        // Presses the button, answers the questions with these, the last one also those after it, and returns what they said.
        QStringList press(const std::vector<QMessageBox::StandardButton>& with)
        {
            QStringList asked;
            QTimer answers;
            answers.setInterval(20);
            QObject::connect(&answers, &QTimer::timeout, [&] {
                for (QWidget* window : QApplication::topLevelWidgets()) {
                    auto* box = qobject_cast<QMessageBox*>(window);
                    if (!box || !box->isVisible()) continue;
                    const auto answer = with[std::min<size_t>(asked.size(), with.size() - 1)];
                    asked << box->text() + (box->detailedText().isEmpty() ? QString() : QString(" details: ") + box->detailedText());
                    if (meanwhile) meanwhile(asked.size());
                    if (auto* button = box->button(answer)) button->click(); else box->accept();
                }
            });
            answers.start();
            const bool pressed{QMetaObject::invokeMethod(&page, "toggleCoinJoin", Qt::DirectConnection)};
            answers.stop();
            if (!pressed || !fixture.model->withCoinJoin([&](auto& client) { mixing = client.isMixing(); })) asked << "not pressed";
            return asked;
        }
    };
    const auto plain = [](const QStringList& asked) {
        QTextDocument words;
        words.setHtml(asked.join('|'));
        return words.toPlainText().simplified().replace(QRegularExpression(R"((\d) (?=\d))"), R"(\1)");
    };
    const QString unit{" " + BitcoinUnits::name(BitcoinUnits::DASH)};
    const auto yes = QMessageBox::Yes, no = QMessageBox::Cancel;

    struct Case {
        CAmount coin;
        int target;       // as it is set
        QString asked;    // for how much, without the spaces between the digits, or empty
        int confirmed;    // what is saved after a Yes
    };
    for (const Case& c : {Case{50000 * COIN, AUTOMATIC_COINJOIN_AMOUNT, "", 0},
                          Case{150000 * COIN, 10000, "", 0},
                          Case{150000 * COIN, AUTOMATIC_COINJOIN_AMOUNT, "10000", 10000},
                          Case{1500000 * COIN, AUTOMATIC_COINJOIN_AMOUNT, "100000", 100000},
                          Case{150000 * COIN, AUTOMATIC_COINJOIN_AMOUNT, "", 100000}}) {
        m_node.coinJoinOptions().setAmount(c.target);
        Asked wallet(m_node, c.coin);
        if (!c.asked.isEmpty()) {
            // Discreet mode hides the target on the page, as it tells about how much the wallet has: here only the details name it.
            wallet.page.setPrivacy(true);
            const QStringList hidden = plain(wallet.press({no})).split(" details: ");
            wallet.page.setPrivacy(false);
            QVERIFY2(hidden.size() == 2 && hidden[0].contains("has chosen a target balance of ####" + unit) && !hidden[0].contains(c.asked) && hidden[1] == c.asked + unit, qPrintable(hidden.join('|')));
            QVERIFY(!wallet.mixing);
            const QVariant before{QSettings().value(key)};
            const QStringList refused{wallet.press({no})};
            const QString shown{plain(refused)};
            QVERIFY2(shown.contains("has chosen a target balance of " + c.asked + unit + ", at most a tenth") && shown.count("Do you want to start mixing?") == 1, qPrintable(shown));
            QVERIFY(!wallet.mixing);
            QCOMPARE(QSettings().value(key), before);
            QCOMPARE(wallet.press({yes}), refused);
            QVERIFY(wallet.mixing);
            QCOMPARE(wallet.press({no}), QStringList()); // stops it
            QVERIFY(!wallet.mixing);
        }
        const QStringList later{wallet.press({no})};
        QVERIFY2(later.isEmpty(), qPrintable(later.join('|')));
        QVERIFY(wallet.mixing);
        QCOMPARE(QSettings().value(key).toInt(), c.confirmed);
        wallet.command(/*start=*/false);
    }

    // The wallet receives more while its passphrase is typed, and chooses a larger target: that is asked for, too, unless a command has started the mixing
    // by then. If one does so while the question is open, that goes on, whatever the answer is, and a Yes is kept.
    m_node.coinJoinOptions().setAmount(AUTOMATIC_COINJOIN_AMOUNT);
    enum class Command { NONE, BEFORE_QUESTION, DURING_QUESTION };
    for (const auto& [by_command, answer] : {std::pair{Command::NONE, no}, std::pair{Command::NONE, yes}, std::pair{Command::BEFORE_QUESTION, no},
                                             std::pair{Command::DURING_QUESTION, no}, std::pair{Command::DURING_QUESTION, yes}}) {
        QSettings().remove(key);
        Asked wallet(m_node, 150000 * COIN);
        const SecureString passphrase{"coinjoin-target-test"};
        QVERIFY(wallet.fixture.wallet->EncryptWallet(passphrase));
        QObject::connect(wallet.fixture.model.get(), &WalletModel::requireUnlock, &wallet.page, [&, before = by_command == Command::BEFORE_QUESTION] {
            if (wallet.payments == 1) wallet.receive(1350000 * COIN);
            wallet.fixture.model->setWalletLocked(false, passphrase, /*fMixing=*/true);
            if (before) wallet.command(/*start=*/true);
        });
        QVERIFY(wallet.fixture.model->getEncryptionStatus() == WalletModel::Locked);
        wallet.meanwhile = [&wallet, during = by_command == Command::DURING_QUESTION](int question) { if (during && question == 2) wallet.command(/*start=*/true); };
        const QStringList asked = plain(wallet.press({yes, answer})).split('|');
        const bool twice{by_command != Command::BEFORE_QUESTION}, starts{by_command != Command::NONE || answer == yes};
        QVERIFY2(asked.size() == (twice ? 2 : 1) && asked[0].contains("of 10000" + unit) && (!twice || asked[1].contains("of 100000" + unit)), qPrintable(asked.join('|')));
        QCOMPARE(QSettings().value(key).toInt(), answer == yes ? 100000 : 10000);
        QCOMPARE(wallet.mixing, starts);
        QVERIFY(wallet.fixture.model->getEncryptionStatus() == WalletModel::UnlockedForMixingOnly); // as after a stop
        wallet.command(/*start=*/false);
        if (starts) continue;
        const QStringList larger = plain(wallet.press({yes})).split('|');
        QVERIFY2(larger.size() == 1 && larger[0].contains("of 100000" + unit), qPrintable(larger.join('|')));
        QVERIFY(wallet.mixing);
        wallet.command(/*start=*/false);
    }

    // The same while the question about the staking is open, also in a wallet that needs no passphrase.
    QSettings().remove(key);
    Asked wallet(m_node, 100000 * COIN);
    struct PutBackStake { // after the fixture, which makes the parameters of the network anew
        CAmount& smallest;
        const CAmount before{smallest};
        ~PutBackStake() { smallest = before; }
    } stake{const_cast<Consensus::Params&>(Params().GetConsensus()).stakeValueRange[0]};
    stake.smallest = 95000 * COIN; // what is left of the coin cannot stake
    wallet.meanwhile = [&wallet](int question) { if (question == 2) wallet.receive(900000 * COIN); };
    const QStringList three = plain(wallet.press({yes, yes, no})).split('|');
    QVERIFY2(three.size() == 3 && three[0].contains("of 10000" + unit) && three[1].contains("out of staking") && three[2].contains("of 100000" + unit), qPrintable(three.join('|')));
    QVERIFY(!wallet.mixing);
    QCOMPARE(QSettings().value(key).toInt(), 10000);
}

void AbyssTests::coinJoinTurnsUnmixedBack()
{
    // A wallet with 160 coins of 10.0001 that were never mixed, as an older
    // version made them for a large target: the Start button asks whether to
    // turn them back into ordinary money. Cancel starts nothing, No starts with
    // the coins as they are and is not asked again, Yes pays all but fifty of
    // them back to the address that their money came from, and starts.
    RestoreAppearance restore;
    Theme("Abyss");
    struct PutBack {
        interfaces::Node& node;
        const int amount{node.coinJoinOptions().getAmount()};
        const bool enabled{node.coinJoinOptions().isEnabled()};
        ~PutBack()
        {
            node.coinJoinOptions().setAmount(amount);
            node.coinJoinOptions().setEnabled(enabled);
        }
    } put_back{m_node};
    m_node.coinJoinOptions().setEnabled(true);
    m_node.coinJoinOptions().setAmount(3000);
    for (const bool encrypted : {false, true}) {
        WalletFixture fixture(m_node, /*dummy_database=*/true);
        struct PutBackHeights { // after the fixture, which makes the parameters of the network anew
            Consensus::Params& consensus{const_cast<Consensus::Params&>(Params().GetConsensus())};
            const int height{consensus.nV231ActivationHeight};
            const std::optional<int> mixing_height{consensus.nDfcnScaleMixingHeightOverride};
            const CAmount smallest{consensus.stakeValueRange[0]};
            ~PutBackHeights()
            {
                consensus.stakeValueRange[0] = smallest;
                consensus.nV231ActivationHeight = height;
                consensus.nDfcnScaleMixingHeightOverride = mixing_height;
            }
        } heights;
        heights.consensus.nV231ActivationHeight = heights.consensus.nDfcnScaleMixingHeightOverride.emplace(1);
        heights.consensus.stakeValueRange[0] = MAX_MONEY; // nothing stakes: no question about that
        const CAmount ten{10 * COIN + 10000};
        const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
        const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
        const auto new_script = [&fixture] {
            CKey key;
            key.MakeNewKey(true);
            LegacyScriptPubKeyMan* spk_man = fixture.wallet->GetLegacyScriptPubKeyMan();
            LOCK2(fixture.wallet->cs_wallet, spk_man->cs_KeyStore);
            assert(spk_man->AddKeyPubKey(key, key.GetPubKey()));
            return GetScriptForDestination(PKHash(key.GetPubKey()));
        };
        const auto add = [&](CMutableTransaction& tx) {
            LOCK(fixture.wallet->cs_wallet);
            fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
            return fixture.wallet->AddToWallet(MakeTransactionRef(tx), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)) != nullptr;
        };
        const CScript from = new_script();
        CMutableTransaction pay, split;
        pay.vin.emplace_back(COutPoint(uint256S("0100000000000000000000000000000000000000000000000000000000000000"), 0));
        pay.vout.emplace_back(6000 * COIN, from);
        QVERIFY(add(pay));
        split.vin.emplace_back(COutPoint(pay.GetHash(), 0));
        for (int i = 0; i < 160; ++i) split.vout.emplace_back(ten, new_script());
        split.vout.emplace_back(4000 * COIN, new_script());
        QVERIFY(add(split));
        fixture.wallet->SetBroadcastTransactions(true); // or there is no offer
        const SecureString passphrase{"coinjoin-unmixed-test"};
        if (encrypted) QVERIFY(fixture.wallet->EncryptWallet(passphrase));
        OverviewPage page;
        page.setClientModel(fixture.client.get());
        page.setWalletModel(fixture.model.get());
        page.setBalance(fixture.model->wallet().getBalances());
        QObject::connect(fixture.model.get(), &WalletModel::requireUnlock, &page, [&] { fixture.model->setWalletLocked(false, passphrase, /*fMixing=*/true); });
        const auto locked = [&] { return fixture.model->getEncryptionStatus() == WalletModel::Locked; };
        const auto left = [&] {
            LOCK(fixture.wallet->cs_wallet);
            int coins{0};
            for (int i = 0; i < 160; ++i) coins += !fixture.wallet->IsSpent(split.GetHash(), i);
            return coins;
        };
        bool mixing{false};
        const auto press = [&](QMessageBox::StandardButton answer) { // returns what it asked
            QStringList asked;
            QTimer answers;
            answers.setInterval(20);
            QObject::connect(&answers, &QTimer::timeout, [&asked, answer] {
                for (QWidget* window : QApplication::topLevelWidgets()) {
                    auto* box = qobject_cast<QMessageBox*>(window);
                    if (!box || !box->isVisible()) continue;
                    asked << box->text() + (box->detailedText().isEmpty() ? QString() : " details: " + box->detailedText());
                    if (auto* button = box->button(answer)) button->click(); else box->accept();
                }
            });
            answers.start();
            const bool pressed{QMetaObject::invokeMethod(&page, "toggleCoinJoin", Qt::DirectConnection)};
            answers.stop();
            if (!pressed || !fixture.model->withCoinJoin([&](auto& client) { mixing = client.isMixing(); })) asked << "not pressed";
            return asked.join('|');
        };
        const QString unit{" " + BitcoinUnits::name(BitcoinUnits::DASH)};
        const QString question{press(QMessageBox::Cancel)};
        QVERIFY2(question.startsWith("110 coins of 10.0001" + unit + ", ") && question.count("ordinary money") == 1 && !question.contains("####"), qPrintable(question));
        QVERIFY(!mixing && left() == 160 && locked() == encrypted);
        page.setPrivacy(true);
        const QString masked{press(QMessageBox::Cancel)};
        page.setPrivacy(false);
        const QStringList parts{masked.split(" details: ")};
        QVERIFY2(parts.size() == 2 && parts[0].startsWith("#### coins of 10.0001" + unit + ", #### together") && parts[0].endsWith("The fee is ####.") && !parts[0].contains("110") &&
                 parts[1].startsWith("110 coins"), qPrintable(masked));
        // A command can lock the wallet after the answer: nothing is signed then.
        if (encrypted) {
            interfaces::CoinJoin::UnmixedCoins plan;
            bilingual_str error;
            bool done{true};
            QVERIFY(fixture.model->withCoinJoin([&](auto& client) { plan = client.getUnmixedCoins(); done = client.returnUnmixedCoins(plan, error); }));
            QVERIFY2(plan.coins == 110 && !done && !error.empty() && left() == 160, error.original.c_str());
        }
        QCOMPARE(press(QMessageBox::No), question);
        QVERIFY(mixing && left() == 160);
        QCOMPARE(press(QMessageBox::Cancel), QString()); // stops it
        QCOMPARE(press(QMessageBox::Cancel), QString()); // asked and answered
        QVERIFY(mixing);
        QCOMPARE(press(QMessageBox::Cancel), QString());
        if (encrypted) QVERIFY(fixture.model->setWalletLocked(true));

        OverviewPage again; // as after the next start of the program
        again.setClientModel(fixture.client.get());
        again.setWalletModel(fixture.model.get());
        again.setBalance(fixture.model->wallet().getBalances());
        QTimer yes;
        yes.setInterval(20);
        QObject::connect(&yes, &QTimer::timeout, [&fixture] {
            fixture.wallet->SetBroadcastTransactions(false); // the node does not have the test's coins: what is made of them is only recorded
            for (QWidget* window : QApplication::topLevelWidgets()) {
                auto* box = qobject_cast<QMessageBox*>(window);
                if (box && box->isVisible() && box->button(QMessageBox::Yes)) box->button(QMessageBox::Yes)->click();
            }
        });
        yes.start();
        QVERIFY(QMetaObject::invokeMethod(&again, "toggleCoinJoin", Qt::DirectConnection));
        yes.stop();
        QVERIFY(fixture.model->withCoinJoin([&](auto& client) { mixing = client.isMixing(); client.stopMixing(); }));
        QVERIFY(mixing && !locked());
        QCOMPARE(left(), 50);
        LOCK(fixture.wallet->cs_wallet);
        int returned{0};
        for (const auto& [hash, wtx] : fixture.wallet->mapWallet) {
            if (hash == pay.GetHash() || hash == split.GetHash()) continue;
            ++returned;
            QVERIFY(wtx.tx->vin.size() == 110 && wtx.tx->vout.size() == 1 && wtx.tx->vout[0].scriptPubKey == from);
            QVERIFY(wtx.tx->vout[0].nValue < 110 * ten && wtx.tx->vout[0].nValue > 110 * ten - COIN / 100);
        }
        QCOMPARE(returned, 1);
    }
}

void AbyssTests::coinJoinGoalOnCard()
{
    // While nothing is mixed, the card of Abyss has the target as a field to
    // type in, in whole DFCN, or to step through: what is set there is used and
    // saved as in the options, at Enter, or when the Start button is pressed.
    // Where the wallet has less than that to mix, the line under it says so.
    // While mixing is on, in discreet mode and in a classic theme there is the
    // line alone, as before.
    const auto restore_backups = interfaces::MakeHandler([backups = nWalletBackups.load()] { nWalletBackups = backups; });
    nWalletBackups = 10;
    RestoreAppearance restore;
    Theme("Abyss");
    struct PutBack {
        interfaces::Node& node;
        const int amount{node.coinJoinOptions().getAmount()};
        const bool enabled{node.coinJoinOptions().isEnabled()};
        std::map<QString, QVariant> settings{};
        ~PutBack()
        {
            node.coinJoinOptions().setAmount(amount);
            node.coinJoinOptions().setEnabled(enabled);
            for (const auto& [key, value] : settings) {
                if (value.isValid()) QSettings().setValue(key, value); else QSettings().remove(key);
            }
        }
    } put_back{m_node};
    for (const char* key : {"nCoinJoinAmount", "fCoinJoinAmountSet", "hasMixed"}) put_back.settings[key] = QSettings().value(key);
    auto& options = m_node.coinJoinOptions();
    options.setEnabled(true);
    QSettings().setValue("hasMixed", "hasMixed"); // no words on the first start

    WalletFixture fixture(m_node, /*dummy_database=*/true);
    NodeContext& node = fixture.chain.m_node;
    QVERIFY(node.netfulfilledman->LoadCache(/*load_cache=*/false)); // the switch asserts it
    if (!fixture.client->masternodeSync().isBlockchainSynced()) node.mn_sync->SwitchToNextAsset();
    fixture.wallet->nKeysLeftSinceAutoBackup = 1000;
    const QModelIndex setting = fixture.options->index(OptionsModel::CoinJoinAmount, 0);
    const auto saved = [&] { return fixture.options->data(setting, Qt::EditRole).toInt(); };
    fixture.options->setData(setting, 1000);
    options.setAmount(1000);

    OverviewPage page;
    page.setClientModel(fixture.client.get());
    page.setWalletModel(fixture.model.get());
    page.resize(1280, 850);
    auto* field = page.findChild<QWidget*>("coinJoinGoal");
    auto* box = page.findChild<QSpinBox*>("coinJoinGoalBox");
    auto* rounds = page.findChild<QLabel*>("coinJoinGoalRounds");
    auto* line = page.findChild<QLabel*>("labelAmountRounds");
    auto* toggle = page.findChild<QPushButton*>("toggleCoinJoin");
    QVERIFY(field && box && rounds && line && toggle);
    interfaces::WalletBalances balances;
    balances.balance = 5000 * COIN;
    balances.anonymized_balance = 5 * COIN;
    page.setBalance(balances);
    page.show();
    const auto tick = [&page] { page.coinJoinStatus(true); Settle(); }; // the page's timer
    tick();
    const auto text = [box] { return box->text().simplified().remove(' ').remove(QChar(0x2009)); }; // the groups are set apart with a thin space
    const QString unit{BitcoinUnits::name(BitcoinUnits::DASH)};
    const auto in_field = [&](int goal) { return text() == QString::number(goal) + unit && box->value() == goal; };
    QVERIFY2(box->isVisible() && in_field(1000), qPrintable(box->text()));
    QVERIFY2(line->isVisible() && line->text().contains("5 " + unit), qPrintable(line->text())); // that is all it has
    QVERIFY(!rounds->isVisible()); // the line has them

    // Typed, it counts at Enter. What the page does each second leaves it alone.
    const auto type = [box](const char* keys) { box->selectAll(); QTest::keyClicks(box, keys); };
    type("5000");
    tick();
    QVERIFY2(text() == "5000" + unit, qPrintable(box->text()));
    QCOMPARE(options.getAmount(), 1000);
    QTest::keyClick(box, Qt::Key_Return);
    QCOMPARE(options.getAmount(), 5000);
    QCOMPARE(saved(), 5000);
    tick();
    QVERIFY2(in_field(5000), qPrintable(box->text()));
    // A digit more in the number as it is shown, with its groups
    QTest::keyClick(box, Qt::Key_Home);
    QTest::keyClicks(box, "1");
    QTest::keyClick(box, Qt::Key_Return);
    QCOMPARE(options.getAmount(), 15000);
    // A whole number, and no more than the options take. A fraction does not count, and does not make it larger. Groups of three digits can be set apart.
    const std::vector<std::pair<const char*, int>> typed_goals{{"12.50000", 12}, {"1000,00", 1000}, {"10,50", 10}, {"0.5", MIN_COINJOIN_AMOUNT}, {"1x2", 12},
                                                               {"100.000", 100000}, {"2,000,000", 1000000}, {"2000000", 1000000}, {"125 000", 125000}};
    for (const auto& [typed, goal] : typed_goals) {
        type(typed);
        QTest::keyClick(box, Qt::Key_Return);
        QVERIFY2(options.getAmount() == goal && saved() == goal, qPrintable(typed + QString(" is taken for ") + box->text()));
        tick();
        QVERIFY2(in_field(goal), qPrintable(box->text()));
    }
    // Half a group: nobody knows which number that is. The one before stays, and the Start button shows it first: it starts with the next click.
    type("1,000,00");
    QTest::keyClick(box, Qt::Key_Return);
    QVERIFY2(options.getAmount() == 125000 && in_field(125000), qPrintable(box->text()));
    for (const char* unclear : {"1,000,00", ".5", ""}) {
        bool mixes{false};
        const auto look = [&] { fixture.model->withCoinJoin([&](auto& client) { mixes = client.isMixing(); }); return mixes; };
        type(unclear);
        if (*unclear == 0) QTest::keyClick(box, Qt::Key_Delete);
        toggle->click(); Settle();
        QVERIFY2(!look() && options.getAmount() == 125000 && in_field(125000), qPrintable(box->text()));
        toggle->click(); Settle();
        QVERIFY(look() && options.getAmount() == 125000);
        toggle->click(); Settle();
        QVERIFY(!look() && in_field(125000));
    }
    // Nothing is no target: the one before stays. The least is 2.
    box->selectAll();
    QTest::keyClick(box, Qt::Key_Delete);
    QTest::keyClick(box, Qt::Key_Return);
    QCOMPARE(options.getAmount(), 125000);
    QVERIFY2(in_field(125000), qPrintable(box->text()));
    type("1");
    QFocusEvent left{QEvent::FocusOut}; // it counts, too, when the field is left
    QApplication::sendEvent(box, &left);
    QCOMPARE(options.getAmount(), MIN_COINJOIN_AMOUNT);
    QCOMPARE(saved(), MIN_COINJOIN_AMOUNT);
    tick();
    QVERIFY2(in_field(MIN_COINJOIN_AMOUNT), qPrintable(box->text()));
    QVERIFY(line->isHidden() && (rounds->isVisible() || !GUIUtil::fontsLoaded())); // it has 5
    QCOMPARE(rounds->text(), QString("/ " + OverviewPage::tr("%n Rounds", "", options.getRounds())));
    QVERIFY(rounds->toolTip().startsWith("Found enough compatible inputs") && box->toolTip().contains("Found enough compatible inputs"));
    // Its steps, down to the wallet's own choice
    for (const int goal : {1000, 2000, 5000}) {
        QTest::keyClick(box, Qt::Key_Up);
        QCOMPARE(options.getAmount(), goal);
    }
    for (const int goal : {2000, 1000, AUTOMATIC_COINJOIN_AMOUNT, AUTOMATIC_COINJOIN_AMOUNT}) {
        QTest::keyClick(box, Qt::Key_Down);
        QCOMPARE(options.getAmount(), goal);
        QCOMPARE(saved(), goal);
    }
    QCOMPARE(box->text(), OverviewPage::tr("Automatic"));
    QVERIFY(line->isVisible() && !rounds->isVisible()); // it says how much that is
    // A step from what was typed sets one target, not both: another wallet that mixes would make coins for the one between them.
    type("1000");
    QTest::keyClick(box, Qt::Key_Return);
    QSignalSpy changes(fixture.options.get(), &OptionsModel::coinJoinAmountChanged);
    type("2000");
    QTest::keyClick(box, Qt::Key_Down);
    QCOMPARE(options.getAmount(), 1000);
    QCOMPARE(changes.count(), 0);

    // Typed, and then the Start button: that amount is mixed, and the line says it while mixing is on. Also if it is what the field had before, and a
    // command has set another one meanwhile.
    bool mixing{false};
    const auto is_mixing = [&] { fixture.model->withCoinJoin([&](auto& client) { mixing = client.isMixing(); }); return mixing; };
    for (const char* typed : {"3000", "1000", "1000"}) {
        type(typed);
        QTest::keyClick(box, Qt::Key_Backspace);
        options.setAmount(2000);
        tick();
        QTest::keyClicks(box, "0");
        QCOMPARE(options.getAmount(), 2000);
        toggle->click(); Settle();
        QCOMPARE(options.getAmount(), QString(typed).toInt());
        QCOMPARE(saved(), QString(typed).toInt());
        QVERIFY(is_mixing() && !box->isVisible() && line->isVisible());
        toggle->click(); Settle();
        QVERIFY(box->isVisible() && !is_mixing());
    }
    // What was typed and not finished is dropped when a command starts the mixing, also where the field is left before the page has seen that.
    for (const bool seen : {true, false}) {
        type("30");
        fixture.model->withCoinJoin([](auto& client) { client.startMixing(); });
        if (seen) tick(); else QApplication::sendEvent(box, &left);
        QVERIFY(!box->isVisible());
        fixture.model->withCoinJoin([](auto& client) { client.stopMixing(); });
        tick();
        QVERIFY2(box->isVisible() && in_field(1000), qPrintable(box->text()));
        QCOMPARE(options.getAmount(), 1000);
    }

    // A command sets another target after the card was shown: the click does not start with that one, but shows it, and the next click starts.
    options.setAmount(21);
    toggle->click(); Settle();
    QVERIFY2(!is_mixing() && box->isVisible() && in_field(21), qPrintable(box->text()));
    toggle->click(); Settle();
    QVERIFY(is_mixing() && options.getAmount() == 21);
    toggle->click(); Settle();
    QVERIFY(!is_mixing());
    // Emptied, the field falls back to the target that it showed, whatever a command has set by then: again only that one starts, or the card shows the other.
    for (const int by_command : {21, 2}) {
        options.setAmount(2);
        tick();
        box->selectAll();
        QTest::keyClick(box, Qt::Key_Delete);
        options.setAmount(21);
        tick();
        QTest::keyClick(box, Qt::Key_Return);
        QVERIFY2(in_field(2), qPrintable(box->text()));
        options.setAmount(by_command);
        toggle->click(); Settle();
        QVERIFY2(is_mixing() == (by_command == 2) && (is_mixing() || in_field(21)), qPrintable(box->text()));
        if (is_mixing()) toggle->click();
        Settle();
    }
    // The card is there for the mixing alone, and a command has stopped that and set another target before the page has seen it: the card stays, and shows it.
    balances.anonymized_balance = 0;
    page.setBalance(balances);
    fixture.model->withCoinJoin([](auto& client) { client.startMixing(); });
    tick();
    QVERIFY(toggle->isVisible());
    fixture.model->withCoinJoin([](auto& client) { client.stopMixing(); });
    options.setAmount(21);
    toggle->click(); Settle();
    QVERIFY2(!is_mixing() && toggle->isVisible() && in_field(21), qPrintable(box->text()));
    balances.anonymized_balance = 5 * COIN;
    page.setBalance(balances);
    tick();
    // Stopped before the page has seen that a command had started it: what was typed is dropped, too.
    type("30");
    fixture.model->withCoinJoin([](auto& client) { client.startMixing(); });
    toggle->click(); Settle();
    QApplication::sendEvent(box, &left);
    QVERIFY2(!is_mixing() && in_field(21) && options.getAmount() == 21, qPrintable(box->text()));
    type("1000");
    QTest::keyClick(box, Qt::Key_Return);

    // The target is one for all wallets, and the field does not set it while another one mixes: that wallet would make coins for the new one without a question. The
    // field stays, and shows the target that counts again, with the reason, however it was left. Nothing is started for what was typed.
    {
        auto other = std::make_shared<CWallet>(node.chain.get(), node.coinjoin_loader.get(), "another", CreateDummyWalletDatabase());
        AddWallet(other);
        const auto remove = interfaces::MakeHandler([&other] { RemoveWallet(other, std::nullopt); other.reset(); });
        QWindow* const window{page.windowHandle()};
        QVERIFY(window != nullptr);
        const auto at = [window](QWidget* widget) { return window->mapFromGlobal(widget->mapToGlobal(widget->rect().center())); };
        const auto press = [&] { QTest::mousePress(window, Qt::LeftButton, {}, at(toggle)); };
        const auto release = [&](QWidget* widget) { QTest::mouseRelease(window, Qt::LeftButton, {}, at(widget)); };
        const auto refused = [&] { return !is_mixing() && box->isVisible() && in_field(1000) && options.getAmount() == 1000 && saved() == 1000; };
        auto* state = page.findChild<QLabel*>("coinJoinState");
        QVERIFY(state != nullptr);
        const auto told = [state] {
            return state->isVisible() && state->text().contains(OverviewPage::tr("Another wallet is mixing. All wallets share the target balance, so it can only be changed here after that mixing has stopped."));
        };
        const auto look = [&page] { QMetaObject::invokeMethod(&page, "updateCoinJoinState"); }; // as the page does each second
        QApplication::setActiveWindow(&page);
        enum class How { ENTER, LEAVE, STEP, START, CLICK, CLICK_AND_BACK, TAB_IN_CLICK, ENTER_IN_CLICK, STEP_IN_CLICK, TAB_BESIDE_AND_BACK };
        for (const How how : {How::ENTER, How::LEAVE, How::STEP, How::START, How::CLICK, How::CLICK_AND_BACK, How::TAB_IN_CLICK, How::ENTER_IN_CLICK, How::STEP_IN_CLICK, How::TAB_BESIDE_AND_BACK}) {
            const bool in_click{how == How::CLICK || how == How::CLICK_AND_BACK || how == How::TAB_IN_CLICK || how == How::ENTER_IN_CLICK || how == How::STEP_IN_CLICK || how == How::TAB_BESIDE_AND_BACK};
            for (const bool seen : {false, true}) {
                // With the focus in the field, as when it is typed in. The other wallet starts before the last step, or while the button is down.
                box->setFocus(Qt::TabFocusReason);
                Settle();
                QVERIFY(box->hasFocus());
                if (how != How::STEP) type("30");
                if (in_click) press();
                QVERIFY(other->StartMixing());
                if (seen) tick();
                QVERIFY2(box->isVisible() && text() == (how == How::STEP ? "1000" : "30") + unit, qPrintable(box->text()));
                switch (how) {
                case How::ENTER: QTest::keyClick(box, Qt::Key_Return); break;
                case How::LEAVE: QTest::keyClick(box, Qt::Key_Tab); break;
                case How::STEP: QTest::keyClick(box, Qt::Key_Up); break;
                case How::START: toggle->click(); break;
                case How::CLICK_AND_BACK:
                    QTest::mouseMove(window, at(box));
                    if (seen) tick();
                    QVERIFY(!toggle->isDown());
                    QTest::mouseMove(window, at(toggle));
                    [[fallthrough]];
                case How::CLICK: release(toggle); break;
                // The number is refused while the button is held down: what is let go is still the click for that number, also after a way out and back.
                case How::TAB_IN_CLICK: QTest::keyClick(box, Qt::Key_Tab); break;
                case How::ENTER_IN_CLICK: QTest::keyClick(box, Qt::Key_Return); break;
                case How::STEP_IN_CLICK: QTest::keyClick(box, Qt::Key_Up); break;
                case How::TAB_BESIDE_AND_BACK:
                    QTest::mouseMove(window, at(box));
                    QTest::keyClick(box, Qt::Key_Tab);
                    QTest::mouseMove(window, at(toggle));
                    break;
                }
                if (how == How::TAB_IN_CLICK || how == How::ENTER_IN_CLICK || how == How::STEP_IN_CLICK || how == How::TAB_BESIDE_AND_BACK) {
                    QVERIFY2(refused() && !toggle->isDown(), qPrintable(box->text()));
                    // Nor does that click start it if a command has started and stopped this wallet meanwhile.
                    if (seen) {
                        fixture.model->withCoinJoin([](auto& client) { client.startMixing(); });
                        tick();
                        fixture.model->withCoinJoin([](auto& client) { client.stopMixing(); });
                        tick();
                    }
                    release(toggle);
                }
                look();
                QVERIFY2(refused() && told(), qPrintable(QString("%1 %2 %3").arg(int(how)).arg(seen).arg(box->text())));
                // The next click is for the target that the field shows. It takes no more than one, also right after it, and the other wallet mixes on.
                for (const bool on : {true, false}) {
                    if (in_click) { press(); release(toggle); } else toggle->click();
                    QVERIFY2(is_mixing() == on && options.getAmount() == 1000 && other->IsMixing(), qPrintable(box->text()));
                }
                look();
                QVERIFY(!told());
                other->StopMixing();
                tick();
                QVERIFY2(refused(), qPrintable(box->text()));
            }
        }
        // Whoever does nothing more reads it for a while.
        QVERIFY(other->StartMixing());
        type("30");
        QTest::keyClick(box, Qt::Key_Return);
        const int64_t now{GetTime()};
        for (const auto& [later, tells] : std::vector<std::pair<int, bool>>{{14, true}, {15, false}, {14, false}, {-3600, false}, {15, false}}) { // it does not come back if the clock is set back
            SetMockTime(now + later);
            look();
            QVERIFY(refused() && told() == tells);
        }
        type("30");
        QTest::keyClick(box, Qt::Key_Return);
        SetMockTime(now - 3600);
        look();
        QVERIFY(refused() && !told());
        SetMockTime(now + 15);
        other->StopMixing();
        // The target that is saved already: the settings tell what they tell when the options set it.
        QSignalSpy data(fixture.options.get(), &QAbstractItemModel::dataChanged), amount(fixture.options.get(), &OptionsModel::coinJoinAmountChanged);
        type("1000");
        QTest::keyClick(box, Qt::Key_Return);
        QVERIFY(refused() && data.count() == 1 && amount.count() == 0);
        // What is no number is no target that is refused.
        type("1,000,00");
        press();
        QVERIFY(other->StartMixing());
        tick();
        release(toggle);
        look();
        QVERIFY(refused() && !told());
        other->StopMixing();
        // Let go beside the button it is no click: what was typed is still in the field, and is set once the other wallet has stopped.
        type("30");
        press();
        QVERIFY(other->StartMixing());
        tick();
        QTest::mouseMove(window, at(box));
        release(box);
        QVERIFY2(!is_mixing() && text() == "30" + unit && options.getAmount() == 1000, qPrintable(box->text()));
        other->StopMixing();
        toggle->click(); Settle();
        look();
        QVERIFY(is_mixing() && options.getAmount() == 30 && saved() == 30 && !told());
        toggle->click(); Settle();
        // While this wallet mixes itself, the line stands for the field, and there is nothing to tell.
        type("40");
        fixture.model->withCoinJoin([](auto& client) { client.startMixing(); });
        QTest::keyClick(box, Qt::Key_Return);
        look();
        QVERIFY(!box->isVisible() && line->isVisible() && options.getAmount() == 30 && !told());
        toggle->click(); Settle();
        type("1000");
        QTest::keyClick(box, Qt::Key_Return);
        QVERIFY2(refused(), qPrintable(box->text()));
    }

    // The wheel over it scrolls the page.
    box->clearFocus();
    QWheelEvent wheel{QPointF(5, 5), box->mapToGlobal(QPoint(5, 5)), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
    QApplication::sendEvent(box, &wheel);
    QVERIFY(!wheel.isAccepted());
    QCOMPARE(options.getAmount(), 1000);

    // What was typed and not finished goes with a page that is closed: the field, which the focus leaves then, does not set it.
    {
        auto closed = std::make_unique<OverviewPage>();
        closed->setClientModel(fixture.client.get());
        closed->setWalletModel(fixture.model.get());
        closed->setBalance(balances);
        closed->show();
        closed->coinJoinStatus(true);
        auto* typed = closed->findChild<QSpinBox*>("coinJoinGoalBox");
        QVERIFY(typed != nullptr && typed->isVisible());
        QApplication::setActiveWindow(closed.get());
        typed->setFocus(Qt::TabFocusReason);
        Settle();
        QVERIFY(typed->hasFocus());
        typed->selectAll();
        QTest::keyClicks(typed, "30");
        closed.reset();
        QCOMPARE(options.getAmount(), 1000);
        QCOMPARE(saved(), 1000);
        QApplication::setActiveWindow(&page);
    }

    // Set by a command, also over what can be typed: it is shown, with a line that fits it, and stays until the user sets another one, of at most 1000000.
    fixture.model->withCoinJoin([&](auto& client) { client.setCachedBlocks(m_node.getNumBlocks()); }); // the start reset it, and the page waits a second then
    for (const int goal : {2, 7000, 2500000}) {
        options.setAmount(goal);
        tick();
        QVERIFY2(in_field(goal), qPrintable(box->text()));
        QCOMPARE(line->isVisible(), goal != 2); // it has 5
        QApplication::sendEvent(box, &left);
        QCOMPARE(options.getAmount(), goal);
    }
    // A number above the most counts as the most, also where the Start button is pressed at once.
    for (const bool start : {false, true}) {
        options.setAmount(2500000);
        tick();
        type("1500000");
        if (start) toggle->click(); else QTest::keyClick(box, Qt::Key_Return);
        Settle();
        QCOMPARE(options.getAmount(), 1000000);
        QCOMPARE(saved(), 1000000);
        QCOMPARE(is_mixing(), start);
        if (start) toggle->click();
        Settle();
        QVERIFY2(!is_mixing() && in_field(1000000), qPrintable(box->text()));
    }
    type("3000");
    QTest::keyClick(box, Qt::Key_Return);
    QCOMPARE(options.getAmount(), 3000);
    QCOMPARE(box->maximum(), 1000000);
    // One of 303000, which the window did not take before, and the steps around it
    type("303000");
    QTest::keyClick(box, Qt::Key_Return);
    QCOMPARE(options.getAmount(), 303000);
    for (const int goal : {500000, 1000000}) {
        QTest::keyClick(box, Qt::Key_Up);
        QCOMPARE(options.getAmount(), goal);
    }
    for (const int goal : {500000, 200000, 100000, 50000}) {
        QTest::keyClick(box, Qt::Key_Down);
        QCOMPARE(options.getAmount(), goal);
    }
    QCOMPARE(saved(), 50000);
    if (GUIUtil::fontsLoaded()) { // the dialog of the options needs them, and has the same limit
        QWidget owner; // the dialog gives it two validators to keep
        OptionsDialog dialog(&owner, true);
        QCOMPARE(dialog.findChild<QSpinBox*>("coinJoinAmount")->maximum(), box->maximum());
    }

    page.setPrivacy(true); Settle();
    QVERIFY2(!box->isVisible() && line->isVisible() && line->text().contains("####"), qPrintable(line->text()));
    page.setPrivacy(false); Settle();
    QVERIFY(box->isVisible());

    // The line names the target with the rounds in each unit, also in the one that has no decimals.
    const auto shown = [line] {
        QTextDocument document;
        document.setHtml(line->text());
        return document.toPlainText().remove(' ').remove(QChar(0x2009));
    };
    const auto after_amount = [](int display, int rounds) { return QString(BitcoinUnits::name(display) + "/" + OverviewPage::tr("%n Rounds", "", rounds).remove(' ')); };
    const auto as_set = [&](int goal, int display, int rounds) { return QString(QString::number(goal * COIN / BitcoinUnits::factor(display)) + after_amount(display, rounds)); };
    const int unit_before{fixture.options->getDisplayUnit()}, rounds_before{options.getRounds()};
    const auto restore_rounds = interfaces::MakeHandler([&options, rounds_before] { options.setRounds(rounds_before); });
    for (const int display : {BitcoinUnits::DASH, BitcoinUnits::duffs}) {
        fixture.options->setDisplayUnit(display);
        options.setAmount(7000);
        tick();
        const QString worked_out{shown()}; // about 5, which is what it has
        QVERIFY2(line->isVisible() && worked_out.endsWith(after_amount(display, rounds_before)) && worked_out != as_set(7000, display, rounds_before), qPrintable(line->text()));
        // While mixing is on and the node is behind, a command sets other rounds, or the user another unit, or a command another target: the line has that,
        // and what was worked out again once it is as it was. The page's timer does that, which goes no further during the sync.
        fixture.model->withCoinJoin([](auto& client) { client.startMixing(); });
        tick();
        node.mn_sync->Reset(/*fForce=*/true, /*fNotifyReset=*/false);
        QVERIFY(!fixture.client->masternodeSync().isBlockchainSynced());
        const auto timer = [&page] { page.coinJoinStatus(); Settle(); };
        options.setRounds(rounds_before + 1);
        timer();
        QVERIFY2(!box->isVisible() && line->toolTip().isEmpty() && shown() == as_set(7000, display, rounds_before + 1), qPrintable(line->text()));
        options.setRounds(rounds_before);
        timer();
        QVERIFY2(shown() == worked_out, qPrintable(line->text()));
        fixture.options->setDisplayUnit(BitcoinUnits::mDASH); Settle();
        QVERIFY2(shown() == as_set(7000, BitcoinUnits::mDASH, rounds_before), qPrintable(line->text()));
        fixture.options->setDisplayUnit(display);
        timer();
        QVERIFY2(shown() == worked_out, qPrintable(line->text()));
        options.setAmount(8000);
        timer();
        QVERIFY2(shown() == as_set(8000, display, rounds_before) && line->toolTip().isEmpty(), qPrintable(line->text()));
        fixture.model->withCoinJoin([](auto& client) { client.stopMixing(); });
        while (!fixture.client->masternodeSync().isBlockchainSynced()) node.mn_sync->SwitchToNextAsset();
    }
    fixture.options->setDisplayUnit(unit_before);
    options.setAmount(7000);
    tick();
    QVERIFY(box->isVisible());
    Theme("Light"); Settle();
    QVERIFY(field->isHidden() && line->parentWidget() == page.findChild<QFrame*>("frameCoinJoin"));
    Theme("Abyss"); Settle(); tick();
    QVERIFY(box->isVisible() && line->parentWidget() == field);
}

void AbyssTests::sendBalanceKeyless()
{
    // The Send page's balance in a wallet without private keys. A legacy one
    // shows what it watches, also before anything was imported into it, when it
    // has no key manager. A descriptor one reports that as its own balance,
    // and its CoinJoin Send page shows the mixed part of it; both pages showed
    // a watch-only balance of 0 before the change.
    RestoreAppearance restore;
    Theme("Abyss");
    interfaces::WalletBalances balances;
    balances.anonymized_balance = 5 * COIN;
    balances.dfcn_scale_anonymized_balance = (100 * COIN) + 100000; // 100.001 DFCN
    for (const auto& [legacy, legacy_keys] : {std::pair{true, true}, std::pair{true, false}, std::pair{false, false}}) {
        WalletFixture fixture(m_node, /*dummy_database=*/false, WALLET_FLAG_DISABLE_PRIVATE_KEYS | (legacy ? uint64_t{0} : uint64_t{WALLET_FLAG_DESCRIPTORS}), legacy_keys);
        QVERIFY(fixture.model->wallet().privateKeysDisabled());
        QCOMPARE(fixture.model->wallet().isDescriptorWallet(), !legacy);
        QCOMPARE(fixture.model->wallet().isLegacy(), legacy_keys);
        balances.balance = legacy ? 0 : 2000 * COIN;
        balances.watch_only_balance = legacy ? 2000 * COIN : 0;
        const int unit = fixture.model->getOptionsModel()->getDisplayUnit();
        for (const bool coinjoin : {false, true}) {
            SendCoinsDialog send(coinjoin);
            auto* name = send.findChild<QLabel*>("labelBalanceName");
            auto* balance = send.findChild<QLabel*>("labelBalance");
            QVERIFY(name && balance);
            const QString plain_name = name->text();
            send.setModel(fixture.model.get());
            send.setBalance(balances);
            const CAmount amount = coinjoin && !legacy ? balances.anonymized_balance + balances.dfcn_scale_anonymized_balance : 2000 * COIN;
            QCOMPARE(balance->text(), BitcoinUnits::formatWithUnit(unit, amount));
            QCOMPARE(name->text(), legacy ? SendCoinsDialog::tr("Watch-only balance:") : plain_name);
            // The Abyss summary shows them on the normal page
            if (!coinjoin) {
                QVERIFY(send.m_summary_balance && send.m_summary_balance_name);
                QCOMPARE(send.m_summary_balance->text(), balance->text());
                QCOMPARE(send.m_summary_balance_name->text(), name->text());
            }
        }
    }
}

void AbyssTests::receiveKeyless()
{
    // A wallet without private keys can still hand out addresses: public keys
    // imported into its pool. The card offers none of them, makes none, and
    // its New address is off; the request form keeps the classic way.
    RestoreAppearance restore;
    WalletFixture fixture(m_node, /*dummy_database=*/false, WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    CKey key;
    key.MakeNewKey(true);
    const CPubKey pubkey = key.GetPubKey();
    {
        LOCK(fixture.wallet->cs_wallet);
        QVERIFY(fixture.wallet->ImportPubKeys({pubkey.GetID()}, {{pubkey.GetID(), pubkey}}, {}, /*add_keypool=*/true, /*internal=*/false, /*timestamp=*/1));
    }
    const auto pool = [&] { LOCK(fixture.wallet->cs_wallet); return fixture.wallet->KeypoolCountExternalKeys(); };
    QCOMPARE(pool(), size_t{1});
    QVERIFY(fixture.model->wallet().canGetAddresses());
    QVERIFY(fixture.model->wallet().privateKeysDisabled());
    Theme("Abyss");
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    receive.resize(1280, 850); receive.show(); Settle();
    auto* text = receive.findChild<QLabel*>("abyssReceiveAddress");
    auto* copy = receive.findChild<QPushButton*>("abyssReceiveCopy");
    auto* fresh = receive.findChild<QPushButton*>("abyssReceiveNewAddress");
    auto* qr = receive.findChild<QRImageWidget*>("abyssReceiveQR");
    QVERIFY(text && copy && fresh && qr);
    QCOMPARE(text->text(), ReceiveCoinsDialog::tr("No receiving address yet."));
    QVERIFY(!copy->isVisible() && !qr->isVisible());
    QVERIFY(!fresh->isEnabled());
    QCOMPARE(pool(), size_t{1});
    // Shown again, or the wallet's addresses signalled as changed: still nothing taken.
    receive.hide(); Settle(); receive.show(); Settle();
    Q_EMIT fixture.model->canGetAddressesChanged();
    Settle();
    QCOMPARE(pool(), size_t{1});
    QCOMPARE(text->text(), ReceiveCoinsDialog::tr("No receiving address yet."));
    QCOMPARE(fixture.model->getAddressTableModel()->rowCount({}), 0);
}

void AbyssTests::receiveKeylessDescriptor()
{
    // A descriptor wallet without private keys reports what its descriptors cover
    // as its own and spendable, and importing a single-key descriptor gives it an
    // unlabeled receiving address. The card shows none of it.
    RestoreAppearance restore;
    WalletFixture fixture(m_node, /*dummy_database=*/false, WALLET_FLAG_DESCRIPTORS | WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    CKey key;
    key.MakeNewKey(true);
    FlatSigningProvider provider;
    std::string error;
    const CPubKey pubkey = key.GetPubKey();
    std::unique_ptr<Descriptor> parsed = Parse("pkh(" + HexStr(pubkey) + ")", provider, error, /*require_checksum=*/false);
    QVERIFY2(parsed, error.c_str());
    WalletDescriptor descriptor(std::move(parsed), /*creation_time=*/1, /*range_start=*/0, /*range_end=*/0, /*next_index=*/0);
    QVERIFY(fixture.wallet->AddWalletDescriptor(descriptor, provider, "", /*internal=*/false));
    Settle();
    const QString watched = QString::fromStdString(EncodeDestination(PKHash(pubkey)));
    AddressTableModel* table = fixture.model->getAddressTableModel();
    QVERIFY(ReceivingAddresses(table).contains(watched));
    QVERIFY(fixture.model->wallet().privateKeysDisabled());
    // The case: the wallet calls it spendable.
    QVERIFY(fixture.model->wallet().isSpendable(DecodeDestination(watched.toStdString())));
    Theme("Abyss");
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    receive.resize(1280, 850); receive.show(); Settle();
    auto* text = receive.findChild<QLabel*>("abyssReceiveAddress");
    auto* copy = receive.findChild<QPushButton*>("abyssReceiveCopy");
    auto* fresh = receive.findChild<QPushButton*>("abyssReceiveNewAddress");
    QVERIFY(text && copy && fresh);
    QCOMPARE(text->text(), ReceiveCoinsDialog::tr("No receiving address yet."));
    QVERIFY(!copy->isVisible() && !fresh->isEnabled());
}

void AbyssTests::receiveMadeAddressPaid()
{
    // A request for a new address may return one a wallet transaction has paid
    // already: a descriptor imported again from its first index does. Here the
    // legacy pool's next key is paid by a transaction added the direct way, which
    // leaves the key in the pool. The card's own request does not show it and asks
    // no more by itself; New address does not show it either, says so, and keeps
    // the card's address, and its next press gets a fresh one.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    fixture.wallet->ConnectScriptPubKeyManNotifiers();
    AddressTableModel* table = fixture.model->getAddressTableModel();
    const auto own = [&](const QString& address) {
        const CTxDestination dest = DecodeDestination(address.toStdString());
        return IsValidDestination(dest) && fixture.model->wallet().isSpendable(dest);
    };
    // The pool's next key, given back when the reservation ends: under the wallet's lock, too, as the wallet then calls the Receive page, which asks it.
    const auto next_key = [&] {
        LOCK(fixture.wallet->cs_wallet);
        ReserveDestination peek(fixture.wallet.get());
        CTxDestination dest;
        return peek.GetReservedDestination(dest, /*internal=*/false) ? QString::fromStdString(EncodeDestination(dest)) : QString();
    };
    const QString paid = next_key();
    QVERIFY(!paid.isEmpty());
    QVERIFY(PayTo(*fixture.wallet, paid, 0));
    Settle();
    QCOMPARE(next_key(), paid);

    Theme("Abyss");
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    receive.resize(1280, 850); receive.show(); Settle();
    auto* text = receive.findChild<QLabel*>("abyssReceiveAddress");
    auto* fresh = receive.findChild<QPushButton*>("abyssReceiveNewAddress");
    QVERIFY(text && fresh);
    // The wallet did give it out, and the card did not show it.
    QVERIFY(ReceivingAddresses(table).contains(paid));
    QCOMPARE(text->text(), ReceiveCoinsDialog::tr("No receiving address yet."));
    const int count = ReceivingAddresses(table).size();
    receive.hide(); Settle(); receive.show(); Settle();
    Q_EMIT fixture.model->canGetAddressesChanged();
    Settle();
    QCOMPARE(ReceivingAddresses(table).size(), count);

    // New address, asked by hand: the pool's next key is a fresh one.
    QVERIFY(fresh->isEnabled());
    fresh->click(); Settle();
    const QString made = text->text();
    QVERIFY2(made != paid && own(made), qPrintable(made));

    // New address that gets a paid one: an error, and the card keeps its address.
    const QString paid_next = next_key();
    QVERIFY(!paid_next.isEmpty() && paid_next != made);
    QVERIFY(PayTo(*fixture.wallet, paid_next, 1));
    Settle();
    QCOMPARE(text->text(), made);
    QString shown_error;
    QTimer closer;
    closer.setInterval(50);
    QObject::connect(&closer, &QTimer::timeout, [&shown_error] {
        for (QWidget* window : QApplication::topLevelWidgets()) {
            auto* box = qobject_cast<QMessageBox*>(window);
            if (box && box->isVisible()) {
                shown_error = box->text();
                box->accept();
            }
        }
    });
    closer.start();
    fresh->click(); Settle();
    closer.stop();
    QCOMPARE(shown_error, ReceiveCoinsDialog::tr("Could not generate new address"));
    QCOMPARE(text->text(), made);
    QVERIFY(ReceivingAddresses(table).contains(paid_next));
    QVERIFY(fresh->isEnabled());
}

void AbyssTests::receivePartialKeys()
{
    // A descriptor wallet with private keys takes a multisig descriptor with only
    // some of its keys (the import only warns), calls its script its own and
    // spendable, and gives it an unlabeled receiving address, though it cannot
    // spend from it alone. The card shows only a single key's address: not that
    // one; a single-key descriptor's, imported with its key, yes, as soon as it
    // is in the list.
    RestoreAppearance restore;
    WalletFixture fixture(m_node, /*dummy_database=*/false, WALLET_FLAG_DESCRIPTORS);
    const auto add = [&](const std::string& text) {
        FlatSigningProvider provider;
        std::string error;
        std::unique_ptr<Descriptor> parsed = Parse(text, provider, error, /*require_checksum=*/false);
        if (!parsed) {
            qWarning() << "RECEIVE_PARTIAL_KEYS" << error.c_str();
            return false;
        }
        WalletDescriptor descriptor(std::move(parsed), /*creation_time=*/1, /*range_start=*/0, /*range_end=*/0, /*next_index=*/0);
        return fixture.wallet->AddWalletDescriptor(descriptor, provider, "", /*internal=*/false) != nullptr;
    };
    AddressTableModel* table = fixture.model->getAddressTableModel();
    const auto spendable = [&](const QString& address) { return fixture.model->wallet().isSpendable(DecodeDestination(address.toStdString())); };
    CKey mine, theirs, single;
    mine.MakeNewKey(true);
    theirs.MakeNewKey(true);
    single.MakeNewKey(true);
    const CPubKey mine_pub = mine.GetPubKey(), theirs_pub = theirs.GetPubKey(), single_pub = single.GetPubKey();
    QVERIFY(add("sh(multi(2," + EncodeSecret(mine) + "," + HexStr(theirs_pub) + "))"));
    Settle();
    const QString shared = QString::fromStdString(EncodeDestination(ScriptHash(GetScriptForMultisig(2, {mine_pub, theirs_pub}))));
    // The case: an unlabeled receiving address the wallet calls spendable, in a wallet with private keys.
    QVERIFY2(ReceivingAddresses(table).contains(shared), qPrintable(ReceivingAddresses(table).join(", ")));
    QVERIFY(spendable(shared));
    QVERIFY(!fixture.model->wallet().privateKeysDisabled());
    Theme("Abyss");
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    receive.resize(1280, 850); receive.show(); Settle();
    auto* text = receive.findChild<QLabel*>("abyssReceiveAddress");
    auto* copy = receive.findChild<QPushButton*>("abyssReceiveCopy");
    auto* fresh = receive.findChild<QPushButton*>("abyssReceiveNewAddress");
    QVERIFY(text && copy && fresh);
    QCOMPARE(text->text(), ReceiveCoinsDialog::tr("No receiving address yet."));
    QVERIFY(!copy->isVisible());
    // No active descriptor to give addresses from: nothing to make either.
    QVERIFY(!fresh->isEnabled());

    // A single key's descriptor with its key: the card takes it when the list gets it.
    QVERIFY(add("pkh(" + EncodeSecret(single) + ")"));
    Settle();
    const QString own = QString::fromStdString(EncodeDestination(PKHash(single_pub)));
    QVERIFY(ReceivingAddresses(table).contains(own) && spendable(own));
    QCOMPARE(text->text(), own);
    QVERIFY(copy->isVisible());
}

void AbyssTests::receivePurposeChanged()
{
    // An entry of the address list changes in place for a new purpose as for a
    // new label (addmultisigaddress turns a receiving script into a sending one).
    // The card looks again at every change: a label given elsewhere keeps its
    // address; a purpose no longer "receive" sends it on to another address, on
    // the page shown and, when shown again, on one away.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    fixture.wallet->ConnectScriptPubKeyManNotifiers();
    const auto own = [&](const QString& address) {
        const CTxDestination dest = DecodeDestination(address.toStdString());
        return IsValidDestination(dest) && fixture.model->wallet().isSpendable(dest);
    };
    Theme("Abyss");
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    receive.resize(1280, 850); receive.show(); Settle();
    auto* text = receive.findChild<QLabel*>("abyssReceiveAddress");
    auto* label = receive.findChild<QLabel*>("abyssReceiveLabel");
    QVERIFY(text && label);
    const QString first = text->text();
    QVERIFY2(own(first), qPrintable(first));
    const CTxDestination first_dest = DecodeDestination(first.toStdString());
    fixture.wallet->SetAddressBook(first_dest, "Rent", "receive");
    Settle();
    QCOMPARE(text->text(), first);
    QVERIFY(label->isVisible());
    QCOMPARE(label->text(), QString("Rent"));
    fixture.wallet->SetAddressBook(first_dest, "Rent", "send");
    Settle();
    const QString second = text->text();
    QVERIFY2(second != first && own(second), qPrintable(second));
    receive.hide(); Settle();
    fixture.wallet->SetAddressBook(DecodeDestination(second.toStdString()), "", "send");
    Settle();
    receive.show(); Settle();
    const QString third = text->text();
    QVERIFY2(third != second && third != first && own(third), qPrintable(third));
}

void AbyssTests::receiveWalletGone()
{
    // At shutdown the wallet models go before their pages, in whatever event loop
    // runs, a box's of this page too. Here New address gets a paid address and
    // says so in a box, while the label dialog is open; the wallet model goes
    // while the box is up, in the shutdown's order. The label dialog goes with
    // it, the card offers nothing of it, and nothing reads it after the box.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    fixture.wallet->ConnectScriptPubKeyManNotifiers();
    Theme("Abyss");
    ReceiveCoinsDialog receive;
    receive.setModel(fixture.model.get());
    receive.resize(1280, 850); receive.show(); Settle();
    auto* text = receive.findChild<QLabel*>("abyssReceiveAddress");
    auto* copy = receive.findChild<QPushButton*>("abyssReceiveCopy");
    auto* fresh = receive.findChild<QPushButton*>("abyssReceiveNewAddress");
    auto* edit = receive.findChild<QPushButton*>("abyssReceiveEditLabel");
    QVERIFY(text && copy && fresh && edit);
    const QString first = text->text();
    QVERIFY(!first.isEmpty() && copy->isVisible() && fresh->isEnabled());
    edit->click(); Settle();
    QPointer<EditAddressDialog> dialog = receive.findChild<EditAddressDialog*>();
    QVERIFY(dialog && dialog->isVisible());
    // The pool's next key, paid: New address gets it, and says it could not make one.
    QString paid;
    {
        LOCK(fixture.wallet->cs_wallet);
        ReserveDestination peek(fixture.wallet.get());
        CTxDestination dest;
        QVERIFY(peek.GetReservedDestination(dest, /*internal=*/false));
        paid = QString::fromStdString(EncodeDestination(dest));
    }
    QVERIFY(PayTo(*fixture.wallet, paid, 0));
    Settle();
    QCOMPARE(text->text(), first);
    bool gone = false, closed = false;
    QString shown_error;
    QTimer shutdown;
    shutdown.setInterval(20);
    QObject::connect(&shutdown, &QTimer::timeout, [&] {
        for (QWidget* window : QApplication::topLevelWidgets()) {
            auto* box = qobject_cast<QMessageBox*>(window);
            if (box == nullptr || !box->isVisible()) continue;
            if (!gone) {
                shown_error = box->text();
                fixture.model.reset(); // as the shutdown's wallet controller deletes its models
                gone = true;
                return;
            }
            closed = true;
            shutdown.stop();
            box->accept();
            return;
        }
    });
    shutdown.start();
    fresh->click(); Settle();
    shutdown.stop();
    QVERIFY(gone && closed);
    QCOMPARE(shown_error, ReceiveCoinsDialog::tr("Could not generate new address"));
    QVERIFY(!dialog || !dialog->isVisible());
    QCOMPARE(text->text(), ReceiveCoinsDialog::tr("No receiving address yet."));
    QVERIFY(!copy->isVisible() && !edit->isVisible() && !fresh->isEnabled());
    // Shown again, its buttons pressed: nothing to read, nothing done.
    receive.hide(); Settle(); receive.show(); Settle();
    fresh->click(); copy->click(); Settle();
    QCOMPARE(text->text(), ReceiveCoinsDialog::tr("No receiving address yet."));
}

void AbyssTests::receiveToast()
{
    // Copy says "Address copied" under the card's buttons for two seconds,
    // then the line goes. It moves nothing, takes no focus, and stops at once
    // when the page is left (the window stays, as when the wallet's stack
    // shows another page) or the window loses the focus.
    RestoreAppearance restore;
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    WalletFixture fixture(m_node);
    Theme("Abyss");
    // A child page, as in the wallet's stack: hiding it leaves its window shown and active.
    QWidget host;
    auto* receive = new ReceiveCoinsDialog;
    receive->setParent(&host);
    receive->setModel(fixture.model.get());
    host.resize(1280, 850); receive->setGeometry(0, 0, 1280, 850);
    host.show(); receive->show(); Settle();
    auto* card = receive->findChild<QFrame*>("abyssReceiveCard");
    auto* copy = receive->findChild<QPushButton*>("abyssReceiveCopy");
    auto* toggle = receive->findChild<QPushButton*>("abyssReceiveRequestToggle");
    auto* toast = receive->findChild<AbyssToast*>("abyssToast");
    QVERIFY(card && copy && toggle && toast);
    QVERIFY(copy->isVisible() && !toast->isVisible());
    QCOMPARE(toast->focusPolicy(), Qt::NoFocus);
    QVERIFY(!toast->isWindow());
    const QRect button = OnPage(*receive, copy);
    const QRect card_rect = OnPage(*receive, card);
    toggle->setFocus(Qt::OtherFocusReason); Settle();
    QWidget* focused = host.focusWidget();
    QCOMPARE(focused, toggle);

    QElapsedTimer clock;
    clock.start();
    copy->click();
    QVERIFY(toast->isVisible() && toast->isShowing());
    QCOMPARE(toast->text(), ReceiveCoinsDialog::tr("Address copied"));
    Settle();
    QCOMPARE(host.focusWidget(), focused);
    QCOMPARE(OnPage(*receive, copy), button);
    QCOMPARE(OnPage(*receive, card), card_rect);
    QVERIFY(card_rect.contains(OnPage(*receive, toast)));
    QVERIFY(OnPage(*receive, toast).top() >= button.bottom());
    if (!output.isEmpty()) {
        QTest::qWait(400); // past the fade in
        QVERIFY(QDir().mkpath(output));
        QVERIFY(receive->grab().save(QDir(output).filePath("Abyss-receive-toast.png")));
    }
    QTRY_VERIFY_WITH_TIMEOUT(!toast->isVisible(), AbyssToast::DURATION_MS + 2000);
    const qint64 shown = clock.elapsed();
    qInfo() << "RECEIVE_TOAST shown for" << shown << "ms";
    QVERIFY2(shown >= AbyssToast::DURATION_MS - 250, qPrintable(QString::number(shown)));
    QVERIFY(!toast->isShowing());
    QCOMPARE(host.focusWidget(), focused);
    QCOMPARE(OnPage(*receive, copy), button);

    // A second copy while it shows starts the two seconds again.
    copy->click();
    QTest::qWait(AbyssToast::DURATION_MS / 2);
    copy->click();
    QTest::qWait(AbyssToast::DURATION_MS * 3 / 4);
    QVERIFY(toast->isShowing());
    QTRY_VERIFY_WITH_TIMEOUT(!toast->isVisible(), AbyssToast::DURATION_MS + 2000);

    // The page left while the window stays: it stops; back on the page, no toast is left over.
    copy->click();
    QVERIFY(toast->isShowing());
    receive->hide(); Settle();
    QVERIFY(host.isVisible());
    QVERIFY(!toast->isShowing());
    receive->show(); Settle();
    QVERIFY(!toast->isVisible() && !toast->isShowing());
    // The window losing the focus ends it too.
    copy->click();
    QVERIFY(toast->isShowing());
    QEvent deactivate(QEvent::WindowDeactivate);
    QApplication::sendEvent(&host, &deactivate);
    QVERIFY(!toast->isShowing() && !toast->isVisible());
    // No toast on a page that is not on screen.
    receive->hide(); Settle();
    toast->showMessage("unseen");
    QVERIFY(!toast->isShowing());
    receive->show(); Settle();
    QVERIFY(!toast->isVisible());
    // A classic theme has no card, and so no toast.
    Theme("Light"); Settle();
    QVERIFY(!toast->isVisible() && !card->isVisible());
}

void AbyssTests::receiveFits()
{
    // List item 18: at 175% on a display some 1600 pixels high, the bottom of
    // the Receive form and of the empty history card were cut off. The page now
    // scrolls rather than asking the window for more, and what it shows first
    // (the address card, the open request form and a folded history) fits in
    // the height the unlocked Overview takes anyway, so the window the Overview
    // gets, as on that display, shows it all. Also run at QT_SCALE_FACTOR=1.75.
    if (!GUIUtil::fontsLoaded()) QSKIP("Page heights require a font-capable platform; run minimal:enable_fonts");
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    GUIUtil::setFontFamily(GUIUtil::FontFamily::Roboto);
    GUIUtil::setFontScale(0);
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    // Both pages as children, as in the wallet's stack.
    QWidget overview_host;
    auto* overview = new OverviewPage(&overview_host);
    overview->setClientModel(fixture.client.get());
    overview->setWalletModel(fixture.model.get());
    overview->setStakingStatus(StakingCase("off"));
    overview_host.resize(1280, 850); overview->setGeometry(0, 0, 1280, 850);
    overview_host.show(); Settle();
    QWidget host;
    auto* receive = new ReceiveCoinsDialog;
    receive->setParent(&host);
    receive->setModel(fixture.model.get());
    host.resize(1280, 850); receive->setGeometry(0, 0, 1280, 850);
    host.show(); receive->show(); Settle();
    auto* scroll = receive->findChild<QScrollArea*>("abyssReceiveScroll");
    auto* card = receive->findChild<QFrame*>("abyssReceiveCard");
    auto* toggle = receive->findChild<QPushButton*>("abyssReceiveRequestToggle");
    auto* form = receive->findChild<QFrame*>("frame2");
    auto* create = receive->findChild<QPushButton*>("receiveButton");
    auto* history = receive->findChild<QFrame*>("frame");
    auto* none = receive->findChild<QLabel*>("abyssReceiveHistoryNone");
    auto* header = receive->findChild<QWidget*>("abyssPageHeader");
    QVERIFY(scroll && card && toggle && form && create && history && none && header);
    toggle->click(); Settle();
    QVERIFY(form->isVisible() && none->isVisible());
    QStringList found;
    interfaces::WalletBalances zero{};
    interfaces::WalletBalances large{};
    large.balance = 50'820'975 * COIN + 99 * COIN / 100;
    for (int width : {704, 1026, 1225}) {
        // The smaller of the unlocked Overview's minimums, with and without a balance.
        int height = std::numeric_limits<int>::max();
        for (const interfaces::WalletBalances* balances : {&zero, &large}) {
            overview->setBalance(*balances); Settle();
            overview->setGeometry(0, 0, std::max(width, overview->minimumWidth()), 850); Settle();
            height = std::min(height, overview->minimumSizeHint().height());
        }
        host.resize(width, height);
        receive->setGeometry(0, 0, width, height); Settle();
        const QString at = QString("at %1x%2").arg(width).arg(height);
        qInfo().noquote() << "RECEIVE_FITS" << at << "header" << header->height() << "card" << card->height()
                          << "link" << toggle->height() << "form" << form->height() << "history" << history->height()
                          << "viewport" << scroll->viewport()->height() << "needs" << (scroll->widget() ? scroll->widget()->minimumSizeHint().height() : -1)
                          << "page minimum" << receive->minimumSizeHint().height() << "DPR" << receive->devicePixelRatioF();
        if (scroll->verticalScrollBar()->maximum() != 0) {
            found << QString("%1: the page scrolls by %2").arg(at).arg(scroll->verticalScrollBar()->maximum());
        }
        // With room to spare: the native trial at 175% (U2) had the history line
        // 20 pixels short with the form open, where this platform measured 36 to
        // spare -- so the native page has some 56 less, and 60 is asked for here.
        // On a native platform the page itself is measured, and the line only
        // has to fit (natively at DPR 2 and 1.75 it has 46 to spare; QT-T2).
        const bool virtual_platform = QGuiApplication::platformName() == QLatin1String("minimal") ||
                                      QGuiApplication::platformName() == QLatin1String("offscreen");
        const int wanted = virtual_platform ? 60 : 0;
        const int spare = scroll->viewport()->height() - (scroll->widget() ? scroll->widget()->minimumSizeHint().height() : 0);
        if (spare < wanted) found << QString("%1: only %2 px to spare under the history line").arg(at).arg(spare);
        for (QWidget* part : {static_cast<QWidget*>(card), static_cast<QWidget*>(create), static_cast<QWidget*>(none), static_cast<QWidget*>(history)}) {
            const QRect inside = OnPage(*receive, part);
            if (!receive->rect().contains(inside) || part->visibleRegion() != QRegion(part->rect())) {
                found << QString("%1: %2 at %3 is not all on the page").arg(at, part->objectName()).arg(QString("%1,%2 %3x%4").arg(inside.x()).arg(inside.y()).arg(inside.width()).arg(inside.height()));
            }
        }
        // The page never asks the window for more than the Overview does.
        if (receive->minimumSizeHint().height() > height) {
            found << QString("%1: the page asks for %2").arg(at).arg(receive->minimumSizeHint().height());
        }
        if (scroll->horizontalScrollBar()->maximum() != 0) found << QString("%1: the page scrolls sideways").arg(at);
        if (!output.isEmpty() && width == 1225) {
            QVERIFY(QDir().mkpath(output));
            QVERIFY(PageImage(*receive).save(QDir(output).filePath("Abyss-receive-fits.png")));
        }
    }
    // Given less than that, the page still asks for no more: it scrolls, and
    // the form's button can be brought into view.
    host.resize(1026, 420);
    receive->setGeometry(0, 0, 1026, 420); Settle();
    qInfo().noquote() << "RECEIVE_FITS at 1026x420: page minimum" << receive->minimumSizeHint().height()
                      << "scrolls by" << scroll->verticalScrollBar()->maximum();
    if (receive->minimumSizeHint().height() > 420) found << QString("at 1026x420 the page asks for %1").arg(receive->minimumSizeHint().height());
    if (scroll->verticalScrollBar()->maximum() == 0) found << "at 1026x420 the page does not scroll";
    scroll->ensureWidgetVisible(create); Settle();
    if (create->visibleRegion() != QRegion(create->rect())) found << "at 1026x420 the form's button cannot be brought into view";
    // A long history takes the room left and scrolls within; the card stays whole above it.
    RecentRequestsTableModel* requests = fixture.model->getRecentRequestsTableModel();
    const QString address = receive->findChild<QLabel*>("abyssReceiveAddress")->text();
    for (int i = 0; i < 30; ++i) requests->addNewRequest(SendCoinsRecipient(address, QString("Request %1").arg(i), (i + 1) * COIN, QString()));
    toggle->click(); Settle();
    QVERIFY(!form->isVisible());
    host.resize(1225, 640); receive->setGeometry(0, 0, 1225, 640); Settle();
    auto* table = receive->findChild<QTableView*>("recentRequestsView");
    QVERIFY(table && table->isVisible() && !none->isVisible());
    qInfo().noquote() << "RECEIVE_FITS history of 30: table" << table->height() << "page scrolls by" << scroll->verticalScrollBar()->maximum();
    if (card->visibleRegion() != QRegion(card->rect())) found << "with 30 requests the card is not whole";
    if (table->verticalScrollBar()->maximum() == 0) found << "the 30 requests do not scroll within the table";
    if (!output.isEmpty()) QVERIFY(PageImage(*receive).save(QDir(output).filePath("Abyss-receive-history.png")));
    for (const QString& line : found) qInfo().noquote() << "RECEIVE_FITS" << line;
    QCOMPARE(found.join("\n"), QString());
}

void AbyssTests::transactionCommonTypes()
{
    // "Most Common", and the Overview's recent list, which filters with the
    // same default, leave out CoinJoin's own housekeeping only. The mask was
    // a number written for Dash's order of types; with DeFCoN's Staked
    // inserted before SendToAddress it left out payments to yourself,
    // platform transfers and masternode rewards, and let "Create
    // Denominations" in. Every theme: the filter is not the look's.
    using Proxy = TransactionFilterProxy;
    using Record = TransactionRecord;

    // A wallet with a payment received, a payment to itself, a masternode
    // reward and a stake: the common lists show all four.
    RestoreAppearance restore;
    Theme("Light");
    WalletFixture fixture(m_node);
    AddressTableModel* addresses = fixture.model->getAddressTableModel();
    const QString first = addresses->addRow(AddressTableModel::Receive, "", "");
    const QString second = addresses->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!first.isEmpty() && !second.isEmpty());
    const auto to = [](const QString& address) { return GetScriptForDestination(DecodeDestination(address.toStdString())); };
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
    QVERIFY(tip && tip->nHeight > 20);
    {
        LOCK(fixture.wallet->cs_wallet);
        fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
    QVERIFY(deep);
    const CWalletTx::Confirmation in_tip(CWalletTx::CONFIRMED, tip->nHeight, tip->GetBlockHash(), 1);
    const CWalletTx::Confirmation deep_down(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1);
    CMutableTransaction fund;
    fund.vin.emplace_back(COutPoint(uint256S("0700000000000000000000000000000000000000000000000000000000000000"), 0));
    fund.vout.emplace_back(10 * COIN, to(first));
    const CTransactionRef fund_tx = MakeTransactionRef(std::move(fund));
    QVERIFY(fixture.wallet->AddToWallet(fund_tx, deep_down));
    CMutableTransaction self;
    self.vin.emplace_back(COutPoint(fund_tx->GetHash(), 0));
    self.vout.emplace_back(9 * COIN, to(second));
    QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(self)), deep_down));
    CMutableTransaction masternode;
    masternode.vin.resize(1);
    masternode.vin[0].prevout.SetNull();
    masternode.vin[0].scriptSig = CScript() << tip->nHeight << OP_1;
    masternode.vout.emplace_back(0, CScript());
    masternode.vout.emplace_back(4 * COIN, to(first));
    QVERIFY(CTransaction(masternode).IsMasternodeReward());
    QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(masternode)), in_tip));
    CMutableTransaction stake;
    stake.vin.emplace_back(COutPoint(uint256S("0800000000000000000000000000000000000000000000000000000000000000"), 0));
    stake.vout.emplace_back(0, CScript());
    stake.vout.emplace_back(3 * COIN, to(second));
    QVERIFY(CTransaction(stake).IsCoinStake());
    QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(stake)), in_tip));
    Settle();
    const std::multiset<int> wanted{Record::RecvWithAddress, Record::SendToSelf, Record::MasternodeReward, Record::Staked};
    const auto types = [](const QAbstractItemModel* rows) {
        std::multiset<int> found;
        for (int row = 0; row < rows->rowCount(); ++row) found.insert(rows->index(row, 0).data(TransactionTableModel::TypeRole).toInt());
        return found;
    };
    const auto names = [](const std::multiset<int>& found) {
        QStringList list;
        for (int type : found) list << QString::number(type);
        return list.join(",");
    };
    QVERIFY2(types(fixture.model->getTransactionTableModel()) == wanted, qPrintable(names(types(fixture.model->getTransactionTableModel()))));

    // The Overview's recent list.
    QWidget host;
    auto* overview = new OverviewPage(&host);
    overview->setClientModel(fixture.client.get());
    overview->setWalletModel(fixture.model.get());
    host.resize(1280, 850); overview->setGeometry(0, 0, 1280, 850);
    host.show(); Settle();
    auto* recent = overview->findChild<QListView*>("listTransactions");
    QVERIFY(recent && recent->model());
    QVERIFY2(types(recent->model()) == wanted, qPrintable("recent: " + names(types(recent->model()))));
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) QVERIFY(QDir().mkpath(output) && overview->grab().save(QDir(output).filePath("Light-overview-recent-common.png")));

    // The Transactions page's "Most Common".
    TransactionView view;
    view.setModel(fixture.model.get());
    view.resize(1280, 420);
    view.show(); Settle();
    QComboBox* type = nullptr;
    for (QComboBox* combo : view.findChildren<QComboBox*>()) {
        if (combo->findText(TransactionView::tr("Most Common")) >= 0) type = combo;
    }
    auto* table = view.findChild<QTableView*>("transactionView");
    QVERIFY(type && table);
    const int common = type->findText(TransactionView::tr("Most Common"));
    QCOMPARE(type->itemData(common).toUInt(), Proxy::COMMON_TYPES);
    type->setCurrentIndex(common);
    view.chooseType(common);
    Settle();
    QVERIFY2(types(table->model()) == wanted, qPrintable("Most Common: " + names(types(table->model()))));

    // Every type: common, unless it is CoinJoin's housekeeping.
    const std::set<int> housekeeping{Record::RecvWithCoinJoin, Record::CoinJoinMixing, Record::CoinJoinCollateralPayment,
                                     Record::CoinJoinMakeCollaterals, Record::CoinJoinCreateDenominations};
    for (int kind = Record::Other; kind <= Record::MasternodeReward; ++kind) {
        QVERIFY2(bool(Proxy::COMMON_TYPES & Proxy::TYPE(kind)) == (housekeeping.count(kind) == 0), qPrintable(QString("type %1").arg(kind)));
    }
}

//! A second wallet beside a fixture's, under a name of the case's choosing;
//! unregistered when the case ends.
struct NamedWallet {
    std::shared_ptr<CWallet> wallet;
    NamedWallet(interfaces::Node& node, const std::string& name)
        : wallet(std::make_shared<CWallet>(node.context()->chain.get(), node.context()->coinjoin_loader.get(), name, CreateMockWalletDatabase()))
    {
        AddWallet(wallet);
        wallet->LoadWallet();
        wallet->GetOrCreateLegacyScriptPubKeyMan();
    }
    ~NamedWallet() { RemoveWallet(wallet, std::nullopt); }
};

void AbyssTests::sendConfirmationEscapes()
{
    // The send confirmation's question is rich text. A recipient's label and
    // the wallet's name are the user's words, and a label can arrive in a
    // defcon: URI: read as markup they could put lines of their own into what
    // the user is asked to confirm. In the question they read as written, and
    // in the plain "Show Details" text under it they are the words
    // themselves, not their escaped form. Every theme: the text is not the
    // look's.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    const QString name = "<u>mine</u><br>&amp;";
    NamedWallet named(fixture.node, name.toStdString());
    WalletModel model(interfaces::MakeWallet(named.wallet), *fixture.client);
    QVERIFY(model.isMultiwallet());
    QCOMPARE(model.getWalletName(), name);
    AddressTableModel* addresses = model.getAddressTableModel();
    const QString funded = addresses->addRow(AddressTableModel::Receive, "", "");
    const QString first = addresses->addRow(AddressTableModel::Receive, "", "");
    const QString second = addresses->addRow(AddressTableModel::Receive, "", "");
    QVERIFY(!funded.isEmpty() && !first.isEmpty() && !second.isEmpty());
    // A payment received ten blocks deep: something to send from.
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
    QVERIFY(tip && tip->nHeight > 20);
    {
        LOCK(named.wallet->cs_wallet);
        named.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
    QVERIFY(deep);
    CMutableTransaction fund;
    fund.vin.emplace_back(COutPoint(uint256S("0900000000000000000000000000000000000000000000000000000000000000"), 0));
    fund.vout.emplace_back(10 * COIN, GetScriptForDestination(DecodeDestination(funded.toStdString())));
    QVERIFY(named.wallet->AddToWallet(MakeTransactionRef(std::move(fund)), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));
    Settle();
    const QString label = "<b>bold</b><br>Total Amount: 0 DFCN &lt; <a href=\"x\">here</a>";
    const auto fill = [](SendCoinsEntry* entry, const QString& address, const QString& label, CAmount amount) {
        auto* pay_to = entry->findChild<QLineEdit*>("payTo");
        auto* add_label = entry->findChild<QLineEdit*>("addAsLabel");
        auto* pay_amount = entry->findChild<BitcoinAmountField*>("payAmount");
        if (!pay_to || !add_label || !pay_amount) return false;
        pay_to->setText(address);
        add_label->setText(label);
        pay_amount->setValue(amount);
        return true;
    };
    for (const char* theme : {"Light", "Dark", "Traditional", "Abyss"}) {
        Theme(theme);
        QWidget host;
        auto* send = new SendCoinsDialog(false, &host);
        send->setModel(&model);
        host.resize(1280, 850); send->setGeometry(0, 0, 1280, 850);
        host.show(); send->show(); Settle();
        auto* entry = send->findChild<SendCoinsEntry*>();
        QVERIFY2(entry && fill(entry, first, label, COIN), theme);
        // A second recipient: the question then comes with its details.
        SendCoinsEntry* other = send->addEntry();
        QVERIFY2(other && fill(other, second, "", 2 * COIN), theme);
        QString question, informative, details;
        QVERIFY2(send->PrepareSendText(question, informative, details), theme);
        // As markup: the two escaped, neither as it was typed.
        QVERIFY2(question.contains(GUIUtil::HtmlEscape(label)) && !question.contains(label), qPrintable(QString("%1: %2").arg(theme, question)));
        QVERIFY2(question.contains(GUIUtil::HtmlEscape(name)) && !question.contains(name), qPrintable(QString("%1: %2").arg(theme, question)));
        // As the dialog shows it: both as typed, the label on its recipient's line.
        QTextDocument shown;
        shown.setHtml(question);
        const QString seen = shown.toPlainText();
        QVERIFY2(seen.contains(QString("'%1' (%2)").arg(label, first)), qPrintable(QString("%1: %2").arg(theme, seen)));
        QVERIFY2(seen.contains(QString("'%1'").arg(name)), qPrintable(QString("%1: %2").arg(theme, seen)));
        QVERIFY2(seen.contains(second), qPrintable(QString("%1: %2").arg(theme, seen)));
        // The details are plain text: the words, nothing escaped.
        QVERIFY2(!informative.isEmpty(), theme);
        QVERIFY2(details.contains(QString("'%1' (%2)").arg(label, first)) && details.contains(QString("'%1'").arg(name)),
                 qPrintable(QString("%1: %2").arg(theme, details)));
        QVERIFY2(!details.contains("&lt;u&gt;") && !details.contains("&lt;b&gt;") && !details.contains("&amp;amp;"),
                 qPrintable(QString("%1: %2").arg(theme, details)));
    }
}

void AbyssTests::sendConfirmationFeeNote()
{
    // The confirmation shows the amount each recipient gets. With "Subtract
    // fee from amount" that is less than the user entered, and the line says
    // why; the line of a recipient who gets the amount as entered does not.
    // In the question and in its details. Nothing is broadcast.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    AddressTableModel* addresses = fixture.model->getAddressTableModel();
    const QString funded = addresses->addRow(AddressTableModel::Receive, "", "");
    const QStringList payees{addresses->addRow(AddressTableModel::Receive, "", ""), addresses->addRow(AddressTableModel::Receive, "", "")};
    QVERIFY(!funded.isEmpty() && !payees[0].isEmpty() && !payees[1].isEmpty());
    // A payment received ten blocks deep: something to send from.
    const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
    QVERIFY(tip && tip->nHeight > 20);
    {
        LOCK(fixture.wallet->cs_wallet);
        fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    const CBlockIndex* deep = tip->GetAncestor(tip->nHeight - 10);
    QVERIFY(deep);
    CMutableTransaction fund;
    fund.vin.emplace_back(COutPoint(uint256S("0a00000000000000000000000000000000000000000000000000000000000000"), 0));
    fund.vout.emplace_back(10 * COIN, GetScriptForDestination(DecodeDestination(funded.toStdString())));
    QVERIFY(fixture.wallet->AddToWallet(MakeTransactionRef(std::move(fund)), CWalletTx::Confirmation(CWalletTx::CONFIRMED, deep->nHeight, deep->GetBlockHash(), 1)));
    Settle();
    const int unit = fixture.model->getOptionsModel()->getDisplayUnit();
    const QString note = "(fee subtracted from amount)";
    // For each recipient: is the fee taken out of its amount?
    const std::vector<std::vector<bool>> cases{{false}, {true}, {false, false}, {true, false}, {false, true}, {true, true}};
    for (const auto& subtract : cases) {
        QString name;
        for (const bool from_amount : subtract) name += from_amount ? "subtracted " : "added ";
        SendCoinsDialog send;
        send.setModel(fixture.model.get());
        std::vector<CAmount> entered;
        for (size_t i = 0; i < subtract.size(); ++i) {
            SendCoinsEntry* entry = i == 0 ? send.findChild<SendCoinsEntry*>() : send.addEntry();
            QVERIFY2(entry, qPrintable(name));
            entered.push_back(CAmount(i + 1) * COIN);
            entry->setValue(SendCoinsRecipient(payees[int(i)], i == 0 ? "Shop" : "", entered.back(), QString()));
            auto* checkbox = entry->findChild<QCheckBox*>("checkboxSubtractFeeFromAmount");
            QVERIFY2(checkbox, qPrintable(name));
            checkbox->setChecked(subtract[i]);
        }
        QString question, informative, details;
        QVERIFY2(send.PrepareSendText(question, informative, details), qPrintable(name));
        QTextDocument shown;
        shown.setHtml(question);
        QStringList texts{shown.toPlainText()};
        if (subtract.size() > 1) texts << details;
        for (const QString& text : texts) {
            QCOMPARE(text.count(note), int(std::count(subtract.begin(), subtract.end(), true)));
            for (size_t i = 0; i < subtract.size(); ++i) {
                const QStringList lines = text.split('\n').filter(payees[int(i)]);
                QVERIFY2(lines.size() == 1, qPrintable(name + text));
                QVERIFY2(lines[0].endsWith(note) == subtract[i], qPrintable(name + text));
                QVERIFY2(lines[0].startsWith(BitcoinUnits::formatWithUnit(unit, entered[i])) == !subtract[i], qPrintable(name + text));
            }
        }
    }
}

namespace {
//! The options and a wallet's model with their receivers counted: a page's
//! connections to them, while it lives and after it is gone.
struct CountedOptions : OptionsModel {
    using QObject::receivers;
};
struct CountedWallet : WalletModel {
    using WalletModel::WalletModel;
    using QObject::receivers;
};
} // namespace

void AbyssTests::closedPageConnections()
{
    // A wallet's pages listen to the options and to the wallet's model. A
    // lambda connected without the page as its context stays connected when
    // the page is deleted. The options live as long as the program, so the
    // Overview's lambda for the CoinJoin switch then ran on the page that was
    // gone (switch CoinJoin in Options after closing a wallet). Two more
    // were built the same way toward the wallet's model, which today dies
    // right after its view: the Overview's for the watch-only notice and the
    // Receive page's for the wallet's ability to give addresses. A closed
    // page leaves no receiver behind, on any of the three.
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    CountedOptions options;
    options.setNode(fixture.node);
    ClientModel client(fixture.node, &options);
    CountedWallet model(interfaces::MakeWallet(fixture.wallet), client);
    const auto receivers = [&] {
        return std::array<int, 3>{options.receivers(SIGNAL(coinJoinEnabledChanged())),
                                  model.receivers(SIGNAL(notifyWatchonlyChanged(bool))),
                                  model.receivers(SIGNAL(canGetAddressesChanged()))};
    };
    const char* const signal_names[3]{"coinJoinEnabledChanged", "notifyWatchonlyChanged", "canGetAddressesChanged"};
    for (const char* theme : {"Light", "Abyss"}) {
        Theme(theme);
        const std::array<int, 3> before = receivers();
        {
            OverviewPage overview;
            overview.setClientModel(&client);
            overview.setWalletModel(&model);
            ReceiveCoinsDialog receive;
            receive.setModel(&model);
            Settle();
            const std::array<int, 3> open = receivers();
            for (int i = 0; i < 3; ++i) {
                QVERIFY2(open[i] > before[i], qPrintable(QString("%1, %2: %3 with the pages, %4 before").arg(theme, signal_names[i]).arg(open[i]).arg(before[i])));
            }
        }
        const std::array<int, 3> closed = receivers();
        for (int i = 0; i < 3; ++i) {
            QVERIFY2(closed[i] == before[i], qPrintable(QString("%1, %2: %3 after the pages, %4 before").arg(theme, signal_names[i]).arg(closed[i]).arg(before[i])));
        }
    }
}

void AbyssTests::optionsLanguageGone()
{
    // The language list is what this version ships. A saved language it
    // does not ship (v23.0.0 had twelve that are gone) is none of the list's
    // rows, so the box was empty, and OK saved the value of no row and asked
    // for a restart. "(default)" stands for such a language and keeps the
    // saved value, which is good again if the language comes back: leaving
    // the box alone changes nothing and asks for nothing. Any row the user
    // chooses is that row: a language is saved as ever, and "(default)",
    // chosen, is the empty value, the system's language, where it stood or
    // after another row; chosen where it stood, the dialog says at once that
    // a restart is needed, as it does for any other change of the language.
    // What is saved is what the dialog's own mapper submits, as OK makes it,
    // with the language box the one field left mapped.
    if (!GUIUtil::fontsLoaded()) QSKIP("The options dialog needs the application fonts; run minimal:enable_fonts");
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    // Whatever the dialog and its mapper write to the settings is put back.
    struct PutBack {
        QMap<QString, QVariant> all;
        PutBack()
        {
            QSettings settings;
            for (const QString& key : settings.allKeys()) all.insert(key, settings.value(key));
        }
        ~PutBack()
        {
            QSettings settings;
            for (const QString& key : settings.allKeys()) {
                if (!all.contains(key)) settings.remove(key);
            }
            for (auto it = all.constBegin(); it != all.constEnd(); ++it) settings.setValue(it.key(), it.value());
        }
    } put_back;
    // No language's name: none that could ship.
    const QString gone = "zz_ZZ";
    QVERIFY(!QDir(":/translations").entryList().contains(gone));
    const QString default_row = QString("(%1)").arg(OptionsDialog::tr("default"));
    // One dialog on a saved language: what the user does in the box, then what OK's mapper saves.
    struct Saved {
        QString language;
        bool restart;
        QString problem;
    };
    // The options the dialogs read. "Start at login" is the one row that is
    // read from the system and not from the settings (on Windows the read
    // makes the startup folder where it is missing): the dialog gets a fixed
    // answer for it, and nothing can be written through it. Every other row,
    // the language among them, is the real model's.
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
    } model;
    model.setNode(m_node);
    // The settings but for the two the language's own step writes.
    const auto other_settings = [] {
        QMap<QString, QVariant> all;
        QSettings settings;
        for (const QString& key : settings.allKeys()) {
            if (key != "language" && key != "fRestartRequired") all.insert(key, settings.value(key));
        }
        return all;
    };
    const auto dialog_on = [&](const QString& saved, const std::function<QString(OptionsDialog&, QValueComboBox*)>& user) {
        QSettings().setValue("language", saved);
        QSettings().setValue("fRestartRequired", false);
        // The dialog gives its two proxy validators to its parent to keep: they go with this one.
        QWidget owner;
        OptionsDialog options(&owner, true);
        options.setModel(&model);
        options.setCurrentTab(OptionsDialog::TAB_DISPLAY);
        options.show(); Settle();
        auto* lang = options.findChild<QValueComboBox*>("lang");
        const QList<QDataWidgetMapper*> mappers = options.findChildren<QDataWidgetMapper*>(QString(), Qt::FindDirectChildrenOnly);
        if (!lang || mappers.size() != 1) return Saved{QString(), false, "the dialog's language box or its mapper was not found"};
        QDataWidgetMapper* mapper = mappers.first();
        const int section = mapper->mappedSection(lang);
        if (section != OptionsModel::Language) return Saved{QString(), false, QString("the language box is mapped to section %1").arg(section)};
        const QString problem = user(options, lang);
        if (!problem.isEmpty()) return Saved{QString(), false, problem};
        // OK's submit() on the dialog's own mapper, with the language box the
        // one widget left mapped. The other fields are none of this case's,
        // and not all of them stop at the settings: "start at login" writes
        // the system's own entry even when its box is as it was, and on a
        // profile that never saved them the two tab boxes ask for a restart
        // of their own.
        for (int other = 0; other < model.rowCount(); ++other) {
            if (other == section) continue;
            while (QWidget* widget = mapper->mappedWidgetAt(other)) mapper->removeMapping(widget);
        }
        if (mapper->mappedSection(lang) != section) return Saved{QString(), false, "the language box lost its mapping"};
        const QMap<QString, QVariant> before = other_settings();
        if (!mapper->submit()) return Saved{QString(), false, "the mapper did not submit"};
        // Every other setting is as it was: none written, none added, none removed.
        const QMap<QString, QVariant> after = other_settings();
        if (after != before) {
            QStringList changed;
            for (auto it = before.constBegin(); it != before.constEnd(); ++it) {
                if (!after.contains(it.key()) || after.value(it.key()) != it.value()) changed << it.key();
            }
            for (auto it = after.constBegin(); it != after.constEnd(); ++it) {
                if (!before.contains(it.key())) changed << it.key();
            }
            return Saved{QString(), false, QString("the submit changed settings that are not the language's: %1").arg(changed.join(", "))};
        }
        return Saved{QSettings().value("language").toString(), model.isRestartRequired(), QString()};
    };
    // What the dialog says when a change needs a restart.
    const QString restart_notice = OptionsDialog::tr("This change would require a client restart.");
    // The user's choices: a row taken in the open list (the only way to take the row the box
    // is on), and the arrow keys on the closed box.
    const auto choose_in_list = [](QValueComboBox* lang, int row) {
        QSignalSpy activated(lang, qOverload<int>(&QComboBox::activated));
        lang->showPopup(); Settle();
        lang->view()->setCurrentIndex(lang->model()->index(row, lang->modelColumn(), lang->rootModelIndex()));
        QTest::keyClick(lang->view(), Qt::Key_Return); Settle();
        return activated.count() == 1 && activated.first().at(0).toInt() == row && lang->currentIndex() == row;
    };

    // Left alone: the saved language stays, and nothing asks for a restart.
    Saved saved = dialog_on(gone, [&](OptionsDialog&, QValueComboBox* lang) {
        if (lang->currentIndex() != 0 || lang->currentText() != default_row) return QString("the box is on row %1, \"%2\"").arg(lang->currentIndex()).arg(lang->currentText());
        for (int i = 0; i < lang->count(); ++i) {
            if (lang->itemText(i).contains(gone)) return QString("a row names the language: %1").arg(lang->itemText(i));
        }
        return QString();
    });
    QVERIFY2(saved.problem.isEmpty(), qPrintable(saved.problem));
    QCOMPARE(saved.language, gone);
    QVERIFY(!saved.restart);

    // "(default)" chosen where it stands: the system's language, and a
    // restart. The dialog says so at once, before anything is saved: the
    // row did not change, so nothing else would say it.
    saved = dialog_on(gone, [&](OptionsDialog& options, QValueComboBox* lang) {
        const auto* status = options.findChild<QLabel*>("statusLabel");
        if (!status) return QString("the dialog's status line was not found");
        if (status->text() == restart_notice) return QString("the status line asks for a restart before any choice");
        if (!choose_in_list(lang, 0)) return QString("\"(default)\" could not be chosen in the list");
        return status->text() == restart_notice ? QString() : QString("the status line after \"(default)\" was chosen where it stood: \"%1\"").arg(status->text());
    });
    QVERIFY2(saved.problem.isEmpty(), qPrintable(saved.problem));
    QVERIFY2(saved.language.isEmpty(), qPrintable(saved.language));
    QVERIFY(saved.restart);

    // A language chosen, then "(default)" again, with the keys: the same.
    saved = dialog_on(gone, [&](OptionsDialog&, QValueComboBox* lang) {
        QTest::keyClick(lang, Qt::Key_Down);
        if (lang->currentIndex() != 1) return QString("the Down key left the box on row %1").arg(lang->currentIndex());
        QTest::keyClick(lang, Qt::Key_Up);
        return lang->currentIndex() == 0 ? QString() : QString("the Up key left the box on row %1").arg(lang->currentIndex());
    });
    QVERIFY2(saved.problem.isEmpty(), qPrintable(saved.problem));
    QVERIFY2(saved.language.isEmpty(), qPrintable(saved.language));
    QVERIFY(saved.restart);

    // A language chosen: saved as ever.
    QString chosen;
    saved = dialog_on(gone, [&](OptionsDialog&, QValueComboBox* lang) {
        QTest::keyClick(lang, Qt::Key_Down);
        chosen = lang->itemData(lang->currentIndex()).toString();
        return lang->currentIndex() == 1 && !chosen.isEmpty() ? QString() : QString("the Down key left the box on row %1").arg(lang->currentIndex());
    });
    QVERIFY2(saved.problem.isEmpty(), qPrintable(saved.problem));
    QCOMPARE(saved.language, chosen);
    QVERIFY(saved.restart);

    // With that shipped language saved the box is on it, "(default)" is the
    // empty value from the start, and choosing it saves the empty value.
    saved = dialog_on(chosen, [&](OptionsDialog&, QValueComboBox* lang) {
        if (lang->currentIndex() != 1 || lang->itemText(0) != default_row || !lang->itemData(0).toString().isEmpty()) {
            return QString("the box is on row %1, its first row is \"%2\" with the value \"%3\"").arg(lang->currentIndex()).arg(lang->itemText(0), lang->itemData(0).toString());
        }
        QTest::keyClick(lang, Qt::Key_Up);
        return lang->currentIndex() == 0 ? QString() : QString("the Up key left the box on row %1").arg(lang->currentIndex());
    });
    QVERIFY2(saved.problem.isEmpty(), qPrintable(saved.problem));
    QVERIFY2(saved.language.isEmpty(), qPrintable(saved.language));
    QVERIFY(saved.restart);
}

void AbyssTests::optionsCancelTheme()
{
    // Another theme tried on the Options' Appearance page, then Cancel: the
    // page puts the theme back when it is destroyed, and says so with
    // themeChanged, which the dialog answers in its status line. The page
    // went with the dialog's other children, after the dialog had deleted its
    // ui, and the answer read what was already deleted (the program could
    // crash). The answer has to come while the dialog is still whole, and the
    // theme is the one from before, both ways.
    if (!GUIUtil::fontsLoaded()) QSKIP("The options dialog needs the application fonts; run minimal:enable_fonts");
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    // "Start at login" is read from the system and not from the settings (on
    // Windows the read makes the startup folder where it is missing): the
    // dialog gets a fixed answer for it, as in optionsLanguageGone.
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
    } model;
    model.setNode(m_node);
    for (const auto& [from, to] : std::vector<std::pair<QString, QString>>{{"Light", "Abyss"}, {"Abyss", "Light"}}) {
        Theme(from.toUtf8().constData());
        const QString what = from + " -> " + to;
        int answers = 0;
        bool whole = true;
        {
            // The dialog gives its two proxy validators to its parent to keep: they go with this one.
            QWidget owner;
            OptionsDialog options(&owner, true);
            options.setModel(&model);
            options.setCurrentTab(OptionsDialog::TAB_APPEARANCE);
            options.show(); Settle();
            auto* appearance = options.findChild<AppearanceWidget*>();
            auto* theme = appearance ? appearance->findChild<QComboBox*>("theme") : nullptr;
            auto* cancel = options.findChild<QPushButton*>("cancelButton");
            QVERIFY2(appearance && theme && cancel, qPrintable(what));
            const int row = theme->findData(to);
            QVERIFY2(row >= 0, qPrintable(what));
            theme->setCurrentIndex(row); Settle();
            QVERIFY2(GUIUtil::getActiveTheme() == to, qPrintable(what + ": " + GUIUtil::getActiveTheme()));
            // What the dialog is when the page answers: past its own
            // destructor it is only a QWidget, and its ui is gone.
            const QObject* dialog = &options;
            QObject::connect(appearance, &AppearanceWidget::themeChanged, [&answers, &whole, dialog](bool) {
                ++answers;
                whole = whole && dialog->metaObject() == &OptionsDialog::staticMetaObject;
            });
            QSignalSpy rejected(&options, &QDialog::rejected);
            cancel->click(); Settle();
            QVERIFY2(rejected.count() == 1, qPrintable(what + QString(": Cancel rejected the dialog %1 times").arg(rejected.count())));
            QVERIFY2(answers == 0, qPrintable(what + ": the theme went back before the dialog went"));
        }
        QVERIFY2(answers == 1, qPrintable(what + QString(": %1 answers").arg(answers)));
        QVERIFY2(whole, qPrintable(what + ": the page answered a dialog that was already destroyed"));
        QVERIFY2(GUIUtil::getActiveTheme() == from, qPrintable(what + ": " + GUIUtil::getActiveTheme()));
        QCOMPARE(QSettings().value("theme").toString(), from);
    }
}

void AbyssTests::newWalletTheme()
{
    // With no theme stored, on the first start, the wallet is in Abyss, and so is the dialog that asks for the data
    // directory, which comes before the options model stores one. A theme stored, chosen or not, stays.
    RestoreAppearance restore;
    QSettings settings;
    settings.remove("theme");
    QCOMPARE(GUIUtil::getActiveTheme(), QString("Abyss"));
    {
        Intro intro;
        GUIUtil::loadStyleSheet(true);
        auto* welcome = intro.findChild<QLabel*>("welcomeLabel");
        auto* folder = intro.findChild<QPushButton*>("ellipsisButton");
        QVERIFY(welcome && folder);
        intro.setDataDirectory(QDir::tempPath());
        intro.show(); Settle();
        const QColor text = welcome->palette().color(welcome->foregroundRole());
        const QColor background = intro.grab().toImage().pixelColor(2, 2);
        QVERIFY2(background.lightness() < 64, qPrintable("the first dialog's background is " + background.name()));
        QVERIFY2(text.lightness() > 160, qPrintable("the first dialog's text is " + text.name()));
        if (GUIUtil::fontsLoaded()) { // the folder button has room for its dots
            QStyleOptionButton option;
            option.initFrom(folder);
            const int room = folder->style()->subElementRect(QStyle::SE_PushButtonContents, &option, folder).width();
            const int dots = folder->fontMetrics().horizontalAdvance(folder->text());
            QVERIFY2(room >= dots, qPrintable(QString("the folder button's dots: %1 px in %2").arg(dots).arg(room)));
        }
    }
    QVERIFY(!settings.contains("theme"));
    {
        // The first start stores the theme, and the appearance page, which the first start shows, has it selected.
        OptionsModel options;
        QCOMPARE(settings.value("theme").toString(), QString("Abyss"));
        if (GUIUtil::fontsLoaded()) { // the page needs the application fonts
            AppearanceWidget appearance;
            appearance.setModel(&options);
            auto* theme = appearance.findChild<QComboBox*>("theme");
            QVERIFY(theme);
            QCOMPARE(theme->currentText(), QString("Abyss"));
            appearance.accept();
        }
    }
    for (const QString& stored : GUIUtil::listThemes()) {
        settings.setValue("theme", stored);
        OptionsModel options;
        QCOMPARE(settings.value("theme").toString(), stored);
        QCOMPARE(GUIUtil::getActiveTheme(), stored);
    }
}

void AbyssTests::sendInputsFirst()
{
    // U2b: in Abyss the coin control card heads the Send column, above the
    // recipient -- under the recipients and the fee it was a scroll away -- at
    // its own height. With coins chosen its figures take two columns where the
    // column is wide enough, one where it is not. At the height of the unlocked
    // Overview's minimum the Inputs button and the address field show without
    // scrolling. The classic form is the same picture before and after. Also run
    // at QT_SCALE_FACTOR=1.75.
    if (!GUIUtil::fontsLoaded()) QSKIP("Page heights require a font-capable platform; run minimal:enable_fonts");
    RestoreAppearance restore;
    WalletFixture fixture(m_node);
    GUIUtil::setFontFamily(GUIUtil::FontFamily::Roboto);
    GUIUtil::setFontScale(0);
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    // Coins of its own to choose from: the test chain's coinbase key.
    {
        auto spk_man = fixture.wallet->GetOrCreateLegacyScriptPubKeyMan();
        const CBlockIndex* tip = WITH_LOCK(::cs_main, return fixture.chain.m_node.chainman->ActiveChain().Tip());
        LOCK2(fixture.wallet->cs_wallet, spk_man->cs_KeyStore);
        spk_man->AddKeyPubKey(fixture.chain.coinbaseKey, fixture.chain.coinbaseKey.GetPubKey());
        fixture.wallet->SetLastBlockProcessed(tip->nHeight, tip->GetBlockHash());
    }
    {
        WalletRescanReserver reserver(*fixture.wallet);
        reserver.reserve();
        QCOMPARE(fixture.wallet->ScanForWalletTransactions(Params().GetConsensus().hashGenesisBlock, 0, {}, reserver, true).status,
                 CWallet::ScanResult::SUCCESS);
    }
    COutPoint chosen;
    {
        LOCK(fixture.wallet->cs_wallet);
        QVERIFY(!fixture.wallet->mapWallet.empty());
        chosen = COutPoint(fixture.wallet->mapWallet.begin()->first, 0);
    }
    // Made in a classic theme, so Abyss's first pass comes later in its life.
    Theme("Light");
    QWidget overview_host;
    auto* overview = new OverviewPage(&overview_host);
    overview->setClientModel(fixture.client.get());
    overview->setWalletModel(fixture.model.get());
    overview->setStakingStatus(StakingCase("off"));
    QWidget host;
    auto* send = new SendCoinsDialog(false, &host);
    send->setModel(fixture.model.get());
    host.resize(1280, 850); send->setGeometry(0, 0, 1280, 850);
    host.show(); send->show(); Settle();
    QVERIFY(QMetaObject::invokeMethod(send, "coinControlFeatureChanged", Q_ARG(bool, true)));
    send->m_coin_control->Select(chosen);
    QVERIFY(QMetaObject::invokeMethod(send, "coinControlUpdateLabels"));
    Settle();
    auto* control = send->findChild<QFrame*>("frameCoinControl");
    auto* inputs = send->findChild<QPushButton*>("pushButtonCoinControl");
    auto* figures = send->findChild<QWidget*>("widgetCoinControl");
    auto* row = send->findChild<QHBoxLayout*>("horizontalLayoutCoinControl3");
    auto* entry = send->findChild<SendCoinsEntry*>();
    QVERIFY(control && inputs && figures && row && entry);
    auto* pay_to = entry->findChild<QLineEdit*>("payTo");
    QVERIFY(pay_to);
    std::array<QFormLayout*, 4> groups{};
    for (int i = 0; i < 4; ++i) {
        groups[i] = send->findChild<QFormLayout*>(QString("formLayoutCoinControl%1").arg(i + 1));
        QVERIFY(groups[i]);
    }
    QVERIFY(figures->isVisible());
    const auto classic_row = [&] {
        for (int i = 0; i < 4; ++i) {
            if (row->itemAt(i) == nullptr || row->itemAt(i)->layout() != groups[i] || row->stretch(i) != (i == 3 ? 1 : 0)) return false;
        }
        return row->count() == 4;
    };
    QVERIFY(classic_row());
    // Without a focused field: a text cursor blinks.
    const auto classic_picture = [&] {
        if (QWidget* focused = QApplication::focusWidget()) focused->clearFocus();
        Settle();
        return send->grab().toImage();
    };
    const QImage classic = classic_picture();

    Theme("Abyss"); Settle();
    overview_host.resize(1280, 850); overview->setGeometry(0, 0, 1280, 850);
    overview_host.show(); Settle();
    auto* scroll = send->findChild<QScrollArea*>("abyssSendFieldsScroll");
    QVERIFY(scroll && scroll->widget());
    auto* column = qobject_cast<QVBoxLayout*>(scroll->widget()->layout());
    QVERIFY(column);
    QStringList found;
    // First in the column, above the recipient.
    if (column->itemAt(0) == nullptr || column->itemAt(0)->widget() != control) found << "the coin control card is not first in the column";
    // At its own height, however much room the column has.
    host.resize(1280, 1400); send->setGeometry(0, 0, 1280, 1400); Settle();
    if (control->height() != control->sizeHint().height()) {
        found << QString("with room to spare the card is %1 px for %2").arg(control->height()).arg(control->sizeHint().height());
    }
    interfaces::WalletBalances zero{};
    interfaces::WalletBalances large{};
    large.balance = 50'820'975 * COIN + 99 * COIN / 100;
    auto* quantity = send->findChild<QLabel*>("labelCoinControlQuantityText");
    auto* amount = send->findChild<QLabel*>("labelCoinControlAmountText");
    auto* fee = send->findChild<QLabel*>("labelCoinControlFeeText");
    auto* change_box = send->findChild<QWidget*>("checkBoxCoinControlChange");
    auto* change_edit = send->findChild<QWidget*>("lineEditCoinControlChange");
    QVERIFY(quantity && amount && fee && change_box && change_edit);
    for (const bool coins : {false, true}) {
        if (coins) send->m_coin_control->Select(chosen); else send->m_coin_control->UnSelectAll();
        QVERIFY(QMetaObject::invokeMethod(send, "coinControlUpdateLabels"));
        Settle();
        QCOMPARE(figures->isVisible(), coins);
        for (int width : {1280, 1026, 704}) {
            // The smaller of the unlocked Overview's minimums, with and without a balance.
            int height = std::numeric_limits<int>::max();
            for (const interfaces::WalletBalances* balances : {&zero, &large}) {
                overview->setBalance(*balances); Settle();
                overview->setGeometry(0, 0, std::max(width, overview->minimumWidth()), 850); Settle();
                height = std::min(height, overview->minimumSizeHint().height());
            }
            host.resize(width, height); send->setGeometry(0, 0, width, height); Settle();
            scroll->verticalScrollBar()->setValue(0); Settle();
            const QString at = QString("%1 at %2x%3").arg(coins ? "chosen" : "automatic").arg(width).arg(height);
            qInfo().noquote() << "SEND_INPUTS" << at << "columns" << send->m_coin_figure_columns << "card" << control->height()
                              << "recipient at" << OnPage(*send, entry).top() << "address at" << OnPage(*send, pay_to).top()
                              << "viewport" << scroll->viewport()->height() << "DPR" << send->devicePixelRatioF();
            if (scroll->horizontalScrollBar()->maximum() != 0) found << at + ": the column scrolls sideways";
            if (OnPage(*send, control).bottom() >= OnPage(*send, entry).top()) found << at + ": the card is not above the recipient";
            if (inputs->visibleRegion() != QRegion(inputs->rect())) found << at + ": the Inputs button is not in view";
            // With coins chosen the address may scroll in a narrow column; with
            // two columns of figures it must not.
            if ((!coins || send->m_coin_figure_columns == 2) && pay_to->visibleRegion() != QRegion(pay_to->rect())) {
                found << at + ": the address field is not in view";
            }
            if (!coins) continue;
            // Every figure whole inside the card.
            for (QLabel* label : figures->findChildren<QLabel*>()) {
                if (!label->isVisibleTo(send)) continue;
                const QRect inside = OnPage(*send, label);
                if (!OnPage(*send, control).contains(inside) || label->width() < label->minimumSizeHint().width()) {
                    found << QString("%1: %2 is not whole in the card").arg(at, label->objectName());
                }
            }
            const QRect q = OnPage(*send, quantity), a = OnPage(*send, amount), f = OnPage(*send, fee);
            const QRect box = OnPage(*send, change_box), edit = OnPage(*send, change_edit);
            if (send->m_coin_figure_columns == 2) {
                // Amount right of Quantity on its row, Fee under Quantity in its
                // column (each group keeps the form's own margins); the change
                // address box beside its check box.
                if (std::abs(a.top() - q.top()) > 2 || a.left() <= q.right()) found << at + ": Amount is not beside Quantity";
                if (f.top() <= q.bottom() || f.left() >= a.left()) found << at + ": Fee is not under Quantity";
                if (edit.left() <= box.right() || std::abs(edit.center().y() - box.center().y()) > 4) found << at + ": the change address box is not beside its check box";
            } else if (send->m_coin_figure_columns == 1) {
                if (a.top() <= q.bottom() || f.top() <= a.bottom()) found << at + ": the groups are not one under the other";
                if (edit.top() <= box.bottom()) found << at + ": the change address box is not under its check box";
            } else {
                found << at + ": the figures are not arranged";
            }
            if (width == 1280 && send->m_coin_figure_columns != 2) found << at + ": a wide column does not take two columns";
            if (!output.isEmpty() && (width == 1280 || width == 704)) {
                QVERIFY(QDir().mkpath(output));
                QVERIFY(PageImage(*send).save(QDir(output).filePath(QString("Abyss-send-inputs-%1.png").arg(width))));
            }
        }
        if (!coins && !output.isEmpty()) {
            QVERIFY(QDir().mkpath(output));
            QVERIFY(PageImage(*send).save(QDir(output).filePath("Abyss-send-inputs-automatic.png")));
        }
    }
    for (const QString& line : found) qInfo().noquote() << "SEND_INPUTS" << line;
    QCOMPARE(found.join("\n"), QString());

    // Back in the classic theme: the form's own row and the same picture.
    Theme("Light");
    host.resize(1280, 850); send->setGeometry(0, 0, 1280, 850); Settle();
    QVERIFY(classic_row());
    QCOMPARE(send->m_coin_figure_columns, 0);
    const QImage again = classic_picture();
    if (again != classic && again.size() == classic.size()) {
        // Where they differ, and what is drawn there.
        QRect differs;
        for (int y = 0; y < again.height(); ++y) {
            for (int x = 0; x < again.width(); ++x) {
                if (again.pixel(x, y) != classic.pixel(x, y)) differs |= QRect(x, y, 1, 1);
            }
        }
        const qreal dpr = again.devicePixelRatio();
        QWidget* there = send->childAt((differs.center() / dpr));
        qInfo() << "SEND_INPUTS classic picture differs in" << differs << "at" << (there ? there->objectName() : QString("nothing"))
                << (there && there->parentWidget() ? there->parentWidget()->objectName() : QString());
        if (!output.isEmpty()) {
            QVERIFY(QDir().mkpath(output));
            classic.save(QDir(output).filePath("Light-send-inputs-before.png"));
            again.save(QDir(output).filePath("Light-send-inputs-after.png"));
        }
    }
    QCOMPARE(again, classic);
}

void AbyssTests::overviewDiscreetHeader()
{
    // Discreet mode hides the recent transactions, and their card's title row
    // was then given the whole card: the title sat in its middle and the "out of
    // sync" chip ran its full height. In Abyss the row keeps to the top, as
    // with the list shown; the classic themes keep the form's layout.
    RestoreAppearance restore;
    Theme("Abyss");
    WalletFixture fixture(m_node);
    QWidget host;
    auto* page = new OverviewPage(&host);
    page->setClientModel(fixture.client.get());
    page->setWalletModel(fixture.model.get());
    host.resize(1280, 850); page->setGeometry(0, 0, 1280, 850);
    host.show(); Settle();
    page->showOutOfSyncWarning(true); Settle();
    auto* card = page->findChild<QFrame*>("frame_2");
    auto* title = page->findChild<QLabel*>("label_4");
    auto* chip = page->findChild<QLabel*>("labelTransactionsStatus");
    auto* list = page->findChild<QWidget*>("listTransactions");
    auto* layout = page->findChild<QVBoxLayout*>("verticalLayout");
    QVERIFY(card && title && chip && list && layout);
    QVERIFY(chip->isVisible());
    page->setPrivacy(false); Settle();
    const QRect title_shown = OnPage(*page, title);
    const QRect chip_shown = OnPage(*page, chip);
    page->setPrivacy(true); Settle();
    QVERIFY(!list->isVisible());
    const QRect title_hidden = OnPage(*page, title);
    const QRect chip_hidden = OnPage(*page, chip);
    qInfo() << "DISCREET_HEADER card" << OnPage(*page, card) << "title" << title_shown << title_hidden << "chip" << chip_shown << chip_hidden;
    QVERIFY2(std::abs(title_hidden.top() - title_shown.top()) <= 1 && std::abs(title_hidden.height() - title_shown.height()) <= 1,
             "the title moves when the list is hidden");
    QVERIFY2(std::abs(chip_hidden.top() - chip_shown.top()) <= 1 && std::abs(chip_hidden.height() - chip_shown.height()) <= 1,
             "the out-of-sync chip changes when the list is hidden");
    QVERIFY2(title_hidden.top() - OnPage(*page, card).top() < 40, "the title is not at the card's top");
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    if (!output.isEmpty()) {
        QVERIFY(QDir().mkpath(output));
        QVERIFY(PageImage(*page).save(QDir(output).filePath("Abyss-overview-discreet.png")));
    }
    // The classic themes: the form's layout.
    Theme("Light"); Settle();
    QCOMPARE(layout->itemAt(0)->alignment(), Qt::Alignment());
    Theme("Abyss"); Settle();
    QCOMPARE(layout->itemAt(0)->alignment(), Qt::Alignment(Qt::AlignTop));
    page->setPrivacy(false);
}

void AbyssTests::sidebarLogoCentred()
{
    // The wordmark sits in the middle of its gap: as much room above its ink,
    // to the bar's top under the menu, as below it to the next box -- the
    // wallet selector's frame with two wallets, the first page's button with
    // one. It had 6 above and 20 below (28 with two wallets). Measured on what
    // the bar draws. The window is sized again after each wallet: the minimal
    // platform's small screen would otherwise fold the bar under the wordmark.
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    NodeContext& context = *m_node.context();
    auto second = std::make_shared<CWallet>(context.chain.get(), context.coinjoin_loader.get(), "second", CreateMockWalletDatabase());
    AddWallet(second);
    second->LoadWallet();
    second->GetOrCreateLegacyScriptPubKeyMan();
    const auto forget = interfaces::MakeHandler([&] { RemoveWallet(second, std::nullopt); });
    WalletModel second_model(interfaces::MakeWallet(second), *fixture.client);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.resize(1280, 850);
    window.show(); Settle();
    window.addWallet(fixture.model.get()); Settle();
    window.gotoOverviewPage();
    window.resize(1280, 850); Settle();
    auto* bar = window.findChild<QToolBar*>("navigationToolBar");
    QVERIFY(bar);
    auto* logo = bar->findChild<QLabel*>("lblToolbarLogo");
    QVERIFY(logo);
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto gaps = [&](const char* what) {
        const QImage shot = bar->grab().toImage().convertToFormat(QImage::Format_RGB32);
        const qreal dpr = shot.devicePixelRatio();
        if (!output.isEmpty()) {
            QDir().mkpath(output);
            shot.save(QDir(output).filePath(QString("Abyss-sidebar-logo-%1.png").arg(what)));
        }
        // The bar's own colour: its top-left corner is padding.
        const QRgb backdrop = shot.pixel(2, 2);
        const auto drawn = [&](int x, int y) {
            const QRgb p = shot.pixel(x, y);
            return std::abs(qRed(p) - qRed(backdrop)) + std::abs(qGreen(p) - qGreen(backdrop)) + std::abs(qBlue(p) - qBlue(backdrop)) > 24;
        };
        const QRect label(logo->mapTo(bar, QPoint()) * dpr, logo->size() * dpr);
        int top = -1, bottom = -1;
        for (int y = std::max(0, label.top()); y <= std::min(shot.height() - 1, label.bottom()); ++y) {
            for (int x = std::max(0, label.left()); x <= std::min(shot.width() - 1, label.right()); ++x) {
                if (drawn(x, y)) {
                    if (top < 0) top = y;
                    bottom = y;
                    break;
                }
            }
        }
        // The next box: the first row under the ink drawn across the bar's middle.
        int next = -1;
        const int middle = shot.width() / 2;
        for (int y = bottom + 1; y < shot.height() && next < 0; ++y) {
            for (int x = middle - 40; x <= middle + 40; ++x) {
                if (drawn(x, y)) { next = y; break; }
            }
        }
        const qreal above = top / dpr;
        const qreal below = (next - bottom - 1) / dpr;
        qInfo() << "SIDEBAR_LOGO" << what << "ink" << top << bottom << "next" << next << "above" << above << "below" << below << "DPR" << dpr;
        return std::make_tuple(top >= 0 && next > bottom, above, below);
    };
    for (const char* what : {"one", "two"}) {
        if (QString(what) == "two") {
            window.addWallet(&second_model); Settle();
            window.resize(1280, 850); Settle();
        }
        const auto [found, above, below] = gaps(what);
        QVERIFY2(found, qPrintable(QString("%1 wallet(s): the wordmark or the box under it draws nothing").arg(what)));
        QVERIFY2(std::abs(above - below) <= 2,
                 qPrintable(QString("%1 wallet(s): %2 px above the wordmark, %3 px below").arg(what).arg(above).arg(below)));
    }
    window.removeWallet(&second_model); Settle();
}

namespace {
QKeySequence PageKey(int n)
{
#ifdef Q_OS_MAC
    return QKeySequence(QString("Ctrl+%1").arg(n));
#else
    return QKeySequence(QString("Alt+%1").arg(n));
#endif
}
//! What the window does when a QShortcut's key is pressed, without depending
//! on the platform delivering a key to an active window.
void PressShortcut(QShortcut* shortcut)
{
    QShortcutEvent press(shortcut->key(), shortcut->id());
    QCoreApplication::sendEvent(shortcut, &press);
    Settle();
}
} // namespace

void AbyssTests::sidebarMoreGroup()
{
    // Abyss folds CoinJoin, Multisig, Masternodes and Governance under one
    // "More" header right under Transactions. It starts closed, a click opens
    // and closes it, QSettings keeps the choice, a page reached while it is
    // closed opens it, and a folded page keeps its Alt+N. Without CoinJoin its
    // page is neither shown nor numbered. The classic themes have no header.
    RestoreAppearance restore;
    QSettings settings;
    std::map<QString, QVariant> saved;
    for (const char* key : {"fShowMultisigTab", "fShowMasternodesTab", "fShowGovernanceTab", "fSidebarMoreOpen"}) {
        saved.emplace(key, settings.value(key));
    }
    const auto restore_keys = interfaces::MakeHandler([saved] {
        QSettings settings;
        for (const auto& [key, value] : saved) {
            if (value.isValid()) settings.setValue(key, value); else settings.remove(key);
        }
    });
    for (const char* tab : {"fShowMultisigTab", "fShowMasternodesTab", "fShowGovernanceTab"}) settings.setValue(tab, true);
    settings.remove("fSidebarMoreOpen");
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.resize(1280, 850);
    window.show(); Settle();
    window.addWallet(fixture.model.get()); Settle();
    window.gotoOverviewPage();
    window.resize(1280, 850); Settle();
    // CoinJoin's page follows the node's option; the test sets it both ways.
    window.m_coinjoin_tab_enabled = true;
    window.updateMoreGroup(); Settle();

    auto* bar = window.findChild<QToolBar*>("navigationToolBar");
    auto* more = window.findChild<QToolButton*>("abyssMoreButton");
    QVERIFY(bar && more);
    QVERIFY(!more->group()); // Not a page: never the checked one, no Alt+N of its own.
    const QList<QToolButton*> top{window.overviewButton, window.sendCoinsButton, window.receiveCoinsButton, window.historyButton};
    const QList<QToolButton*> pages{window.coinJoinCoinsButton, window.multisigButton, window.masternodeButton, window.governanceButton};
    for (QToolButton* page : pages) QVERIFY(page);
    QVERIFY(window.moreGroupPages() == pages);
    const auto folded = [&window](QToolButton* page) { return window.m_folded_shortcuts.value(page); };
    for (QToolButton* page : pages) QVERIFY(folded(page));
    const auto view_shows = [&window](const char* type) {
        QWidget* current = window.walletFrame->currentWalletView()->currentWidget();
        return current && current->inherits(type);
    };
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto save = [&](const char* name) {
        return output.isEmpty() || (QDir().mkpath(output) && bar->grab().save(QDir(output).filePath(name)));
    };
    const auto arrow = [&] { return more->icon().pixmap(window.windowHandle(), more->iconSize()).toImage(); };

    // Closed at first: the header right under Transactions, its pages hidden;
    // Alt+1 to Alt+4 on the pages in the bar, Alt+5 on through the window.
    QVERIFY(!window.m_more_open);
    QVERIFY(more->isVisible());
    QVERIFY(OnPage(window, more).top() > OnPage(window, window.historyButton).bottom());
    for (int i = 0; i < top.size(); ++i) {
        QVERIFY(top[i]->isVisible());
        QCOMPARE(top[i]->shortcut(), PageKey(i + 1));
    }
    for (int i = 0; i < pages.size(); ++i) {
        QVERIFY2(pages[i]->isHidden(), qPrintable(pages[i]->text()));
        QVERIFY(pages[i]->shortcut().isEmpty());
        QVERIFY(folded(pages[i])->isEnabled());
        QCOMPARE(folded(pages[i])->key(), PageKey(5 + i));
    }
    const QImage closed_arrow = arrow();
    QVERIFY(!closed_arrow.isNull());
    QVERIFY(save("Abyss-sidebar-more-closed.png"));

    // Open: the four pages under the header, in order, with their own Alt+N.
    more->click(); Settle();
    QVERIFY(window.m_more_open);
    QVERIFY(QSettings().contains("fSidebarMoreOpen"));
    QCOMPARE(QSettings().value("fSidebarMoreOpen").toBool(), true);
    QVERIFY2(arrow() != closed_arrow, "the arrow does not say the header is open");
    int above = OnPage(window, more).bottom();
    for (int i = 0; i < pages.size(); ++i) {
        QVERIFY2(pages[i]->isVisible(), qPrintable(pages[i]->text()));
        QVERIFY(OnPage(window, pages[i]).top() > above);
        above = OnPage(window, pages[i]).bottom();
        QCOMPARE(pages[i]->shortcut(), PageKey(5 + i));
        QVERIFY(!folded(pages[i])->isEnabled());
    }
    QVERIFY(save("Abyss-sidebar-more-open.png"));

    // Closed again by a click, and that is remembered too.
    more->click(); Settle();
    QVERIFY(!window.m_more_open);
    QVERIFY(QSettings().contains("fSidebarMoreOpen"));
    QCOMPARE(QSettings().value("fSidebarMoreOpen").toBool(), false);
    for (QToolButton* page : pages) QVERIFY(page->isHidden());
    QCOMPARE(arrow(), closed_arrow);

    // A folded page's Alt+N opens the header and the page.
    PressShortcut(folded(window.masternodeButton));
    QVERIFY(window.m_more_open);
    QVERIFY(window.masternodeButton->isChecked());
    QVERIFY(window.masternodeButton->isVisible());
    QVERIFY(view_shows("MasternodeList"));

    // Closing it on such a page is allowed; the header then says, in bold,
    // that it holds the page on display. Alt+N still opens it, although the
    // page is already the current one.
    more->click(); Settle();
    QVERIFY(!window.m_more_open);
    QVERIFY(window.masternodeButton->isHidden());
    QVERIFY(more->property("currentInside").toBool());
    // GUIUtil sets fonts only once they are loaded, in the weights it is set to.
    if (GUIUtil::fontsLoaded()) QVERIFY(DrawsWeight(more->font(), GUIUtil::getFontWeightBold()));
    QVERIFY(save("Abyss-sidebar-more-current.png"));
    // A theme switch polishes the bar again, which puts back each widget's first
    // font; the header keeps its weight through it. The minimal platform's small
    // screen folds the bar after a switch, so the window is sized again.
    Theme("Light"); Settle();
    Theme("Abyss"); Settle();
    window.resize(1280, 850); Settle();
    QVERIFY(window.masternodeButton->isHidden() && window.masternodeButton->isChecked());
    QVERIFY(more->property("currentInside").toBool());
    if (GUIUtil::fontsLoaded()) QVERIFY(DrawsWeight(more->font(), GUIUtil::getFontWeightBold()));
    PressShortcut(folded(window.masternodeButton));
    QVERIFY(window.m_more_open);
    QVERIFY(window.masternodeButton->isVisible());
    QVERIFY(!more->property("currentInside").toBool());
    if (GUIUtil::fontsLoaded()) QVERIFY(DrawsWeight(more->font(), GUIUtil::getPresentationFontWeightNormal()));

    // A page reached another way -- the slot its sidebar button or menu entry calls -- opens it as well.
    window.gotoOverviewPage(); Settle();
    more->click(); Settle();
    QVERIFY(!window.m_more_open);
    QVERIFY(!more->property("currentInside").toBool());
    window.gotoGovernancePage(); Settle();
    QVERIFY(window.m_more_open);
    QVERIFY(window.governanceButton->isChecked() && window.governanceButton->isVisible());
    QVERIFY(view_shows("GovernanceList"));

    // Astra r1 R1: the current page, folded away by closing the header on it,
    // chosen again from its menu entry (the same slot, the checked page does not
    // change) shows again.
    window.gotoMultisigPage(); Settle();
    more->click(); Settle();
    QVERIFY(!window.m_more_open && window.multisigButton->isHidden());
    QVERIFY(more->property("currentInside").toBool());
    window.gotoMultisigPage(); Settle();
    QVERIFY(window.m_more_open);
    QVERIFY(window.multisigButton->isVisible() && window.multisigButton->isChecked());
    QVERIFY(!more->property("currentInside").toBool());
    QVERIFY(view_shows("MultisigPage"));
    // Astra r1 R1: a page chosen in a classic theme, with the header closed on
    // another page, is not folded away when Abyss comes back.
    window.gotoOverviewPage(); Settle();
    more->click(); Settle();
    QVERIFY(!window.m_more_open);
    Theme("Light"); Settle();
    QVERIFY(window.masternodeButton->isVisible());
    window.masternodeButton->click(); Settle();
    Theme("Abyss"); Settle();
    window.resize(1280, 850); Settle();
    QVERIFY(window.m_more_open);
    QVERIFY(window.masternodeButton->isVisible() && window.masternodeButton->isChecked());
    QVERIFY(!more->property("currentInside").toBool());
    QVERIFY(view_shows("MasternodeList"));
    window.gotoOverviewPage(); Settle();

    // Without CoinJoin its page is neither shown nor numbered, folded or not.
    window.m_coinjoin_tab_enabled = false;
    window.updateMoreGroup(); Settle();
    QVERIFY(window.coinJoinCoinsButton->isHidden());
    for (int i = 1; i < pages.size(); ++i) QCOMPARE(pages[i]->shortcut(), PageKey(4 + i));
    more->click(); Settle();
    QVERIFY(!folded(window.coinJoinCoinsButton)->isEnabled());
    QVERIFY(folded(window.coinJoinCoinsButton)->key().isEmpty());
    for (int i = 1; i < pages.size(); ++i) QCOMPARE(folded(pages[i])->key(), PageKey(4 + i));
    window.m_coinjoin_tab_enabled = true;
    window.updateMoreGroup(); Settle();
    QCOMPARE(folded(window.coinJoinCoinsButton)->key(), PageKey(5));

    // The classic themes: no header, every page in the bar, numbered in order,
    // whatever the header's state.
    for (const char* classic : {"Light", "Dark", "Traditional"}) {
        Theme(classic); Settle();
        QVERIFY2(more->isHidden(), classic);
        int n = 1;
        for (QToolButton* page : top + pages) {
            QVERIFY2(page->isVisible(), qPrintable(QString("%1: %2").arg(classic, page->text())));
            QCOMPARE(page->shortcut(), PageKey(n++));
        }
        for (QToolButton* page : pages) QVERIFY(!folded(page)->isEnabled());
    }
    Theme("Abyss"); Settle();
    window.resize(1280, 850); Settle();
    QVERIFY(more->isVisible());
    QVERIFY(!window.m_more_open);
    for (QToolButton* page : pages) QVERIFY(page->isHidden());

    // The choice outlives the window. With no page to fold there is no header.
    more->click(); Settle();
    for (const char* tab : {"fShowMultisigTab", "fShowMasternodesTab", "fShowGovernanceTab"}) QSettings().setValue(tab, false);
    {
        BitcoinGUI reopened(m_node, style.get());
        QVERIFY(reopened.m_more_open);
        QVERIFY(reopened.moreGroupPages() == QList<QToolButton*>{reopened.coinJoinCoinsButton});
        QVERIFY(reopened.moreToolbarAction->isVisible());
        reopened.m_coinjoin_tab_enabled = false;
        reopened.updateMoreGroup();
        QVERIFY(!reopened.moreToolbarAction->isVisible());
    }
}

void AbyssTests::sidebarMoreWalletGate()
{
    // Astra r2 R3: a page that needs a wallet (Multisig; CoinJoin, which needs
    // CoinJoin on as well) stays disabled without one, however it comes into
    // view -- the More header opening, a classic theme -- and its folded
    // shortcut does not fire, as a disabled button's own does not. Showing a
    // hidden toolbar action enables it, and its button, unless the action was
    // disabled itself. Masternodes and Governance need no wallet. Checked
    // before the first wallet, with it (the positive control), and after the
    // last one is closed.
    RestoreAppearance restore;
    QSettings settings;
    std::map<QString, QVariant> saved;
    for (const char* key : {"fShowMultisigTab", "fShowMasternodesTab", "fShowGovernanceTab", "fSidebarMoreOpen"}) {
        saved.emplace(key, settings.value(key));
    }
    const auto restore_keys = interfaces::MakeHandler([saved] {
        QSettings settings;
        for (const auto& [key, value] : saved) {
            if (value.isValid()) settings.setValue(key, value); else settings.remove(key);
        }
    });
    for (const char* tab : {"fShowMultisigTab", "fShowMasternodesTab", "fShowGovernanceTab"}) settings.setValue(tab, true);
    settings.remove("fSidebarMoreOpen");
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.resize(1280, 850);
    window.show(); Settle();
    window.resize(1280, 850); Settle();
    // CoinJoin through the node's own option, as the Options dialog sets it.
    interfaces::CoinJoin::Options& coinjoin_option = fixture.client->coinJoinOptions();
    const bool coinjoin_was = coinjoin_option.isEnabled();
    const auto restore_coinjoin = interfaces::MakeHandler([&coinjoin_option, coinjoin_was] { coinjoin_option.setEnabled(coinjoin_was); });
    const auto set_coinjoin = [&](bool on) {
        coinjoin_option.setEnabled(on);
        window.updateCoinJoinVisibility(); Settle();
        QCOMPARE(window.m_coinjoin_tab_enabled, on);
    };
    set_coinjoin(true);

    auto* more = window.findChild<QToolButton*>("abyssMoreButton");
    QVERIFY(more);
    QToolButton* multisig = window.multisigButton;
    QToolButton* coinjoin = window.coinJoinCoinsButton;
    QVERIFY(multisig && coinjoin && window.masternodeButton && window.governanceButton);
    const auto folded = [&window](QToolButton* page) { return window.m_folded_shortcuts.value(page); };
    // What a wallet decides, page by page; the rest of the bar as the base has it.
    const auto gate = [&](bool wallet, const QString& when) {
        QVERIFY2(multisig->isEnabled() == wallet, qPrintable(when + ": Multisig"));
        QVERIFY2(coinjoin->isEnabled() == wallet, qPrintable(when + ": CoinJoin"));
        QVERIFY2(window.masternodeButton->isEnabled(), qPrintable(when + ": Masternodes"));
        QVERIFY2(window.governanceButton->isEnabled(), qPrintable(when + ": Governance"));
        QVERIFY2(window.sendCoinsButton->isEnabled() == wallet, qPrintable(when + ": Send"));
    };
    // The folded shortcuts, with the header closed: numbered as ever, live only where the page is usable.
    const auto folded_live = [&](bool wallet, const QString& when) {
        QVERIFY2(!window.m_more_open && multisig->isHidden(), qPrintable(when));
        QVERIFY2(!folded(multisig)->key().isEmpty(), qPrintable(when + ": Multisig keeps its number"));
        QVERIFY2(folded(multisig)->isEnabled() == wallet, qPrintable(when + ": Multisig's folded shortcut"));
        QVERIFY2(folded(coinjoin)->isEnabled() == wallet, qPrintable(when + ": CoinJoin's folded shortcut"));
        QVERIFY2(folded(window.masternodeButton)->isEnabled(), qPrintable(when + ": Masternodes' folded shortcut"));
        QVERIFY2(folded(window.governanceButton)->isEnabled(), qPrintable(when + ": Governance's folded shortcut"));
    };

    // Before the first wallet: the header opens over disabled wallet pages,
    // in Abyss and in a classic theme, and closes again with dead shortcuts.
    QVERIFY(!window.m_wallet_actions_enabled);
    folded_live(false, "no wallet, closed");
    more->click(); Settle();
    QVERIFY(window.m_more_open && multisig->isVisible() && coinjoin->isVisible());
    gate(false, "no wallet, header opened");
    more->click(); Settle();
    folded_live(false, "no wallet, closed again");
    Theme("Light"); Settle();
    QVERIFY(multisig->isVisible());
    gate(false, "no wallet, Light");
    Theme("Abyss"); Settle();
    window.resize(1280, 850); Settle();
    folded_live(false, "no wallet, back in Abyss");
    more->click(); Settle();
    gate(false, "no wallet, opened after a theme switch");
    more->click(); Settle();

    // The positive control: with a wallet, the same ways bring the pages
    // enabled. Astra r3 R5: the first wallet loads with CoinJoin off, and
    // CoinJoin turned on afterwards brings its page enabled too.
    set_coinjoin(false);
    window.addWallet(fixture.model.get()); Settle();
    window.resize(1280, 850); Settle();
    QVERIFY(window.m_wallet_actions_enabled);
    QVERIFY(!coinjoin->isEnabled());
    QVERIFY(!folded(coinjoin)->isEnabled() && folded(coinjoin)->key().isEmpty());
    set_coinjoin(true);
    folded_live(true, "a wallet, CoinJoin turned on, closed");
    more->click(); Settle();
    gate(true, "a wallet, header opened");
    more->click(); Settle();
    Theme("Light"); Settle();
    gate(true, "a wallet, Light");
    Theme("Abyss"); Settle();
    window.resize(1280, 850); Settle();
    folded_live(true, "a wallet, back in Abyss");

    // The last wallet closed: disabled again, through every way into view.
    window.removeWallet(fixture.model.get()); Settle();
    window.resize(1280, 850); Settle();
    QVERIFY(!window.m_wallet_actions_enabled);
    folded_live(false, "last wallet closed");
    more->click(); Settle();
    gate(false, "last wallet closed, header opened");
    more->click(); Settle();
    Theme("Light"); Settle();
    gate(false, "last wallet closed, Light");
    Theme("Abyss"); Settle();
}

void AbyssTests::quickButtonsCompact()
{
    // In Abyss the four quick buttons (options, discreet mode, padlock,
    // console) stay small and show only their icon: pointed at, reached with
    // Tab or with the wallet locked, none of them grows, moves or writes its
    // name beside the icon, and the row keeps its size. What a button does is
    // in its tooltip. The row stays inside the window and clear of the menus
    // at the narrowest width; a classic theme takes the padlock back into the
    // wallet selector, without a name, as before.
    const bool high_dpi = QCoreApplication::testAttribute(Qt::AA_UseHighDpiPixmaps);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    const auto restore_dpi = interfaces::MakeHandler([high_dpi] { QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps, high_dpi); });
    if (!GUIUtil::fontsLoaded()) QSKIP("Quick-button widths require minimal:enable_fonts or a native platform");
    RestoreAppearance restore;
    const QString app_name = QCoreApplication::applicationName();
    std::unique_ptr<const NetworkStyle> style(NetworkStyle::instantiate(Params().NetworkIDString()));
    QCoreApplication::setApplicationName(app_name);
    QVERIFY(style);
    Theme("Abyss");
    WalletFixture fixture(m_node);
    BitcoinGUI window(m_node, style.get());
    interfaces::BlockAndHeaderTipInfo tip{};
    window.setClientModel(fixture.client.get(), &tip);
    const auto detach = interfaces::MakeHandler([&window] { window.setClientModel(nullptr); });
    window.resize(1280, 850);
    window.show(); Settle();
    auto* row = window.findChild<QWidget*>("abyssQuickControls");
    auto* lock = window.findChild<QToolButton*>("walletLockButton");
    auto* selector = window.findChild<QWidget*>("walletSelector");
    QVERIFY(row && lock && selector);
    QMenuBar* menus = window.menuBar();
    // The pointer over a button, as Qt marks it: under the mouse (what the
    // stylesheet's :hover reads) and told so with Enter; and off it again.
    const auto point = [](QToolButton* button, bool on) {
        button->setAttribute(Qt::WA_UnderMouse, on);
        QEvent event(on ? QEvent::Enter : QEvent::Leave);
        QCoreApplication::sendEvent(button, &event);
        button->update();
        Settle();
    };
    const auto focus = [](QWidget* widget, QEvent::Type type, Qt::FocusReason reason) {
        QFocusEvent event(type, reason);
        QCoreApplication::sendEvent(widget, &event);
        Settle();
    };
    const QString output = qEnvironmentVariable("DEFCON_QT_SCREENSHOTS");
    const auto save = [&](const QString& name) {
        const QRect top(0, 0, window.width(), OnPage(window, row).bottom() + 6);
        return output.isEmpty() || (QDir().mkpath(output) && window.grab(top).save(QDir(output).filePath(name + ".png")));
    };
    // The row inside the window, clear of the menus, every button whole: as wide
    // as it asks to be, or as its stylesheet cap allows (40 px).
    const auto fits = [&](const QString& what) {
        const QRect place = OnPage(window, row);
        QVERIFY2(place.left() >= 0 && place.right() < window.width(), qPrintable(what));
        if (!window.abyssQuickControlsBar) {
            for (QAction* action : menus->actions()) {
                if (action->isVisible()) QVERIFY2(!row->geometry().intersects(menus->actionGeometry(action)), qPrintable(what));
            }
            QWidget* left = menus->cornerWidget(Qt::TopLeftCorner);
            if (left && left->isVisible()) QVERIFY2(!row->geometry().intersects(left->geometry()), qPrintable(what));
        }
        for (QToolButton* button : row->findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (!button->isVisible()) continue;
            QVERIFY2(row->rect().contains(button->geometry()), qPrintable(what + ": " + button->objectName()));
            const int whole = std::min(button->sizeHint().width(), button->maximumWidth());
            QVERIFY2(button->width() >= whole,
                     qPrintable(QString("%1: %2 squeezed to %3 of %4").arg(what, button->objectName()).arg(button->width()).arg(whole)));
        }
    };

    // A button small, icon-only and nameless, exactly where it was, and the row
    // asking for the size it asked for before.
    const auto compact = [&](QToolButton* button, const QRect& place, const QSize& row_hint, const QString& what) {
        const QString who = what + ": " + button->objectName();
        QVERIFY2(button->text().isEmpty(), qPrintable(who + " says \"" + button->text() + "\""));
        QVERIFY2(button->toolButtonStyle() == Qt::ToolButtonIconOnly, qPrintable(who + " is not icon-only"));
        QVERIFY2(button->width() <= 44, qPrintable(QString("%1 is %2 px wide").arg(who).arg(button->width())));
        QVERIFY2(OnPage(window, button) == place, qPrintable(who + " moved or changed size"));
        QVERIFY2(row->sizeHint() == row_hint, qPrintable(what + ": the row asks for another size"));
    };
    // Back in Abyss from a classic theme. On a desktop screen the window keeps
    // its size, and the row must already sit right for all four buttons, the
    // padlock back in it. The minimal platform's 240x320 screen holds the
    // window to it on a theme switch (updateWidth); there the window gets its
    // size back first.
    const auto after_switch = [&](const QString& what) {
        qInfo() << "AFTER_SWITCH" << what << "window" << window.size() << "row" << row->geometry() << "hint" << row->sizeHint()
                << "bar" << menus->size();
        if (window.width() == 1280) fits(what + ", as the switch left it");
        window.resize(1280, 850); Settle();
        fits(what);
    };

    // Without a wallet the padlock is in the row, disabled, and pointing at it
    // changes nothing.
    QCOMPARE(lock->parentWidget(), row);
    QVERIFY(lock->isVisible() && !lock->isEnabled());
    {
        const QRect place = OnPage(window, lock);
        const QSize hint = row->sizeHint();
        compact(lock, place, hint, "no wallet");
        point(lock, true);
        compact(lock, place, hint, "no wallet, pointed at");
        point(lock, false);
        compact(lock, place, hint, "no wallet, left");
        // A classic theme hides the padlock while there is no wallet; back in
        // Abyss it joins the row, shown, after the row was placed in the corner.
        Theme("Light"); Settle();
        Theme("Abyss"); Settle();
        QCOMPARE(lock->parentWidget(), row);
        after_switch("no wallet, back in Abyss");
        // Where the bar puts the row in a window given its size back is the
        // bar's business; the padlock keeps its size and stays compact.
        QCOMPARE(OnPage(window, lock).size(), place.size());
        compact(lock, OnPage(window, lock), hint, "no wallet, back in Abyss");
        if (QTest::currentTestFailed()) return;
    }
    window.addWallet(fixture.model.get()); Settle();
    window.resize(1280, 850); Settle();

    // What each button does stays in its tooltip, as before.
    const std::vector<std::pair<const char*, QString>> tips{
        {"abyssOptionsButton", window.findChild<QAction*>("optionsAction")->statusTip()},
        {"abyssPrivacyButton", window.findChild<QAction*>("m_mask_values_action")->statusTip()},
        {"walletLockButton", BitcoinGUI::tr("Wallet is <b>unencrypted</b>. Click to encrypt it.")},
        {"abyssConsoleButton", window.findChild<QAction*>("openRPCConsoleAction")->statusTip()}};
    QList<QToolButton*> buttons;
    for (const auto& [object, tip] : tips) {
        auto* button = row->findChild<QToolButton*>(object);
        QVERIFY2(button && button->isVisible(), object);
        QVERIFY2(!tip.isEmpty(), object);
        QCOMPARE(button->toolTip(), tip);
        buttons << button;
    }
    const auto places = [&] {
        std::map<QToolButton*, QRect> where;
        for (QToolButton* button : buttons) where[button] = OnPage(window, button);
        return where;
    };
    const auto all_compact = [&](const std::map<QToolButton*, QRect>& where, const QSize& row_hint, const QString& what) {
        for (QToolButton* button : buttons) compact(button, where.at(button), row_hint, what);
        fits(what);
    };

    // Pointed at, one after the other, at the usual and the narrowest width.
    for (int width : {1280, 958}) {
        window.resize(width, 850); Settle();
        const auto rest = places();
        const QSize hint = row->sizeHint();
        all_compact(rest, hint, QString("at rest, %1 px").arg(width));
        for (QToolButton* button : buttons) {
            const QString what = QString("%1 pointed at, %2 px").arg(button->objectName()).arg(width);
            point(button, true);
            all_compact(rest, hint, what);
            if (width == 1280) QVERIFY(save(QString("Abyss-quick-pointed-%1").arg(button->objectName())));
            point(button, false);
            all_compact(rest, hint, what + ", left");
            if (QTest::currentTestFailed()) return;
        }
    }
    window.resize(1280, 850); Settle();
    const auto rest = places();
    const QSize hint = row->sizeHint();

    // Reached with Tab or Shift+Tab, or focused by a click, and pointed at then.
    for (QToolButton* button : buttons) {
        for (Qt::FocusReason reason : {Qt::TabFocusReason, Qt::BacktabFocusReason, Qt::MouseFocusReason}) {
            const QString what = QString("%1 focused (reason %2)").arg(button->objectName()).arg(static_cast<int>(reason));
            focus(button, QEvent::FocusIn, reason);
            all_compact(rest, hint, what);
            point(button, true);
            all_compact(rest, hint, what + ", pointed at");
            point(button, false);
            focus(button, QEvent::FocusOut, reason);
            all_compact(rest, hint, what + ", left");
            if (QTest::currentTestFailed()) return;
        }
    }

    // Locked, unlocked, unlocked for mixing and staking: the padlock changes its
    // icon and its tooltip, nothing else, pointed at or not.
    for (int status : {int(WalletModel::Locked), int(WalletModel::Unlocked), int(WalletModel::UnlockedForMixingOnly)}) {
        window.setEncryptionStatus(status); Settle();
        const QString what = QString("encryption status %1").arg(status);
        all_compact(rest, hint, what);
        point(lock, true);
        all_compact(rest, hint, what + ", padlock pointed at");
        point(lock, false);
        all_compact(rest, hint, what + ", padlock left");
        if (QTest::currentTestFailed()) return;
    }
    window.setEncryptionStatus(WalletModel::Locked); Settle();
    QCOMPARE(lock->toolTip(), BitcoinGUI::tr("Wallet is <b>locked</b>. Click to unlock it."));
    QVERIFY(save("Abyss-quick-locked"));
    window.resize(958, 850); Settle();
    {
        const auto narrow = places();
        QCOMPARE(row->sizeHint(), hint);
        all_compact(narrow, hint, "locked, 958 px");
        point(lock, true);
        all_compact(narrow, hint, "locked, 958 px, padlock pointed at");
        QVERIFY(save("Abyss-quick-locked-958"));
        point(lock, false);
        if (QTest::currentTestFailed()) return;
    }
    window.resize(1280, 850); Settle();

    // A classic theme takes the padlock back into the wallet selector, icon-only
    // and without a name, even while the wallet is locked. A theme switch reads
    // the fixture's real, unencrypted state again, so it is locked once more.
    for (const char* classic : {"Light", "Dark", "Traditional"}) {
        Theme(classic); Settle();
        window.setEncryptionStatus(WalletModel::Locked); Settle();
        QCOMPARE(lock->parentWidget(), selector);
        QVERIFY2(lock->text().isEmpty(), classic);
        QCOMPARE(lock->toolButtonStyle(), Qt::ToolButtonIconOnly);
        point(lock, true);
        QVERIFY2(lock->text().isEmpty(), classic);
        QCOMPARE(lock->toolButtonStyle(), Qt::ToolButtonIconOnly);
        point(lock, false);
    }
    Theme("Abyss"); Settle();
    QCOMPARE(lock->parentWidget(), row);
    after_switch("back in Abyss");
    window.setEncryptionStatus(WalletModel::Locked); Settle();
    const auto again = places();
    for (QToolButton* button : buttons) QCOMPARE(again.at(button).size(), rest.at(button).size());
    all_compact(again, hint, "locked, back in Abyss");
    point(lock, true);
    all_compact(again, hint, "locked, back in Abyss, padlock pointed at");
    point(lock, false);
    window.setEncryptionStatus(fixture.model->getEncryptionStatus()); Settle();
    all_compact(again, hint, "back in Abyss");
}
