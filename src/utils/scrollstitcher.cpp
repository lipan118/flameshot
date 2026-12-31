// SPDX-License-Identifier: GPL-3.0-or-later

#include "scrollstitcher.h"

#include <QHash>
#include <cstring>

namespace {

// Keep within signed 16-bit raster coordinates. Bound the ARGB32 result
// to 48 MiB, leaving headroom for PNG encoding and the D-Bus byte array
// used by the clipboard daemon.
bool exceedsLimit(int width, int height)
{
    return width > 32767 || height > 32767 ||
           qint64(width) * height > 12 * 1024 * 1024;
}

// Ignore narrow side gutters (e.g. a scrollbar) for matching only.
const QRgb* row(const QImage& image, int y)
{
    return reinterpret_cast<const QRgb*>(image.constScanLine(y)) +
           image.width() / 32;
}

QHash<size_t, int> uniqueRows(const QImage& image,
                              int width,
                              QVector<size_t>& hashes)
{
    QHash<size_t, int> rows;
    for (int y = 0; y < image.height(); ++y) {
        hashes.append(qHashBits(row(image, y), width * sizeof(QRgb)));
        auto& position = rows[hashes.last()];
        // Store one-based positions so zero means unseen and -1 repeated.
        position = position == 0 ? y + 1 : -1;
    }
    return rows;
}

int scrollOffset(const QImage& previous, const QImage& frame, int minVotes = 3)
{
    if (previous == frame) {
        return 0;
    }

    const int width = frame.width() - 2 * (frame.width() / 32);
    QVector<size_t> prevHashes, nextHashes;
    const auto before = uniqueRows(previous, width, prevHashes);
    const auto after = uniqueRows(frame, width, nextHashes);

    // A blank row or repeated line of text can match at many offsets.
    // Require three independent rows to agree on a single displacement,
    // with at least a quarter of the viewport left for verification.
    QHash<int, int> votes;
    int offset = -1;
    for (auto it = after.cbegin(); it != after.cend(); ++it) {
        const int dy = before.value(it.key()) - it.value();
        if (it.value() > 0 && dy >= 0 && dy <= 3 * frame.height() / 4 &&
            ++votes[dy] == 3) {
            if (offset >= 0) {
                return -1;
            }
            offset = dy;
        }
    }
    if (offset < 0 || votes.value(offset) < minVotes) {
        return -1;
    }

    // A periodic pattern can have a second exact overlap made exclusively
    // of repeated rows. Those rows cast no votes above. Reject such a join.
    for (int dy = 0; dy <= 3 * frame.height() / 4; ++dy) {
        if (dy != offset &&
            std::memcmp(prevHashes.constData() + dy,
                        nextHashes.constData(),
                        (frame.height() - dy) * sizeof(size_t)) == 0) {
            return -1;
        }
    }

    // Verify the actual overlap, allowing up to 0.5% of its pixels to
    // change (e.g. a blinking caret). A hash match alone is insufficient.
    const int overlap = frame.height() - offset;
    int budget = width * overlap / 200;
    for (int y = 0; y < overlap; ++y) {
        const auto* first = row(previous, y + offset);
        const auto* second = row(frame, y);
        if (std::memcmp(first, second, width * sizeof(QRgb)) == 0) {
            continue;
        }
        for (int x = 0; x < width; ++x) {
            if (first[x] != second[x] && --budget < 0) {
                return -1;
            }
        }
    }
    return offset;
}

} // namespace

ScrollStitcher::Result ScrollStitcher::append(const QImage& frame,
                                              bool allowHeader)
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

    int added = m_previous.isNull() ? current.height()
                                    : scrollOffset(m_previous, current);
    if (added < 0 && allowHeader && current.height() >= 128) {
        // A sticky heading can appear after the moving pane was detected.
        // Only the top of the overlap is affected. Require stronger evidence
        // from the rest and keep the original pixels, including the first
        // heading. Only new rows at the bottom are appended.
        const auto body =
          current.rect().adjusted(0, current.height() / 32, 0, 0);
        const auto oldBody = m_previous.copy(body);
        const auto newBody = current.copy(body);
        if (!oldBody.isNull() && !newBody.isNull()) {
            added = scrollOffset(oldBody, newBody, 12);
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

    // Keep only the new rows and the latest viewport. Reallocating a tall
    // image on every scroll would copy the same pixels over and over.
    const auto strip =
      m_previous.isNull()
        ? current
        : current.copy(0, current.height() - added, current.width(), added);
    if (strip.isNull()) {
        return Result::LimitReached;
    }
    m_strips.append(strip);
    m_previous = current;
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
    for (const auto& strip : m_strips) {
        for (int i = 0; i < strip.height(); ++i) {
            std::memcpy(result.scanLine(y++),
                        strip.constScanLine(i),
                        strip.width() * sizeof(QRgb));
        }
    }
    return result;
}
