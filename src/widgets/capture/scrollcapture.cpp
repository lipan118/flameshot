// SPDX-License-Identifier: GPL-3.0-or-later

#include "scrollcapture.h"
#include "capturewidget.h"
#include "core/flameshot.h"
#include "utils/scrollstitcher.h"

#include <QApplication>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <memory>

#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>

namespace {

class RegionPicker : public QDialog
{
    Q_DECLARE_TR_FUNCTIONS(RegionPicker)
public:
    explicit RegionPicker(QScreen* screen)
      : QDialog(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
      , m_desktop(screen->grabWindow(0))
    {
        setGeometry(screen->geometry());
        setCursor(Qt::CrossCursor);
        setWindowTitle(tr("Flameshot — Select scrolling region"));
    }

    QRect region() const { return m_region; }
    bool hasImage() const { return !m_desktop.isNull(); }

private:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::RightButton) {
            reject();
        } else if (event->button() == Qt::LeftButton) {
            m_start = event->pos();
            m_region = {};
            update();
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (event->buttons() & Qt::LeftButton) {
            m_region =
              QRect(m_start, event->pos()).normalized().intersected(rect());
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton) {
            m_region =
              QRect(m_start, event->pos()).normalized().intersected(rect());
            // Leave room for the controls outside the captured pixels.
            if (m_region.width() >= 100 && m_region.height() >= 100 &&
                (m_region.top() >= 64 || height() - m_region.bottom() > 64)) {
                accept();
            } else {
                m_region = {};
                m_retry = true;
                update();
            }
        }
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.drawPixmap(0, 0, m_desktop);
        p.setClipRegion(QRegion(rect()).subtracted(m_region));
        p.fillRect(rect(), QColor(0, 0, 0, 112));
        p.setClipping(false);
        if (!m_region.isEmpty()) {
            p.setPen(QPen(QColor("#30c7ae"), 2));
            p.drawRect(m_region);
            return;
        }
        const QString text =
          m_retry ? tr("Select at least 100 × 100. Leave space above or below "
                       "for controls.")
                  : tr("Drag over scrolling content only. Release to scroll "
                       "down automatically. Esc cancels.");
        QRect box =
          p.fontMetrics().boundingRect(text).adjusted(-18, -12, 18, 12);
        box.moveCenter(rect().center());
        p.setBrush(QColor("#18252f"));
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(box, 8, 8);
        p.setPen(Qt::white);
        p.drawText(box, Qt::AlignCenter, text);
    }

    QPixmap m_desktop;
    QPoint m_start;
    QRect m_region;
    bool m_retry = false;
};

Window inputFocus(Display* display)
{
    Window focus;
    int revert;
    XGetInputFocus(display, &focus, &revert);
    return focus;
}

// Never move the cursor. Stop sending wheel events if the user leaves the
// region, changes windows or holds a modifier (Ctrl+wheel can zoom).
class ScrollSession : public QDialog
{
    Q_DECLARE_TR_FUNCTIONS(ScrollSession)
public:
    ScrollSession(QScreen* screen, QRect region, Display* display, Window focus)
      : QDialog(nullptr,
                Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                  Qt::WindowDoesNotAcceptFocus | Qt::X11BypassWindowManagerHint)
      , m_screen(screen)
      , m_region(region)
      , m_display(display)
      , m_focus(focus)
    {
        setWindowTitle(tr("Flameshot — Scrolling"));
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_X11DoNotAcceptFocus);
        auto* layout = new QHBoxLayout(this);
        m_status = new QLabel(tr("Starting…"), this);
        m_status->setMinimumWidth(
          fontMetrics().horizontalAdvance(tr("Move pointer into selection")) +
          20);
        layout->addWidget(m_status);
        m_done = new QPushButton(tr("Finish"), this);
        m_done->setEnabled(false);
        auto* cancel = new QPushButton(tr("Cancel"), this);
        layout->addWidget(m_done);
        layout->addWidget(cancel);
        connect(m_done, &QPushButton::clicked, this, &QDialog::accept);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        adjustSize();
        const auto bounds = screen->geometry();
        const int x = qBound(0,
                             region.center().x() - width() / 2,
                             qMax(0, bounds.width() - width()));
        const int y = region.top() >= height() + 6 ? region.top() - height() - 6
                                                   : region.bottom() + 7;
        move(bounds.topLeft() + QPoint(x, y));
        connect(&m_timer, &QTimer::timeout, this, &ScrollSession::step);
        m_timer.start(350);
    }

    QImage resultImage() const { return m_stitcher.image(); }
    QString error() const { return m_error; }
    bool hasCapture() const { return m_stitcher.height() > 0; }

private:
    Window targetUnderPointer() const
    {
        Window root, child;
        int x, y, wx, wy;
        unsigned int mask;
        if (!XQueryPointer(m_display,
                           DefaultRootWindow(m_display),
                           &root,
                           &child,
                           &x,
                           &y,
                           &wx,
                           &wy,
                           &mask) ||
            !child ||
            !m_region.contains(QCursor::pos() -
                               m_screen->geometry().topLeft()) ||
            (mask & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask |
                     Button1Mask | Button2Mask | Button3Mask))) {
            return 0;
        }
        return child;
    }

    void step()
    {
        if (!m_screen || inputFocus(m_display) != m_focus) {
            stop(tr("The active window or display changed."));
            return;
        }
        const Window child = targetUnderPointer();
        if (!child) {
            m_status->setText(tr("Move pointer into selection"));
            return;
        }
        if (m_target && child != m_target) {
            stop(tr("The window under the pointer changed."));
            return;
        }
        m_target = child;
        auto frame = m_screen->grabWindow(
          0, m_region.x(), m_region.y(), m_region.width(), m_region.height());
        if (frame.isNull()) {
            stop(tr("Could not read the selected area."));
            return;
        }
        switch (m_stitcher.append(frame.toImage())) {
            case ScrollStitcher::Result::Unchanged:
                // Give slow applications a second chance to repaint.
                if (++m_unchanged >= 3) {
                    accept();
                }
                return;
            case ScrollStitcher::Result::NoMatch:
                stop(tr("Could not align the next view. Exclude fixed headers "
                        "and footers."));
                return;
            case ScrollStitcher::Result::LimitReached:
                stop(tr("The capture reached its image size limit."));
                return;
            case ScrollStitcher::Result::Appended:
                m_unchanged = 0;
                m_status->setText(
                  tr("Captured %1 px").arg(m_stitcher.height()));
                m_done->setEnabled(true);
                break;
        }
        // Matching may take long enough for the user to change targets.
        if (inputFocus(m_display) != m_focus ||
            targetUnderPointer() != m_target ||
            QGuiApplication::queryKeyboardModifiers() != Qt::NoModifier) {
            stop(tr("Focus, pointer position or modifiers changed."));
            return;
        }
        if (!XTestFakeButtonEvent(m_display, Button5, True, 0) ||
            !XTestFakeButtonEvent(m_display, Button5, False, 0)) {
            stop(tr("Could not send a scroll event."));
            return;
        }
        XFlush(m_display);
    }

    void stop(const QString& message)
    {
        m_error = message;
        m_timer.stop();
        reject();
    }

    QPointer<QScreen> m_screen;
    QRect m_region;
    Display* m_display;
    Window m_focus;
    Window m_target = 0;
    QTimer m_timer;
    ScrollStitcher m_stitcher;
    QLabel* m_status;
    QPushButton* m_done;
    int m_unchanged = 0;
    QString m_error;
};

} // namespace

int runScrollCapture()
{
    using Ptr = std::unique_ptr<Display, decltype(&XCloseDisplay)>;
    Ptr display(QGuiApplication::platformName() == "xcb" ? XOpenDisplay(nullptr)
                                                         : nullptr,
                XCloseDisplay);
    int event, error, major, minor;
    if (!display || qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland" ||
        !XTestQueryExtension(display.get(), &event, &error, &major, &minor)) {
        QMessageBox::warning(
          nullptr,
          "Flameshot",
          QObject::tr("Scrolling capture requires X11 with XTEST."));
        return E_GENERAL;
    }

    QPointer<QScreen> screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) {
        return E_GENERAL;
    }
    const auto focus = inputFocus(display.get());
    QRect region;
    {
        RegionPicker picker(screen);
        if (!picker.hasImage()) {
            return E_GENERAL;
        }
        picker.showFullScreen();
        if (!picker.exec() || !screen) {
            return E_ABORTED;
        }
        region = picker.region();
    }
    QImage image;
    {
        ScrollSession session(screen, region, display.get(), focus);
        QEventLoop loop;
        QObject::connect(
          &session, &QDialog::finished, &loop, &QEventLoop::quit);
        session.show();
        loop.exec();
        const bool finished = session.result() == QDialog::Accepted;
        if (!session.error().isEmpty()) {
            if (!session.hasCapture()) {
                QMessageBox::warning(nullptr, "Flameshot", session.error());
                return E_GENERAL;
            }
            if (QMessageBox::warning(
                  nullptr,
                  "Flameshot",
                  session.error() + QObject::tr("\nOpen the partial capture?"),
                  QMessageBox::Yes | QMessageBox::No,
                  QMessageBox::No) != QMessageBox::Yes) {
                return E_ABORTED;
            }
        } else if (!finished) {
            return E_ABORTED;
        }
        image = session.resultImage();
    }
    if (image.isNull()) {
        return E_GENERAL;
    }
    CaptureRequest request(CaptureRequest::GRAPHICAL_MODE);

    QScrollArea area;
    area.setWindowTitle(QObject::tr("Flameshot — Scrolling capture (%1 × %2)")
                          .arg(image.width())
                          .arg(image.height()));
    auto pixmap = QPixmap::fromImage(std::move(image));
    if (pixmap.isNull()) {
        return E_GENERAL;
    }
    auto* editor = new CaptureWidget(request, pixmap);
    area.setWidget(editor);
    area.setAlignment(Qt::AlignCenter);
    QObject::connect(editor, &QObject::destroyed, &area, &QWidget::close);
    area.resize(
      (editor->size() + QSize(32, 32))
        .boundedTo(
          QGuiApplication::primaryScreen()->availableGeometry().size() * 0.85));
    for (auto* bar : { area.verticalScrollBar(), area.horizontalScrollBar() }) {
        QObject::connect(bar,
                         &QScrollBar::rangeChanged,
                         editor,
                         &CaptureWidget::updateEditorViewport);
    }
    area.show();
    editor->updateEditorViewport();
    return qApp->exec();
}
