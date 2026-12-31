// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QBitArray>
#include <QImage>
#include <QVector>

/// Stitches overlapping views of a vertically scrolling region, in device
/// pixels. Only an Appended result changes the last accepted view.
class ScrollStitcher
{
public:
    enum class Result
    {
        Appended,
        Unchanged,
        NoMatch,
        LimitReached
    };

    Result append(const QImage& frame,
                  bool allowHeader = false,
                  int pointerY = -1);
    QImage image() const;
    int height() const { return m_height; }

private:
    QImage m_previous;
    QVector<QImage> m_strips;
    QBitArray m_footerEvidence;
    int m_footerAt = -1;
    int m_height = 0;
    int m_pointerY = -1;
};
