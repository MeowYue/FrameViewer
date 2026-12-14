#include "app/Diagnostics.h"
#include "app/Icons.h"
#include "app/ProjectTabs.h"
#include "view/VideoCanvas.h"
#include "app/ReviewControl.h"
#include "app/ReviewExchange.h"
#include "app/SingleInstance.h"
#include "mcp/McpServer.h"
#include "app/Theme.h"
#include <QApplication>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QTimer>
#include <utility>

class FrameViewerApp final : public QApplication {
  public:
    using QApplication::QApplication;
    fv::ProjectTabs *window = nullptr;
    QStringList pending;
    bool openScheduled = false;
    bool event(QEvent *e) override {
        if (e->type() == QEvent::FileOpen) {
            auto file = static_cast<QFileOpenEvent *>(e)->file();
            if (!file.isEmpty()) {
                if (!pending.contains(file)) pending.append(file);
                if (window && !openScheduled) {
                    openScheduled = true;
                    QTimer::singleShot(0, this, [this] {
                        openScheduled = false;
                        window->openPaths(std::exchange(pending, {}), true);
                    });
                }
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
    QCoreApplication::setApplicationVersion(QStringLiteral(FRAMEVIEWER_VERSION));
    if (argc == 3 && QByteArray(argv[1]) == "--verify-update") {
        fv::VideoCanvas::configureGraphics();
        FrameViewerApp probe(argc, argv);
        return probe.arguments().value(2) == probe.applicationVersion() && !fv::brandIcon().isNull() ? 0 : 1;
    }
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
    QStringList files = std::exchange(app.pending, {});
    for (const auto &arg : args) {
        if (arg.startsWith("-")) continue;
        const QFileInfo file(arg);
        if (file.isFile()) {
            const auto path = file.absoluteFilePath();
            if (!files.contains(path)) files.append(path);
        } else qWarning() << "File supplied at startup does not exist:" << arg;
    }
    fv::SingleInstance instance;
    QString error;
    const auto role = instance.start(files, error);
    if (role == fv::SingleInstance::Forwarded) return 0;
    if (role == fv::SingleInstance::Failed) { qCritical() << error; return 1; }

    fv::ProjectTabs window;
    fv::ReviewExchange exchange(window.inbox());
    fv::ReviewControl control(window);
    fv::McpServer mcp(control, window.inbox());
    app.window = &window;
    app.setWindowIcon(fv::brandIcon());
    QObject::connect(&instance, &fv::SingleInstance::openRequested, &window, [&window](const QStringList &paths) {
        if (window.isMinimized()) window.setWindowState(window.windowState() & ~Qt::WindowMinimized);
        window.show();
        window.raise();
        window.activateWindow();
        if (!paths.isEmpty()) window.openPaths(paths, true);
    });
    window.show();
    window.startUpdateChecks();
    if (!files.isEmpty())
        QTimer::singleShot(0, &window, [&window, files] { window.openPaths(files, true); });
    return app.exec();
}
