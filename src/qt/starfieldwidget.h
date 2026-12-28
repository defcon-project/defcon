// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QT_STARFIELDWIDGET_H
#define BITCOIN_QT_STARFIELDWIDGET_H

#include <QPixmap>
#include <QRect>
#include <QWidget>

class QPainter;
class QRegion;

/**
 * What stands behind the pages in Abyss: the wave backdrop (WaveBackdrop), one
 * still picture for the area beside the sidebar. Under the page cards, which
 * are matte glass, it shows a blurred copy of that picture. The caller says
 * whether the theme has it; no node, wallet or setting is read here, and
 * nothing moves. The stylesheet still owns the background colour.
 */
class StarfieldWidget : public QWidget
{
    Q_OBJECT

public:
    explicit StarfieldWidget(QWidget* parent = nullptr);

    /** Whether the waves show; a classic theme has none. */
    void setWaves(bool waves);
    bool waves() const { return m_waves; }
    /** A page card that is matte glass in Abyss: the backdrop of the window it
     *  is in paints the blurred waves under it, wherever it stands by then. The
     *  card's own fill, of the stylesheet, lets them through. */
    static void addGlassCard(QWidget* card);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    friend class AbyssTests;
    /** What the wave backdrop covers: the widget without the opaque sidebar. */
    QRect waveArea() const;
    void paintGlass(QPainter& painter, const QRect& area, const QRegion& region);

    QPixmap m_wave;         //!< The wave backdrop for m_wave_area's size and the pixel ratio.
    QRect m_wave_area;      //!< Where the wave backdrop was last painted.
    int m_wave_redraws{0};  //!< How often the wave backdrop was computed; tests watch it.
    QPixmap m_glass;        //!< Its blurred copy, for the same size and pixel ratio, once a card needs it.
    int m_glass_redraws{0}; //!< How often that was computed; tests watch it.
    bool m_waves{false};
};

#endif // BITCOIN_QT_STARFIELDWIDGET_H
