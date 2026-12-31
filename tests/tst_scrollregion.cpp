// SPDX-License-Identifier: GPL-3.0-or-later

#include "utils/scrollregion.h"

#include <QPainter>
#include <QTest>

namespace {

QImage view(QRect body, int offset)
{
    QImage image(720, 420, QImage::Format_RGB32);
    image.fill(Qt::white);
    for (int y = body.top(); y <= body.bottom(); ++y) {
        const int row = y - body.top() + offset;
        if (row % 25 < 15) {
            continue;
        }
        for (int x = 0; x < 108; ++x) {
            if (x % 7 && (x / 7 + row / 25) % 3) {
                image.setPixel(
                  body.left() + 20 + x, y, qRgb(row / 256, row % 256, 15));
            }
        }
    }
    return image;
}

} // namespace

class TestScrollRegion : public QObject
{
    Q_OBJECT

private slots:
    void splitWindow_data();
    void splitWindow();
    void scrollbar();
    void insetScrollbar();
    void edgeContent();
    void numberedDocument();
    void gutterOnly();
    void document();
    void fullHeightMarker();
    void terminal_data();
    void terminal();
    void noScroll();
};

void TestScrollRegion::splitWindow_data()
{
    QTest::addColumn<int>("separator");
    QTest::newRow("offset") << 380;
    QTest::newRow("crossing at midpoint") << 400;
}

void TestScrollRegion::splitWindow()
{
    QFETCH(int, separator);
    QImage window(1200, 800, QImage::Format_RGB32);
    window.fill(Qt::black);
    QPainter painter(&window);
    // Text highlights, short rules and window decorations aren't dividers.
    painter.fillRect(0, 250, 1200, 24, Qt::darkGray);
    painter.fillRect(420, 350, 350, 2, Qt::gray);
    painter.fillRect(0, 30, 1200, 2, Qt::gray);
    painter.end();
    QCOMPARE(detectScrollPanes(window, 100), QList<QRect>{ window.rect() });

    painter.begin(&window);
    painter.fillRect(0, 0, 200, 800, Qt::darkGray);
    painter.fillRect(200, 33, 1, 760, Qt::lightGray);
    painter.fillRect(800, 33, 5, 760, Qt::gray);
    painter.fillRect(805, separator, 395, 5, Qt::gray);
    painter.end();
    const QList<QRect> panes{ QRect(0, 0, 200, 800),
                              QRect(201, 0, 599, 800),
                              QRect(805, 0, 395, separator),
                              QRect(805, separator + 5, 395, 795 - separator) };
    QCOMPARE(detectScrollPanes(window, 100), panes);
}

void TestScrollRegion::insetScrollbar()
{
    // A window shadow places the moving scrollbar inside the original
    // matching area but outside the text area of the detected pane.
    const QRect body(0, 30, 668, 360);
    auto first = view(body, 0);
    auto next = view(body, 44);
    for (auto* image : { &first, &next }) {
        QPainter p(image);
        p.fillRect(668, 0, 52, 420, Qt::darkGray);
        p.fillRect(0, 0, 668, 30, Qt::black);
        p.fillRect(0, 390, 668, 30, Qt::black);
        for (int y = 30; y < 390; ++y) {
            if ((y + (image == &first ? 0 : 44)) % 25 == 0) {
                p.fillRect(0, y, body.width(), 1, Qt::lightGray);
            }
        }
        p.fillRect(660, image == &first ? 32 : 58, 6, 135, Qt::gray);
    }
    QCOMPARE(detectScrollRegion(first, next, { 220, 160 }), body);
}

void TestScrollRegion::gutterOnly()
{
    QImage first(720, 420, QImage::Format_RGB32);
    first.fill(Qt::white);
    auto next = first;
    for (auto* image : { &first, &next }) {
        for (int y = 0; y < image->height(); ++y) {
            const int row = y + (image == &first ? 0 : 45);
            for (int x = 0; x < 17; ++x) {
                image->setPixel(x, y, qRgb(row % 256, row / 256, 0));
            }
            image->setPixel(18, y, qRgb(0, 0, 0));
            if (row == 100 || row == 200) {
                for (int x = 100; x < 103; ++x) {
                    image->setPixel(x, y, qRgb(30, 30, 30));
                }
            }
        }
    }
    QCOMPARE(detectScrollRegion(first, next, { 80, 110 }), QRect());
    for (auto* image : { &first, &next }) {
        for (int y = 0; y < image->height(); ++y) {
            image->setPixel(719, y, image->pixel(0, y));
        }
    }
    QCOMPARE(detectScrollRegion(first, next, { 80, 110 }), QRect());
}

void TestScrollRegion::edgeContent()
{
    const QRect body(0, 0, 720, 420);
    auto first = view(body, 0);
    auto next = view(body, 45);
    for (auto* image : { &first, &next }) {
        for (int y = 0; y < image->height(); ++y) {
            // Changing row numbers separated from the text by a rule.
            const int row = y + (image == &first ? 0 : 45);
            image->setPixel(4, y, qRgb(row % 256, 0, 0));
            image->setPixel(16, y, qRgb(30, 30, 30));
        }
    }
    QCOMPARE(detectScrollRegion(first, next, { 90, 180 }), body);
}

void TestScrollRegion::numberedDocument()
{
    const QRect body(0, 65, 720, 355);
    auto first = view(body.adjusted(10, 0, 0, 0), 0);
    auto next = view(body.adjusted(10, 0, 0, 0), 45);
    for (auto* image : { &first, &next }) {
        QPainter(image).fillRect(0, 0, 720, 65, Qt::darkGray);
        for (int y = body.top(); y <= body.bottom(); ++y) {
            const int row = y + (image == &first ? 0 : 45);
            image->setPixel(4, y, qRgb(row % 256, 0, 0));
            image->setPixel(22, y, qRgb(30, 30, 30));
        }
    }
    QCOMPARE(detectScrollRegion(first, next, { 90, 180 }), body);
}

void TestScrollRegion::scrollbar()
{
    const QRect body(0, 65, 720, 355);
    auto first = view(body, 0);
    auto next = view(body, 45);
    for (auto* image : { &first, &next }) {
        QPainter painter(image);
        painter.fillRect(0, 0, 720, 65, Qt::darkGray);
        painter.fillRect(707, image == &first ? 65 : 83, 10, 110, Qt::gray);
    }
    const auto region = detectScrollRegion(first, next, { 240, 180 });
    QCOMPARE(region.top(), body.top());
    QCOMPARE(region.bottom(), body.bottom());
    QVERIFY(region.contains(QRect(20, 65, 108, 355)));
}

void TestScrollRegion::document()
{
    const QRect body(0, 0, 720, 420);
    const auto first = view(body, 0);
    const auto next = view(body, 45);
    QCOMPARE(detectScrollRegion(first, next, { 719, 419 }), body);
}

void TestScrollRegion::fullHeightMarker()
{
    const QRect body(148, 0, 430, 420);
    auto first = view(body, 0);
    auto next = view(body, 245);
    for (auto* image : { &first, &next }) {
        QPainter painter(image);
        painter.fillRect(147, 0, 1, 420, Qt::black);
        painter.fillRect(165, 0, 1, 420, Qt::black);
        painter.fillRect(578, 0, 120, 80, Qt::black);
        painter.fillRect(150, image == &first ? 245 : 0, 12, 175, Qt::red);
        painter.fillRect(707, image == &first ? 80 : 110, 10, 245, Qt::gray);
    }
    QCOMPARE(detectScrollRegion(first, next, { 115, 328 }), body);
}

void TestScrollRegion::terminal_data()
{
    QTest::addColumn<QRect>("body");
    QTest::addColumn<int>("step");
    QTest::newRow("large step") << QRect(148, 50, 430, 280) << 100;
    QTest::newRow("normal") << QRect(148, 50, 430, 280) << 50;
    QTest::newRow("tall fixed bars") << QRect(148, 75, 430, 225) << 75;
}

void TestScrollRegion::terminal()
{
    QFETCH(QRect, body);
    QFETCH(int, step);
    auto first = view(body, 0);
    auto next = view(body, step);
    for (auto* image : { &first, &next }) {
        for (int y = 0; y < image->height(); ++y) {
            if (y < body.top() || y > body.bottom()) {
                for (int x = 0; x < image->width(); ++x) {
                    image->setPixel(x, y, qRgb(20, 20, 20));
                }
            } else if (y % 16 < 8) {
                image->setPixel(body.left() - 1, y, qRgb(0, 0, 0));
                image->setPixel(body.right() + 1, y, qRgb(0, 0, 0));
            }
        }
    }
    for (int x = 6; x < 90; ++x) {
        next.setPixel(x, 25, qRgb(255, 0, 0));
    }
    // The same dark glyph stroke may recur at an edge of the text block
    // without being part of a stationary sidebar.
    for (int y = 20; y < body.height(); y += 25) {
        first.setPixel(body.left() + 21, body.top() + y, qRgb(0, 0, 0));
        next.setPixel(body.left() + 21, body.top() + y, qRgb(0, 0, 0));
    }
    QCOMPARE(detectScrollRegion(first, next, { 115, 328 }), body);

    auto tallFirst = first;
    auto tallNext = next;
    QPainter(&tallFirst).fillRect(707, 130, 10, 100, Qt::gray);
    QPainter(&tallNext).fillRect(707, 160, 10, 100, Qt::gray);
    QCOMPARE(detectScrollRegion(tallFirst, tallNext, { 115, 328 }), body);

    // A stationary track border and a moving thumb border must both
    // preserve the body, even when the thumb touches the top of the track.
    for (const bool fixed : { true, false }) {
        auto borderedFirst = tallFirst;
        auto borderedNext = tallNext;
        QPainter(&borderedFirst)
          .fillRect(707, fixed ? 129 : 130, 10, 1, Qt::black);
        QPainter(&borderedNext)
          .fillRect(707, fixed ? 129 : 160, 10, 1, Qt::black);
        QCOMPARE(detectScrollRegion(borderedFirst, borderedNext, { 115, 328 }),
                 body);
        if (fixed) {
            QPainter(&borderedFirst).fillRect(707, 129, 10, 1, Qt::gray);
            QPainter(&borderedNext).fillRect(707, 129, 10, 1, Qt::gray);
            QCOMPARE(
              detectScrollRegion(borderedFirst, borderedNext, { 115, 328 }),
              body);
        }
    }

    if (step == 100) {
        // A matching separator at either end of the gutter does not
        // establish a track next to a marker moving up to the toolbar.
        for (int rule : { 0, 21 }) {
            auto leftFirst = tallFirst;
            auto leftNext = tallNext;
            for (auto* image : { &leftFirst, &leftNext }) {
                QPainter painter(image);
                painter.fillRect(147, 50, 1, 280, Qt::white);
                const QColor ink(20, 20, 20);
                painter.fillRect(21, 50, 1, 280, Qt::black);
                painter.fillRect(rule, 50, 1, 280, ink);
                painter.fillRect(1, image == &leftFirst ? 150 : 50, 5, 10, ink);
            }
            QCOMPARE(detectScrollRegion(leftFirst, leftNext, { 115, 328 }),
                     QRect(0, 50, 578, 280));
        }
    }

    // A moving marker across a rule must survive a scrollbar retry.
    if (step == 100) {
        for (auto* image : { &tallFirst, &tallNext }) {
            QPainter painter(image);
            painter.fillRect(165, 50, 1, 280, Qt::black);
            painter.fillRect(
              150, image == &tallFirst ? 215 : 115, 12, 10, Qt::red);
        }
        QCOMPARE(detectScrollRegion(tallFirst, tallNext, { 115, 328 }), body);

        // A nearby same-color rule does not turn the background between
        // the marker positions into a moving scrollbar thumb.
        QPainter(&tallFirst).fillRect(150, 114, 12, 1, Qt::red);
        QPainter(&tallNext).fillRect(150, 114, 12, 1, Qt::red);
        QCOMPARE(detectScrollRegion(tallFirst, tallNext, { 115, 328 }), body);

        // Check both contacts with fixed toolbars outside the viewport.
        for (bool atTop : { true, false }) {
            auto markedFirst = tallFirst;
            auto markedNext = tallNext;
            for (auto* image : { &markedFirst, &markedNext }) {
                QPainter painter(image);
                painter.fillRect(150, 50, 12, 280, Qt::white);
                painter.fillRect(150, atTop ? 49 : 330, 12, 1, Qt::red);
                const int y = atTop ? 150 : 320;
                painter.fillRect(
                  150, image == &markedFirst ? y : y - step, 12, 10, Qt::red);
            }
            QCOMPARE(detectScrollRegion(markedFirst, markedNext, { 115, 328 }),
                     body);
        }
    }

    if (step == 100) {
        // A large scroll can carry the thumb from one image edge to
        // the other, leaving no adjacent track outside the changed span.
        auto edgeFirst = view(body, 0);
        auto edgeNext = view(body, 200);
        for (auto* image : { &edgeFirst, &edgeNext }) {
            QPainter painter(image);
            painter.fillRect(0, 0, 720, 50, Qt::black);
            painter.fillRect(0, 330, 720, 90, Qt::black);
            for (int y = body.top(); y <= body.bottom(); ++y) {
                if (y % 16 < 8) {
                    painter.fillRect(147, y, 1, 1, Qt::black);
                    painter.fillRect(578, y, 1, 1, Qt::black);
                }
            }
            painter.fillRect(707, 0, 10, 420, Qt::white);
            painter.fillRect(
              707, image == &edgeFirst ? 0 : 175, 10, 245, Qt::gray);
        }
        QCOMPARE(detectScrollRegion(edgeFirst, edgeNext, { 115, 328 }), body);
    }

    // A thumb moving down next to the stationary sidebar can appear to
    // move up by its own height when matching the exposed background.
    for (auto* image : { &first, &next }) {
        QPainter painter(image);
        painter.fillRect(707, image == &first ? 65 : 74, 10, 50, Qt::gray);
    }
    QCOMPARE(detectScrollRegion(first, next, { 115, 328 }), body);
    for (auto* image : { &first, &next }) {
        QPainter painter(image);
        painter.fillRect(697, image == &first ? 65 : 74, 20, 50, Qt::gray);
    }
    QCOMPARE(detectScrollRegion(first, next, { 115, 328 }), body);
}

void TestScrollRegion::noScroll()
{
    const auto first = view(QRect(0, 0, 720, 420), 0);
    QCOMPARE(detectScrollRegion(first, first, {}), QRect());
    auto next = first;
    for (int y = 22; y < 52; ++y) {
        next.setPixel(12, y, qRgb(0, 0, 0));
    }
    QCOMPARE(detectScrollRegion(first, next, { 12, 40 }), QRect());
    QCOMPARE(detectScrollRegion(first, QImage(), {}), QRect());
}

QTEST_APPLESS_MAIN(TestScrollRegion)

#include "tst_scrollregion.moc"
