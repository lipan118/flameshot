// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QImage>
#include <QRect>

/// Locate the downward-scrolling viewport in two grabs, in device pixels.
/// The pointer position is a hint, not necessarily inside the moving content.
/// An empty rectangle indicates insufficient evidence of vertical motion.
QRect detectScrollRegion(const QImage& first,
                         const QImage& second,
                         QPoint hint);
