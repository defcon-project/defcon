// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QT_WHOLENUMBERSPINBOX_H
#define BITCOIN_QT_WHOLENUMBERSPINBOX_H

#include <QChar>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QValidator>

#include <algorithm>
#include <limits>
#include <optional>

/** A spin box for a whole number. Its digits can be set apart with spaces, and in groups of three with points or with commas. Other digits after a point or a
 *  comma are a fraction, which can be typed and does not count. A plain spin box refuses the point, and takes the digits after it for more digits of the number.
 *  The two Arabic signs have one meaning each: one is always the point before a fraction, the other always sets groups apart. */
class WholeNumberSpinBox : public QSpinBox
{
public:
    using QSpinBox::QSpinBox;

    //! The number that a text stands for, or the largest int for a larger one. None for a text that is no number, or that does not tell which one it is.
    static std::optional<int> Number(const QString& text)
    {
        QStringList parts{QString()}; // the digits between the points and commas
        QString signs;                // and those
        for (const QChar c : text) {
            if (c.isDigit()) {
                parts.last() += QChar('0' + c.digitValue());
            } else if (IsSign(c)) {
                signs += c;
                parts += QString();
            } else if (!c.isSpace()) {
                return std::nullopt;
            }
        }
        // Whether so many of them, from the first one, are one number
        const auto in_groups = [&](int count) {
            if (parts[0].isEmpty()) return false;
            return count == 1 || (parts[0].size() <= 3 && parts[0][0] != '0' && signs[0] != ARABIC_POINT && signs.left(count - 1) == QString(count - 1, signs[0]) &&
                                  std::all_of(parts.begin() + 1, parts.begin() + count, [](const QString& part) { return part.size() == 3; }));
        };
        int whole{parts.size()};
        // If not, the last one is a fraction, unless its sign is that of the groups: such a number is not complete.
        if (!in_groups(whole) && (--whole == 0 || !in_groups(whole) || signs[whole - 1] == ARABIC_COMMA || signs.left(whole - 1).contains(signs[whole - 1]))) return std::nullopt;
        bool fits{false};
        const int number{QStringList(parts.mid(0, whole)).join(QString()).toInt(&fits)};
        if (!fits) return std::numeric_limits<int>::max();
        const bool fraction{whole < parts.size() && parts.last().count('0') < parts.last().size()};
        return number == 0 && fraction ? 1 : number; // zero can have a meaning of its own, which half a coin has not
    }

    //! The smallest number that it takes beside minimum(), which has a meaning of its own: one between them counts as this one.
    void setLeast(int least) { m_least = least; }
    void stepBy(int steps) override
    {
        QSpinBox::stepBy(steps);
        if (value() > minimum() && value() < m_least) setValue(m_least);
    }

protected:
    //! The text as it was typed, without the suffix
    QString typed(QString text) const
    {
        if (!suffix().isEmpty() && text.endsWith(suffix())) text.chop(suffix().size());
        return text;
    }
    //! A number out of the range counts as the end of it.
    int valueFromText(const QString& text) const override
    {
        if (text == specialValueText()) return minimum();
        const int number{std::clamp(Number(typed(text)).value_or(value()), minimum(), maximum())};
        return number > minimum() ? std::max(number, m_least) : number;
    }
    QValidator::State validate(QString& text, int&) const override
    {
        if (!specialValueText().isEmpty() && text == specialValueText()) return QValidator::Acceptable;
        const QString number{typed(text)};
        if (!std::all_of(number.begin(), number.end(), [](QChar c) { return c.isDigit() || c.isSpace() || IsSign(c); })) return QValidator::Invalid;
        return Number(number) ? QValidator::Acceptable : QValidator::Intermediate;
    }
    //! A plain one takes the commas away where they set groups apart, and has another number then.
    void fixup(QString&) const override {}

private:
    static constexpr QChar ARABIC_POINT{0x066B}, ARABIC_COMMA{0x066C};
    static bool IsSign(QChar c) { return c == '.' || c == ',' || c == ARABIC_POINT || c == ARABIC_COMMA; }

    int m_least{std::numeric_limits<int>::min()};
};

#endif // BITCOIN_QT_WHOLENUMBERSPINBOX_H
