// Copyright (c) 2026 The DeFCoN developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/nightsky.h>

#include <algorithm>
#include <cmath>
#include <random>

namespace NightSky {
namespace {
struct Colour {
    float red, green, blue; //!< 0 to 255
};

//! The night at the top, what is added towards the bottom, and the Milky Way's light where it is strongest.
constexpr Colour TOP{5, 10, 22};
constexpr Colour LOWER{3, 7, 16};
constexpr Colour MILKY{15, 24, 40};

//! The cards' own colour and how much of what is behind them it covers, both as in the stylesheet (rgba(11, 23, 39, 0.55)).
constexpr Colour CARD_FILL{11, 23, 39};
constexpr float CARD_COVER = 0.55f;
//! How a card should look on this sky: this much of this colour, the rest is the sky.
constexpr Colour CARD_LOOK{14, 28, 48};
constexpr float CARD_LOOK_SHARE = 0.42f;

//! The stars stand on a plane that never moves; the area shows its upper left corner.
constexpr double PLANE_WIDTH = 7680;
constexpr double PLANE_HEIGHT = 4320;
constexpr int PLANE_STARS = 60000;
//! Of these, the share that is there everywhere; the others are only where the Milky Way is.
constexpr double EVERYWHERE = 0.5;
constexpr uint32_t STAR_SEED = 0xDEFC0FFE;
constexpr uint32_t CLOUD_SEED = 0x4D494C4B;

//! A smooth random field on the plane, about 0 with a deviation of about 1: a random value at each corner of `cell` sized squares, and a soft way between.
//! The squares are turned by `angle`, so that those of several fields do not line up with each other or with the window.
float cloud(double x, double y, double cell, double angle, uint32_t seed)
{
    const auto corner = [seed](int64_t column, int64_t row) {
        // splitmix64, so that any corner can be asked for
        uint64_t z = (static_cast<uint64_t>(column) << 32) ^ static_cast<uint64_t>(row) ^ (static_cast<uint64_t>(seed) << 17);
        z += 0x9e3779b97f4a7c15;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
        z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
        return static_cast<float>((z ^ (z >> 31)) >> 40) / (1 << 24) * 2 - 1;
    };
    const double u = (x * std::cos(angle) - y * std::sin(angle)) / cell, v = (x * std::sin(angle) + y * std::cos(angle)) / cell;
    const int64_t column = static_cast<int64_t>(std::floor(u)), row = static_cast<int64_t>(std::floor(v));
    const auto soft = [](double t) { return static_cast<float>(t * t * t * (t * (t * 6 - 15) + 10)); };
    const float s = soft(u - column), t = soft(v - row);
    const float above = corner(column, row) + (corner(column + 1, row) - corner(column, row)) * s;
    const float below = corner(column, row + 1) + (corner(column + 1, row + 1) - corner(column, row + 1)) * s;
    return (above + (below - above) * t) * 2.4f;
}

//! The Milky Way at a point of an area of `width` by `height` logical pixels, 0 to about 1: a wide band that falls from the upper right to the lower left,
//! uneven like clouds.
float milkyWay(double x, double y, double width, double height)
{
    const double off = ((x - 0.66 * width) * 0.80 + (y - 0.45 * height) * 0.60) / (0.17 * width);
    if (off * off > 12) return 0;
    const float uneven = 0.7f * cloud(x, y, 230, 0.4, CLOUD_SEED) + 0.6f * cloud(x, y, 140, 1.3, CLOUD_SEED + 1) + 0.5f * cloud(x, y, 85, 2.2, CLOUD_SEED + 2) +
                         0.35f * cloud(x, y, 48, 0.9, CLOUD_SEED + 3) + 0.2f * cloud(x, y, 27, 1.8, CLOUD_SEED + 4);
    return static_cast<float>(std::exp(-off * off)) * std::clamp(0.62f + 0.24f * uneven, 0.0f, 1.1f);
}

//! Ordered dither, 8x8: the dark, slow gradients would band in eight bits.
constexpr unsigned char BAYER[8][8] = {
    {0, 32, 8, 40, 2, 34, 10, 42},
    {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44, 4, 36, 14, 46, 6, 38},
    {60, 28, 52, 20, 62, 30, 54, 22},
    {3, 35, 11, 43, 1, 33, 9, 41},
    {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47, 7, 39, 13, 45, 5, 37},
    {63, 31, 55, 23, 61, 29, 53, 21},
};

QRgb rounded(const Colour& colour, int x, int y)
{
    const float dither = (BAYER[y & 7][x & 7] + 0.5f) / 64.0f;
    const auto channel = [dither](float value) { return std::clamp(static_cast<int>(value + dither), 0, 255); };
    return qRgb(channel(colour.red), channel(colour.green), channel(colour.blue));
}
} // namespace

Grounds renderGrounds(const QSize& pixels, qreal dpr)
{
    const int w = pixels.width(), h = pixels.height();
    if (w <= 0 || h <= 0) return {};
    // The Milky Way has nothing finer than a few points of this grid, which are four logical pixels apart.
    const int cell = std::max(1, static_cast<int>(4 * dpr));
    const int cols = w / cell + 2, rows = h / cell + 2;
    std::vector<float> light(static_cast<size_t>(cols) * rows);
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < cols; ++x) light[static_cast<size_t>(y) * cols + x] = milkyWay(x * cell / dpr, y * cell / dpr, w / dpr, h / dpr);
    }
    Grounds grounds{QImage(w, h, QImage::Format_RGB32), QImage(w, h, QImage::Format_RGB32)};
    if (grounds.open.isNull() || grounds.under_card.isNull()) return {}; // no memory for them
    grounds.open.setDevicePixelRatio(dpr);
    grounds.under_card.setDevicePixelRatio(dpr);
    const auto behind_card = [](float sky, float look, float fill) {
        // What the card's fill has to be laid over so that the card looks as it should
        return (look * CARD_LOOK_SHARE + sky * (1 - CARD_LOOK_SHARE) - fill * CARD_COVER) / (1 - CARD_COVER);
    };
    for (int y = 0; y < h; ++y) {
        const float down = (y + 0.5f) / h;
        const float* above = &light[static_cast<size_t>(y / cell) * cols];
        const float* below = above + cols;
        const float t = static_cast<float>(y % cell) / cell;
        QRgb* open = reinterpret_cast<QRgb*>(grounds.open.scanLine(y));
        QRgb* under = reinterpret_cast<QRgb*>(grounds.under_card.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const int i = x / cell;
            const float s = static_cast<float>(x % cell) / cell;
            const float a = above[i] + (above[i + 1] - above[i]) * s, b = below[i] + (below[i + 1] - below[i]) * s;
            const float milky = a + (b - a) * t;
            const Colour sky{TOP.red + LOWER.red * down + MILKY.red * milky, TOP.green + LOWER.green * down + MILKY.green * milky,
                             TOP.blue + LOWER.blue * down + MILKY.blue * milky};
            open[x] = rounded(sky, x, y);
            under[x] = rounded({behind_card(sky.red, CARD_LOOK.red, CARD_FILL.red), behind_card(sky.green, CARD_LOOK.green, CARD_FILL.green),
                                behind_card(sky.blue, CARD_LOOK.blue, CARD_FILL.blue)}, x, y);
        }
    }
    return grounds;
}

std::vector<Star> stars(const QSize& area)
{
    std::vector<Star> shown;
    std::mt19937 rng(STAR_SEED);
    // Not std::uniform_real_distribution, whose numbers go by the library
    const auto unit = [&rng] { return static_cast<double>(rng()) / 4294967296.0; };
    for (int i = 0; i < PLANE_STARS; ++i) {
        const double x = unit() * PLANE_WIDTH, y = unit() * PLANE_HEIGHT;
        const double everywhere = unit(), in_milky_way = unit(), size = unit(), tint = unit();
        if (x > area.width() + GLOW_RADIUS || y > area.height() + GLOW_RADIUS) continue;
        if (everywhere >= EVERYWHERE && in_milky_way >= milkyWay(x, y, area.width(), area.height())) continue;
        // Most are small and faint; size and brightness go together.
        Star star;
        star.at = QPointF(x, y);
        star.radius = 0.5 + 0.55 * std::pow(size, 6) + (size > 0.985 ? 0.55 : 0);
        star.brightness = (45 + 210 * std::pow(size, 5)) / 255;
        star.tint = tint < 0.75 ? QColor(203, 220, 255) : QColor(255, 242, 217);
        star.glows = size > 0.965;
        shown.push_back(star);
    }
    return shown;
}

Shine shine(const Star& star, Place place)
{
    // How bright it ends up at the most, however bright it is, with small stars kept
    const auto held = [&star](double most) { return most * (1 - std::exp(-star.brightness / most * 1.6)); };
    constexpr double THROUGH = 1 - CARD_COVER; // the card's fill is laid over it
    switch (place) {
    case Place::OPEN: return {star.brightness, 0.05 * star.brightness};
    case Place::OPEN_TEXT: return {held(0.045), 0};
    case Place::CARD: return {std::min(1.0, std::min(0.85 * star.brightness, held(0.49)) / THROUGH), 0.09 * star.brightness};
    case Place::CARD_TEXT: return {held(0.075) / THROUGH, 0.035 * star.brightness};
    } // no default case, so the compiler can warn about missing cases
    return {0, 0};
}
} // namespace NightSky
