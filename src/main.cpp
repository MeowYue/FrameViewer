#include "app/Icons.h"
#include "app/ReviewWindow.h"
#include "app/Theme.h"
#include <QApplication>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QTimer>

class FrameViewerApp final : public QApplication {
  public:
    using QApplication::QApplication;
    fv::ReviewWindow *window = nullptr;
    QStringList pending;
    bool event(QEvent *e) override {
        if (e->type() == QEvent::FileOpen) {
            auto file = static_cast<QFileOpenEvent *>(e)->file();
            if (!file.isEmpty()) {
                if (window)
                    window->openPaths({file});
                else
                    pending.append(file);
                return true;
            }
        }
        return QApplication::event(e);
    }
};
int main(int argc, char **argv) {
#ifdef Q_OS_MACOS
    if (qEnvironmentVariableIsEmpty("QT_MEDIA_BACKEND"))
        qputenv("QT_MEDIA_BACKEND", "darwin");
#endif
    fv::VideoCanvas::configureGraphics();
    FrameViewerApp app(argc, argv);
    app.setApplicationName("FrameViewer");
    app.setOrganizationName("FrameViewer");
    fv::applyTheme(app);
    auto args = app.arguments();
    args.removeFirst();
    if (args.size() == 2 && args.first() == "--export-icon")
        return fv::brandIcon().pixmap(512, 512).save(args.last()) ? 0 : 1;
    fv::ReviewWindow window;
    app.window = &window;
    app.setWindowIcon(fv::brandIcon());
    QStringList files = app.pending;
    for (const auto &arg : args)
        if (!arg.startsWith("-") && QFileInfo::exists(arg) && !files.contains(arg))
            files.append(arg);
    window.show();
    if (!files.isEmpty())
        QTimer::singleShot(0, &window, [&window, files] { window.openPaths(files); });
    return app.exec();
}
