// SPDX-License-Identifier: GPL-3.0-or-later

#include "utils/scrollstitcher.h"

#include <QTest>
#include <algorithm>
#include <utility>

using Result = ScrollStitcher::Result;

namespace {

// Sparse, unique text-like rows separated by identical blank lines, with no
// dependency on the platform's fonts, antialiasing or window system.
QImage page(int height, int width = 320)
{
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(Qt::white);
    for (int y = 0; y < height; ++y) {
        if (y % 16 < 6) {
            continue;
        }
        for (int x = 20; x < std::min(220, width); ++x) {
            if ((x / 5 + y / 16) % 3 && x % 5 != 0) {
                image.setPixel(x, y, qRgb(y % 256, y / 256, 0));
            }
        }
    }
    return image;
}

} // namespace

class TestScrollStitcher : public QObject
{
    Q_OBJECT

private slots:
    void stitchesInDevicePixels();
    void toleratesCursorAndScrollbar();
    void rejectsAmbiguousContent();
    void numberedFiles_data();
    void numberedFiles();
    void rejectsInvalidFramesAndRecovers();
    void respectsSizeLimit();
    void stickyHeadingAppears();
    void stationaryFooter();
    void whiteFooter_data();
    void whiteFooter();
    void newObstruction();
    void repeatedThickSeparator_data();
    void repeatedThickSeparator();
    void stalePointer();
    void linkHover_data();
    void linkHover();
};

void TestScrollStitcher::stitchesInDevicePixels()
{
    QImage source = page(411);
    source.setDevicePixelRatio(1.5);
    ScrollStitcher stitcher;
    QVERIFY(stitcher.image().isNull());
    QCOMPARE(stitcher.height(), 0);
    for (int y : { 0, 1, 100, 200, 259 }) {
        const auto frame = source.copy(0, y, source.width(), 152);
        QCOMPARE(stitcher.append(frame), Result::Appended);
        QCOMPARE(stitcher.append(frame), Result::Unchanged);
        QCOMPARE(stitcher.height(), y + frame.height());
    }
    QCOMPARE(stitcher.image().devicePixelRatio(), source.devicePixelRatio());
    QCOMPARE(stitcher.image(), source);
}

void TestScrollStitcher::toleratesCursorAndScrollbar()
{
    const QImage source = page(280);
    ScrollStitcher stitcher;
    QCOMPARE(stitcher.append(source.copy(0, 0, 320, 200)), Result::Appended);
    QImage next = source.copy(0, 80, 320, 200);
    for (int y = 60; y < 80; ++y) {
        for (int x = 312; x < 320; ++x) {
            next.setPixel(x, y, qRgb(50, 50, 50));
        }
        next.setPixel(50, y, qRgb(0, 0, 0));
    }
    QCOMPARE(stitcher.append(next), Result::Appended);
    QCOMPARE(stitcher.append(source.copy(0, 80, 320, 200)), Result::Unchanged);
    QCOMPARE(stitcher.image(), source);
}

void TestScrollStitcher::numberedFiles_data()
{
    QTest::addColumn<int>("firstStroke");
    QTest::newRow("wide first stroke") << 7;
    QTest::newRow("thin first stroke") << 1;
}

void TestScrollStitcher::numberedFiles()
{
    QFETCH(int, firstStroke);
    // Many rows have the same icon, size and date. Only the small file
    // number distinguishes one row from the next on an otherwise wide view.
    QImage list(976, 1027, QImage::Format_ARGB32);
    list.fill(Qt::white);
    for (int y = 0; y < list.height(); ++y) {
        if (y % 46 < 10) {
            for (int x = 32; x < 96; ++x) {
                list.setPixel(x, y, qRgb(y % 46, 64, 128));
            }
            const int stroke = y % 46 == 0 ? firstStroke : 7;
            for (int x = 100; x < 100 + stroke; ++x) {
                list.setPixel(x, y, qRgb(y / 46, y % 46, 0));
            }
        }
    }
    ScrollStitcher stitcher;
    for (int y : { 0, 84, 168, 252 }) {
        QCOMPARE(stitcher.append(list.copy(0, y, 976, 775), true, 293),
                 Result::Appended);
    }
    QCOMPARE(stitcher.image(), list);
}

void TestScrollStitcher::rejectsAmbiguousContent()
{
    ScrollStitcher stitcher;
    QImage stripes(320, 160, QImage::Format_ARGB32);
    for (int y = 0; y < stripes.height(); ++y) {
        std::fill_n(reinterpret_cast<QRgb*>(stripes.scanLine(y)),
                    stripes.width(),
                    qRgb(y % 16, 0, 0));
    }
    const auto start = stripes.copy(0, 0, 320, 120);
    QCOMPARE(stitcher.append(start), Result::Appended);
    QCOMPARE(stitcher.append(stripes.copy(0, 24, 320, 120)), Result::NoMatch);
    QCOMPARE(stitcher.image(), start);

    // Offsets 8 and 80 both match exactly. Only the smaller one gets
    // enough unique votes because the true overlap contains repeated rows.
    ScrollStitcher periodic;
    QImage pattern(320, 200, QImage::Format_ARGB32);
    for (int y = 0; y < pattern.height(); ++y) {
        std::fill_n(reinterpret_cast<QRgb*>(pattern.scanLine(y)),
                    pattern.width(),
                    qRgb(y % 72, 0, 0));
    }
    const auto first = pattern.copy(0, 0, 320, 120);
    QCOMPARE(periodic.append(first), Result::Appended);
    QCOMPARE(periodic.append(pattern.copy(0, 80, 320, 120)), Result::NoMatch);
    auto changed = pattern.copy(0, 80, 320, 120);
    changed.setPixel(64, 0, qRgb(255, 255, 255));
    QCOMPARE(periodic.append(changed, true), Result::NoMatch);
    QCOMPARE(periodic.image(), first);

    // A caret moving eight pixels can create an exact but wrong join.
    // Its pixels span all thirds of the true 40-row overlap.
    auto oldCaret = first;
    auto newCaret = pattern.copy(0, 80, 320, 120);
    for (int y = 10; y < 30; ++y) {
        for (int x = 64; x < 67; ++x) {
            oldCaret.setPixel(x, y + 8, qRgb(255, 255, 255));
            newCaret.setPixel(x, y, qRgb(255, 255, 255));
        }
    }
    ScrollStitcher caret;
    QCOMPARE(caret.append(oldCaret), Result::Appended);
    QCOMPARE(caret.append(newCaret, true), Result::NoMatch);
    QCOMPARE(caret.image(), oldCaret);

    // A heading hides eight rows of a 256-row viewport. The true offset
    // of 190 still competes with 10, even though 190 exceeds 3/4 of 248.
    QImage repeated(320, 446, QImage::Format_ARGB32);
    for (int y = 0; y < repeated.height(); ++y) {
        std::fill_n(reinterpret_cast<QRgb*>(repeated.scanLine(y)),
                    repeated.width(),
                    qRgb(y % 180, 0, 0));
    }
    auto sticky = repeated.copy(0, 190, 320, 256);
    for (int y = 0; y < 8; ++y) {
        std::fill_n(reinterpret_cast<QRgb*>(sticky.scanLine(y)),
                    sticky.width(),
                    qRgb(32, 64, 128));
    }
    ScrollStitcher heading;
    QCOMPARE(heading.append(repeated.copy(0, 0, 320, 256)), Result::Appended);
    QCOMPARE(heading.append(sticky, true), Result::NoMatch);
    QCOMPARE(heading.height(), 256);

    // Exercise the inclusive upper bound on the smallest supported retry.
    QImage limit(320, 224, QImage::Format_ARGB32);
    for (int y = 0; y < limit.height(); ++y) {
        std::fill_n(reinterpret_cast<QRgb*>(limit.scanLine(y)),
                    limit.width(),
                    y == 16 ? qRgb(255, 255, 255) : qRgb(y % 80, 0, 0));
    }
    ScrollStitcher edge;
    QCOMPARE(edge.append(limit.copy(0, 0, 320, 128)), Result::Appended);
    QCOMPARE(edge.append(limit.copy(0, 96, 320, 128), true), Result::NoMatch);
    QCOMPARE(edge.height(), 128);

    // Two otherwise convincing offsets in a sparse image. Both would pass
    // the changed-pixel budget, so neither should be picked arbitrarily.
    ScrollStitcher conflicting;
    QImage before(320, 120, QImage::Format_ARGB32);
    before.fill(Qt::white);
    QImage after = before;
    for (int y : { 30, 31, 32, 90, 91, 92 }) {
        before.setPixel(64, y, qRgb(y, 0, 0));
        after.setPixel(64, y - (y < 60 ? 10 : 20), qRgb(y, 0, 0));
    }
    QCOMPARE(conflicting.append(before), Result::Appended);
    QCOMPARE(conflicting.append(after), Result::NoMatch);
    QCOMPARE(conflicting.image(), before);
}

void TestScrollStitcher::rejectsInvalidFramesAndRecovers()
{
    const QImage source = page(500);
    ScrollStitcher stitcher;
    const QImage start = source.copy(0, 40, 320, 160);
    QCOMPARE(stitcher.append(start), Result::Appended);
    QCOMPARE(stitcher.append(QImage()), Result::NoMatch);
    QCOMPARE(stitcher.append(source.copy(0, 0, 320, 160)), Result::NoMatch);
    QCOMPARE(stitcher.append(source.copy(0, 180, 320, 160)), Result::NoMatch);
    QCOMPARE(stitcher.append(source.copy(0, 320, 320, 160)), Result::NoMatch);
    QCOMPARE(stitcher.append(source.copy(0, 96, 319, 160)), Result::NoMatch);
    QImage next = source.copy(0, 96, 320, 160);
    next.setDevicePixelRatio(2);
    QCOMPARE(stitcher.append(next), Result::NoMatch);
    next.setDevicePixelRatio(1);
    QImage changed = next;
    for (int y = 30; y < 50; ++y) {
        std::fill_n(reinterpret_cast<QRgb*>(changed.scanLine(y)),
                    changed.width(),
                    qRgb(0, 0, 0));
    }
    QCOMPARE(stitcher.append(changed), Result::NoMatch);
    QCOMPARE(stitcher.image(), start);
    QCOMPARE(stitcher.append(next.convertToFormat(QImage::Format_RGB888)),
             Result::Appended);
    QCOMPARE(stitcher.image(), source.copy(0, 40, 320, 216));
}

void TestScrollStitcher::stalePointer()
{
    const auto source = page(672);
    ScrollStitcher stitcher;
    QCOMPARE(stitcher.append(source.copy(0, 0, 320, 480), false, 235),
             Result::Appended);
    QCOMPARE(stitcher.append(source.copy(0, 96, 320, 480), true, 390),
             Result::Appended);
    auto last = source.copy(0, 192, 320, 480);
    for (int y = 230; y < 238; ++y) {
        for (int x = 20; x < 200; ++x) {
            if (last.pixel(x, y) != qRgb(255, 255, 255)) {
                last.setPixel(x, y, qRgb(99, 168, 248));
            }
        }
    }
    QCOMPARE(stitcher.append(last, true, 390), Result::NoMatch);
}

void TestScrollStitcher::linkHover_data()
{
    QTest::addColumn<int>("nextY");
    QTest::newRow("stationary pointer") << 235;
    QTest::newRow("moving pointer") << 331;
}

void TestScrollStitcher::linkHover()
{
    QFETCH(int, nextY);
    const auto source = page(576);
    auto first = source.copy(0, 0, 320, 480);
    auto next = source.copy(0, 96, 320, 480);
    for (auto* image : { &first, &next }) {
        const int start = image == &first ? 230 : nextY - 5;
        for (int y = start; y < start + 8; ++y) {
            for (int x = 20; x < 200; ++x) {
                if (image->pixel(x, y) != qRgb(255, 255, 255)) {
                    image->setPixel(x, y, qRgb(99, 168, 248));
                }
            }
        }
    }
    ScrollStitcher stitcher;
    QCOMPARE(stitcher.append(first, false, 235), Result::Appended);
    QCOMPARE(stitcher.append(next, true), Result::NoMatch);
    QCOMPARE(stitcher.append(next, true, 390), Result::NoMatch);
    QCOMPARE(stitcher.append(next, true, nextY), Result::Appended);
    QCOMPARE(stitcher.height(), source.height());
    QCOMPARE(stitcher.image().copy(0, 480, 320, 96),
             source.copy(0, 480, 320, 96));
}

void TestScrollStitcher::stationaryFooter()
{
    const auto source = page(687);
    const auto badge = [](QImage& image, QRgb color) {
        for (int y = image.height() - 18; y < image.height(); ++y) {
            std::fill_n(
              reinterpret_cast<QRgb*>(image.scanLine(y)) + 165, 145, color);
        }
    };
    ScrollStitcher stitcher;
    for (int y : { 0, 98, 198, 207 }) {
        auto frame = source.copy(0, y, 320, 480);
        badge(frame, qRgb(201, 202, 203));
        QCOMPARE(stitcher.append(frame, true), Result::Appended);
        auto expected = source.copy(0, 0, 320, 480 + y);
        badge(expected, qRgb(201, 202, 203));
        QCOMPARE(stitcher.image(), expected);
    }

    ScrollStitcher changed;
    auto first = source.copy(0, 0, 320, 480);
    badge(first, qRgb(180, 40, 45));
    QCOMPARE(changed.append(first), Result::Appended);
    auto second = source.copy(0, 98, 320, 480);
    badge(second, qRgb(0, 255, 0));
    QCOMPARE(changed.append(second, true), Result::NoMatch);
    QCOMPARE(changed.image(), first);
}

void TestScrollStitcher::whiteFooter_data()
{
    QTest::addColumn<int>("thickness");
    QTest::newRow("thin border") << 1;
    QTest::newRow("thick border over a separator") << 2;
}

void TestScrollStitcher::whiteFooter()
{
    QFETCH(int, thickness);
    auto source = page(687);
    if (thickness == 2) {
        // The last border row alone would match the moving content.
        std::fill_n(reinterpret_cast<QRgb*>(source.scanLine(511)) + 100,
                    210,
                    qRgb(0, 0, 0));
    }
    const auto badge = [thickness](QImage& image) {
        const int top = image.height() - 18;
        for (int y = top; y < image.height(); ++y) {
            std::fill_n(reinterpret_cast<QRgb*>(image.scanLine(y)) + 100,
                        210,
                        y < top + thickness ? qRgb(0, 0, 0)
                                            : qRgb(255, 255, 255));
        }
    };
    ScrollStitcher stitcher;
    for (int y : { 0, 48, 168 }) {
        auto frame = source.copy(0, y, 320, 480);
        badge(frame);
        QCOMPARE(stitcher.append(frame, true), Result::Appended);
        auto expected = source.copy(0, 0, 320, 480 + y);
        badge(expected);
        QCOMPARE(stitcher.image(), expected);
    }
}

void TestScrollStitcher::newObstruction()
{
    for (const auto& [dy, lines] : { std::pair{ 15, false },
                                     std::pair{ 98, false },
                                     std::pair{ 98, true } }) {
        auto source = page(687);
        if (lines) {
            // A scrolling separator can recur at the same screen position.
            for (int y : { 367, 464, 562 }) {
                std::fill_n(reinterpret_cast<QRgb*>(source.scanLine(y)) + 220,
                            90,
                            qRgb(133, 133, 133));
            }
        }
        const auto first = source.copy(0, 0, 320, 480);
        ScrollStitcher stitcher;
        QCOMPARE(stitcher.append(first), Result::Appended);
        auto second = source.copy(0, dy, 320, 480);
        // The same blank background in both frames is not a fixed badge.
        for (int y = 465 - dy; y < 480 - dy; ++y) {
            std::fill_n(reinterpret_cast<QRgb*>(second.scanLine(y)) + 220,
                        90,
                        qRgb(0, 0, 0));
        }
        QCOMPARE(stitcher.append(second, true), Result::NoMatch);
        QCOMPARE(stitcher.image(), first);
    }
}

void TestScrollStitcher::repeatedThickSeparator_data()
{
    QTest::addColumn<bool>("otherBadge");
    QTest::newRow("first step") << false;
    QTest::newRow("unrelated badge") << true;
}

void TestScrollStitcher::repeatedThickSeparator()
{
    QFETCH(bool, otherBadge);
    const int start = otherBadge ? 98 : 0;
    auto source = page(687);
    for (int y : { 367, 463, 464, 561, 562 }) {
        std::fill_n(reinterpret_cast<QRgb*>(source.scanLine(y + start)) + 220,
                    90,
                    qRgb(133, 133, 133));
    }
    const auto frame = [&](int top) {
        auto view = source.copy(0, top, 320, 480);
        if (otherBadge) {
            for (int y = 462; y < 480; ++y) {
                std::fill_n(reinterpret_cast<QRgb*>(view.scanLine(y)) + 20,
                            40,
                            qRgb(201, 202, 203));
            }
        }
        return view;
    };
    ScrollStitcher stitcher;
    if (otherBadge) {
        QCOMPARE(stitcher.append(frame(0)), Result::Appended);
    }
    QCOMPARE(stitcher.append(frame(start), true), Result::Appended);
    const auto accepted = stitcher.image();
    auto second = frame(start + 98);
    // One row of a repeated separator is obscured, one still aligns.
    for (int y = 365; y < 382; ++y) {
        if (y != 366) {
            std::fill_n(reinterpret_cast<QRgb*>(second.scanLine(y)) + 220,
                        90,
                        qRgb(0, 0, 0));
        }
    }
    QCOMPARE(stitcher.append(second, true), Result::NoMatch);
    QCOMPARE(stitcher.image(), accepted);
}

void TestScrollStitcher::stickyHeadingAppears()
{
    const auto source = page(680);
    ScrollStitcher stitcher;
    QCOMPARE(stitcher.append(source.copy(0, 0, 320, 480)), Result::Appended);
    auto next = source.copy(0, 100, 320, 480);
    for (int y = 0; y < 12; ++y) {
        std::fill_n(
          reinterpret_cast<QRgb*>(next.scanLine(y)), 320, qRgb(33, 44, 55));
    }
    QCOMPARE(stitcher.append(next), Result::NoMatch);
    QCOMPARE(stitcher.append(next, true), Result::Appended);
    QCOMPARE(stitcher.append(source.copy(0, 200, 320, 480), true),
             Result::Appended);
    QCOMPARE(stitcher.image(), source);
}

void TestScrollStitcher::respectsSizeLimit()
{
    ScrollStitcher stitcher;
    const QImage oversized(2048, 24577, QImage::Format_ARGB32);
    QCOMPARE(stitcher.append(oversized), Result::LimitReached);
    const QImage source = page(32768, 32);
    QCOMPARE(stitcher.append(source), Result::LimitReached);
    const auto start = source.copy(0, 0, 32, 32767);
    QCOMPARE(stitcher.append(start), Result::Appended);
    QCOMPARE(stitcher.append(source.copy(0, 1, 32, 32767)),
             Result::LimitReached);
    QCOMPARE(stitcher.image(), start);
}

QTEST_APPLESS_MAIN(TestScrollStitcher)

#include "tst_scrollstitcher.moc"
