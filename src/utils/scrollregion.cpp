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

// Only remove a column on retry if all its changes are explained by
// a solid thumb translating down a uniform track. Text that moves up
// across a separator must not be discarded along with the scrollbar.
bool downwardThumb(const QImage& a, const QImage& b, int x)
{
    int start = 0;
    int end = a.height() - 1;
    while (start <= end && line(a, start)[x] == line(b, start)[x]) {
        ++start;
    }
    while (end > start && line(a, end)[x] == line(b, end)[x]) {
        --end;
    }
    if (start >= end) {
        return false;
    }
    // A marker moving up can make its background look like a thumb
    // moving down. If the ends blend into their surroundings or span
    // the entire image, only trust an edge gutter with visible track
    // beside the thumb in both frames.
    const auto track = line(b, start)[x];
    const bool spansImage = start == 0 && end + 1 == a.height();
    const bool blends =
      (start > 0 && line(a, start - 1)[x] == line(a, start)[x]) ||
      (end + 1 < a.height() && line(b, end + 1)[x] == line(b, end)[x]);
    if (spansImage || blends) {
        const int gutter = a.width() / 32;
        if (x >= gutter && x < a.width() - gutter) {
            return false;
        }
        // Follow the changed band to its actual sides. An unrelated
        // separator elsewhere in the gutter can have the same color.
        const int mid = (start + end) / 2;
        const auto partOfThumb = [&](int col) {
            return line(a, start)[col] != track &&
                   line(b, start)[col] == track && line(a, end)[col] == track &&
                   line(b, end)[col] != track;
        };
        const int left = x < gutter ? 0 : a.width() - gutter;
        const int right = left + gutter;
        const auto onTrack = [&](int col) {
            return line(a, mid)[col] == track && line(b, mid)[col] == track;
        };
        if (!onTrack(left) && !onTrack(right - 1)) {
            return false;
        }
        for (int direction : { -1, 1 }) {
            int col = x + direction;
            while (col >= left && col < right && partOfThumb(col)) {
                col += direction;
            }
            // Require a strip of stationary track immediately adjacent
            // to each visible side, not just a single divider pixel.
            for (int i = 0; i < 2 && col >= 0 && col < a.width(); ++i) {
                if (!onTrack(col)) {
                    return false;
                }
                col += direction;
            }
        }
    }
    if (!spansImage && (start == 0 || line(a, start - 1)[x] != track) &&
        (end + 1 == a.height() || line(a, end + 1)[x] != track)) {
        return false;
    }
    int shift = 1;
    while (start + shift < end && line(b, start + shift)[x] == track) {
        ++shift;
    }
    if (2 * shift >= end - start + 1) {
        return false;
    }
    for (int y = start; y <= end - shift; ++y) {
        const auto pixel = line(a, y)[x];
        if (pixel == track || line(b, y + shift)[x] != pixel) {
            return false;
        }
    }
    for (int y = end - shift + 1; y <= end; ++y) {
        if (line(a, y)[x] != track) {
            return false;
        }
    }
    return true;
}

QRect movingRegion(const QImage& a, const QImage& b, int dy, bool checkThumbs)
{
    // Require both the source and destination to have changed in place.
    // This excludes stationary controls and most uniform background pixels.
    const int w = a.width();
    const int h = a.height();
    const int gutter = w / 32;
    QVector<int> columns(w);
    int top = h;
    int bottom = -1;
    // Find an initial overlap using all columns. Recompute the extent
    // after rejecting inconsistent columns such as a scrollbar.
    const auto measure = [&](bool initial) {
        top = h;
        bottom = -1;
        for (int y = 0; y < h - dy; ++y) {
            const auto* from = line(a, y + dy);
            const auto* to = line(b, y);
            const auto* old = line(a, y);
            const auto* now = line(b, y + dy);
            int count = 0;
            for (int x = 0; x < w; ++x) {
                if (from[x] != to[x] || old[x] == to[x] || now[x] == from[x]) {
                    continue;
                }
                if (initial) {
                    ++columns[x];
                }
                if (columns[x] && x >= gutter && x < w - gutter &&
                    ++count == 3) {
                    top = std::min(top, y);
                    bottom = y + dy;
                    if (!initial) {
                        break;
                    }
                }
            }
        }
        return bottom - top - dy >= 8;
    };
    if (!measure(true)) {
        return {};
    }

    // A thumb can expose background that appears to move up. Look for
    // contradictory motion at the other edge, initially within the overlap:
    // a fixed toolbar replacing scrolled-out text is not a contradiction.
    QVector<int> conflicts(w);
    for (int y = top; y <= bottom - dy; ++y) {
        const auto* from = line(a, y + dy);
        const auto* to = line(b, y);
        const auto* old = line(a, y);
        const auto* now = line(b, y + dy);
        for (int x = 0; x < w; ++x) {
            if (from[x] != to[x] && (old[x] != to[x] || now[x] != from[x])) {
                ++conflicts[x];
            }
        }
    }
    int left = w;
    int right = -1;
    int firstColumn = w;
    int lastColumn = -1;
    for (int x = 0; x < w; ++x) {
        if (columns[x] <= conflicts[x] ||
            (checkThumbs && downwardThumb(a, b, x))) {
            columns[x] = 0;
        }
        if (columns[x] >= 3) {
            left = std::min(left, x);
            right = x;
            if (x >= gutter && x < w - gutter) {
                firstColumn = std::min(firstColumn, x);
                lastColumn = x;
            }
        }
    }
    // Require independent evidence inside the gutters before retaining
    // moving edge content such as line numbers across a fixed rule.
    if (lastColumn - firstColumn < 16 || !measure(false)) {
        return {};
    }

    // Retain blank margins, stopping at stationary text or pane boundaries.
    auto fixedColumn = [&](int x, int adjacent) {
        // The same glyph edge can recur in a scrolling line, so require
        // the adjacent column to be stationary over the whole text block.
        if (columns[x]) {
            return false;
        }
        if (columns[adjacent]) {
            // A list separator may move all the way to the window edge.
            // On retry, stop only at an unbroken, contrasting border.
            if (!checkThumbs) {
                return false;
            }
            const auto border = line(a, top)[x];
            for (int y = top; y <= bottom; ++y) {
                if (line(a, y)[x] != border || line(b, y)[x] != border ||
                    line(a, y)[adjacent] == border ||
                    line(b, y)[adjacent] == border) {
                    return false;
                }
            }
            return true;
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
    // A shadow can place a scrollbar inside the original matching area.
    // On retry, also exclude the detected pane's own side gutters.
    const int margin = checkThumbs ? (right - left + 1) / 32 : 0;
    const int begin = std::max(left + margin, gutter);
    const int end = std::min(right + 1 - margin, w - gutter);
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
        // The opposite edge of a tall scrollbar may lie outside the
        // estimated overlap. Retry once excluding confirmed downward motion.
        return checkThumbs ? QRect() : movingRegion(a, b, dy, true);
    }
    return QRect(QPoint(left, top), QPoint(right, bottom));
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

    return movingRegion(a, b, dy, false);
}
