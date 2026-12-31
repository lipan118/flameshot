// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QImage>
#include <QList>
#include <QRect>

/// Locate the downward-scrolling viewport in two grabs, in device pixels.
/// The pointer position is a hint, not necessarily inside the moving content.
/// An empty rectangle indicates insufficient evidence of vertical motion.
QRect detectScrollRegion(const QImage& first,
                         const QImage& second,
                         QPoint hint);

/// Find panes separated by continuous narrow dividers in a window snapshot.
/// The returned rectangles use device pixels, as does minimumExtent.
QList<QRect> detectScrollPanes(const QImage& window, int minimumExtent);
