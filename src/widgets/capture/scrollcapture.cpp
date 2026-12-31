// SPDX-License-Identifier: GPL-3.0-or-later

#include "scrollcapture.h"
#include "capturewidget.h"
#include "core/flameshot.h"
#include "utils/dprscaling.h"
#include "utils/scrollregion.h"
#include "utils/scrollstitcher.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSharedMemory>
#include <QShortcut>
#include <QSocketNotifier>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <cstdlib>
#include <memory>

#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#include <xcb/xcb.h>
#undef KeyPress

namespace {

// Repeating the desktop shortcut runs the same command. Do not register
// a second global shortcut or hard-code the user's choice of key.
QString finishSocket()
{
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) +
           QStringLiteral("/flameshot-scroll-") + QStringLiteral(APP_VERSION);
}

struct CaptureTarget
{
    Window window = 0;
    QRect bounds;
};

// Snapshot the stacking order before our own overlay covers the desktop.
// Root children use the same window IDs as XQueryPointer during capture.
QList<CaptureTarget> visibleWindows(QScreen* screen, Window root)
{
    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> connection(
      xcb_connect(nullptr, nullptr), xcb_disconnect);
    auto* c = connection.get();
    if (!c || xcb_connection_has_error(c)) {
        return {};
    }
    auto* tree = xcb_query_tree_reply(c, xcb_query_tree(c, root), nullptr);
    if (!tree) {
        return {};
    }
    QList<CaptureTarget> targets;
    const auto* windows = xcb_query_tree_children(tree);
    const auto scale = screen->devicePixelRatio();
    const auto origin = screen->geometry().topLeft();
    for (int i = xcb_query_tree_children_length(tree) - 1; i >= 0; --i) {
        const auto id = windows[i];
        auto* attributes = xcb_get_window_attributes_reply(
          c, xcb_get_window_attributes(c, id), nullptr);
        const bool visible =
          attributes && attributes->map_state == XCB_MAP_STATE_VIEWABLE &&
          attributes->_class == XCB_WINDOW_CLASS_INPUT_OUTPUT;
        std::free(attributes);
        if (!visible) {
            continue;
        }
        auto* geo = xcb_get_geometry_reply(c, xcb_get_geometry(c, id), nullptr);
        if (geo) {
            QRect area((QPoint(geo->x, geo->y) - origin) / scale,
                       QSize(geo->width, geo->height) / scale);
            area = area.intersected(QRect(QPoint(), screen->size()));
            if (area.width() >= 100 && area.height() >= 100) {
                targets.append({ id, area });
            }
            std::free(geo);
        }
    }
    std::free(tree);
    return targets;
}

class RegionPicker : public QDialog
{
    Q_DECLARE_TR_FUNCTIONS(RegionPicker)
public:
    RegionPicker(QScreen* screen, Window root)
      : QDialog(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
      , m_desktop(screen->grabWindow(0))
      , m_windows(visibleWindows(screen, root))
    {
        setGeometry(screen->geometry());
        setCursor(Qt::CrossCursor);
        setMouseTracking(true);
        highlight(QCursor::pos() - screen->geometry().topLeft());
        setWindowTitle(tr("Flameshot — Select scrolling region"));
    }

    CaptureTarget target() const { return { m_target, m_region }; }
    bool hasImage() const { return !m_desktop.isNull(); }

private:
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::KeyPress &&
            static_cast<QKeyEvent*>(event)->key() == Qt::Key_Tab &&
            !(QApplication::mouseButtons() & Qt::LeftButton)) {
            m_whole = !m_whole;
            highlight(mapFromGlobal(QCursor::pos()));
            return true;
        }
        return QDialog::event(event);
    }

    void highlight(QPoint pos)
    {
        m_region = {};
        m_target = 0;
        for (const auto& candidate : m_windows) {
            if (candidate.bounds.contains(pos)) {
                m_region = candidate.bounds;
                m_target = candidate.window;
                if (!m_whole) {
                    if (m_cachedWindow != m_target) {
                        m_cachedWindow = m_target;
                        const auto scale = m_desktop.devicePixelRatio();
                        const auto bounds =
                          DprScaling::toDevicePixels(m_region, scale);
                        const auto panes = detectScrollPanes(
                          m_desktop.copy(bounds).toImage(), qCeil(100 * scale));
                        m_panes.clear();
                        for (const auto& pane : panes) {
                            m_panes.append(DprScaling::toDevicePixels(
                              pane.translated(bounds.topLeft()), 1 / scale));
                        }
                    }
                    for (const auto& pane : m_panes) {
                        if (pane.contains(pos)) {
                            m_region = pane.intersected(candidate.bounds);
                            break;
                        }
                    }
                }
                break;
            }
        }
        update();
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::RightButton) {
            reject();
        } else if (event->button() == Qt::LeftButton) {
            m_start = event->pos();
            highlight(m_start);
            update();
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (!(event->buttons() & Qt::LeftButton)) {
            highlight(event->pos());
        } else if ((m_start - event->pos()).manhattanLength() >=
                   QApplication::startDragDistance()) {
            m_region =
              QRect(m_start, event->pos()).normalized().intersected(rect());
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton) {
            return;
        }
        if ((m_start - event->pos()).manhattanLength() <
            QApplication::startDragDistance()) {
            highlight(event->pos());
        } else {
            m_region =
              QRect(m_start, event->pos()).normalized().intersected(rect());
        }
        if (m_target && m_region.width() >= 100 && m_region.height() >= 100) {
            // A drag normally ends right on the border, often over a
            // scrollbar or outside the last included device pixel.
            if ((m_start - event->pos()).manhattanLength() >=
                QApplication::startDragDistance()) {
                QCursor::setPos(mapToGlobal(m_region.center()));
            }
            accept();
        } else {
            m_region = {};
            m_retry = true;
            update();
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
            p.drawRect(m_region.adjusted(1, 1, -1, -1));
        }
        const QString text =
          m_retry ? tr("Choose a window or drag an area of at least 100 × 100.")
          : m_whole
            ? tr("Click window · Tab for panes · Drag for region · Esc cancels")
            : tr("Click pane · Tab for window · Drag for region · Esc cancels");
        QRect box =
          p.fontMetrics().boundingRect(text).adjusted(-18, -12, 18, 12);
        box.moveCenter(QPoint(rect().center().x(), 38));
        if (box.contains(mapFromGlobal(QCursor::pos()))) {
            box.moveBottom(height() - 14);
        }
        p.setBrush(QColor("#18252f"));
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(box, 8, 8);
        p.setPen(Qt::white);
        p.drawText(box, Qt::AlignCenter, text);
    }

    QPixmap m_desktop;
    QList<CaptureTarget> m_windows;
    Window m_target = 0;
    Window m_cachedWindow = 0;
    QList<QRect> m_panes;
    bool m_whole = false;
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
    ScrollSession(QScreen* screen,
                  CaptureTarget target,
                  Display* display,
                  Window focus)
      : QDialog(nullptr,
                Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                  Qt::WindowDoesNotAcceptFocus | Qt::X11BypassWindowManagerHint)
      , m_screen(screen)
      , m_region(target.bounds)
      , m_display(display)
      , m_focus(focus)
      , m_target(target.window)
    {
        setWindowTitle(tr("Flameshot — Scrolling"));
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_X11DoNotAcceptFocus);
        auto* layout = new QHBoxLayout(this);
        layout->addWidget(
          new QLabel(tr("Click to finish · Esc to cancel"), this));
        m_status = new QLabel(tr("Starting…"), this);
        m_status->setMinimumWidth(
          fontMetrics().horizontalAdvance(tr("Move pointer into selection")) +
          20);
        layout->addWidget(m_status);
        m_done = new QPushButton(tr("Finish"), this);

        m_cancel = new QPushButton(tr("Cancel"), this);
        layout->addWidget(m_done);
        layout->addWidget(m_cancel);
        connect(m_done, &QPushButton::clicked, this, &ScrollSession::finish);
        connect(m_cancel, &QPushButton::clicked, this, &QDialog::reject);
        adjustSize();
        const auto bounds = screen->geometry();
        // Full-height windows have no margin for the controls. Keep them
        // in the normally fixed title area and out of the sampled pixels.
        if (m_region.top() < height() + 6 &&
            bounds.height() - m_region.bottom() <= height() + 6) {
            m_region.setTop(height() + 6);
        }
        const auto& region = m_region;
        const int x = qBound(0,
                             region.center().x() - width() / 2,
                             qMax(0, bounds.width() - width()));
        const int y = region.top() >= height() + 6 ? region.top() - height() - 6
                                                   : region.bottom() + 7;
        move(bounds.topLeft() + QPoint(x, y));
        connect(&m_timer, &QTimer::timeout, this, &ScrollSession::step);
        connect(&m_server, &QLocalServer::newConnection, this, [this]() {
            if (auto* socket = m_server.nextPendingConnection()) {
                socket->deleteLater();
                finish();
            }
        });
        connect(this, &QDialog::finished, this, [this]() {
            m_timer.stop();
            m_server.close();
            if (m_input) {
                m_input->setEnabled(false);
            }
            m_events.reset();
        });
    }

    bool start()
    {
        // Use a separate connection so closing it always releases both
        // passive grabs, including on cancel, focus loss and partial results.
        m_events.reset(xcb_connect(nullptr, nullptr));
        auto* c = m_events.get();
        if (!c || xcb_connection_has_error(c)) {
            return false;
        }
        const auto root = DefaultRootWindow(m_display);
        m_escape = XKeysymToKeycode(m_display, XK_Escape);
        if (!m_escape) {
            return false;
        }
        const auto ok = [c](xcb_void_cookie_t request) {
            auto* error = xcb_request_check(c, request);
            const bool success = !error;
            std::free(error);
            return success;
        };
        // Only plain clicks and Escape. Leave desktop modifier shortcuts
        // alone and account for Caps Lock and Num Lock.
        for (const int mask : { 0, LockMask, Mod2Mask, LockMask | Mod2Mask }) {
            if (!ok(xcb_grab_button_checked(c,
                                            false,
                                            root,
                                            XCB_EVENT_MASK_BUTTON_PRESS |
                                              XCB_EVENT_MASK_BUTTON_RELEASE,
                                            XCB_GRAB_MODE_ASYNC,
                                            XCB_GRAB_MODE_ASYNC,
                                            XCB_NONE,
                                            XCB_NONE,
                                            1,
                                            mask)) ||
                !ok(xcb_grab_key_checked(c,
                                         false,
                                         root,
                                         mask,
                                         m_escape,
                                         XCB_GRAB_MODE_ASYNC,
                                         XCB_GRAB_MODE_ASYNC))) {
                m_events.reset();
                return false;
            }
        }
        m_input = new QSocketNotifier(
          xcb_get_file_descriptor(c), QSocketNotifier::Read, this);
        connect(m_input,
                &QSocketNotifier::activated,
                this,
                &ScrollSession::readInput);
        m_server.setSocketOptions(QLocalServer::UserAccessOption);
        // The calling process holds the GUI mutex, so only a stale socket
        // can remain here after a crash.
        QLocalServer::removeServer(finishSocket());
        if (!m_server.listen(finishSocket())) {
            m_input->setEnabled(false);
            m_events.reset();
            return false;
        }
        m_timer.start(350);
        QTimer::singleShot(0, this, &ScrollSession::readInput);
        return true;
    }

    QImage resultImage() const { return m_stitcher.image(); }
    QString error() const { return m_error; }
    bool hasCapture() const { return m_stitcher.height() > 0; }

private:
    void readInput()
    {
        while (m_events) {
            auto* event = xcb_poll_for_event(m_events.get());
            if (!event) {
                if (xcb_connection_has_error(m_events.get())) {
                    reject();
                }
                return;
            }
            const int type = event->response_type;
            const int key =
              reinterpret_cast<xcb_key_press_event_t*>(event)->detail;
            std::free(event);
            if (type == XCB_KEY_PRESS && key == m_escape) {
                // Stop now but consume the release too, so neither half
                // reaches the application underneath.
                m_timer.stop();
                m_cancelling = true;
            } else if (type == XCB_KEY_RELEASE && key == m_escape) {
                reject();
                return;
            } else if (type == XCB_BUTTON_PRESS) {
                m_timer.stop();
                m_cancelPressed = m_cancel->rect().contains(
                  m_cancel->mapFromGlobal(QCursor::pos()));
            } else if (type == XCB_BUTTON_RELEASE) {
                if (m_cancelPressed) {
                    reject();
                } else {
                    finish();
                }
                return;
            }
        }
    }

    void finish()
    {
        // Sample once more after the last wheel event has settled. Do not
        // send another step or lose the last visible lines.
        if (m_cancelling) {
            return;
        }
        m_finishing = true;
        if (!m_timer.isActive()) {
            m_timer.start(100);
        }
    }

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
            (mask & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask |
                     Button1Mask | Button2Mask | Button3Mask))) {
            return 0;
        }
        const auto scale = m_screen->devicePixelRatio();
        const auto pixel = QPoint(x, y) - m_screen->geometry().topLeft() -
                           m_region.topLeft() * scale;
        const QRect allowed =
          m_body.isEmpty() ? QRect(QPoint(), m_region.size() * scale) : m_body;
        return allowed.contains(pixel) ? child : 0;
    }

    ScrollStitcher::Result append(const QImage& image, int pointerY)
    {
        using Result = ScrollStitcher::Result;
        if (!m_body.isEmpty()) {
            return m_stitcher.append(
              image.copy(m_body), true, pointerY - m_body.y());
        }
        const auto result = m_stitcher.append(
          image, m_stitcher.height() > image.height(), pointerY);
        if ((result != Result::NoMatch && result != Result::Unchanged) ||
            m_stitcher.height() != image.height()) {
            return result;
        }
        // The first wheel step reveals which pane actually moved. Only
        // replace the initial frame after validating the cropped join.
        const auto first = m_stitcher.image();
        const auto body = detectScrollRegion(first, image, m_hint);
        if (body.isEmpty() || body == image.rect()) {
            return result;
        }
        ScrollStitcher cropped;
        if (cropped.append(first.copy(body), false, m_hint.y() - body.y()) ==
              Result::Appended &&
            cropped.append(image.copy(body), true, pointerY - body.y()) ==
              Result::Appended) {
            m_stitcher = std::move(cropped);
            m_body = body;
            return Result::Appended;
        }
        return result;
    }

    void step()
    {
        if (!m_screen || inputFocus(m_display) != m_focus) {
            stop(tr("The active window or display changed."));
            return;
        }
        const Window child = targetUnderPointer();
        if (!m_finishing && !child) {
            m_status->setText(tr("Move pointer into selection"));
            return;
        }
        if (child && child != m_target) {
            stop(tr("The window under the pointer changed."));
            return;
        }
        auto frame = m_screen->grabWindow(
          0, m_region.x(), m_region.y(), m_region.width(), m_region.height());
        if (frame.isNull()) {
            stop(tr("Could not read the selected area."));
            return;
        }
        const QPoint pointer =
          (QCursor::pos() - m_screen->geometry().topLeft() -
           m_region.topLeft()) *
          frame.devicePixelRatio();
        if (!hasCapture()) {
            m_hint = pointer;
        }
        const int previousHeight = m_stitcher.height();
        switch (append(frame.toImage(), pointer.y())) {
            case ScrollStitcher::Result::Unchanged:
                if (m_finishing) {
                    accept();
                    return;
                }
                // Give delayed repaints five ticks before a single guarded
                // retry. A widget may combine both events in one repaint.
                if (m_pendingWheel || (++m_unchanged == 5 && m_safeRetry)) {
                    break;
                }
                if (m_unchanged >= 10) {
                    if (m_scrolled) {
                        accept();
                    } else {
                        stop(tr("No scrolling detected. Start above the bottom "
                                "and click inside the scrolling content."));
                    }
                } else {
                    m_status->setText(tr("Checking for more content…"));
                }
                return;
            case ScrollStitcher::Result::NoMatch:
                // Smooth scrolling and slow repaints can expose transient
                // frames. Re-sample without scrolling further.
                m_unchanged = 0;
                if (++m_misses < 4) {
                    m_status->setText(tr("Waiting for content…"));
                    return;
                }
                stop(tr("Content changed or moved too far. Try a taller region "
                        "around the scrolling text."));
                return;
            case ScrollStitcher::Result::LimitReached:
                stop(tr("The capture reached its image size limit."));
                return;
            case ScrollStitcher::Result::Appended: {
                // Two steps must still leave a quarter of the viewport for
                // overlap. Until the first join, budget 120 px per detent
                // (a common browser step). A crop replaces the first frame.
                const int viewport =
                  m_body.isEmpty() ? frame.height() : m_body.height();
                const int step = previousHeight == 0
                                   ? 120
                                   : m_stitcher.height() -
                                       (m_scrolled ? previousHeight : viewport);
                m_safeRetry = step > 0 && step * 8 <= viewport * 3;
                m_scrolled = previousHeight > 0;
                m_unchanged = 0;
                m_misses = 0;
                m_status->setText(
                  tr("Captured %1 px").arg(m_stitcher.height()));
                if (m_finishing) {
                    accept();
                    return;
                }
                break;
            }
        }
        // Matching may take long enough for the user to change targets.
        const auto current = targetUnderPointer();
        if (inputFocus(m_display) != m_focus ||
            (current && current != m_target)) {
            stop(tr("The active window or scrolling target changed."));
            return;
        }
        if (!current ||
            QGuiApplication::queryKeyboardModifiers() != Qt::NoModifier) {
            m_pendingWheel = true;
            return;
        }
        m_pendingWheel = false;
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
    QLocalServer m_server;
    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> m_events{
        nullptr,
        xcb_disconnect
    };
    QSocketNotifier* m_input = nullptr;
    QPushButton* m_cancel;
    bool m_cancelPressed = false;
    bool m_finishing = false;
    bool m_cancelling = false;
    KeyCode m_escape = 0;
    ScrollStitcher m_stitcher;
    QLabel* m_status;
    QPushButton* m_done;
    int m_unchanged = 0;
    int m_misses = 0;
    bool m_pendingWheel = false;
    bool m_scrolled = false;
    bool m_safeRetry = false;
    QPoint m_hint;
    QRect m_body;
    QString m_error;
};

// Scale only the preview. Editing, saving and copying use the original
// pixmap, including its device pixel ratio.
class FitPreview : public QAbstractButton
{
public:
    explicit FitPreview(const QPixmap& image)
      : m_image(image)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setCursor(Qt::PointingHandCursor);
        setAccessibleName(QObject::tr("Open full-size editor"));
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor("#20242a"));
        const auto dpr = devicePixelRatioF();
        const auto target =
          (m_image.size() / m_image.devicePixelRatio()).boundedTo(size()) * dpr;
        if (target.isEmpty()) {
            return;
        }
        const auto scaled = m_image.size().scaled(target, Qt::KeepAspectRatio);
        if (m_fit.size() != scaled) {
            m_fit = m_image.scaled(
              scaled, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
        m_fit.setDevicePixelRatio(dpr);
        painter.drawPixmap((size() - m_fit.size() / dpr).width() / 2,
                           (size() - m_fit.size() / dpr).height() / 2,
                           m_fit);
    }

private:
    QPixmap m_image;
    QPixmap m_fit;
};

} // namespace

int finishScrollCapture()
{
    QLocalSocket socket;
    socket.connectToServer(finishSocket());
    return socket.waitForConnected(250) ? E_OK : E_ABORTED;
}

int runScrollCapture(QSharedMemory& lock)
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
    CaptureTarget target;
    {
        RegionPicker picker(screen, DefaultRootWindow(display.get()));
        if (!picker.hasImage()) {
            return E_GENERAL;
        }
        picker.showFullScreen();
        if (!picker.exec() || !screen) {
            return E_ABORTED;
        }
        target = picker.target();
    }
    QImage image;
    {
        ScrollSession session(screen, target, display.get(), focus);
        QEventLoop loop;
        QObject::connect(
          &session, &QDialog::finished, &loop, &QEventLoop::quit);
        if (!session.start()) {
            lock.detach();
            QMessageBox::warning(
              nullptr,
              "Flameshot",
              QObject::tr("Could not register scrolling capture controls."));
            return E_GENERAL;
        }
        session.show();
        loop.exec();
        // finished() has closed the control socket and released the input
        // grabs. A partial-result prompt must not block the next capture.
        lock.detach();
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

    QStackedWidget window;
    window.setWindowTitle(QObject::tr("Flameshot — Scrolling capture (%1 × %2)")
                            .arg(image.width())
                            .arg(image.height()));
    auto pixmap = QPixmap::fromImage(std::move(image));
    if (pixmap.isNull()) {
        return E_GENERAL;
    }
    auto* overview = new QWidget;
    auto* layout = new QVBoxLayout(overview);
    auto* preview = new FitPreview(pixmap);
    layout->addWidget(preview, 1);
    auto* actions = new QHBoxLayout;
    layout->addLayout(actions);
    auto* edit = new QPushButton(QObject::tr("Edit at actual size"));
    actions->addWidget(edit);
    actions->addStretch();
    window.addWidget(overview);

    auto* area = new QScrollArea;
    auto* editor = new CaptureWidget(request, pixmap);
    area->setWidget(editor);
    area->setAlignment(Qt::AlignCenter);
    window.addWidget(area);
    QObject::connect(editor, &QObject::destroyed, &window, &QWidget::close);
    for (auto* bar :
         { area->verticalScrollBar(), area->horizontalScrollBar() }) {
        QObject::connect(bar,
                         &QScrollBar::rangeChanged,
                         editor,
                         &CaptureWidget::updateEditorViewport);
    }

    auto openEditor = [&window, area, editor]() {
        window.setCurrentWidget(area);
        editor->setFocus();
        editor->updateEditorViewport();
    };
    QObject::connect(preview, &QAbstractButton::clicked, editor, openEditor);
    QObject::connect(edit, &QPushButton::clicked, editor, openEditor);
    for (auto action : { CaptureTool::TYPE_COPY, CaptureTool::TYPE_SAVE }) {
        auto* button = new QPushButton(action == CaptureTool::TYPE_COPY
                                         ? QObject::tr("Copy")
                                         : QObject::tr("Save"));
        actions->addWidget(button);
        editor->bindEditorExport(button, action);
    }
    auto* escape = new QShortcut(Qt::Key_Escape, overview);
    QObject::connect(escape, &QShortcut::activated, overview, [&window]() {
        if (!ConfigHandler().showQuitPrompt()) {
            window.close();
            return;
        }
        // The editor is hidden on this page. Parent the prompt to the
        // visible window and avoid entering a nested modal event loop.
        auto* prompt = new QMessageBox(
          QMessageBox::Question,
          CaptureWidget::tr("Quit Capture"),
          CaptureWidget::tr("Are you sure you want to quit capture?"),
          QMessageBox::Yes | QMessageBox::No,
          &window);
        prompt->setAttribute(Qt::WA_DeleteOnClose);
        prompt->setDefaultButton(QMessageBox::No);
        prompt->setCheckBox(
          new QCheckBox(CaptureWidget::tr("Do not show this again")));
        QObject::connect(
          prompt, &QDialog::finished, &window, [prompt, &window](int result) {
              if (prompt->checkBox()->isChecked()) {
                  ConfigHandler().setShowQuitPrompt(false);
              }
              if (result == QMessageBox::Yes) {
                  window.close();
              }
          });
        prompt->open();
    });
    const auto available =
      screen ? screen->availableGeometry()
             : QGuiApplication::primaryScreen()->availableGeometry();
    const auto bounds = available.size() * 0.9;
    window.resize((editor->size() + QSize(32, 80))
                    .expandedTo(QSize(460, 260))
                    .boundedTo(bounds));
    window.move(available.center() - window.rect().center());
    window.show();
    window.raise();
    window.activateWindow();
    return qApp->exec();
}
