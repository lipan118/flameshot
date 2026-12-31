// SPDX-License-Identifier: GPL-3.0-or-later

#include "utils/scrollregion.h"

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
    void document();
    void terminal();
    void noScroll();
};

void TestScrollRegion::document()
{
    const QRect body(0, 0, 720, 420);
    const auto first = view(body, 0);
    const auto next = view(body, 45);
    QCOMPARE(detectScrollRegion(first, next, { 719, 419 }), body);
}

void TestScrollRegion::terminal()
{
    const QRect body(148, 50, 430, 280);
    auto first = view(body, 0);
    auto next = view(body, 50);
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
