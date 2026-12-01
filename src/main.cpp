#include "app/Diagnostics.h"
#include "app/Icons.h"
#include "app/ProjectTabs.h"
#include "view/VideoCanvas.h"
#include "app/ReviewControl.h"
#include "app/Theme.h"
#include <QApplication>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QTimer>

class FrameViewerApp final : public QApplication {
  public:
    using QApplication::QApplication;
    fv::ProjectTabs *window = nullptr;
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
    QCoreApplication::setApplicationName("FrameViewer");
    QCoreApplication::setOrganizationName("FrameViewer");
    fv::Diagnostics diagnostics(fv::logDirectory());
    fv::VideoCanvas::configureGraphics();
    FrameViewerApp app(argc, argv);
    fv::applyTheme(app);
    auto args = app.arguments();
    args.removeFirst();
    if (args.size() == 2 && args.first() == "--export-icon") {
        if (fv::brandIcon().pixmap(512, 512).save(args.last())) return 0;
        qCritical() << "Icon export failed:" << args.last();
        return 1;
    }
    fv::ProjectTabs window;
    fv::ReviewControl control(window);
    app.window = &window;
    app.setWindowIcon(fv::brandIcon());
    QStringList files = app.pending;
    for (const auto &arg : args) {
        if (arg.startsWith("-") || files.contains(arg)) continue;
        if (QFileInfo::exists(arg)) files.append(arg);
        else qWarning() << "File supplied at startup does not exist:" << arg;
    }
    window.show();
    if (!files.isEmpty())
        QTimer::singleShot(0, &window, [&window, files] { window.openPaths(files); });
    return app.exec();
}
