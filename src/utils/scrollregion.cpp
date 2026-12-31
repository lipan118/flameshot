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

// A divider has two contrasting edges and an almost continuous solid
// interior. Sample across its length so text, gutters and wide blocks of
// highlighted text don't normally divide the window.
QList<QRect> split(const QImage& image, QRect area, int minimum, bool columns)
{
    const int length = columns ? area.width() : area.height();
    const int span = columns ? area.height() : area.width();
    const auto pixel = [&](int i, int j) {
        return columns ? line(image, area.y() + j)[area.x() + i]
                       : line(image, area.y() + i)[area.x() + j];
    };
    const auto section = [&](int start, int end) {
        return columns ? QRect(area.x() + start, area.y(), end - start, span)
                       : QRect(area.x(), area.y() + start, span, end - start);
    };
    QList<QRect> parts;
    int start = 0;
    for (int i = minimum; i < length - minimum; ++i) {
        // An intersecting divider can hide an edge exactly at mid-span.
        for (int sample : { span / 2, span / 3, 2 * span / 3 }) {
            const QRgb color = pixel(i, sample);
            const auto contrasts = [color](QRgb other) {
                return qAbs(qGray(color) - qGray(other)) > 8;
            };
            if (!contrasts(pixel(i - 1, sample))) {
                continue;
            }
            int end = i + 1;
            while (end < length && end - i <= 8 &&
                   pixel(end, sample) == color) {
                ++end;
            }
            if (end - i > 8 || end > length - minimum ||
                !contrasts(pixel(end, sample))) {
                continue;
            }
            int votes = 0;
            for (int k = 0; k < 64; ++k) {
                const int j = k * span / 64;
                if (pixel(i, j) == color && pixel(end - 1, j) == color &&
                    contrasts(pixel(i - 1, j)) && contrasts(pixel(end, j))) {
                    ++votes;
                }
            }
            if (votes >= 52) {
                parts.append(section(start, i));
                start = end;
                i = start + minimum - 1;
                break;
            }
        }
    }
    parts.append(section(start, length));
    return parts;
}

} // namespace

QList<QRect> detectScrollPanes(const QImage& window, int minimumExtent)
{
    const auto image = window.convertToFormat(QImage::Format_ARGB32);
    if (image.isNull() || minimumExtent < 1) {
        return {};
    }
    QList<QRect> panes;
    const auto columns = split(image, image.rect(), minimumExtent, true);
    for (const auto& column : columns) {
        panes.append(split(image, column, minimumExtent, false));
    }
    return panes;
}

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
    // A scrollbar moving down can expose background that looks like
    // upward motion. Check its other edge too: the exposed pixels agree
    // with the document shift but the newly covered ones contradict it.
    QVector<int> columns(w);
    QVector<int> conflicts(w);
    for (int y = 0; y < h - dy; ++y) {
        const auto* from = line(a, y + dy);
        const auto* to = line(b, y);
        const auto* old = line(a, y);
        const auto* now = line(b, y + dy);
        for (int x = 0; x < w; ++x) {
            if (from[x] == to[x]) {
                if (old[x] != to[x] && now[x] != from[x]) {
                    ++columns[x];
                }
            } else if (old[x] != to[x] || now[x] != from[x]) {
                ++conflicts[x];
            }
        }
    }
    const int gutter = w / 32;
    int left = w;
    int right = -1;
    for (int x = 0; x < w; ++x) {
        if (columns[x] <= conflicts[x]) {
            columns[x] = 0;
        }
        if (columns[x] >= 3) {
            left = std::min(left, x);
            right = x;
        }
    }
    // Require a usable overlap away from the gutters, but retain all
    // supported columns, including line numbers across a fixed rule.
    const int firstColumn = std::max(left, gutter);
    const int lastColumn = std::min(right, w - 1 - gutter);
    if (lastColumn - firstColumn < 16) {
        return {};
    }
    int top = h;
    int bottom = -1;
    for (int y = 0; y < h - dy; ++y) {
        const auto* from = line(a, y + dy);
        const auto* to = line(b, y);
        const auto* old = line(a, y);
        const auto* now = line(b, y + dy);
        int count = 0;
        for (int x = firstColumn; x <= lastColumn; ++x) {
            if (columns[x] && from[x] == to[x] && old[x] != to[x] &&
                now[x] != from[x] && ++count == 3) {
                top = std::min(top, y);
                bottom = y + dy;
                break;
            }
        }
    }
    if (bottom - top - dy < 8) {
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
    const int begin = std::max(left, gutter);
    const int end = std::min(right + 1, w - gutter);
    if (end <= begin) {
        return {};
    }
    auto matches = [&](int y) {
        return std::memcmp(line(a, y + dy) + begin,
                           line(b, y) + begin,
                           (end - begin) * sizeof(QRgb)) == 0;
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
