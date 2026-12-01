#pragma once

#include <QMainWindow>

namespace fv {
// Keep the native backing store aligned with the logical window after a DPI change.
class DisplayWindow : public QMainWindow {
  public:
    using QMainWindow::QMainWindow;

  protected:
    bool event(QEvent *event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override;
#endif

  private:
    void scheduleDisplayRefresh();
    bool m_displayRefreshQueued = false;
};
} // namespace fv
