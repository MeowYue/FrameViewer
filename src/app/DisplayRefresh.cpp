#include "DisplayWindow.h"

#include <QTimer>

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QResizeEvent>
#include <QWindow>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace fv {
namespace {
Q_LOGGING_CATEGORY(displayLog, "frameviewer.display")
}

void DisplayWindow::scheduleDisplayRefresh() {
    if (!isWindow() || m_displayRefreshQueued) return;
    m_displayRefreshQueued = true;
    // Let the platform apply the new scale and its suggested client rectangle first.
    QTimer::singleShot(0, this, [this] {
        auto *handle = windowHandle();
        if (handle && isVisible() && !isMinimized() && !handle->size().isEmpty()) {
            // After a same-screen scale change Qt 6.8 can retain the old QWidget
            // geometry when the native client pixel size did not change. Deliver
            // the missing logical resize via the window so Qt updates its widget
            // hierarchy and backing store without moving or unmaximizing the window.
            if (handle->size() != size()) {
                qCWarning(displayLog) << "Resyncing logical client size" << size() << "to"
                                      << handle->size() << "at device pixel ratio" << handle->devicePixelRatio();
                QResizeEvent resize(handle->size(), size());
                QCoreApplication::sendEvent(handle, &resize);
            }
            // Revalidate the OpenGL framebuffer and repaint the whole backing
            // store, including paused video, when the screen comes back.
            QEvent scaleChanged(QEvent::DevicePixelRatioChange);
            QCoreApplication::sendEvent(handle, &scaleChanged);
        }
        m_displayRefreshQueued = false;
    });
}

bool DisplayWindow::event(QEvent *event) {
    const auto type = event->type();
    const bool handled = QMainWindow::event(event);
    if (type == QEvent::DevicePixelRatioChange || type == QEvent::ScreenChangeInternal ||
        ((type == QEvent::Show || type == QEvent::WindowStateChange) && windowHandle() &&
         windowHandle()->size() != size()))
        scheduleDisplayRefresh();
    return handled;
}

#ifdef Q_OS_WIN
bool DisplayWindow::nativeEvent(const QByteArray &type, void *message, qintptr *result) {
    const auto id = static_cast<MSG *>(message)->message;
    if (id == WM_DISPLAYCHANGE || id == WM_DPICHANGED)
        scheduleDisplayRefresh();
    return QMainWindow::nativeEvent(type, message, result);
}
#endif
} // namespace fv
