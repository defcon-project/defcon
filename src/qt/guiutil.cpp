// Copyright (c) 2011-2020 The Bitcoin Core developers
// Copyright (c) 2014-2024 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/guiutil.h>
#include <qt/winframetheme.h>

#include <qt/appearancewidget.h>
#include <qt/bitcoinaddressvalidator.h>
#include <qt/bitcoingui.h>
#include <qt/bitcoinunits.h>
#include <qt/optionsdialog.h>
#include <qt/qvalidatedlineedit.h>
#include <qt/sendcoinsrecipient.h>

#include <base58.h>
#include <chainparams.h>
#include <fs.h>
#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <key_io.h>
#include <policy/policy.h>
#include <primitives/transaction.h>
#include <protocol.h>
#include <script/script.h>
#include <script/standard.h>
#include <util/system.h>
#include <util/time.h>

#include <atomic>
#include <cmath>
#include <limits>

#ifdef WIN32
#include <io.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDoubleValidator>
#include <QFile>
#include <QFileDialog>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <optional>

#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QIcon>
#include <QImage>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLatin1String>
#include <QLineEdit>
#include <QList>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPixmapCache>
#include <QPlainTextEdit>
#include <QPluginLoader>
#include <QPointer>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QScreen>
#include <QSettings>
#include <QVBoxLayout>
#include <QShortcut>
#include <QSize>
#include <QString>
#include <QTextDocument> // for Qt::mightBeRichText
#include <QThread>
#include <QTimer>
#include <QToolTip>
#include <QUrlQuery>
#include <QtGlobal>
#include <QWindow>

#include <algorithm>
#include <chrono>
#include <exception>
#include <fstream>
#include <string>
#include <vector>

#if defined(Q_OS_MAC)

#include <QProcess>

void ForceActivation();
#endif

using namespace std::chrono_literals;

namespace GUIUtil {

static RecursiveMutex cs_css;
// The default stylesheet directory
static const QString defaultStylesheetDirectory = ":css";
// The actual stylesheet directory
static QString stylesheetDirectory = defaultStylesheetDirectory;
// The theme whose built-in stylesheet the application wears, empty before the
// first one and with the user's own. The stored theme can be another one: the
// window of -version has no stylesheet, and a second wallet shares the setting.
static QString wornTheme;
// The name of the traditional theme
static const QString traditionalTheme = "Traditional";
// The theme to set by default if settings are missing or incorrect. The first
// start stores the theme, chosen or not, so a wallet that has been started
// before keeps the one it had when this changes.
static const QString defaultTheme = "Abyss";
// Names of the built-in and modern DeFCoN themes
static const QString darkTheme = "Dark";
static const QString defconDarkTheme = "Abyss";
static const QString lightTheme = "Light";
// Themes that no longer exist, and the surviving theme each stored selection
// resolves to. A name here is accepted on read and rewritten once, so removing
// a theme never resets a user's appearance to the default -- that regression
// already happened once with the theme setting and must not come back.
//
// Each removed theme maps to its own kind rather than to the default: the dark
// ones to Abyss and the light one to Light, so nobody who had chosen a dark
// wallet is handed a white one on the next start.
static const std::map<QString, QString> mapLegacyThemeNames{
    {"DeFCon Dark", defconDarkTheme},
    {"DeFCon Galaxy", defconDarkTheme},
    {"DeFCon Light", lightTheme},
    {"Nebula", defconDarkTheme},
    {"Arctic", lightTheme},
};
// The theme to set as a base one for non-traditional themes
static const QString generalTheme = "general";
// Mapping theme => css file
static const std::map<QString, QString> mapThemeToStyle{
    {generalTheme, "general.css"},
    {darkTheme, "dark.css"},
    {defconDarkTheme, "defcon-dark.css"},
    {lightTheme, "light.css"},
    {"Traditional", "traditional.css"},
};

/** loadFonts stores the SystemDefault font in osDefaultFont to be able to reference it later again */
static std::unique_ptr<QFont> osDefaultFont;
/** Font related default values. */
static const FontFamily defaultFontFamily = FontFamily::SystemDefault;
static const int defaultFontSize = 12;
static const double fontScaleSteps = 0.01;
#ifdef Q_OS_MAC
static const QFont::Weight defaultFontWeightNormal = QFont::ExtraLight;
static const QFont::Weight defaultFontWeightBold = QFont::Medium;
static const int defaultFontScale = 0;
#else
static const QFont::Weight defaultFontWeightNormal = QFont::Light;
static const QFont::Weight defaultFontWeightBold = QFont::Medium;
static const int defaultFontScale = 0;
#endif

/** Font related variables. */
// Application font family. May be overwritten by -font-family.
static FontFamily fontFamily = defaultFontFamily;
static bool fontFamilyExplicit{false};
// Whether the normal weight was chosen (in the Appearance settings or with -font-weight-normal); see
// getPresentationFontWeightNormal.
static bool fontWeightNormalExplicit{false};
// The normal weight the application font was last set from: setApplicationFont takes the weight held, at the points it
// always did (the fonts loading, a family, a theme). See setFontWeightNormal.
static QFont::Weight applicationFontWeightNormal{defaultFontWeightNormal};
// Application font scale value. May be overwritten by -font-scale.
static int fontScale = defaultFontScale;
// Contains the weight settings separated for all available fonts
static std::map<FontFamily, std::pair<QFont::Weight, QFont::Weight>> mapDefaultWeights;
static std::map<FontFamily, std::pair<QFont::Weight, QFont::Weight>> mapWeights;
// Contains all widgets and its font attributes (weight, italic, size) with font changes due to GUIUtil::setFont
static std::map<QPointer<QWidget>, std::tuple<FontWeight, bool, int, bool>> mapFontUpdates;
// Contains a list of supported font weights for all members of GUIUtil::FontFamily
static std::map<FontFamily, std::vector<QFont::Weight>> mapSupportedWeights;

#ifdef Q_OS_MAC
// Contains all widgets where the macOS focus rect has been disabled.
static std::set<QWidget*> setRectsDisabled;
#endif

static const std::map<ThemedColor, QColor> themedColors = {
    { ThemedColor::DEFAULT, QColor(85, 85, 85) },
    { ThemedColor::UNCONFIRMED, QColor(128, 128, 128) },
    { ThemedColor::BLUE, QColor(0, 141, 228) },
    { ThemedColor::ORANGE, QColor(199, 147, 4) },
    { ThemedColor::RED, QColor(168, 72, 50) },
    { ThemedColor::GREEN, QColor(94, 140, 65) },
    { ThemedColor::BAREADDRESS, QColor(140, 140, 140) },
    { ThemedColor::TX_STATUS_OPENUNTILDATE, QColor(64, 64, 255) },
    { ThemedColor::BACKGROUND_WIDGET, QColor(234, 234, 236) },
    { ThemedColor::BORDER_WIDGET, QColor(220, 220, 220) },
    { ThemedColor::BACKGROUND_NETSTATS, QColor(210, 210, 210, 230) },
    { ThemedColor::BORDER_NETSTATS, QColor(180, 180, 180) },
    { ThemedColor::QR_PIXEL, QColor(85, 85, 85) },
    { ThemedColor::ICON_ALTERNATIVE_COLOR, QColor(167, 167, 167) },
};

static const std::map<ThemedColor, QColor> themedDarkColors = {
    { ThemedColor::DEFAULT, QColor(199, 199, 199) },
    { ThemedColor::UNCONFIRMED, QColor(170, 170, 170) },
    { ThemedColor::BLUE, QColor(0, 141, 228) },
    { ThemedColor::ORANGE, QColor(199, 147, 4) },
    { ThemedColor::RED, QColor(168, 72, 50) },
    { ThemedColor::GREEN, QColor(94, 140, 65) },
    { ThemedColor::BAREADDRESS, QColor(140, 140, 140) },
    { ThemedColor::TX_STATUS_OPENUNTILDATE, QColor(64, 64, 255) },
    { ThemedColor::BACKGROUND_WIDGET, QColor(45, 45, 46) },
    { ThemedColor::BORDER_WIDGET, QColor(74, 74, 75) },
    { ThemedColor::BACKGROUND_NETSTATS, QColor(45, 45, 46, 230) },
    { ThemedColor::BORDER_NETSTATS, QColor(74, 74, 75) },
    { ThemedColor::QR_PIXEL, QColor(199, 199, 199) },
    { ThemedColor::ICON_ALTERNATIVE_COLOR, QColor(74, 74, 75) },
};

static const std::map<ThemedColor, QColor> themedDefconDarkColors = {
    { ThemedColor::DEFAULT, QColor(230, 237, 247) },
    { ThemedColor::UNCONFIRMED, QColor(126, 145, 168) },
    { ThemedColor::BLUE, QColor(18, 151, 255) },
    { ThemedColor::ORANGE, QColor(245, 180, 45) },
    { ThemedColor::RED, QColor(239, 83, 80) },
    { ThemedColor::GREEN, QColor(126, 211, 33) },
    { ThemedColor::BAREADDRESS, QColor(126, 145, 168) },
    { ThemedColor::TX_STATUS_OPENUNTILDATE, QColor(18, 151, 255) },
    { ThemedColor::BACKGROUND_WIDGET, QColor(11, 23, 39) },
    { ThemedColor::BORDER_WIDGET, QColor(32, 52, 76) },
    { ThemedColor::BACKGROUND_NETSTATS, QColor(11, 23, 39, 235) },
    { ThemedColor::BORDER_NETSTATS, QColor(32, 52, 76) },
    { ThemedColor::QR_PIXEL, QColor(230, 237, 247) },
    { ThemedColor::ICON_ALTERNATIVE_COLOR, QColor(72, 94, 121) },
};

static const std::map<ThemedStyle, QString> themedStyles = {
    { ThemedStyle::TS_INVALID, "background:#a84832;" },
    { ThemedStyle::TS_ERROR, "color:#a84832;" },
    { ThemedStyle::TS_WARNING, "color:#999900;" },
    { ThemedStyle::TS_SUCCESS, "color:#5e8c41;" },
    { ThemedStyle::TS_COMMAND, "color:#008de4;" },
    { ThemedStyle::TS_PRIMARY, "color:#333;" },
    { ThemedStyle::TS_SECONDARY, "color:#444;" },
};

static const std::map<ThemedStyle, QString> themedDarkStyles = {
    { ThemedStyle::TS_INVALID, "background:#a84832;" },
    { ThemedStyle::TS_ERROR, "color:#a84832;" },
    { ThemedStyle::TS_WARNING, "color:#999900;" },
    { ThemedStyle::TS_SUCCESS, "color:#5e8c41;" },
    { ThemedStyle::TS_COMMAND, "color:#00599a;" },
    { ThemedStyle::TS_PRIMARY, "color:#c7c7c7;" },
    { ThemedStyle::TS_SECONDARY, "color:#aaa;" },
};

static const std::map<ThemedStyle, QString> themedDefconDarkStyles = {
    { ThemedStyle::TS_INVALID, "background:#ef5350;" },
    { ThemedStyle::TS_ERROR, "color:#ef5350;" },
    { ThemedStyle::TS_WARNING, "color:#f5b42d;" },
    { ThemedStyle::TS_SUCCESS, "color:#7ed321;" },
    { ThemedStyle::TS_COMMAND, "color:#1297ff;" },
    { ThemedStyle::TS_PRIMARY, "color:#e6edf7;" },
    { ThemedStyle::TS_SECONDARY, "color:#7e91a8;" },
};

QColor getThemedQColor(ThemedColor color)
{
    const QString theme = getActiveTheme();
    if (theme == defconDarkTheme) {
        return themedDefconDarkColors.at(color);
    }
    return theme == darkTheme ? themedDarkColors.at(color) : themedColors.at(color);
}

QString getThemedStyleQString(ThemedStyle style)
{
    const QString theme = getActiveTheme();
    if (theme == defconDarkTheme) {
        return themedDefconDarkStyles.at(style);
    }
    return theme == darkTheme ? themedDarkStyles.at(style) : themedStyles.at(style);
}

QString getLinkStyleQString(const QString& written)
{
    return wornTheme == darkTheme ? QStringLiteral("color:#3da5f4;") : written;
}

namespace {
//! Keeps the text a label was given and writes it anew, with the link style of the moment, when the style changes.
class LinkStyleFilter : public QObject
{
public:
    LinkStyleFilter(QLabel* label, const QString& written)
        : QObject(label), m_label(label), m_html(label->text()), m_written(written)
    {
        setObjectName("linkStyleFilter");
        label->installEventFilter(this);
        restyle();
    }
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::StyleChange) restyle();
        return QObject::eventFilter(watched, event);
    }

private:
    void restyle()
    {
        const QString attribute = QStringLiteral("style=\"%1\"");
        m_label->setText(QString(m_html).replace(attribute.arg(m_written), attribute.arg(getLinkStyleQString(m_written))));
    }

    QLabel* const m_label;
    const QString m_html;
    const QString m_written;
};
} // namespace

void setLinkStyle(QLabel* label, const QString& written)
{
    delete label->findChild<QObject*>("linkStyleFilter", Qt::FindDirectChildrenOnly); // that of an earlier text
    new LinkStyleFilter(label, written);
}

QIcon getIcon(const QString& strIcon, const ThemedColor color, const ThemedColor colorAlternative, const QString& strIconPath)
{
    QColor qcolor = getThemedQColor(color);
    QColor qcolorAlternative = getThemedQColor(colorAlternative);
    // A list asks for the icon of a row whenever it paints that, and the one of a confirmed transaction has 380 times 380 pixels. So a recoloured one is kept, by its
    // colours, which another theme does not share.
    const QString path{strIconPath + strIcon};
    const QString key{QStringLiteral("themed-icon/%1/%2/%3/%4").arg(path, qcolor.name(), qcolorAlternative.name(), QString::number(qApp->devicePixelRatio(), 'g', 17))};
    QPixmap kept;
    if (QPixmapCache::find(key, &kept)) return QIcon(kept);
    QIcon icon(path);
    const QList<QSize> sizes{icon.availableSizes()};
    QIcon themedIcon;
    for (const QSize& size : sizes) {
        QImage image(icon.pixmap(size).toImage());
        image = image.convertToFormat(QImage::Format_ARGB32);
        for (int x = 0; x < image.width(); ++x) {
            for (int y = 0; y < image.height(); ++y) {
                const QRgb rgb = image.pixel(x, y);
                QColor* pColor;
                if ((rgb & RGB_MASK) < RGB_HALF) {
                    pColor = &qcolor;
                } else {
                    pColor = &qcolorAlternative;
                }
                image.setPixel(x, y, qRgba(pColor->red(), pColor->green(), pColor->blue(), qAlpha(rgb)));
            }
        }
        kept = QPixmap::fromImage(image);
        themedIcon.addPixmap(kept);
    }
    if (sizes.size() == 1) QPixmapCache::insert(key, kept); // one with several sizes is more than a pixmap
    return themedIcon;
}

QIcon getIcon(const QString& strIcon, const ThemedColor color, const QString& strIconPath)
{
    return getIcon(strIcon, color, ThemedColor::ICON_ALTERNATIVE_COLOR, strIconPath);
}

QWidget* createPageHeader(QWidget* parent, const QString& title, const QString& subtitle, QWidget* action)
{
    auto* header = new QWidget(parent);
    header->setObjectName("abyssPageHeader");
    auto* row = new QHBoxLayout(header);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(12);
    auto* text = new QVBoxLayout;
    text->setSpacing(4);
    auto* heading = new QLabel(title, header);
    heading->setObjectName("abyssPageTitle");
    heading->setWordWrap(true);
    auto* caption = new QLabel(subtitle, header);
    caption->setObjectName("abyssPageSubtitle");
    caption->setWordWrap(true);
    setFont({heading}, FontWeight::Normal, 22);
    setFont({caption}, FontWeight::Normal, 13);
    text->addWidget(heading);
    text->addWidget(caption);
    row->addLayout(text, 1);
    if (action) row->addWidget(action, 0, Qt::AlignVCenter);
    return header;
}

void alignPageHeader(QWidget* header, int bottom)
{
    const QWidget* page = header->parentWidget();
    const QMargins margins = page && page->layout() ? page->layout()->contentsMargins() : QMargins();
    header->setContentsMargins(std::max(0, PAGE_HEADER_INSET - margins.left()), std::max(0, PAGE_HEADER_INSET - margins.top()), 0, bottom);
}

QPixmap getTintedSvgPixmap(const QString& resource, const QSize& size, const QColor& color, qreal dpr)
{
    if (dpr <= 0) dpr = qApp->devicePixelRatio();
    const QString key = QStringLiteral("abyss-svg/%1/%2x%3/%4/%5")
        .arg(resource).arg(size.width()).arg(size.height())
        .arg(color.name(QColor::HexArgb), QString::number(dpr, 'g', 17));
    QPixmap cached;
    if (QPixmapCache::find(key, &cached)) return cached;
    QImage image(size * dpr, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    QIcon(resource).paint(&painter, image.rect());
    // Keep only the artwork's coverage, filled with the one color.
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(image.rect(), color);
    painter.end();
    QPixmap pixmap = QPixmap::fromImage(image);
    pixmap.setDevicePixelRatio(dpr);
    QPixmapCache::insert(key, pixmap);
    return pixmap;
}

SvgIconFilter::SvgIconFilter(QWidget* target) : QObject(target), m_target(target)
{
    target->installEventFilter(this);
}

void SvgIconFilter::setSource(const QString& resource, const QSize& size, const QColor& color, bool checked_white)
{
    m_resource = resource;
    m_size = size;
    m_color = color;
    m_checked_white = checked_white;
    refresh(false);
}

void SvgIconFilter::refresh(bool preserve_empty)
{
    if (!isModernTheme()) return;
    const qreal dpr = m_target->devicePixelRatioF();
    if (auto* label = qobject_cast<QLabel*>(m_target)) {
        // A spinner or another direct writer may have replaced this artwork.
        // Only resize content still owned by this descriptor.
        if (preserve_empty && (!HasPixmap(label) ||
            label->pixmap(Qt::ReturnByValue).cacheKey() != m_content_key)) return;
        if (preserve_empty && qFuzzyCompare(dpr, m_rendered_dpr)) return;
        const QPixmap next = getTintedSvgPixmap(m_resource, m_size, m_color, dpr);
        if (!HasPixmap(label) || label->pixmap(Qt::ReturnByValue).cacheKey() != next.cacheKey()) {
            label->setPixmap(next);
        }
        m_content_key = label->pixmap(Qt::ReturnByValue).cacheKey();
    } else if (auto* button = qobject_cast<QAbstractButton*>(m_target)) {
        if (preserve_empty && button->icon().cacheKey() != m_content_key) return;
        if (preserve_empty && qFuzzyCompare(dpr, m_rendered_dpr)) return;
        QIcon icon(getTintedSvgPixmap(m_resource, m_size, m_color, dpr));
        if (m_checked_white) {
            icon.addPixmap(getTintedSvgPixmap(m_resource, m_size, Qt::white, dpr), QIcon::Normal, QIcon::On);
        }
        button->setIcon(icon);
        m_content_key = button->icon().cacheKey();
    }
    m_rendered_dpr = dpr;
}

bool SvgIconFilter::eventFilter(QObject*, QEvent* event)
{
    // Qt5 sends ScreenChangeInternal recursively to a window's descendants.
    // Show/ParentChange also cover icons prepared before a native window exists.
    if (event->type() == QEvent::ScreenChangeInternal ||
        event->type() == QEvent::Show || event->type() == QEvent::ParentChange) {
        refresh(true);
    }
    return false;
}

namespace {
SvgIconFilter* svgIconFilter(QWidget* target)
{
    auto* filter = target->findChild<SvgIconFilter*>(QString(), Qt::FindDirectChildrenOnly);
    return filter ? filter : new SvgIconFilter(target);
}
} // namespace

void setTintedSvgPixmap(QLabel* target, const QString& resource, const QSize& size, const QColor& color)
{
    svgIconFilter(target)->setSource(resource, size, color, false);
}

void setTintedSvgIcon(QAbstractButton* target, const QString& resource, const QSize& size, const QColor& color, bool checked_white)
{
    svgIconFilter(target)->setSource(resource, size, color, checked_white);
}

void setThemedPixmap(QLabel* target, const QString& classic, const QString& abyss, const QSize& size, ThemedColor color)
{
    if (isModernTheme()) {
        setTintedSvgPixmap(target, ":/icons/tabler/" + abyss + ".svg", size, getThemedQColor(color));
    } else {
        target->setPixmap(getIcon(classic, color).pixmap(size));
    }
}

void setThemedIcon(QAbstractButton* target, const QString& classic, const QString& abyss, const QSize& size, ThemedColor color)
{
    if (isModernTheme()) {
        setTintedSvgIcon(target, ":/icons/tabler/" + abyss + ".svg", size, getThemedQColor(color));
    } else {
        target->setIcon(getIcon(classic, color));
    }
}

QPixmap getThemedPixmap(const QString& classic, const QString& abyss, const QSize& size, ThemedColor color)
{
    if (isModernTheme()) {
        return getTintedSvgPixmap(":/icons/tabler/" + abyss + ".svg", size, getThemedQColor(color));
    }
    return getIcon(classic, color).pixmap(size);
}

QIcon getThemedIcon(const QString& classic, const QString& abyss, const QSize& size, ThemedColor color)
{
    if (!isModernTheme()) return getIcon(classic, color);
    return QIcon(getThemedPixmap(classic, abyss, size, color));
}

void setIcon(QAbstractButton* button, const QString& strIcon, const ThemedColor color, const ThemedColor colorAlternative, const QSize& size)
{
    button->setIcon(getIcon(strIcon, color, colorAlternative));
    button->setIconSize(size);
}

void setIcon(QAbstractButton* button, const QString& strIcon, const ThemedColor color, const QSize& size)
{
    setIcon(button, strIcon, color, ThemedColor::ICON_ALTERNATIVE_COLOR, size);
}

QString dateTimeStr(const QDateTime &date)
{
    return QLocale::system().toString(date.date(), QLocale::ShortFormat) + QString(" ") + date.toString("hh:mm");
}

QString dateTimeStr(qint64 nTime)
{
    return dateTimeStr(QDateTime::fromSecsSinceEpoch((qint32)nTime));
}

QFont fixedPitchFont(bool use_embedded_font)
{
    if (use_embedded_font) {
        return {"Roboto Mono"};
    }
    return QFontDatabase::systemFont(QFontDatabase::FixedFont);
}

// Just some dummy data to generate a convincing random-looking (but consistent) address
static const uint8_t dummydata[] = {0xeb,0x15,0x23,0x1d,0xfc,0xeb,0x60,0x92,0x58,0x86,0xb6,0x7d,0x06,0x52,0x99,0x92,0x59,0x15,0xae,0xb1,0x72,0xc0,0x66,0x47};

// Generate a dummy address with invalid CRC, starting with the network prefix.
static std::string DummyAddress(const CChainParams &params)
{
    std::vector<unsigned char> sourcedata = params.Base58Prefix(CChainParams::PUBKEY_ADDRESS);
    sourcedata.insert(sourcedata.end(), dummydata, dummydata + sizeof(dummydata));
    for(int i=0; i<256; ++i) { // Try every trailing byte
        std::string s = EncodeBase58(sourcedata);
        if (!IsValidDestinationString(s)) {
            return s;
        }
        sourcedata[sourcedata.size()-1] += 1;
    }
    return "";
}

void setupAddressWidget(QValidatedLineEdit *widget, QWidget *parent, bool fAllowURI)
{
    // We don't want translators to use own addresses in translations
    // and this is the only place, where this address is supplied.
    widget->setPlaceholderText(QObject::tr("Enter a DeFCoN address (e.g. %1)").arg(
        QString::fromStdString(DummyAddress(Params()))));
    widget->setValidator(new BitcoinAddressEntryValidator(parent, fAllowURI));
    widget->setCheckValidator(new BitcoinAddressCheckValidator(parent));
}

void setupAppearance(QWidget* parent, OptionsModel* model)
{
    if (!QSettings().value("fAppearanceSetupDone", false).toBool()) {
        // The window behind follows each choice, as it does with the options, also one that is not of the style (the night sky). A dialog that is closed
        // without saving has put the settings back when this ends.
        const auto follow = [parent] {
            QEvent changed(QEvent::StyleChange);
            if (parent) QCoreApplication::sendEvent(parent, &changed);
        };
        const auto at_the_end = interfaces::MakeHandler(follow);
        // Create the dialog
        QDialog dlg(parent);
        dlg.setObjectName("AppearanceSetup");
        dlg.setWindowTitle(QObject::tr("Appearance Setup"));
        dlg.setWindowIcon(QIcon(":icons/dash"));
        // And the widgets we add to it
        QLabel lblHeading(QObject::tr("Please choose your preferred settings for the appearance of %1").arg(PACKAGE_NAME), &dlg);
        lblHeading.setObjectName("lblHeading");
        lblHeading.setWordWrap(true);
        QLabel lblSubHeading(QObject::tr("This can also be adjusted later in the \"Appearance\" tab of the preferences."), &dlg);
        lblSubHeading.setObjectName("lblSubHeading");
        lblSubHeading.setWordWrap(true);
        AppearanceWidget appearance(&dlg);
        appearance.setModel(model);
        QObject::connect(&appearance, &AppearanceWidget::appearanceChanged, follow);
        QFrame line(&dlg);
        line.setFrameShape(QFrame::HLine);
        QDialogButtonBox buttonBox(QDialogButtonBox::Save);
        // Put them into a vbox and add the vbox to the dialog
        QVBoxLayout layout;
        layout.addWidget(&lblHeading);
        layout.addWidget(&lblSubHeading);
        layout.addWidget(&line);
        layout.addWidget(&appearance);
        layout.addWidget(&buttonBox);
        dlg.setLayout(&layout);
        // Adjust the headings
        setFont({&lblHeading}, FontWeight::Bold, 16);
        setFont({&lblSubHeading}, FontWeight::Normal, 14, true);
        // Make sure the dialog closes and accepts the settings if save has been pressed
        QObject::connect(&buttonBox, &QDialogButtonBox::accepted, [&]() {
            QSettings().setValue("fAppearanceSetupDone", true);
            appearance.accept();
            dlg.accept();
        });
        // And fire it!
        dlg.exec();
    }
}

void AddButtonShortcut(QAbstractButton* button, const QKeySequence& shortcut)
{
    QObject::connect(new QShortcut(shortcut, button), &QShortcut::activated, [button]() { button->animateClick(); });
}

bool parseBitcoinURI(const QUrl &uri, SendCoinsRecipient *out)
{
    // return if URI is not valid or is no dash: URI
    if(!uri.isValid() || uri.scheme() != QString("defcon"))
        return false;

    SendCoinsRecipient rv;
    rv.address = uri.path();
    // Trim any following forward slash which may have been added by the OS
    if (rv.address.endsWith("/")) {
        rv.address.truncate(rv.address.length() - 1);
    }
    rv.amount = 0;

    QUrlQuery uriQuery(uri);
    QList<QPair<QString, QString> > items = uriQuery.queryItems();

    for (QList<QPair<QString, QString> >::iterator i = items.begin(); i != items.end(); i++)
    {
        bool fShouldReturnFalse = false;
        if (i->first.startsWith("req-"))
        {
            i->first.remove(0, 4);
            fShouldReturnFalse = true;
        }

        if (i->first == "label")
        {
            rv.label = i->second;
            fShouldReturnFalse = false;
        }
        if (i->first == "IS")
        {
            // we simply ignore IS
            fShouldReturnFalse = false;
        }
        if (i->first == "message")
        {
            rv.message = i->second;
            fShouldReturnFalse = false;
        }
        else if (i->first == "amount")
        {
            if(!i->second.isEmpty())
            {
                if(!BitcoinUnits::parse(BitcoinUnits::DASH, i->second, &rv.amount))
                {
                    return false;
                }
            }
            fShouldReturnFalse = false;
        }

        if (fShouldReturnFalse)
            return false;
    }
    if(out)
    {
        *out = rv;
    }
    return true;
}

bool parseBitcoinURI(QString uri, SendCoinsRecipient *out)
{
    QUrl uriInstance(uri);
    return parseBitcoinURI(uriInstance, out);
}

bool validateBitcoinURI(const QString& uri)
{
    SendCoinsRecipient rcp;
    return parseBitcoinURI(uri, &rcp);
}

QString formatBitcoinURI(const SendCoinsRecipient &info)
{
    QString ret = QString("defcon:%1").arg(info.address);
    int paramCount = 0;

    if (info.amount)
    {
        ret += QString("?amount=%1").arg(BitcoinUnits::format(BitcoinUnits::DASH, info.amount, false, BitcoinUnits::SeparatorStyle::NEVER));
        paramCount++;
    }

    if (!info.label.isEmpty())
    {
        QString lbl(QUrl::toPercentEncoding(info.label));
        ret += QString("%1label=%2").arg(paramCount == 0 ? "?" : "&").arg(lbl);
        paramCount++;
    }

    if (!info.message.isEmpty())
    {
        QString msg(QUrl::toPercentEncoding(info.message));
        ret += QString("%1message=%2").arg(paramCount == 0 ? "?" : "&").arg(msg);
        paramCount++;
    }

    return ret;
}

bool isDust(interfaces::Node& node, const QString& address, const CAmount& amount)
{
    CTxDestination dest = DecodeDestination(address.toStdString());
    CScript script = GetScriptForDestination(dest);
    CTxOut txOut(amount, script);
    return IsDust(txOut, node.getDustRelayFee());
}

QString HtmlEscape(const QString& str, bool fMultiLine)
{
    QString escaped = str.toHtmlEscaped();
    if(fMultiLine)
    {
        escaped = escaped.replace("\n", "<br>\n");
    }
    return escaped;
}

QString HtmlEscape(const std::string& str, bool fMultiLine)
{
    return HtmlEscape(QString::fromStdString(str), fMultiLine);
}

void copyEntryData(const QAbstractItemView *view, int column, int role)
{
    if(!view || !view->selectionModel())
        return;
    QModelIndexList selection = view->selectionModel()->selectedRows(column);

    if(!selection.isEmpty())
    {
        // Copy first item
        setClipboard(selection.at(0).data(role).toString());
    }
}

QList<QModelIndex> getEntryData(const QAbstractItemView *view, int column)
{
    if(!view || !view->selectionModel())
        return QList<QModelIndex>();
    return view->selectionModel()->selectedRows(column);
}

bool hasEntryData(const QAbstractItemView *view, int column, int role)
{
    QModelIndexList selection = getEntryData(view, column);
    if (selection.isEmpty()) return false;
    return !selection.at(0).data(role).toString().isEmpty();
}

void LoadFont(const QString& file_name)
{
    const int id = QFontDatabase::addApplicationFont(file_name);
    assert(id != -1);
}

QString getDefaultDataDirectory()
{
    return PathToQString(GetDefaultDataDir());
}

QString getSaveFileName(QWidget *parent, const QString &caption, const QString &dir,
    const QString &filter,
    QString *selectedSuffixOut)
{
    QString selectedFilter;
    QString myDir;
    if(dir.isEmpty()) // Default to user documents location
    {
        myDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    }
    else
    {
        myDir = dir;
    }
    /* Directly convert path to native OS path separators */
    QString result = QDir::toNativeSeparators(QFileDialog::getSaveFileName(parent, caption, myDir, filter, &selectedFilter));

    /* Extract first suffix from filter pattern "Description (*.foo)" or "Description (*.foo *.bar ...) */
    const QRegularExpression filter_re(QRegularExpression::anchoredPattern(QStringLiteral(".* \\(\\*\\.(.*)[ \\)]")));
    QString selectedSuffix;
    const QRegularExpressionMatch filter_match = filter_re.match(selectedFilter);
    if (filter_match.hasMatch()) {
        selectedSuffix = filter_match.captured(1);
    }

    /* Add suffix if needed */
    QFileInfo info(result);
    if(!result.isEmpty())
    {
        if(info.suffix().isEmpty() && !selectedSuffix.isEmpty())
        {
            /* No suffix specified, add selected suffix */
            if(!result.endsWith("."))
                result.append(".");
            result.append(selectedSuffix);
        }
    }

    /* Return selected suffix if asked to */
    if(selectedSuffixOut)
    {
        *selectedSuffixOut = selectedSuffix;
    }
    return result;
}

QString getOpenFileName(QWidget *parent, const QString &caption, const QString &dir,
    const QString &filter,
    QString *selectedSuffixOut)
{
    QString selectedFilter;
    QString myDir;
    if(dir.isEmpty()) // Default to user documents location
    {
        myDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    }
    else
    {
        myDir = dir;
    }
    /* Directly convert path to native OS path separators */
    QString result = QDir::toNativeSeparators(QFileDialog::getOpenFileName(parent, caption, myDir, filter, &selectedFilter));

    if(selectedSuffixOut)
    {
        /* Extract first suffix from filter pattern "Description (*.foo)" or "Description (*.foo *.bar ...) */
        const QRegularExpression filter_re(QRegularExpression::anchoredPattern(QStringLiteral(".* \\(\\*\\.(.*)[ \\)]")));
        QString selectedSuffix;
        const QRegularExpressionMatch filter_match = filter_re.match(selectedFilter);
        if (filter_match.hasMatch()) {
            selectedSuffix = filter_match.captured(1);
        }
        *selectedSuffixOut = selectedSuffix;
    }
    return result;
}

//! Whether what the system holds of the open file has reached the device.
static bool SyncedToDisk(QFileDevice& file)
{
    const int fd = file.handle();
    if (fd == -1) {
        return false;
    }
#ifdef WIN32
    return _commit(fd) == 0;
#elif defined(Q_OS_MAC) && defined(F_FULLFSYNC)
    // On macOS fsync() can leave the data in the drive's own cache: the full
    // sync, as FileCommit (util/system.cpp) asks for it.
    return fcntl(fd, F_FULLFSYNC, 0) != -1;
#else
    return fsync(fd) == 0;
#endif
}

bool SaveFile(QFile& file, const char* data, size_t size)
{
    // A write is asked for a qint64 of bytes: a size beyond that is refused
    // before the file is touched.
    if (size > static_cast<size_t>(std::numeric_limits<qint64>::max())) {
        return false;
    }
    const qint64 length = static_cast<qint64>(size);
    // Written into the file that is there, as these places always wrote: it
    // stays the same file, with its owner, its group and everything else
    // that says who may read it. A file put in its place would bring none of
    // that along. A save that fails leaves the file as far as it got, as
    // these places always did, and nothing is removed (the name can lead
    // elsewhere, or another program can have saved under it meanwhile): the
    // caller says that the file was not saved.
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    // Every byte has to be taken, then leave the buffer for the system, then
    // reach the device, then the file has to close: an error that only shows
    // in one of the last three (a full disk, a failing one, a network share)
    // would otherwise pass for a saved file.
    const bool written = file.write(data, length) == length && file.flush() && SyncedToDisk(file);
    // Closed here, not when the file object goes: the caller may tell the
    // user first. The close keeps the error of its own flush and of the
    // system's close.
    file.close();
    return written && file.error() == QFileDevice::NoError;
}

bool SaveFile(QFile& file, const QByteArray& data)
{
    return SaveFile(file, data.constData(), static_cast<size_t>(data.size()));
}

Qt::ConnectionType blockingGUIThreadConnection()
{
    if(QThread::currentThread() != qApp->thread())
    {
        return Qt::BlockingQueuedConnection;
    }
    else
    {
        return Qt::DirectConnection;
    }
}

bool checkPoint(const QPoint &p, const QWidget *w)
{
    QWidget *atW = QApplication::widgetAt(w->mapToGlobal(p));
    if (!atW) return false;
    return atW->window() == w;
}

bool isObscured(QWidget *w)
{
    return !(checkPoint(QPoint(0, 0), w)
        && checkPoint(QPoint(w->width() - 1, 0), w)
        && checkPoint(QPoint(0, w->height() - 1), w)
        && checkPoint(QPoint(w->width() - 1, w->height() - 1), w)
        && checkPoint(QPoint(w->width() / 2, w->height() / 2), w));
}

void bringToFront(QWidget* w)
{
#ifdef Q_OS_MAC
    ForceActivation();
#endif

    if (w) {
        // activateWindow() (sometimes) helps with keyboard focus on Windows
        if (w->isMinimized()) {
            w->showNormal();
        } else {
            w->show();
        }
        w->activateWindow();
        w->raise();
    }
}

void handleCloseWindowShortcut(QWidget* w)
{
    QObject::connect(new QShortcut(QKeySequence(QObject::tr("Ctrl+W")), w), &QShortcut::activated, w, &QWidget::close);
}

void openDebugLogfile()
{
    fs::path pathDebug = gArgs.GetDataDirNet() / "debug.log";

    /* Open debug.log with the associated application */
    if (fs::exists(pathDebug))
        QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(pathDebug)));
}

void openConfigfile()
{
    fs::path pathConfig = GetConfigFile(gArgs.GetArg("-conf", BITCOIN_CONF_FILENAME));

    /* Open dash.conf with the associated application */
    if (fs::exists(pathConfig)) {
        // Workaround for macOS-specific behavior; see #15409.
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(pathConfig)))) {
#ifdef Q_OS_MAC
            QProcess::startDetached("/usr/bin/open", QStringList{"-t", PathToQString(pathConfig)});
#endif
            return;
        }
    }
}

void showBackups()
{
    fs::path backupsDir = gArgs.GetBackupsDirPath();

    /* Open folder with default browser */
    if (fs::exists(backupsDir))
        QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(backupsDir)));
}

ToolTipToRichTextFilter::ToolTipToRichTextFilter(int _size_threshold, QObject *parent) :
    QObject(parent),
    size_threshold(_size_threshold)
{

}

//! The tooltip with a width to wrap at, if a line of it can be wider than the screen; nothing for the others.
static QString WrappedToolTip(const QString& tooltip)
{
    const QFont font{QToolTip::font()};
    const int letter{QFontMetrics(font).horizontalAdvance('x')};
    QString text{Qt::mightBeRichText(tooltip) ? tooltip : "<qt style='white-space:pre'>" + tooltip.toHtmlEscaped().replace("\n", "<br>") + "</qt>"};
    QTextDocument shown;
    shown.setDefaultFont(font);
    shown.setHtml(text);
    if (shown.idealWidth() <= 100 * letter) return {};
    return "<table width='" + QString::number(80 * letter) + "' cellspacing='0' cellpadding='0'><tr><td style='white-space:pre-wrap'>" +
           text.replace("white-space:pre'", "white-space:pre-wrap'") + "</td></tr></table>";
}

bool ToolTipToRichTextFilter::eventFilter(QObject *obj, QEvent *evt)
{
    if (evt->type() == QEvent::ToolTip) {
        auto* widget = qobject_cast<QWidget*>(obj);
        const QString wrapped{widget && !widget->toolTip().isEmpty() ? WrappedToolTip(widget->toolTip()) : QString()};
        if (!wrapped.isEmpty()) {
            // As long as Qt shows the hint itself, which goes by the letters of it
            const int duration{widget->toolTipDuration() > 0 ? widget->toolTipDuration() : 10000 + 40 * std::max(0, widget->toolTip().size() - 100)};
            QToolTip::showText(static_cast<QHelpEvent*>(evt)->globalPos(), wrapped, widget, QRect(), duration);
            return true;
        }
    }
    if(evt->type() == QEvent::ToolTipChange)
    {
        QWidget *widget = static_cast<QWidget*>(obj);
        QString tooltip = widget->toolTip();
        if(tooltip.size() > size_threshold && !tooltip.startsWith("<qt"))
        {
            const QString envelope{"<qt style='white-space:pre'>"};
            const int enveloped = tooltip.indexOf(envelope);
            if (enveloped > 0) {
                // Something was put before a tooltip that was here already, as the Overview does with an amount: only that part can need the escape.
                const QString before{tooltip.left(enveloped)};
                tooltip = (Qt::mightBeRichText(before) ? before : HtmlEscape(before, true)) + tooltip.mid(enveloped + envelope.size());
                if (tooltip.endsWith("</qt>")) tooltip.chop(5);
            }
            // Escape the current message as HTML and replace \n by <br> if it's not rich text
            else if(!Qt::mightBeRichText(tooltip))
                tooltip = HtmlEscape(tooltip, true);
            // Envelop with <qt></qt> to make sure Qt detects every tooltip as rich text
            // and style='white-space:pre' to preserve line composition
            tooltip = envelope + tooltip + "</qt>";
            widget->setToolTip(tooltip);
            return true;
        }
    }
    return QObject::eventFilter(obj, evt);
}

LabelOutOfFocusEventFilter::LabelOutOfFocusEventFilter(QObject* parent)
    : QObject(parent)
{
}

bool LabelOutOfFocusEventFilter::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::FocusOut) {
        auto focus_out = static_cast<QFocusEvent*>(event);
        if (focus_out->reason() != Qt::PopupFocusReason) {
            auto label = qobject_cast<QLabel*>(watched);
            if (label) {
                auto flags = label->textInteractionFlags();
                label->setTextInteractionFlags(Qt::NoTextInteraction);
                label->setTextInteractionFlags(flags);
            }
        }
    }

    return QObject::eventFilter(watched, event);
}

HintColorFilter::HintColorFilter(QObject* parent)
    : QObject(parent)
{
}

bool HintColorFilter::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::PaletteChange && (qobject_cast<QLineEdit*>(watched) || qobject_cast<QPlainTextEdit*>(watched))) {
        const QString theme = getActiveTheme();
        if ((theme == lightTheme || theme == darkTheme) && !isStyleSheetDirectoryCustom()) {
            // Only what Qt made of the theme's text colour is replaced, and only on the theme's own field ground:
            // a palette without the style sheet, which Qt puts back when the theme changes, has to stay as it was,
            // and the colour is not made for another ground, such as the red one of an invalid field.
            const QColor ground = getThemedQColor(ThemedColor::BACKGROUND_WIDGET);
            QColor half_strength = getThemedQColor(ThemedColor::DEFAULT);
            half_strength.setAlpha(128);
            const QColor hint = theme == darkTheme ? QColor(148, 148, 148) : QColor(105, 105, 105);
            auto* field = static_cast<QWidget*>(watched);
            QPalette palette = field->palette();
            bool changed{false};
            for (const auto group : {QPalette::Active, QPalette::Inactive}) {
                if (palette.color(group, QPalette::PlaceholderText) == half_strength && palette.color(group, QPalette::Base) == ground) {
                    palette.setColor(group, QPalette::PlaceholderText, hint);
                    changed = true;
                }
            }
            if (changed) field->setPalette(palette);
        }
    }

    return QObject::eventFilter(watched, event);
}

#ifdef WIN32
fs::path static StartupShortcutPath()
{
    std::string chain = gArgs.GetChainName();
    if (chain == CBaseChainParams::MAIN)
        return GetSpecialFolderPath(CSIDL_STARTUP) / "DeFCoN.lnk";
    if (chain == CBaseChainParams::TESTNET) // Remove this special case when CBaseChainParams::TESTNET = "testnet4"
        return GetSpecialFolderPath(CSIDL_STARTUP) / "DeFCoN (testnet).lnk";
    return GetSpecialFolderPath(CSIDL_STARTUP) / strprintf("DeFCoN (%s).lnk", chain);
}

bool GetStartOnSystemStartup()
{
    // check for "Dash Core*.lnk"
    return fs::exists(StartupShortcutPath());
}

bool SetStartOnSystemStartup(bool fAutoStart)
{
    // If the shortcut exists already, remove it for updating
    fs::remove(StartupShortcutPath());

    if (fAutoStart)
    {
        CoInitialize(nullptr);

        // Get a pointer to the IShellLink interface.
        IShellLinkW* psl = nullptr;
        HRESULT hres = CoCreateInstance(CLSID_ShellLink, nullptr,
            CLSCTX_INPROC_SERVER, IID_IShellLinkW,
            reinterpret_cast<void**>(&psl));

        if (SUCCEEDED(hres))
        {
            // Get the current executable path
            WCHAR pszExePath[MAX_PATH];
            GetModuleFileNameW(nullptr, pszExePath, ARRAYSIZE(pszExePath));

            // Start client minimized
            QString strArgs = "-min";
            // Set -testnet /-regtest options
            strArgs += QString::fromStdString(strprintf(" -chain=%s", gArgs.GetChainName()));

            // Set the path to the shortcut target
            psl->SetPath(pszExePath);
            PathRemoveFileSpecW(pszExePath);
            psl->SetWorkingDirectory(pszExePath);
            psl->SetShowCmd(SW_SHOWMINNOACTIVE);
            psl->SetArguments(strArgs.toStdWString().c_str());

            // Query IShellLink for the IPersistFile interface for
            // saving the shortcut in persistent storage.
            IPersistFile* ppf = nullptr;
            hres = psl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&ppf));
            if (SUCCEEDED(hres))
            {
                // Save the link by calling IPersistFile::Save.
                hres = ppf->Save(StartupShortcutPath().wstring().c_str(), TRUE);
                ppf->Release();
                psl->Release();
                CoUninitialize();
                return true;
            }
            psl->Release();
        }
        CoUninitialize();
        return false;
    }
    return true;
}
#elif defined(Q_OS_LINUX)

// Follow the Desktop Application Autostart Spec:
// https://specifications.freedesktop.org/autostart-spec/autostart-spec-latest.html

fs::path static GetAutostartDir()
{
    char* pszConfigHome = getenv("XDG_CONFIG_HOME");
    if (pszConfigHome) return fs::path(pszConfigHome) / "autostart";
    char* pszHome = getenv("HOME");
    if (pszHome) return fs::path(pszHome) / ".config" / "autostart";
    return fs::path();
}

fs::path static GetAutostartFilePath()
{
    std::string chain = gArgs.GetChainName();
    if (chain == CBaseChainParams::MAIN)
        return GetAutostartDir() / "dashcore.desktop";
    return GetAutostartDir() / strprintf("dashcore-%s.desktop", chain);
}

bool GetStartOnSystemStartup()
{
    std::ifstream optionFile{GetAutostartFilePath()};
    if (!optionFile.good())
        return false;
    // Scan through file for "Hidden=true":
    std::string line;
    while (!optionFile.eof())
    {
        getline(optionFile, line);
        if (line.find("Hidden") != std::string::npos &&
            line.find("true") != std::string::npos)
            return false;
    }
    optionFile.close();

    return true;
}

bool SetStartOnSystemStartup(bool fAutoStart)
{
    if (!fAutoStart)
        fs::remove(GetAutostartFilePath());
    else
    {
        char pszExePath[MAX_PATH+1];
        ssize_t r = readlink("/proc/self/exe", pszExePath, sizeof(pszExePath));
        if (r == -1 || r > MAX_PATH) {
            return false;
        }
        pszExePath[r] = '\0';

        fs::create_directories(GetAutostartDir());

        std::ofstream optionFile{GetAutostartFilePath(), std::ios_base::out | std::ios_base::trunc};
        if (!optionFile.good())
            return false;
        std::string chain = gArgs.GetChainName();
        // Write a dashcore.desktop file to the autostart directory:
        optionFile << "[Desktop Entry]\n";
        optionFile << "Type=Application\n";
        if (chain == CBaseChainParams::MAIN)
            optionFile << "Name=DeFCoN\n";
        else
            optionFile << strprintf("Name=DeFCoN (%s)\n", chain);
        optionFile << "Exec=" << pszExePath << strprintf(" -min -chain=%s\n", chain);
        optionFile << "Terminal=false\n";
        optionFile << "Hidden=false\n";
        optionFile.close();
    }
    return true;
}

#else

bool GetStartOnSystemStartup() { return false; }
bool SetStartOnSystemStartup(bool fAutoStart) { return false; }

#endif

void setStyleSheetDirectory(const QString& path)
{
    stylesheetDirectory = path;
}

bool isStyleSheetDirectoryCustom()
{
    return stylesheetDirectory != defaultStylesheetDirectory;
}

const std::vector<QString> listStyleSheets()
{
    std::vector<QString> vecStylesheets;
    for (const auto& it : mapThemeToStyle) {
        vecStylesheets.push_back(it.second);
    }
    return vecStylesheets;
}

const std::vector<QString> listThemes()
{
    std::vector<QString> vecThemes;
    for (const auto& it : mapThemeToStyle) {
        if (it.first == generalTheme) continue;
        vecThemes.push_back(it.first);
    }
    return vecThemes;
}

const QString getDefaultTheme()
{
    return defaultTheme;
}

bool isValidTheme(const QString& strTheme)
{
    return strTheme != generalTheme && mapThemeToStyle.count(strTheme) != 0;
}

bool isDefconDarkTheme()
{
    return getActiveTheme() == defconDarkTheme;
}

bool themeIsDark()
{
    const QString theme = getActiveTheme();
    return theme == defconDarkTheme || theme == darkTheme;
}

bool isModernTheme()
{
    // Abyss is the only modern theme. The name stays because the question the
    // callers ask is "is a modern override layer active", not "is it Abyss".
    return isDefconDarkTheme();
}

// Read on every paint of every button and label, so it is a flag that
// loadStyleSheet() sets, not a settings lookup.
static std::atomic<bool> g_underline_shortcuts{true};

int ThemeStyle::styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const
{
    if (hint == QStyle::SH_UnderlineShortcut && !g_underline_shortcuts.load()) return 0;
    return QProxyStyle::styleHint(hint, option, widget, data);
}

void installThemeStyle()
{
    if (qobject_cast<ThemeStyle*>(QApplication::style())) return;
    QApplication::setStyle(new ThemeStyle(QApplication::style()->objectName()));
}

void loadStyleSheet(bool fForceUpdate)
{
    AssertLockNotHeld(cs_css);
    LOCK(cs_css);

    // One reading for the files and for wornTheme: another running wallet can store another theme meanwhile.
    const QString active = getActiveTheme();

    static std::unique_ptr<QString> stylesheet;

    bool fDebugCustomStyleSheets = gArgs.GetBoolArg("-debug-ui", false) && isStyleSheetDirectoryCustom();
    bool fStyleSheetChanged = false;

    if (stylesheet == nullptr || fForceUpdate || fDebugCustomStyleSheets) {
        auto hasModified = [](const std::vector<QString>& vecFiles) -> bool {
            static std::map<const QString, QDateTime> mapLastModified;

            bool fModified = false;
            for (auto file = vecFiles.begin(); file != vecFiles.end() && !fModified; ++file) {
                QFileInfo info(*file);
                QDateTime lastModified = info.lastModified(), prevLastModified;
                auto it = mapLastModified.emplace(std::make_pair(*file, lastModified));
                prevLastModified = it.second ? QDateTime() : it.first->second;
                it.first->second = lastModified;
                fModified = prevLastModified != lastModified;
            }
            return fModified;
        };

        auto loadFiles = [&](const std::vector<QString>& vecFiles) -> bool {
            if (!fForceUpdate && fDebugCustomStyleSheets && !hasModified(vecFiles)) {
                return false;
            }

            std::string platformName = gArgs.GetArg("-uiplatform", BitcoinGUI::DEFAULT_UIPLATFORM);
            stylesheet = std::make_unique<QString>();

            for (const auto& file : vecFiles) {
                QFile qFile(file);
                if (!qFile.open(QFile::ReadOnly)) {
                    throw std::runtime_error(strprintf("%s: Failed to open file: %s", __func__, file.toStdString()));
                }

                QString strStyle = QLatin1String(qFile.readAll());
                // Process all <os=...></os> groups in the stylesheet first
                QRegularExpressionMatch osStyleMatch;
                QRegularExpression osStyleExp(
                        "^"
                        "(<os=(?:'|\").+(?:'|\")>)" // group 1
                        "((?:.|\n)+?)"              // group 2
                        "(</os>?)"                  // group 3
                        "$");
                osStyleExp.setPatternOptions(QRegularExpression::MultilineOption);
                QRegularExpressionMatchIterator it = osStyleExp.globalMatch(strStyle);

                // For all <os=...></os> sections
                while (it.hasNext() && (osStyleMatch = it.next()).isValid()) {
                    QStringList listMatches = osStyleMatch.capturedTexts();

                    // Full match + 3 group matches
                    if (listMatches.size() % 4) {
                        throw std::runtime_error(strprintf("%s: Invalid <os=...></os> section in file %s", __func__, file.toStdString()));
                    }

                    for (int i = 0; i < listMatches.size(); i += 4) {
                        if (!listMatches[i + 1].contains(QString::fromStdString(platformName))) {
                            // If os is not supported for this styles
                            // just remove the full match
                            strStyle.replace(listMatches[i], "");
                        } else {
                            // If its supported remove the <os=...></os> tags
                            strStyle.replace(listMatches[i + 1], "");
                            strStyle.replace(listMatches[i + 3], "");
                        }
                    }
                }
                stylesheet->append(strStyle);
            }
            return true;
        };

        auto pathToFile = [&](const QString& theme) -> QString {
            return stylesheetDirectory + "/" + (isStyleSheetDirectoryCustom() ? mapThemeToStyle.at(theme) : theme);
        };

        std::vector<QString> vecFiles;
        // If a DeFCoN theme is used load general styles first.
        if (active != traditionalTheme) {
            vecFiles.push_back(pathToFile(generalTheme));
        }
        // Modern themes are override layers on top of the corresponding proven theme.
        if (active == defconDarkTheme) {
            vecFiles.push_back(pathToFile(darkTheme));
        }
        vecFiles.push_back(pathToFile(active));

        fStyleSheetChanged = loadFiles(vecFiles);
    }

    g_underline_shortcuts = !isModernTheme();
    bool fUpdateStyleSheet = fForceUpdate || (fDebugCustomStyleSheets && fStyleSheetChanged);

    if (fUpdateStyleSheet && stylesheet != nullptr) {
        // First, as the windows that write a colour into their text ask for it while the stylesheet is being set.
        wornTheme = isStyleSheetDirectoryCustom() ? QString() : active;
        qApp->setStyleSheet(*stylesheet);
    }

    // The frame is outside the reach of any stylesheet, so it has to be told.
    applyWindowFrameThemeToAll();
}

FontFamily fontFamilyFromString(const QString& strFamily)
{
    if (strFamily == "SystemDefault") {
        return FontFamily::SystemDefault;
    }
    if (strFamily == "Montserrat") {
        return FontFamily::Montserrat;
    }
    if (strFamily == "Roboto") {
        return FontFamily::Roboto;
    }
    throw std::invalid_argument(strprintf("Invalid font-family: %s", strFamily.toStdString()));
}

QString fontFamilyToString(FontFamily family)
{
    switch (family) {
    case FontFamily::SystemDefault:
        return "SystemDefault";
    case FontFamily::Montserrat:
        return "Montserrat";
    case FontFamily::Roboto:
        return "Roboto";
    default:
        assert(false);
    }
}

void setFontFamily(FontFamily family, bool explicit_selection)
{
    fontFamily = family;
    fontFamilyExplicit = explicit_selection;
    setApplicationFont();
    updateFonts();
}

bool hasExplicitFontFamily()
{
    return fontFamilyExplicit;
}

// The old Abyss CSS forced Roboto even over an explicit Appearance choice.
// Keep that theme default only while no family was chosen. SystemDefault is
// a real choice too; the marker distinguishes a fresh/default settings entry
// from a deliberate selection without changing the other themes' defaults.
static FontFamily presentationFontFamily()
{
    return isDefconDarkTheme() && !fontFamilyExplicit ? FontFamily::Roboto : fontFamily;
}

FontFamily getFontFamilyDefault()
{
    return defaultFontFamily;
}

FontFamily getFontFamily()
{
    return fontFamily;
}

bool weightFromArg(int nArg, QFont::Weight& weight)
{
    const std::map<int, QFont::Weight> mapWeight{
        {0, QFont::Thin},
        {1, QFont::ExtraLight},
        {2, QFont::Light},
        {3, QFont::Normal},
        {4, QFont::Medium},
        {5, QFont::DemiBold},
        {6, QFont::Bold},
        {7, QFont::ExtraBold},
        {8, QFont::Black}
    };
    auto it = mapWeight.find(nArg);
    if (it == mapWeight.end()) {
        return false;
    }
    weight = it->second;
    return true;
}

int weightToArg(const QFont::Weight weight)
{
    const std::map<QFont::Weight, int> mapWeight{
        {QFont::Thin, 0},
        {QFont::ExtraLight, 1},
        {QFont::Light, 2},
        {QFont::Normal, 3},
        {QFont::Medium, 4},
        {QFont::DemiBold, 5},
        {QFont::Bold, 6},
        {QFont::ExtraBold, 7},
        {QFont::Black, 8}
    };
    assert(mapWeight.count(weight));
    return mapWeight.find(weight)->second;
}

QFont::Weight getFontWeightNormalDefault()
{
    return defaultFontWeightNormal;
}

QFont::Weight toQFontWeight(FontWeight weight)
{
    return weight == FontWeight::Bold ? getFontWeightBold() : getPresentationFontWeightNormal();
}

QFont::Weight getFontWeightNormal()
{
    if (!mapWeights.count(fontFamily)) {
        return defaultFontWeightNormal;
    }
    return mapWeights[fontFamily].first;
}

static QFont::Weight presentationFontWeightNormal(QFont::Weight weight);
static void applyApplicationFont();

void setFontWeightNormal(QFont::Weight weight, bool explicit_selection)
{
    if (!mapWeights.count(fontFamily)) {
        throw std::runtime_error(strprintf("%s: Font family not loaded: %s", __func__, fontFamilyToString(fontFamily).toStdString()));
    }
    const QFont::Weight application_drawn = presentationFontWeightNormal(applicationFontWeightNormal);
    mapWeights[fontFamily].first = weight;
    fontWeightNormalExplicit = explicit_selection;
    // The application font keeps the weight it was set from, as before. In
    // Abyss the Regular stands in for that weight while none was chosen:
    // where a choice made or put back starts or ends that, the application
    // font is drawn again, from the same weight.
    if (presentationFontWeightNormal(applicationFontWeightNormal) != application_drawn) {
        applyApplicationFont();
    }
    updateFonts();
}

bool hasExplicitFontWeightNormal()
{
    return fontWeightNormalExplicit;
}

// Abyss draws normal text Regular while no weight was chosen, as it draws
// Roboto while no family was chosen (presentationFontFamily): the Light the
// other themes start with is thin on its dark background. Only the stored
// default gives way, and only where the family drawn is one of the wallet's
// own with a Regular face: the system font is drawn at its own weight
// (setApplicationFont). A chosen weight, the Light too, is drawn as chosen in
// every theme.
static QFont::Weight presentationFontWeightNormal(QFont::Weight weight)
{
    if (fontWeightNormalExplicit || weight != defaultFontWeightNormal || !isDefconDarkTheme()) {
        return weight;
    }
    // Abyss's family drawn (presentationFontFamily), with the theme read once.
    const FontFamily family = fontFamilyExplicit ? fontFamily : FontFamily::Roboto;
    if (family == FontFamily::SystemDefault) {
        return weight;
    }
    const auto supported = mapSupportedWeights.find(family);
    if (supported == mapSupportedWeights.end() ||
        std::find(supported->second.begin(), supported->second.end(), QFont::Normal) == supported->second.end()) {
        return weight;
    }
    return QFont::Normal;
}

QFont::Weight getPresentationFontWeightNormal()
{
    return presentationFontWeightNormal(getFontWeightNormal());
}

QFont::Weight getFontWeightBoldDefault()
{
    return defaultFontWeightBold;
}

QFont::Weight getFontWeightBold()
{
    if (!mapWeights.count(fontFamily)) {
        return defaultFontWeightBold;
    }
    return mapWeights[fontFamily].second;
}

void setFontWeightBold(QFont::Weight weight)
{
    if (!mapWeights.count(fontFamily)) {
        throw std::runtime_error(strprintf("%s: Font family not loaded: %s", __func__, fontFamilyToString(fontFamily).toStdString()));
    }
    mapWeights[fontFamily].second = weight;
    updateFonts();
}

int getFontScaleDefault()
{
    return defaultFontScale;
}

int getFontScale()
{
    return fontScale;
}

void setFontScale(int nScale)
{
    fontScale = nScale;
    updateFonts();
}

double getScaledFontSize(double nSize)
{
    // Takes a double so a pixel-derived size reaches the scaler exactly as it
    // was converted. The quarter-point rounding of the RESULT is unchanged --
    // that is the fork's scaling rule, and it stays. What used to happen and
    // no longer does is rounding the INPUT to whole points first: 17 px at
    // 96 DPI is 12.75 pt, and scaling 13 pt instead is a systematic size error
    // on every pixel-sized stylesheet font (dash#7465).
    //
    // Existing int callers convert implicitly and are unaffected: for a whole
    // number this returns exactly what it always did.
    return std::round(nSize * (1 + (fontScale * fontScaleSteps)) * 4) / 4.0;
}

bool loadFonts()
{
    // Before any font changes store the applications default font to use it as SystemDefault.
    osDefaultFont = std::make_unique<QFont>(QApplication::font());

    const QString italic = "Italic";

    // Every bundled family, the styles it ships, and whether each style has an
    // italic companion. The resource alias is "<Family>-<Style>", so a family
    // is added here and in dash.qrc and nowhere else.
    const std::map<FontFamily, std::map<QString, bool>> mapFamilies{
        {FontFamily::Montserrat, {
            {"Thin", true}, {"ExtraLight", true}, {"Light", true}, {"Italic", false}, {"Regular", false},
            {"Medium", true}, {"SemiBold", true}, {"Bold", true}, {"ExtraBold", true}, {"Black", true},
        }},
        {FontFamily::Roboto, {
            {"Thin", true}, {"Light", true}, {"Italic", false}, {"Regular", false},
            {"Medium", true}, {"Bold", true}, {"Black", true},
        }},
    };

    QFontDatabase database;
    std::vector<int> vecFontIds;

    for (const auto& [bundled, mapStyles] : mapFamilies) {
        const QString family = fontFamilyToString(bundled);
        for (const auto& it : mapStyles) {
            QString font = ":fonts/" + family + "-" + it.first;
            vecFontIds.push_back(QFontDatabase::addApplicationFont(font));
            qDebug() << __func__ << ": " << font << " loaded with id " << vecFontIds.back();
            if (it.second) {
                vecFontIds.push_back(QFontDatabase::addApplicationFont(font + italic));
                qDebug() << __func__ << ": " << font + italic << " loaded with id " << vecFontIds.back();
            }
        }
    }

    // Fail if an added id is -1 which means QFontDatabase::addApplicationFont failed.
    if (std::find(vecFontIds.begin(), vecFontIds.end(), -1) != vecFontIds.end()) {
        osDefaultFont = nullptr;
        return false;
    }

    // Print debug logs for added fonts fetched by the added ids
    for (const auto& i : vecFontIds) {
        auto families = QFontDatabase::applicationFontFamilies(i);
        for (const QString& f : families) {
            qDebug() << __func__ << ": - Font id " << i << " is family: " << f;
            const QStringList fontStyles = database.styles(f);
            for (const QString& style : fontStyles) {
                qDebug() << __func__ << ": Style for family " << f << " with id: " << i << ": " << style;
            }
        }
    }
    // Print debug logs for added fonts fetched by the family name
    const QStringList fontFamilies = database.families();
    for (const QString& f : fontFamilies) {
        if (f.contains(fontFamilyToString(FontFamily::Montserrat)) || f.contains(fontFamilyToString(FontFamily::Roboto))) {
            const QStringList fontStyles = database.styles(f);
            for (const QString& style : fontStyles) {
                qDebug() << __func__ << ": Family: " << f << ", Style: " << style;
            }
        }
    }

    setApplicationFont();

    // Initialize supported font weights for all available fonts
    // Generate a vector with supported font weights by comparing the width of a certain test text for all font weights
    auto supportedWeights = [](FontFamily family) -> std::vector<QFont::Weight> {
        auto getTestWidth = [&](QFont::Weight weight) -> int {
            QFont font = getFont(family, weight, false, defaultFontSize);
            return TextWidth(QFontMetrics(font), ("Check the width of this text to see if the weight change has an impact!"));
        };
        std::vector<QFont::Weight> vecWeights{QFont::Thin, QFont::ExtraLight, QFont::Light,
                                              QFont::Normal, QFont::Medium, QFont::DemiBold,
                                              QFont::Bold, QFont::ExtraBold, QFont::Black};
        std::vector<QFont::Weight> vecSupported;
        QFont::Weight prevWeight = vecWeights.front();
        for (auto weight = vecWeights.begin() + 1; weight != vecWeights.end(); ++weight) {
            if (getTestWidth(prevWeight) != getTestWidth(*weight)) {
                if (vecSupported.empty()) {
                    vecSupported.push_back(prevWeight);
                }
                vecSupported.push_back(*weight);
            }
            prevWeight = *weight;
        }
        if (vecSupported.empty()) {
            vecSupported.push_back(QFont::Normal);
        }
        return vecSupported;
    };

    mapSupportedWeights.insert(std::make_pair(FontFamily::SystemDefault, supportedWeights(FontFamily::SystemDefault)));
    mapSupportedWeights.insert(std::make_pair(FontFamily::Montserrat, supportedWeights(FontFamily::Montserrat)));
    mapSupportedWeights.insert(std::make_pair(FontFamily::Roboto, supportedWeights(FontFamily::Roboto)));

    auto getBestMatch = [&](FontFamily fontFamily, QFont::Weight targetWeight) {
        auto& vecSupported = mapSupportedWeights[fontFamily];
        auto it = vecSupported.begin();
        QFont::Weight bestWeight = *it;
        int nBestDiff = abs(*it - targetWeight);
        while (++it != vecSupported.end()) {
            int nDiff = abs(*it - targetWeight);
            if (nDiff < nBestDiff) {
                bestWeight = *it;
                nBestDiff = nDiff;
            }
        }
        return bestWeight;
    };

    auto addBestDefaults = [&](FontFamily family) -> auto {
        QFont::Weight normalWeight = getBestMatch(family, defaultFontWeightNormal);
        QFont::Weight boldWeight = getBestMatch(family, defaultFontWeightBold);
        if (normalWeight == boldWeight) {
            // If the results are the same use the next possible weight for bold font
            auto& vecSupported = mapSupportedWeights[fontFamily];
            auto it = std::find(vecSupported.begin(), vecSupported.end(),normalWeight);
            if (++it != vecSupported.end()) {
                boldWeight = *it;
            }
        }
        mapDefaultWeights.emplace(family, std::make_pair(normalWeight, boldWeight));
    };

    addBestDefaults(FontFamily::SystemDefault);
    addBestDefaults(FontFamily::Montserrat);
    addBestDefaults(FontFamily::Roboto);

    // Load supported defaults. May become overwritten later.
    mapWeights = mapDefaultWeights;

    return true;
}

bool fontsLoaded()
{
    return osDefaultFont != nullptr;
}

void setApplicationFont()
{
    // The weight held now: the application font keeps it until it is set
    // again (setFontWeightNormal).
    applicationFontWeightNormal = getFontWeightNormal();
    applyApplicationFont();
}

static void applyApplicationFont()
{
    if (!fontsLoaded()) {
        return;
    }

    std::unique_ptr<QFont> font;

    // The weight the application font was set from, as Abyss draws it.
    const QFont::Weight weight_drawn = presentationFontWeightNormal(applicationFontWeightNormal);
    const FontFamily family_selected = presentationFontFamily();
    if (family_selected != FontFamily::SystemDefault) {
        QString family = fontFamilyToString(family_selected);
#ifdef Q_OS_MAC
        // The face by its style name where the weight set from is not the
        // default, as before; the default, or the Regular standing in for it,
        // by its weight alone.
        if (applicationFontWeightNormal != getFontWeightNormalDefault()) {
            font = std::make_unique<QFont>(getFont(weight_drawn));
        } else {
            font = std::make_unique<QFont>(family);
            font->setWeight(weight_drawn);
        }
#else
        font = std::make_unique<QFont>(family);
        font->setWeight(weight_drawn);
#endif
    } else {
        font = std::make_unique<QFont>(*osDefaultFont);
    }

    font->setPointSizeF(defaultFontSize);
    qApp->setFont(*font);

    qDebug() << __func__ << ": " << qApp->font().toString() <<
                " family: " << qApp->font().family() <<
                ", style: " << qApp->font().styleName() <<
                " match: " << qApp->font().exactMatch();
}

void setFont(const std::vector<QWidget*>& vecWidgets, FontWeight weight, int nPointSize, bool fItalic, bool preserve_point_size)
{
    // A deleted widget's key has turned null where it stands, out of order. A new
    // key that meets one on its way in can land where updateFonts() never finds it.
    for (auto it = mapFontUpdates.begin(); it != mapFontUpdates.end();) {
        it = it->first.isNull() ? mapFontUpdates.erase(it) : std::next(it);
    }
    for (auto it : vecWidgets) {
        auto fontAttributes = std::make_tuple(weight, fItalic, nPointSize, preserve_point_size);
        auto itFontUpdate = mapFontUpdates.emplace(std::make_pair(it, fontAttributes));
        if (!itFontUpdate.second) {
            itFontUpdate.first->second = fontAttributes;
        }
    }
}

void unsetFont(const QWidget* widget)
{
    for (auto it = mapFontUpdates.begin(); it != mapFontUpdates.end();) {
        it = it->first.isNull() || it->first == widget ? mapFontUpdates.erase(it) : std::next(it);
    }
}


//! Return the font's size in points, converting from pixels when a stylesheet
//! sized it that way: `font-size: Npx` leaves pointSize() at -1, and QFont
//! stores exactly one of the two units. Returns nullopt when no usable size
//! can be derived -- a font can carry no valid size at all, and a widget's
//! logicalDpiY() is not guaranteed positive. Mirrors dash#7465.
//!
//! Declared in the header under GUIUtil::internal so a Qt test can pin the
//! arithmetic directly. Upstream's widget-level regression QSKIPs on the
//! `minimal` platform plugin, which is the only one built here, so the
//! arithmetic case is the one that has to be carried.
namespace internal {
std::optional<double> EffectivePointSize(const QFont& font, int dpi_y)
{
    // Compare against 0 rather than the -1 sentinel: a box-engine fallback
    // can report values such as -0.72.
    if (const double point_size{font.pointSizeF()}; point_size > 0) {
        return point_size;
    }
    if (const int pixel_size{font.pixelSize()}; pixel_size > 0 && dpi_y > 0) {
        // Qt's own pixel-to-point conversion from QFontDatabase::load().
        return pixel_size * 72.0 / dpi_y;
    }
    return std::nullopt;
}
} // namespace internal

using internal::EffectivePointSize;

void updateFonts()
{
    // Fonts need to be loaded by GUIIUtil::loadFonts(), if not just return.
    if (!osDefaultFont) {
        return;
    }

    // double, not int: this holds the widget's converted base size, and
    // rounding it here is what made a 12.75 pt font render as 13 pt. Dash's
    // map is <..., double> for the same reason (dash#7465).
    static std::map<QPointer<QWidget>, double> mapWidgetDefaultFontSizes;

    // QPointer becomes nullptr for objects that were deleted.
    // Remove them from mapDefaultFontSize and mapFontUpdates
    // before proceeding any further.
    size_t nRemovedDefaultFonts{0};
    auto itd = mapWidgetDefaultFontSizes.begin();
    while (itd != mapWidgetDefaultFontSizes.end()) {
        if (itd->first.isNull()) {
            itd = mapWidgetDefaultFontSizes.erase(itd);
            ++nRemovedDefaultFonts;
        } else {
            ++itd;
        }
    }

    size_t nRemovedFontUpdates{0};
    auto itn = mapFontUpdates.begin();
    while (itn != mapFontUpdates.end()) {
        if (itn->first.isNull()) {
            itn = mapFontUpdates.erase(itn);
            ++nRemovedFontUpdates;
        } else {
            ++itn;
        }
    }

    size_t nUpdatable{0}, nUpdated{0};
    std::map<QWidget*, QFont> mapWidgetFonts;
    // The weight drawn, once for the whole pass (it reads the theme).
    const QFont::Weight normal_weight = getPresentationFontWeightNormal();
    // Where the Regular stands in, a style name the application font carries
    // (macOS picks a face by it, setApplicationFont) names another face: the
    // widgets take the weight alone then.
    const QString style_name = normal_weight != getFontWeightNormal() ? QString() : qApp->font().styleName();
    // Loop through all widgets
    for (QWidget* w : qApp->allWidgets()) {
        std::vector<QString> vecIgnoreClasses{
            "QWidget", "QDialog", "QFrame", "QStackedWidget", "QDesktopWidget", "QDesktopScreenWidget",
            "QTipLabel", "QMessageBox", "QMenu", "QComboBoxPrivateScroller", "QComboBoxPrivateContainer",
            "QScrollBar", "QListView", "BitcoinGUI", "WalletView", "WalletFrame", "QVBoxLayout", "QGroupBox"
        };
        std::vector<QString> vecIgnoreObjects{
            "messagesWidget"
        };
        if (std::find(vecIgnoreClasses.begin(), vecIgnoreClasses.end(), w->metaObject()->className()) != vecIgnoreClasses.end() ||
            std::find(vecIgnoreObjects.begin(), vecIgnoreObjects.end(), w->objectName()) != vecIgnoreObjects.end()) {
            continue;
        }
        QFont font = w->font();
        // A stylesheet rule such as `font-size: Npx` leaves the widget with a
        // pixel-sized font, which reports no point size; the assert that used
        // to sit here aborted the whole GUI the moment a theme did that --
        // selecting DeFCon Dark killed the process in OverviewPage. Convert
        // instead, and skip the widget when no size can be derived: one
        // unscaled widget beats a dead process. (dash#7465, adapted.)
        const std::optional<double> base_size{EffectivePointSize(font, w->logicalDpiY())};
        if (!base_size) {
            continue;
        }
        ++nUpdatable;
        font.setFamily(qApp->font().family());
        font.setWeight(normal_weight);
        font.setStyleName(style_name);
        font.setStyle(qApp->font().style());

        // Insert/Get the default font size of the widget. Stored exactly as
        // converted; EffectivePointSize only ever returns a value above zero,
        // so the old std::max(1, ...) clamp guarded nothing the scaler needs.
        auto itDefault = mapWidgetDefaultFontSizes.emplace(w, *base_size);

        auto it = mapFontUpdates.find(w);
        if (it != mapFontUpdates.end()) {
            int nSize = std::get<2>(it->second);
            if (nSize == -1) {
                // An explicit mapFontUpdates override is a whole-point size and
                // stays one, so the stored default is rounded on the way into
                // getFont(). Only the unscaled path below gets the exact value.
                nSize = std::max(1, qRound(itDefault.first->second));
            }
            const QFont::Weight weight = std::get<0>(it->second) == FontWeight::Bold ? getFontWeightBold() : normal_weight;
            font = getFont(weight, std::get<1>(it->second), nSize);
            // A responsive label owns its fitted point size. Global Appearance
            // updates still supply family/style/weight, but must not undo that
            // fit at every dialog construction and start a resize feedback loop.
            if (std::get<3>(it->second)) font.setPointSizeF(*base_size);
        } else {
            font.setPointSizeF(getScaledFontSize(itDefault.first->second));
        }

        if (w->font() != font) {
            auto itWidgetFont = mapWidgetFonts.emplace(w, font);
            assert(itWidgetFont.second);
            ++nUpdated;
        }
    }
    qDebug().nospace() << __func__ << " - widget counts: updated/updatable/total(" << nUpdated << "/" << nUpdatable << "/" << qApp->allWidgets().size() << ")"
             << ", removed items: mapWidgetDefaultFontSizes/mapFontUpdates(" << nRemovedDefaultFonts << "/" << nRemovedFontUpdates << ")";

    // Perform the required font updates
    // NOTE: This is done as separate step to avoid scaling issues due to font inheritance
    //       hence all fonts are calculated and stored in mapWidgetFonts above.
    for (auto it : mapWidgetFonts) {
        it.first->setFont(it.second);
    }

    // Scale the global font size for the classes in the map below.
    //
    // std::optional<double> rather than an int with a -1 sentinel: the size is
    // now stored exactly as converted, and "not captured yet" must stay
    // distinguishable from any real value without comparing a double against a
    // magic number.
    static std::map<std::string, std::optional<double>> mapClassFontUpdates{
        {"QTipLabel", std::nullopt}, {"QMenu", std::nullopt}, {"QMessageBox", std::nullopt}
    };
    // These fonts belong to no widget, so the primary screen supplies the DPI
    // for any pixel-to-point conversion.
    const QScreen* primary_screen{QGuiApplication::primaryScreen()};
    const int screen_dpi_y{primary_screen ? qRound(primary_screen->logicalDotsPerInchY()) : 0};
    for (auto& it : mapClassFontUpdates) {
        QFont fontClass = qApp->font(it.first.c_str());
        if (!it.second) {
            const std::optional<double> class_size{EffectivePointSize(fontClass, screen_dpi_y)};
            if (!class_size) {
                // Leave the entry uncaptured and retry on the next pass.
                continue;
            }
            it.second = *class_size;
        }
        double dSize = getScaledFontSize(*it.second);
        if (fontClass.pointSizeF() != dSize) {
            fontClass.setPointSizeF(dSize);
            qApp->setFont(fontClass, it.first.c_str());
        }
    }
}

QFont getFont(FontFamily family, QFont::Weight qWeight, bool fItalic, int nPointSize)
{
    QFont font;
    if (!fontsLoaded()) {
        return font;
    }

    if (family != FontFamily::SystemDefault) {
        // The style file each weight resolves to. A weight the family does not
        // ship maps to its nearest neighbour; loadFonts() then finds that the
        // two render at the same width and offers only one of them.
        static const std::map<FontFamily, std::map<QFont::Weight, QString>> mapStyleNames{
            {FontFamily::Montserrat, {
                {QFont::Thin, "Thin"},
                {QFont::ExtraLight, "ExtraLight"},
                {QFont::Light, "Light"},
                {QFont::Medium, "Medium"},
                {QFont::DemiBold, "SemiBold"},
                {QFont::ExtraBold, "ExtraBold"},
                {QFont::Black, "Black"},
#ifdef Q_OS_MAC
                {QFont::Normal, "Regular"},
                {QFont::Bold, "Bold"},
#else
                {QFont::Normal, ""},
                {QFont::Bold, ""},
#endif
            }},
            {FontFamily::Roboto, {
                {QFont::Thin, "Thin"},
                {QFont::ExtraLight, "Thin"},
                {QFont::Light, "Light"},
                {QFont::Medium, "Medium"},
                {QFont::DemiBold, "Medium"},
                {QFont::ExtraBold, "Bold"},
                {QFont::Black, "Black"},
#ifdef Q_OS_MAC
                {QFont::Normal, "Regular"},
                {QFont::Bold, "Bold"},
#else
                {QFont::Normal, ""},
                {QFont::Bold, ""},
#endif
            }},
        };
        const auto& mapMontserratMapping = mapStyleNames.at(family);

        assert(mapMontserratMapping.count(qWeight));

#ifdef Q_OS_MAC

        QString styleName = mapMontserratMapping.at(qWeight);

        if (fItalic) {
            if (styleName == "Regular") {
                styleName = "Italic";
            } else {
                styleName += " Italic";
            }
        }

        font.setFamily(fontFamilyToString(family));
        font.setStyleName(styleName);
#else
        font.setFamily(fontFamilyToString(family) + " " + mapMontserratMapping.at(qWeight));
        font.setWeight(qWeight);
        font.setStyle(fItalic ? QFont::StyleItalic : QFont::StyleNormal);
#endif
    } else {
        font.setFamily(osDefaultFont->family());
        font.setWeight(qWeight);
        font.setStyle(fItalic ? QFont::StyleItalic : QFont::StyleNormal);
    }

    if (nPointSize != -1) {
        font.setPointSizeF(getScaledFontSize(nPointSize));
    }

    if (gArgs.GetBoolArg("-debug-ui", false)) {
        qDebug() << __func__ << ": font size: " << font.pointSizeF() << " family: " << font.family() << ", style: " << font.styleName() << ", weight:" << font.weight() << " match: " << font.exactMatch();
    }

    return font;
}

QFont getFont(QFont::Weight qWeight, bool fItalic, int nPointSize)
{
    return getFont(presentationFontFamily(), qWeight, fItalic, nPointSize);
}
QFont getFont(FontWeight weight, bool fItalic, int nPointSize)
{
    return getFont(toQFontWeight(weight), fItalic, nPointSize);
}

QFont getFontNormal()
{
    return getFont(FontWeight::Normal);
}

QFont getFontBold()
{
    return getFont(FontWeight::Bold);
}

QFont::Weight getSupportedFontWeightNormalDefault()
{
    if (!mapDefaultWeights.count(fontFamily)) {
        throw std::runtime_error(strprintf("%s: Font family not loaded: %s", __func__, fontFamilyToString(fontFamily).toStdString()));
    }
    return mapDefaultWeights[fontFamily].first;
}

QFont::Weight getSupportedFontWeightBoldDefault()
{
    if (!mapDefaultWeights.count(fontFamily)) {
        throw std::runtime_error(strprintf("%s: Font family not loaded: %s", __func__, fontFamilyToString(fontFamily).toStdString()));
    }
    return mapDefaultWeights[fontFamily].second;
}

std::vector<QFont::Weight> getSupportedWeights()
{
    assert(mapSupportedWeights.count(fontFamily));
    return mapSupportedWeights[fontFamily];
}

QFont::Weight supportedWeightFromIndex(int nIndex)
{
    auto vecWeights = getSupportedWeights();
    assert(vecWeights.size() > uint64_t(nIndex));
    return vecWeights[nIndex];
}

int supportedWeightToIndex(QFont::Weight weight)
{
    auto vecWeights = getSupportedWeights();
    for (uint64_t index = 0; index < vecWeights.size(); ++index) {
        if (weight == vecWeights[index]) {
            return index;
        }
    }
    return -1;
}

bool isSupportedWeight(const QFont::Weight weight)
{
    return supportedWeightToIndex(weight) != -1;
}

QString getActiveTheme()
{
    QSettings settings;
    QString theme = settings.value("theme", defaultTheme).toString();
    if (const auto it = mapLegacyThemeNames.find(theme); it != mapLegacyThemeNames.end()) {
        theme = it->second;
    }
    if (!isValidTheme(theme)) {
        return defaultTheme;
    }
    return theme;
}

void migrateThemeSetting()
{
    QSettings settings;
    const QString stored = settings.value("theme", "").toString();
    const auto it = mapLegacyThemeNames.find(stored);
    if (it != mapLegacyThemeNames.end()) {
        settings.setValue("theme", it->second);
    }
}

bool dashThemeActive()
{
    QSettings settings;
    QString theme = settings.value("theme", defaultTheme).toString();
    return theme != traditionalTheme;
}

void loadTheme(bool fForce)
{
    setApplicationFont();
    loadStyleSheet(fForce);
    updateFonts();
    updateMacFocusRects();
}

void disableMacFocusRect(const QWidget* w)
{
#ifdef Q_OS_MAC
    for (const auto& c : w->findChildren<QWidget*>()) {
        if (c->testAttribute(Qt::WA_MacShowFocusRect)) {
            c->setAttribute(Qt::WA_MacShowFocusRect, !dashThemeActive());
            setRectsDisabled.emplace(c);
        }
    }
#endif
}

void updateMacFocusRects()
{
#ifdef Q_OS_MAC
    QWidgetList allWidgets = QApplication::allWidgets();
    auto it = setRectsDisabled.begin();
    while (it != setRectsDisabled.end()) {
        if (allWidgets.contains(*it)) {
            (*it)->setAttribute(Qt::WA_MacShowFocusRect, !dashThemeActive());
            ++it;
        } else {
            it = setRectsDisabled.erase(it);
        }
    }
#endif
}

void updateButtonGroupShortcuts(QButtonGroup* buttonGroup)
{
    if (buttonGroup == nullptr) {
        return;
    }
#ifdef Q_OS_MAC
    auto modifier = "Ctrl";
#else
    auto modifier = "Alt";
#endif
    int nKey = 1;
    for (auto button : buttonGroup->buttons()) {
        if (button->isVisible()) {
            button->setShortcut(QKeySequence(QString("%1+%2").arg(modifier).arg(nKey++)));
        } else {
            button->setShortcut(QKeySequence());
        }
    }
}

void setClipboard(const QString& str)
{
    QClipboard* clipboard = QApplication::clipboard();
    clipboard->setText(str, QClipboard::Clipboard);
    if (clipboard->supportsSelection()) {
        clipboard->setText(str, QClipboard::Selection);
    }
}

fs::path QStringToPath(const QString &path)
{
    return fs::u8path(path.toStdString());
}

QString PathToQString(const fs::path &path)
{
    return QString::fromStdString(path.u8string());
}

QString NetworkToQString(Network net)
{
    switch (net) {
    case NET_UNROUTABLE: return QObject::tr("Unroutable");
    case NET_IPV4: return "IPv4";
    case NET_IPV6: return "IPv6";
    case NET_ONION: return "Onion";
    case NET_I2P: return "I2P";
    case NET_CJDNS: return "CJDNS";
    case NET_INTERNAL: return QObject::tr("Internal");
    case NET_MAX: assert(false);
    } // no default case, so the compiler can warn about missing cases
    assert(false);
}

QString ConnectionTypeToQString(ConnectionType conn_type, bool prepend_direction)
{
    QString prefix;
    if (prepend_direction) {
        prefix = (conn_type == ConnectionType::INBOUND) ?
                     /*: An inbound connection from a peer. An inbound connection
                         is a connection initiated by a peer. */
                     QObject::tr("Inbound") :
                     /*: An outbound connection to a peer. An outbound connection
                         is a connection initiated by us. */
                     QObject::tr("Outbound") + " ";
    }
    switch (conn_type) {
    case ConnectionType::INBOUND: return prefix;
    //: Peer connection type that relays all network information.
    case ConnectionType::OUTBOUND_FULL_RELAY: return prefix + QObject::tr("Full Relay");
    /*: Peer connection type that relays network information about
        blocks and not transactions or addresses. */
    case ConnectionType::BLOCK_RELAY: return prefix + QObject::tr("Block Relay");
    //: Peer connection type established manually through one of several methods.
    case ConnectionType::MANUAL: return prefix + QObject::tr("Manual");
    //: Short-lived peer connection type that tests the aliveness of known addresses.
    case ConnectionType::FEELER: return prefix + QObject::tr("Feeler");
    //: Short-lived peer connection type that solicits known addresses from a peer.
    case ConnectionType::ADDR_FETCH: return prefix + QObject::tr("Address Fetch");
    } // no default case, so the compiler can warn about missing cases
    assert(false);
}

QString formatDurationStr(std::chrono::seconds dur)
{
    using days = std::chrono::duration<int, std::ratio<86400>>; // can remove this line after C++20
    const auto d{std::chrono::duration_cast<days>(dur)};
    const auto h{std::chrono::duration_cast<std::chrono::hours>(dur - d)};
    const auto m{std::chrono::duration_cast<std::chrono::minutes>(dur - d - h)};
    const auto s{std::chrono::duration_cast<std::chrono::seconds>(dur - d - h - m)};
    QStringList str_list;
    if (auto d2{d.count()}) str_list.append(QObject::tr("%1 d").arg(d2));
    if (auto h2{h.count()}) str_list.append(QObject::tr("%1 h").arg(h2));
    if (auto m2{m.count()}) str_list.append(QObject::tr("%1 m").arg(m2));
    const auto s2{s.count()};
    if (s2 || str_list.empty()) str_list.append(QObject::tr("%1 s").arg(s2));
    return str_list.join(" ");
}

QString FormatPeerAge(std::chrono::seconds time_connected)
{
    const auto time_now{GetTime<std::chrono::seconds>()};
    const auto age{time_now - time_connected};
    if (age >= 24h) return QObject::tr("%1 d").arg(age / 24h);
    if (age >= 1h) return QObject::tr("%1 h").arg(age / 1h);
    if (age >= 1min) return QObject::tr("%1 m").arg(age / 1min);
    return QObject::tr("%1 s").arg(age / 1s);
}

QString formatServicesStr(quint64 mask)
{
    QStringList strList;

    for (const auto& flag : serviceFlagsToStr(mask)) {
        strList.append(QString::fromStdString(flag));
    }

    if (strList.size())
        return strList.join(", ");
    else
        return QObject::tr("None");
}

QString formatPingTime(std::chrono::microseconds ping_time)
{
    return (ping_time == std::chrono::microseconds::max() || ping_time == 0us) ?
        QObject::tr("N/A") :
        QObject::tr("%1 ms").arg(QString::number((int)(count_microseconds(ping_time) / 1000), 10));
}

QString formatTimeOffset(int64_t nTimeOffset)
{
  return QObject::tr("%1 s").arg(QString::number((int)nTimeOffset, 10));
}

QString formatNiceTimeOffset(qint64 secs)
{
    // Represent time from last generated block in human readable text
    QString timeBehindText;
    const int HOUR_IN_SECONDS = 60*60;
    const int DAY_IN_SECONDS = 24*60*60;
    const int WEEK_IN_SECONDS = 7*24*60*60;
    const int YEAR_IN_SECONDS = 31556952; // Average length of year in Gregorian calendar
    if(secs < 60)
    {
        timeBehindText = QObject::tr("%n second(s)","",secs);
    }
    else if(secs < 2*HOUR_IN_SECONDS)
    {
        timeBehindText = QObject::tr("%n minute(s)","",secs/60);
    }
    else if(secs < 2*DAY_IN_SECONDS)
    {
        timeBehindText = QObject::tr("%n hour(s)","",secs/HOUR_IN_SECONDS);
    }
    else if(secs < 2*WEEK_IN_SECONDS)
    {
        timeBehindText = QObject::tr("%n day(s)","",secs/DAY_IN_SECONDS);
    }
    else if(secs < YEAR_IN_SECONDS)
    {
        timeBehindText = QObject::tr("%n week(s)","",secs/WEEK_IN_SECONDS);
    }
    else
    {
        qint64 years = secs / YEAR_IN_SECONDS;
        qint64 remainder = secs % YEAR_IN_SECONDS;
        timeBehindText = QObject::tr("%1 and %2").arg(QObject::tr("%n year(s)", "", years)).arg(QObject::tr("%n week(s)","", remainder/WEEK_IN_SECONDS));
    }
    return timeBehindText;
}

QString formatBytes(uint64_t bytes)
{
    if (bytes < 1'000)
        return QObject::tr("%1 B").arg(bytes);
    if (bytes < 1'000'000)
        return QObject::tr("%1 kB").arg(bytes / 1'000);
    if (bytes < 1'000'000'000)
        return QObject::tr("%1 MB").arg(bytes / 1'000'000);

    return QObject::tr("%1 GB").arg(bytes / 1'000'000'000);
}

qreal calculateIdealFontSize(int width, const QString& text, QFont font, qreal minPointSize, qreal font_size) {
    while(font_size >= minPointSize) {
        font.setPointSizeF(font_size);
        QFontMetrics fm(font);
        if (TextWidth(fm, text) < width) {
            break;
        }
        font_size -= 0.5;
    }
    return font_size;
}

void ClickableLabel::mouseReleaseEvent(QMouseEvent *event)
{
    Q_EMIT clicked(event->pos());
}

void ClickableProgressBar::mouseReleaseEvent(QMouseEvent *event)
{
    Q_EMIT clicked(event->pos());
}

bool ItemDelegate::eventFilter(QObject *object, QEvent *event)
{
    if (event->type() == QEvent::KeyPress) {
        const int key{static_cast<QKeyEvent*>(event)->key()};
        if (key == Qt::Key_Escape) {
            Q_EMIT keyEscapePressed();
        }
        if (m_tab_moves_on && (key == Qt::Key_Tab || key == Qt::Key_Backtab)) return false;
    }
    return QItemDelegate::eventFilter(object, event);
}

void PolishProgressDialog(QProgressDialog* dialog)
{
#ifdef Q_OS_MAC
    // Workaround for macOS-only Qt bug; see: QTBUG-65750, QTBUG-70357.
    const int margin = TextWidth(dialog->fontMetrics(), ("X"));
    dialog->resize(dialog->width() + 2 * margin, dialog->height());
#endif
    // QProgressDialog estimates the time the operation will take (based on time
    // for steps), and only shows itself if that estimate is beyond minimumDuration.
    // The default minimumDuration value is 4 seconds, and it could make users
    // think that the GUI is frozen.
    dialog->setMinimumDuration(0);
}

int TextWidth(const QFontMetrics& fm, const QString& text)
{
    return fm.horizontalAdvance(text);
}

void fitWindowToScreen(QWidget* window, bool center)
{
    if (!window->isWindow() || !window->windowHandle() || !window->windowHandle()->isExposed()
        || window->isMinimized() || window->isMaximized() || window->isFullScreen()) return;
    const QScreen* display = window->screen();
    if (!display) return;
    if (window->layout()) window->layout()->activate();
    const QRect available = display->availableGeometry();
    if (available.isEmpty()) return;

    // Work in logical pixels throughout, including the native title bar/borders.
    const QSize frame_extra = window->frameGeometry().size() - window->size();
    const QSize client_limit = (available.size() - frame_extra).expandedTo(QSize(1, 1));
    window->resize(window->size().boundedTo(client_limit));
    const QRect frame = window->frameGeometry();
    QPoint position = center ? available.center() - QRect(QPoint(), frame.size()).center() : frame.topLeft();
    position.setX(std::clamp(position.x(), available.left(), std::max(available.left(), available.right() - frame.width() + 1)));
    position.setY(std::clamp(position.y(), available.top(), std::max(available.top(), available.bottom() - frame.height() + 1)));
    window->move(window->pos() + position - frame.topLeft());
}

void LogQtInfo()
{
#ifdef QT_STATIC
    const std::string qt_link{"static"};
#else
    const std::string qt_link{"dynamic"};
#endif
    // TODO replace instances of LogPrintf with LogInfo once 28318 is merged
    LogPrintf("Qt %s (%s), plugin=%s\n", qVersion(), qt_link, QGuiApplication::platformName().toStdString());
    const auto static_plugins = QPluginLoader::staticPlugins();
    if (static_plugins.empty()) {
        LogPrintf("No static plugins.\n");
    } else {
        LogPrintf("Static plugins:\n");
        for (const QStaticPlugin& p : static_plugins) {
            QJsonObject meta_data = p.metaData();
            const std::string plugin_class = meta_data.take(QString("className")).toString().toStdString();
            const int plugin_version = meta_data.take(QString("version")).toInt();
            LogPrintf(" %s, version %d\n", plugin_class, plugin_version);
        }
    }

    LogPrintf("Style: %s / %s\n", QApplication::style()->objectName().toStdString(), QApplication::style()->metaObject()->className());
    LogPrintf("System: %s, %s\n", QSysInfo::prettyProductName().toStdString(), QSysInfo::buildAbi().toStdString());
    for (const QScreen* s : QGuiApplication::screens()) {
        LogPrintf("Screen: %s %dx%d, pixel ratio=%.1f\n", s->name().toStdString(), s->size().width(), s->size().height(), s->devicePixelRatio());
    }
}

void PopupMenu(QMenu* menu, const QPoint& point, QAction* at_action)
{
    // The qminimal plugin does not provide window system integration.
    if (QApplication::platformName() == "minimal") return;
    menu->popup(point, at_action);
}

QDateTime StartOfDay(const QDate& date)
{
    return date.startOfDay();
}

bool HasPixmap(const QLabel* label)
{
    return !label->pixmap(Qt::ReturnByValue).isNull();
}

QImage GetImage(const QLabel* label)
{
    if (!HasPixmap(label)) {
        return QImage();
    }

    return label->pixmap(Qt::ReturnByValue).toImage();
}

QString MakeHtmlLink(const QString& source, const QString& link)
{
    return QString(source).replace(
        link,
        QLatin1String("<a href=\"") + link + QLatin1String("\">") + link + QLatin1String("</a>"));
}

void PrintSlotException(
    const std::exception* exception,
    const QObject* sender,
    const QObject* receiver)
{
    std::string description = sender->metaObject()->className();
    description += "->";
    description += receiver->metaObject()->className();
    PrintExceptionContinue(std::make_exception_ptr(exception), description.c_str());
}

} // namespace GUIUtil
