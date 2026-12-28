// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/starfieldwidget.h>

#include <qt/wavebackdrop.h>

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QBrush>
#include <QElapsedTimer>
#include <QEvent>
#include <QImage>
#include <QLabel>
#include <QLinearGradient>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QRadialGradient>
#include <QRandomGenerator>
#include <QRegion>
#include <QStyle>
#include <QStyleOption>
#include <QTimer>
#include <QToolBar>
#include <QTransform>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
//! A shooting star comes at random, this long after the one before it (or after the sky appeared).
constexpr int SHOOTING_GAP_MIN_MS = 45000;
constexpr int SHOOTING_GAP_MAX_MS = 180000;
constexpr qint64 SHOOTING_MS = 900;
constexpr int SHOOTING_FRAME_MS = 33;
constexpr qreal SHOOTING_TAIL = 90;
} // namespace

StarfieldWidget::StarfieldWidget(QWidget* parent) :
    QWidget(parent), m_timer(new QTimer(this))
{
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, &StarfieldWidget::onTimer);
}

void StarfieldWidget::setBackdrop(Backdrop backdrop)
{
    if (m_backdrop == backdrop) return;
    m_backdrop = backdrop;
    // A classic theme keeps no picture.
    m_wave = QPixmap();
    m_calm_wave = QPixmap();
    m_stars.clear();
    m_star_places.clear();
    updateTimer();
    update();
}

qint64 StarfieldWidget::clockMilliseconds() const
{
    static const QElapsedTimer clock = [] {
        QElapsedTimer started;
        started.start();
        return started;
    }();
    return clock.elapsed();
}

bool StarfieldWidget::mayMove() const
{
    const QWidget* top = window();
    return m_backdrop == Backdrop::NIGHT_SKY && isVisible() && !top->isMinimized() && top->isActiveWindow();
}

void StarfieldWidget::updateTimer()
{
    if (mayMove()) {
        if (!m_timer->isActive()) m_timer->start(QRandomGenerator::global()->bounded(SHOOTING_GAP_MIN_MS, SHOOTING_GAP_MAX_MS));
        return;
    }
    m_timer->stop();
    // One in flight would stay on a still window like a scratch.
    m_shooting_started = -1;
    if (!m_shooting_drawn.isEmpty()) update(m_shooting_drawn);
}

void StarfieldWidget::onTimer()
{
    m_timer->stop();
    if (!mayMove()) return updateTimer();
    if (m_shooting_started < 0 && !m_wave_area.isEmpty()) {
        QRandomGenerator* random = QRandomGenerator::global();
        const qreal width = m_wave_area.width(), height = m_wave_area.height();
        m_shooting_started = clockMilliseconds();
        // From the upper part down to the right, or to the left, and mostly within the area
        const bool to_the_right = random->bounded(2) == 1;
        m_shooting_from = QPointF(width * ((to_the_right ? 0.05 : 0.45) + random->bounded(0.5)), height * (0.02 + random->bounded(0.35)));
        const qreal way = 260 + random->bounded(160.0), fall = 0.35 + random->bounded(0.35); // logical pixels, radians
        m_shooting_way = QPointF((to_the_right ? 1 : -1) * way * std::cos(fall), way * std::sin(fall));
    }
    // What the last step drew goes, and the next one is drawn.
    const qreal progress = flight();
    update(m_shooting_drawn.united(flightRect(progress)));
    if (progress >= 1) m_shooting_started = -1;
    if (m_shooting_started >= 0) m_timer->start(SHOOTING_FRAME_MS); else updateTimer();
}

qreal StarfieldWidget::flight() const
{
    return m_shooting_started < 0 ? 1 : static_cast<qreal>(clockMilliseconds() - m_shooting_started) / SHOOTING_MS;
}

QRect StarfieldWidget::flightRect(qreal progress) const
{
    if (progress < 0 || progress >= 1) return QRect();
    const QPointF head = m_wave_area.topLeft() + m_shooting_from + m_shooting_way * progress;
    const QPointF tail = head - m_shooting_way / std::hypot(m_shooting_way.x(), m_shooting_way.y()) * SHOOTING_TAIL;
    return QRectF(QPointF(std::min(head.x(), tail.x()), std::min(head.y(), tail.y())),
                  QPointF(std::max(head.x(), tail.x()), std::max(head.y(), tail.y()))).adjusted(-3, -3, 3, 3).toAlignedRect() & m_wave_area;
}

void StarfieldWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    window()->installEventFilter(this);
    updateTimer();
}

void StarfieldWidget::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    updateTimer();
}

bool StarfieldWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == window() && (event->type() == QEvent::ActivationChange || event->type() == QEvent::WindowStateChange)) updateTimer();
    return QWidget::eventFilter(watched, event);
}

QRect StarfieldWidget::waveArea() const
{
    // The sidebar is opaque and the picture is composed for the pages: it
    // starts where the sidebar ends, on whichever side that is.
    QRect area = rect();
    const auto* bar = findChild<QToolBar*>(QStringLiteral("navigationToolBar"), Qt::FindDirectChildrenOnly);
    if (bar != nullptr && !bar->isHidden() && bar->orientation() == Qt::Vertical) {
        const QRect taken = bar->geometry();
        if (taken.center().x() < area.center().x()) {
            area.setLeft(std::max(area.left(), taken.right() + 1));
        } else {
            area.setRight(std::min(area.right(), taken.left() - 1));
        }
    }
    return area;
}

namespace {
QVector<QWidget*>& glassCards()
{
    static QVector<QWidget*> cards;
    return cards;
}
} // namespace

void StarfieldWidget::addGlassCard(QWidget* card)
{
    if (glassCards().contains(card)) return;
    glassCards().append(card);
    QObject::connect(card, &QObject::destroyed, [card] { glassCards().removeOne(card); });
}

QRect StarfieldWidget::shownPart(const QWidget& widget, const QRect& part) const
{
    QRect shown(widget.mapTo(this, part.topLeft()), part.size());
    for (const QWidget* up = &widget; up != this; up = up->parentWidget()) shown &= QRect(up->mapTo(this, QPoint(0, 0)), up->size());
    return shown;
}

std::vector<QRect> StarfieldWidget::cardsIn(const QRegion& region, const QRect& area) const
{
    // A card is not opaque, so Qt repaints what is under it whenever it moves,
    // changes its size, appears or goes: its place is looked up then.
    std::vector<QRect> cards;
    for (const QWidget* card : glassCards()) {
        if (!card->isVisible() || !isAncestorOf(card)) continue;
        const QRect shown = shownPart(*card, card->rect()) & area;
        if (region.intersects(shown)) cards.push_back(shown);
    }
    return cards;
}

std::vector<QRect> StarfieldWidget::textsIn(const QRegion& region) const
{
    // Those of a window of its own that a page has opened are not here. What an opaque widget covers does not matter.
    std::vector<QRect> texts;
    for (const QLabel* label : findChildren<QLabel*>()) {
        if (!label->isVisible() || !isAncestorOf(label) || label->text().trimmed().isEmpty()) continue;
        // No further than what Qt paints again when the words change or go: what is behind them would stay as it was beyond that.
        const QRect within = label->contentsRect();
        const QSize words = label->wordWrap() ? within.size() : label->sizeHint().boundedTo(within.size());
        const QRect shown = shownPart(*label, QStyle::alignedRect(label->layoutDirection(), label->alignment(), words, within).adjusted(-2, -2, 2, 2) & within);
        if (region.intersects(shown)) texts.push_back(shown);
    }
    for (const QAbstractButton* button : findChildren<QAbstractButton*>()) {
        if (!button->isVisible() || !isAncestorOf(button) || button->text().isEmpty()) continue;
        const QRect shown = shownPart(*button, button->rect());
        if (region.intersects(shown)) texts.push_back(shown);
    }
    for (const QAbstractItemView* view : findChildren<QAbstractItemView*>()) {
        if (!view->isVisible() || !isAncestorOf(view) || view->model() == nullptr || view->model()->rowCount(view->rootIndex()) == 0) continue;
        const QRect last = view->visualRect(view->model()->index(view->model()->rowCount(view->rootIndex()) - 1, 0, view->rootIndex()));
        QRect rows = view->viewport()->rect();
        rows.setBottom(std::min(rows.bottom(), last.bottom()));
        const QRect shown = shownPart(*view->viewport(), rows);
        if (region.intersects(shown)) texts.push_back(shown);
    }
    return texts;
}

void StarfieldWidget::paintStars(QPainter& painter, const QRect& area, const std::vector<QRect>& cards, const std::vector<QRect>& texts, const QRegion& region)
{
    using NightSky::Place;
    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setRenderHint(QPainter::Antialiasing);
    QRegion open(area); // a glow reaches further than its star, but not behind text
    for (const QRect& text : texts) open -= text;
    for (size_t i = 0; i < m_stars.size(); ++i) {
        const NightSky::Star& star = m_stars[i];
        const QPointF at = star.at + area.topLeft();
        const auto around = [&at](qreal radius) { return QRectF(at.x() - radius, at.y() - radius, 2 * radius, 2 * radius).toAlignedRect(); };
        const QRect box = around(star.glows ? NightSky::GLOW_RADIUS : star.radius + 1), core_box = around(star.radius);
        if (!region.intersects(box)) continue;
        // The whole star goes by where its middle is, so none is cut in two. One that reaches behind text does not show.
        const QPoint middle(static_cast<int>(at.x()), static_cast<int>(at.y()));
        const bool on_card = std::any_of(cards.begin(), cards.end(), [&](const QRect& card) { return card.contains(middle); });
        const bool behind_text = std::any_of(texts.begin(), texts.end(), [&](const QRect& text) { return text.intersects(core_box); });
        const Place place = behind_text ? Place::TEXT : on_card ? Place::CARD : Place::OPEN;
        // Only a part of it can be repainted now, with another brightness than the rest has: then all of it is, next.
        if (std::exchange(m_star_places[i], place) != place && !QRegion(box & area).subtracted(region).isEmpty()) update(box);
        if (place == Place::TEXT) continue;
        const NightSky::Shine shine = NightSky::shine(star, place);
        if (star.glows && shine.glow > 0) {
            QRadialGradient glow(at, NightSky::GLOW_RADIUS);
            // Like a Gaussian of a third of the radius
            for (const auto& [where, share] : {std::pair{0.0, 1.0}, {0.25, 0.75}, {0.5, 0.32}, {0.75, 0.08}, {1.0, 0.0}}) {
                QColor colour = star.tint;
                colour.setAlphaF(shine.glow * share);
                glow.setColorAt(where, colour);
            }
            painter.setBrush(glow);
            painter.setClipRegion(open);
            painter.drawEllipse(at, NightSky::GLOW_RADIUS, NightSky::GLOW_RADIUS);
            painter.setClipRect(area);
        }
        QColor core = star.tint;
        core.setAlphaF(shine.core);
        painter.setBrush(core);
        painter.drawEllipse(at, star.radius, star.radius);
    }
    painter.restore();
}

void StarfieldWidget::paintShootingStar(QPainter& painter, const std::vector<QRect>& texts, qreal progress) const
{
    if (progress < 0 || progress >= 1) return;
    const QPointF head = m_wave_area.topLeft() + m_shooting_from + m_shooting_way * progress;
    const QPointF tail = head - m_shooting_way / std::hypot(m_shooting_way.x(), m_shooting_way.y()) * SHOOTING_TAIL;
    // Its head is bright: behind text it does not show.
    QRegion open(m_wave_area);
    for (const QRect& text : texts) open -= text;
    if (open.isEmpty()) return;
    QLinearGradient trail(tail, head);
    const int alpha = static_cast<int>(255 * 0.85 * std::sin(progress * 3.14159265));
    trail.setColorAt(0, QColor(203, 220, 255, 0));
    trail.setColorAt(0.7, QColor(203, 220, 255, alpha / 3));
    trail.setColorAt(1, QColor(255, 255, 255, alpha));
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setClipRegion(open);
    painter.setPen(QPen(QBrush(trail), 1.4, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(tail, head);
    painter.restore();
}

void StarfieldWidget::paintEvent(QPaintEvent* event)
{
    // A stylesheet does not paint a QWidget subclass automatically. Ask the
    // active style for the background first.
    QStyleOption option;
    option.initFrom(this);
    QPainter painter(this);
    style()->drawPrimitive(QStyle::PE_Widget, &option, &painter, this);
    if (m_backdrop == Backdrop::NONE) return;
    const QRect area = waveArea();
    if (area.isEmpty()) return;
    const qreal dpr = devicePixelRatioF();
    const QSize pixels(static_cast<int>(std::ceil(area.width() * dpr)), static_cast<int>(std::ceil(area.height() * dpr)));
    if (m_wave.size() != pixels || !qFuzzyCompare(m_wave.devicePixelRatioF(), dpr)) {
        if (m_backdrop == Backdrop::WAVES) {
            m_wave = QPixmap::fromImage(WaveBackdrop::render(pixels, dpr));
            m_calm_wave = QPixmap();
        } else {
            m_wave = QPixmap::fromImage(NightSky::renderGround(pixels, dpr));
            m_stars = NightSky::stars(area.size());
            m_star_places.assign(m_stars.size(), NightSky::Place::OPEN);
        }
        ++m_wave_redraws;
    }
    // The sidebar moved the area (a wider wallet selector, a layout
    // direction): this event may cover a part only, the rest follows.
    if (area != m_wave_area) {
        m_wave_area = area;
        update();
    }
    painter.drawPixmap(area.topLeft(), m_wave);
    if (m_backdrop != Backdrop::NIGHT_SKY) {
        QRegion behind_text;
        for (const QRect& text : textsIn(event->region())) behind_text += text & area;
        if (behind_text.isEmpty()) return;
        if (m_calm_wave.isNull()) m_calm_wave = QPixmap::fromImage(WaveBackdrop::render(pixels, dpr, /*highlights=*/false));
        painter.setClipRegion(behind_text);
        painter.drawPixmap(area.topLeft(), m_calm_wave);
        return;
    }
    QRegion nearby = event->region();
    constexpr int reach = static_cast<int>(NightSky::GLOW_RADIUS) + 3; // from the edge of a glow over its star's other side
    for (const QRect& part : event->region()) nearby += part.adjusted(-reach, -reach, reach, reach);
    const std::vector<QRect> cards = cardsIn(nearby, area);
    painter.setClipRect(area);
    const std::vector<QRect> texts = textsIn(nearby);
    paintStars(painter, area, cards, texts, event->region());
    const qreal progress = flight(); // one look at the clock, for what is drawn and for where
    paintShootingStar(painter, texts, progress);
    m_shooting_drawn -= event->region(); // what was there is gone now
    m_shooting_drawn += event->region().intersected(flightRect(progress));
}
