// SPDX-License-Identifier: GPL-3.0-or-later

#include "scrollregion.h"

#include <QHash>
#include <QVector>
#include <algorithm>
#include <cstring>

namespace {

const QRgb* line(const QImage& image, int y)
{
    return reinterpret_cast<const QRgb*>(image.constScanLine(y));
}

// Narrow strips allow a line to match even when a sidebar occupies part of
// the window. Repeated rows (including blank ones) do not establish motion.
QHash<size_t, int> positions(const QImage& image, int x, int width)
{
    QHash<size_t, int> rows;
    for (int y = 0; y < image.height(); ++y) {
        auto& pos = rows[qHashBits(line(image, y) + x, width * sizeof(QRgb))];
        pos = pos ? -1 : y + 1;
    }
    return rows;
}

int displacement(const QImage& a, const QImage& b, QPoint hint)
{
    const int step = std::clamp(a.width() / 12, 24, 96);
    QVector<int> votes(a.height());
    for (int x = 0; x < a.width(); x += step) {
        const int width = std::min(step, a.width() - x);
        const auto oldRows = positions(a, x, width);
        const auto newRows = positions(b, x, width);
        for (auto it = newRows.cbegin(); it != newRows.cend(); ++it) {
            const int dy = oldRows.value(it.key()) - it.value();
            if (it.value() > 0 && dy > 0 && dy <= a.height() * 3 / 4) {
                votes[dy] += hint.x() >= x && hint.x() < x + width ? 2 : 1;
            }
        }
    }
    const auto best = std::max_element(votes.cbegin(), votes.cend());
    if (*best < 6 || std::count(votes.cbegin(), votes.cend(), *best) != 1) {
        return 0;
    }
    return int(best - votes.cbegin());
}

} // namespace

QRect detectScrollRegion(const QImage& first, const QImage& second, QPoint hint)
{
    if (first.isNull() || first.size() != second.size() || first == second) {
        return {};
    }
    const auto a = first.convertToFormat(QImage::Format_ARGB32);
    const auto b = second.convertToFormat(QImage::Format_ARGB32);
    if (a.isNull() || b.isNull()) {
        return {};
    }
    const int dy = displacement(a, b, hint);
    if (!dy) {
        return {};
    }

    // Require both the source and destination to have changed in place.
    // This excludes stationary controls and most uniform background pixels.
    const int w = a.width();
    const int h = a.height();
    QVector<int> columns(w);
    int top = h;
    int bottom = -1;
    for (int y = 0; y < h - dy; ++y) {
        const auto* from = line(a, y + dy);
        const auto* to = line(b, y);
        const auto* old = line(a, y);
        const auto* now = line(b, y + dy);
        int count = 0;
        for (int x = 0; x < w; ++x) {
            if (from[x] == to[x] && old[x] != to[x] && now[x] != from[x]) {
                ++columns[x];
                ++count;
            }
        }
        if (count >= 3) {
            top = std::min(top, y);
            bottom = y + dy;
        }
    }
    int left = 0;
    int right = w - 1;
    while (left < w && columns[left] < 3) {
        ++left;
    }
    while (right >= 0 && columns[right] < 3) {
        --right;
    }
    if (right - left < 16 || bottom - top - dy < 8) {
        return {};
    }

    // Retain blank margins, stopping at stationary text or pane boundaries.
    auto fixedColumn = [&](int x, int adjacent) {
        // The same glyph edge can recur in a scrolling line, so require
        // the adjacent column to be stationary over the whole text block.
        if (columns[x] || columns[adjacent]) {
            return false;
        }
        for (int y = top; y <= bottom; ++y) {
            const auto* row = line(a, y);
            if (row[x] != row[adjacent] && row[x] == line(b, y)[x] &&
                row[adjacent] == line(b, y)[adjacent]) {
                return true;
            }
        }
        return false;
    };
    while (left > 0 && !fixedColumn(left - 1, left)) {
        --left;
    }
    while (right + 1 < w && !fixedColumn(right + 1, right)) {
        ++right;
    }

    // Recover leading/trailing whitespace, without crossing fixed toolbars.
    auto matches = [&](int y) {
        return std::memcmp(line(a, y + dy) + left,
                           line(b, y) + left,
                           (right - left + 1) * sizeof(QRgb)) == 0;
    };
    while (top > 0 && matches(top - 1)) {
        --top;
    }
    while (bottom + 1 < h && matches(bottom + 1 - dy)) {
        ++bottom;
    }
    int badRows = 0;
    for (int y = top; y <= bottom - dy; ++y) {
        if (!matches(y)) {
            ++badRows;
        }
    }
    if (badRows > (bottom - top + 1 - dy) / 5) {
        return {};
    }
    return QRect(QPoint(left, top), QPoint(right, bottom));
}
