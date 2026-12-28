// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QT_NIGHTSKY_H
#define BITCOIN_QT_NIGHTSKY_H

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QSize>

#include <vector>

/**
 * The other backdrop of Abyss, which the user can choose: a still, deep blue
 * night sky with a faint Milky Way and fine stars. Computed, not shipped as a
 * picture, and the same on every start: a larger window shows more of the same
 * stars. No node, wallet, clock or setting is read here.
 */
namespace NightSky {
//! The sky without its stars, as it is and as it is under a page card, whose own fill (of the stylesheet) covers a part of it.
struct Grounds {
    QImage open;
    QImage under_card;
};
/** For an area of `pixels` device pixels shown at `dpr`. Opaque; null for an empty size. */
Grounds renderGrounds(const QSize& pixels, qreal dpr);

struct Star {
    QPointF at;       //!< in logical pixels, from the area's upper left corner
    qreal radius;
    QColor tint;      //!< opaque
    qreal brightness; //!< of the tint, 0 to 1
    bool glows;       //!< one of the few brightest
};
/** The stars of an area of this size in logical pixels. */
std::vector<Star> stars(const QSize& area);

//! Where a star stands: it is sharp everywhere, but dimmer behind a card, and dimmest behind text.
enum class Place : unsigned char { OPEN, OPEN_TEXT, CARD, CARD_TEXT };
/** How much of a star shows at such a place: the opacity of its core and that at the middle of its glow. */
struct Shine {
    qreal core;
    qreal glow;
};
Shine shine(const Star& star, Place place);
//! How far a glow reaches, in logical pixels
constexpr qreal GLOW_RADIUS = 20;
} // namespace NightSky

#endif // BITCOIN_QT_NIGHTSKY_H
