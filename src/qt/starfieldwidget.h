// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QT_STARFIELDWIDGET_H
#define BITCOIN_QT_STARFIELDWIDGET_H

#include <qt/nightsky.h>

#include <QPixmap>
#include <QPointF>
#include <QRect>
#include <QRegion>
#include <QWidget>

#include <vector>

class QPainter;
class QTimer;

/**
 * What stands behind the pages in Abyss, for the area beside the sidebar: the
 * waves (WaveBackdrop), one still picture, or the night sky (NightSky). Under
 * the page cards, which are matte glass, the waves are blurred, and the stars
 * are dimmer; behind text they are dimmest. The caller says which one shows; no
 * node, wallet or setting is read here. The stylesheet still owns the
 * background colour.
 *
 * Nothing moves but a rare shooting star of the night sky: between two of them
 * nothing is drawn, and no timer runs in a window that is hidden, minimized or
 * not the active one.
 */
class StarfieldWidget : public QWidget
{
    Q_OBJECT

public:
    explicit StarfieldWidget(QWidget* parent = nullptr);

    //! A classic theme has none.
    enum class Backdrop { NONE, WAVES, NIGHT_SKY };
    void setBackdrop(Backdrop backdrop);
    Backdrop backdrop() const { return m_backdrop; }
    /** A page card that is matte glass in Abyss: the backdrop of the window it
     *  is in paints the blurred waves or the dimmer sky under it, wherever it
     *  stands by then. The card's own fill, of the stylesheet, lets them through. */
    static void addGlassCard(QWidget* card);

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    //! What a shooting star goes by; tests have their own.
    virtual qint64 clockMilliseconds() const;

private:
    friend class AbyssTests;
    /** What the backdrop covers: the widget without the opaque sidebar. */
    QRect waveArea() const;
    //! A page card on show: its place, and the part of it that is seen, as a scroll area cuts it off.
    struct Card {
        const QWidget* widget;
        QRect place;
        QRect shown;
    };
    std::vector<Card> cardsIn(const QRegion& region, const QRect& area) const;
    //! Where a widget is seen in this one, cut off by those that it stands in
    QRect shownPart(const QWidget& widget, const QRect& part) const;
    void paintGlass(QPainter& painter, const QRect& area, const std::vector<Card>& cards);
    //! Where text stands, in the cards and beside them: a label's own words, a check box or a link, and the rows of a list
    std::vector<QRect> textsIn(const QRegion& region) const;
    void paintStars(QPainter& painter, const QRect& area, const std::vector<Card>& cards, const std::vector<QRect>& texts, const QRegion& region);
    void paintShootingStar(QPainter& painter, const std::vector<Card>& cards, const std::vector<QRect>& texts, qreal progress) const;

    //! Where the shooting star is by now, 0 to 1; not in flight otherwise
    qreal flight() const;
    QRect flightRect(qreal progress) const;
    bool mayMove() const;
    void updateTimer();
    void onTimer();

    QPixmap m_wave;         //!< The waves, or the sky without its stars, for m_wave_area's size and the pixel ratio.
    QRect m_wave_area;      //!< Where that was last painted.
    int m_wave_redraws{0};  //!< How often that was computed; tests watch it.
    QPixmap m_glass;        //!< What shows of it under the cards, for the same size and pixel ratio, once a card needs it.
    int m_glass_redraws{0}; //!< How often that was computed; tests watch it.
    std::vector<NightSky::Star> m_stars;       //!< for m_wave_area's size
    std::vector<NightSky::Place> m_star_places; //!< Where each was last painted: an area that a text left can be repainted in part.
    Backdrop m_backdrop{Backdrop::NONE};

    QTimer* m_timer;               //!< Single shot: for the next shooting star, or the next step of one in flight.
    qint64 m_shooting_started{-1}; //!< by clockMilliseconds(); -1 while there is none
    QPointF m_shooting_from;       //!< from the area's upper left corner
    QPointF m_shooting_way;        //!< the whole way of its head
    QRegion m_shooting_drawn;      //!< where it was last painted, and is still seen
};

#endif // BITCOIN_QT_STARFIELDWIDGET_H
