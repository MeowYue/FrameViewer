#include "app/ReviewWindow.h"
#include "app/Theme.h"
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QLabel>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <cstdio>

using namespace fv;

int main(int argc, char **argv) {
    VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    applyTheme(app);
    if (app.arguments().size() != 2) return 1;
    QTemporaryDir settingsDir;
    app.setOrganizationName("FrameViewerTests");
    app.setApplicationName("AboutTest");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    ReviewWindow window;
    window.show();
    auto *action = window.findChild<QAction *>("aboutFrameViewer");
    if (!action || action->menuRole() != QAction::AboutRole) return 1;
    action->trigger();
    auto *dialog = window.findChild<QDialog *>("aboutDialog");
    if (!dialog || !dialog->isVisible()) return 1;
    auto *adapters = dialog->findChild<QLabel *>("aboutAdapters");
    auto *renderer = dialog->findChild<QLabel *>("aboutCanvas");
    auto *driver = dialog->findChild<QLabel *>("aboutDriver");
    auto *decoder = dialog->findChild<QLabel *>("aboutDecoder");
    auto *canvas = window.findChild<VideoCanvas *>("videoCanvas");
    if (!canvas || !adapters || adapters->text().isEmpty() || !renderer || !driver ||
        !decoder || !decoder->text().contains("CPU")) return 1;
    action->trigger();
    if (window.findChildren<QDialog *>("aboutDialog").size() != 1) return 1;
    window.openPaths({app.arguments().at(1)});
    if (!QTest::qWaitFor([&] { return window.source(0)->info().ready && window.presentedFrame() == 0 &&
                                      canvas->graphicsInfo().backend != GraphicsBackend::Pending; }, 20000))
        return 1;
    const auto info = canvas->graphicsInfo();
    if (info.backend == GraphicsBackend::OpenGL) {
        if (info.renderer.isEmpty() || !renderer->text().contains(info.renderer) || !driver->isVisible()) return 1;
    } else if (!renderer->text().contains("软件渲染") || driver->isVisible()) {
        return 1;
    }
    std::printf("Adapters: %s\nCanvas: %s\n", qUtf8Printable(adapters->text()), qUtf8Printable(renderer->text()));
    dialog->close();
    return 0;
}
