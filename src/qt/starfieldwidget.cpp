// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/starfieldwidget.h>

#include <qt/wavebackdrop.h>

#include <QBrush>
#include <QImage>
#include <QPaintEvent>
#include <QPainter>
#include <QRegion>
#include <QStyle>
#include <QStyleOption>
#include <QToolBar>
#include <QTransform>
#include <QVector>

#include <algorithm>
#include <cmath>

StarfieldWidget::StarfieldWidget(QWidget* parent) :
    QWidget(parent)
{
}

void StarfieldWidget::setWaves(bool waves)
{
    if (m_waves == waves) return;
    m_waves = waves;
    // A classic theme keeps no picture.
    m_wave = QPixmap();
    m_glass = QPixmap();
    update();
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
//! The corners of the page cards in the stylesheet
constexpr qreal CARD_RADIUS = 10;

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

void StarfieldWidget::paintGlass(QPainter& painter, const QRect& area, const QRegion& region)
{
    // A card is not opaque, so Qt repaints what is under it whenever it moves,
    // changes its size, appears or goes: its place is looked up then.
    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setRenderHint(QPainter::Antialiasing);
    for (const QWidget* card : glassCards()) {
        if (!card->isVisible() || !isAncestorOf(card)) continue;
        const QRect place(card->mapTo(this, QPoint(0, 0)), card->size());
        QRect shown = place & area; // a scroll area cuts it off
        for (const QWidget* up = card->parentWidget(); up != this; up = up->parentWidget()) shown &= QRect(up->mapTo(this, QPoint(0, 0)), up->size());
        if (!region.intersects(shown)) continue;
        if (m_glass.isNull()) {
            QImage blurred = WaveBackdrop::renderBlurred(m_wave.size(), m_wave.devicePixelRatioF());
            if (blurred.isNull()) break; // then the cards let the waves through as they are
            blurred.setDevicePixelRatio(1); // a brush goes by the pixels, scaled below
            m_glass = QPixmap::fromImage(blurred);
            ++m_glass_redraws;
        }
        QBrush brush(m_glass);
        const qreal scale = 1 / m_wave.devicePixelRatioF();
        brush.setTransform(QTransform::fromTranslate(area.left(), area.top()).scale(scale, scale));
        painter.setClipRect(shown);
        painter.setBrush(brush);
        painter.drawRoundedRect(place, CARD_RADIUS, CARD_RADIUS);
    }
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
    if (!m_waves) return;
    const QRect area = waveArea();
    if (area.isEmpty()) return;
    const qreal dpr = devicePixelRatioF();
    const QSize pixels(static_cast<int>(std::ceil(area.width() * dpr)), static_cast<int>(std::ceil(area.height() * dpr)));
    if (m_wave.size() != pixels || !qFuzzyCompare(m_wave.devicePixelRatioF(), dpr)) {
        m_wave = QPixmap::fromImage(WaveBackdrop::render(pixels, dpr));
        ++m_wave_redraws;
        m_glass = QPixmap();
    }
    // The sidebar moved the area (a wider wallet selector, a layout
    // direction): this event may cover a part only, the rest follows.
    if (area != m_wave_area) {
        m_wave_area = area;
        update();
    }
    painter.drawPixmap(area.topLeft(), m_wave);
    paintGlass(painter, area, event->region());
}
