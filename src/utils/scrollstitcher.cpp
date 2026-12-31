// SPDX-License-Identifier: GPL-3.0-or-later

#include "scrollstitcher.h"

#include <QHash>
#include <cstring>

namespace {

// Keep within signed 16-bit raster coordinates and cap ARGB32 storage
// at 192 MiB. Large captures stay in the editor process on X11.
bool exceedsLimit(int width, int height)
{
    return width > 32767 || height > 32767 ||
           qint64(width) * height > 48 * 1024 * 1024;
}

// Ignore narrow side gutters (e.g. a scrollbar) for matching only.
const QRgb* row(const QImage& image, int y)
{
    return reinterpret_cast<const QRgb*>(image.constScanLine(y)) +
           image.width() / 32;
}

QHash<size_t, int> uniqueRows(const QImage& image,
                              int width,
                              QVector<int>& brightness)
{
    QHash<size_t, int> rows;
    for (int y = 0; y < image.height(); ++y) {
        const auto* pixels = row(image, y);
        int sum = 0;
        for (int x = 0; x < width; ++x) {
            sum += qGray(pixels[x]);
        }
        brightness.append(sum);
        auto& position = rows[qHashBits(pixels, width * sizeof(QRgb))];
        // Store one-based positions so zero means unseen and -1 repeated.
        position = position == 0 ? y + 1 : -1;
    }
    return rows;
}

int scrollOffset(const QImage& previous,
                 const QImage& frame,
                 int viewportHeight,
                 int previousY,
                 int pointerY,
                 int minVotes = 3)
{
    if (previous == frame) {
        return 0;
    }

    const int width = frame.width() - 2 * (frame.width() / 32);
    QVector<int> prevBrightness, nextBrightness;
    const auto before = uniqueRows(previous, width, prevBrightness);
    const auto after = uniqueRows(frame, width, nextBrightness);

    // A blank row or repeated line of text can match at many offsets.
    // Require three independent rows to agree on a single displacement,
    // with at least a quarter of the viewport left for verification.
    QHash<int, int> votes;
    QVector<int> rowVote(frame.height(), -1);
    int offset = -1;
    for (auto it = after.cbegin(); it != after.cend(); ++it) {
        const int dy = before.value(it.key()) - it.value();
        if (it.value() <= 0 || dy < 0 || dy > 3 * frame.height() / 4) {
            continue;
        }
        rowVote[it.value() - 1] = dy;
        if (++votes[dy] == 3) {
            if (offset >= 0) {
                return -1;
            }
            offset = dy;
        }
    }
    if (offset < 0 || votes.value(offset) < minVotes) {
        return -1;
    }

    // A link under the pointer can change color in both frames. Only
    // allow extra differences near those two rows, and only for a motion
    // strongly supported by independent, pixel-identical scanlines.
    const bool hover = previousY >= 0 && previousY < frame.height() &&
                       pointerY >= 0 && pointerY < frame.height() &&
                       offset > 0 &&
                       votes.value(offset) >= qMax(32, frame.height() / 8);
    bool exact = votes.value(offset) >= 12;
    const auto matches = [&](int dy) {
        const int overlap = frame.height() - dy;
        int budget = width * overlap / 200;
        // Each changed pixel alters the row brightness sum by at most 255.
        // This lower bound cheaply eliminates most alternative offsets.
        int hoverBudget = hover ? 2 * budget : 0;
        int remaining = budget + hoverBudget;
        for (int y = 0; y < overlap; ++y) {
            const int delta = qAbs(prevBrightness[y + dy] - nextBrightness[y]);
            remaining -= (delta + 254) / 255;
            if (remaining < 0) {
                return false;
            }
        }
        int differentRows[3] = {};
        int groups = 0;
        int lastDifference = -1;
        bool counted = false;
        for (int y = 0; y < overlap; ++y) {
            const auto* first = row(previous, y + dy);
            const auto* second = row(frame, y);
            if (std::memcmp(first, second, width * sizeof(QRgb)) == 0) {
                continue;
            }
            if (dy == offset) {
                exact = false;
            }
            int changed = 0;
            const bool nearPointer =
              hover && qMin(qAbs(y - pointerY), qAbs(y + dy - previousY)) <=
                         frame.height() / 32;
            for (int x = 0; x < width; ++x) {
                if (first[x] == second[x]) {
                    continue;
                }
                ++changed;
                if (nearPointer && hoverBudget > 0) {
                    --hoverBudget;
                } else if (--budget < 0) {
                    return false;
                }
            }
            // In a file list, most pixels repeat at each row stride. An
            // exact join can rule out a near match if it disagrees on
            // unique rows in all three sections of the overlap.
            // Require separate groups as well. A single caret can span
            // every third of a short overlap. Count a new group only
            // after at least eight completely matching scanlines.
            if (lastDifference >= 0 && y - lastDifference > 8) {
                counted = false;
            }
            // The leading edge of a glyph can be only one pixel wide.
            // Count the group on its first qualifying row, not its first
            // difference, and never count the same group twice.
            if (exact && changed >= 3 && rowVote[y] == offset) {
                if (!counted) {
                    ++groups;
                    counted = true;
                }
                ++differentRows[3 * y / overlap];
                if (groups >= 3 && differentRows[0] >= 3 &&
                    differentRows[1] >= 3 && differentRows[2] >= 3) {
                    return false;
                }
            }
            lastDifference = y;
        }
        return true;
    };
    if (!matches(offset)) {
        return -1;
    }
    // Repeated rows cast no votes. Reject a second plausible overlap using
    // exactly the same tolerance, even if a caret changed one of its pixels.
    // A cropped retry may accept only offsets with sufficient overlap in
    // the crop, but must still rule out every offset in the original view.
    for (int dy = 0; dy <= 3 * viewportHeight / 4; ++dy) {
        if (dy != offset && matches(dy)) {
            return -2; // Ambiguous even before excluding a possible heading.
        }
    }
    return offset;
}

// A stationary status badge can cover the last rows of a file list.
// Only forgive mismatches that are still at the same screen coordinates.
// Other changes must fit the normal per-pixel budget.
bool stationaryFooter(const QImage& previous,
                      const QImage& current,
                      int dy,
                      int band,
                      QBitArray& evidence)
{
    const int width = current.width() - 2 * (current.width() / 32);
    if (evidence.isEmpty()) {
        evidence.resize(width * band);
    }
    int budget = width * band / 200;
    int fixed = 0;
    int background = 0;
    QVector<bool> bordered(width, false);
    QVector<bool> fixedRun(width, false);
    for (int y = current.height() - band; y < current.height(); ++y) {
        const int base = (y - (current.height() - band)) * width;
        const int nextY = qMin(y + 1, current.height() - 1);
        const auto* below = row(previous, nextY);
        const auto* old = row(previous, y);
        const auto* above = row(previous, y - dy);
        const auto* aligned = row(current, y - dy);
        const auto* next = row(current, nextY);
        const auto* now = row(current, y);
        for (int x = 0; x < width; ++x) {
            // A white badge can match the page background. Its fixed
            // border still identifies the pixels below it, until that
            // column changes. A blank area alone provides no evidence.
            if (old[x] != now[x]) {
                evidence.clearBit(base + x);
                bordered[x] = false;
                fixedRun[x] = false;
                if (old[x] != aligned[x] && --budget < 0) {
                    return false;
                }
                continue;
            }
            if (old[x] != aligned[x]) {
                if (old[x] != above[x]) {
                    ++fixed;
                    // Only propagate from a previously verified pixel
                    // at this position. An unrelated badge or a new
                    // separator cannot establish a multi-row edge.
                    if (below[x] != old[x] || evidence.testBit(base + x)) {
                        fixedRun[x] = true;
                    }
                    evidence.setBit(base + x);
                } else if (!bordered[x]) {
                    ++background;
                }
            }
            // A thick border can align with a scrolling separator on
            // its last row. Require independent evidence somewhere in
            // the same unbroken run of stationary, equal-colored pixels.
            if (below[x] != old[x]) {
                if (fixedRun[x] && below[x] == next[x]) {
                    bordered[x] = true;
                }
                fixedRun[x] = false;
            }
        }
    }
    return fixed > background && fixed > width * band / 200;
}

} // namespace

ScrollStitcher::Result ScrollStitcher::append(const QImage& frame,
                                              bool allowHeader,
                                              int pointerY)
{
    if (frame.isNull() ||
        (!m_previous.isNull() &&
         (frame.size() != m_previous.size() ||
          frame.devicePixelRatio() != m_previous.devicePixelRatio()))) {
        return Result::NoMatch;
    }
    if (exceedsLimit(frame.width(), frame.height())) {
        return Result::LimitReached;
    }
    const auto current = frame.convertToFormat(QImage::Format_ARGB32);
    if (current.isNull()) {
        return Result::LimitReached;
    }

    int added =
      m_previous.isNull()
        ? current.height()
        : scrollOffset(
            m_previous, current, current.height(), m_pointerY, pointerY);
    if (added == -1 && allowHeader && current.height() >= 128) {
        // A sticky heading can appear after the moving pane was detected.
        // Only the top of the overlap is affected. Require stronger evidence
        // from the rest and keep the original pixels, including the first
        // heading. Only new rows at the bottom are appended.
        const auto body =
          current.rect().adjusted(0, current.height() / 32, 0, 0);
        const auto oldBody = m_previous.copy(body);
        const auto newBody = current.copy(body);
        if (!oldBody.isNull() && !newBody.isNull()) {
            added = scrollOffset(oldBody,
                                 newBody,
                                 current.height(),
                                 m_pointerY - body.top(),
                                 pointerY - body.top(),
                                 12);
        }
    }
    int footerAt = m_footerAt;
    QBitArray evidence;
    if (added == -1 && allowHeader && current.height() >= 128) {
        // Retry without the bottom band, keeping the original displacement
        // range for ambiguity checks. Never retry an ambiguous join (-2).
        const int band = current.height() / 16;
        const auto body = current.rect().adjusted(0, 0, 0, -band);
        const auto oldBody = m_previous.copy(body);
        const auto newBody = current.copy(body);
        if (!oldBody.isNull() && !newBody.isNull()) {
            const int dy = scrollOffset(
              oldBody, newBody, current.height(), m_pointerY, pointerY, 12);
            evidence = m_footerEvidence;
            if (dy > 0 &&
                stationaryFooter(m_previous, current, dy, band, evidence)) {
                added = dy;
                if (footerAt < 0) {
                    footerAt = m_strips.size();
                }
            }
        }
    }
    if (added < 0) {
        return Result::NoMatch;
    }
    if (added == 0) {
        return Result::Unchanged;
    }
    if (exceedsLimit(frame.width(), m_height + added)) {
        return Result::LimitReached;
    }

    // Once a footer is detected, take only the newly exposed rows
    // above it. The latest viewport already holds the final footer.
    const int end =
      current.height() - (footerAt < 0 ? 0 : current.height() / 16);
    const auto strip = m_previous.isNull()
                         ? current
                         : current.copy(0, end - added, current.width(), added);
    if (strip.isNull()) {
        return Result::LimitReached;
    }
    // An ordinary match can occur between footer retries. Invalidate
    // any evidence whose screen pixel has changed in the meantime.
    if (evidence.isEmpty() && !m_footerEvidence.isEmpty()) {
        evidence = m_footerEvidence;
        const int width = current.width() - 2 * (current.width() / 32);
        const int top = current.height() - current.height() / 16;
        for (int y = top; y < current.height(); ++y) {
            const auto* old = row(m_previous, y);
            const auto* now = row(current, y);
            for (int x = 0; x < width; ++x) {
                if (old[x] != now[x]) {
                    evidence.clearBit((y - top) * width + x);
                }
            }
        }
    }
    m_footerEvidence = evidence;
    m_strips.append(strip);
    m_footerAt = footerAt;
    m_previous = current;
    m_pointerY = pointerY;
    m_height += added;
    return Result::Appended;
}

QImage ScrollStitcher::image() const
{
    if (m_strips.size() < 2) {
        return m_previous;
    }
    QImage result(m_previous.width(), m_height, QImage::Format_ARGB32);
    if (result.isNull()) {
        return {};
    }
    result.setDevicePixelRatio(m_previous.devicePixelRatio());
    int y = 0;
    const int band = m_previous.height() / 16;
    const auto copyRows = [&](const QImage& image, int start) {
        for (int i = start; i < image.height(); ++i) {
            std::memcpy(result.scanLine(y++),
                        image.constScanLine(i),
                        image.width() * sizeof(QRgb));
        }
    };
    for (int i = 0; i < m_strips.size(); ++i) {
        if (i == m_footerAt) {
            y -= band; // Replace the first covered rows exactly once.
        }
        copyRows(m_strips.at(i), 0);
    }
    if (m_footerAt >= 0) {
        copyRows(m_previous, m_previous.height() - band);
    }
    return result;
}
