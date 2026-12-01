#include "app/ProjectTabs.h"
#include "app/ReviewWindow.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QFileInfo>
#include <QMessageBox>
#include <QSettings>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>

#include <cstdio>
#include <stdexcept>

namespace {
void check(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

void run(const QString &video) {
    fv::ProjectTabs host;
    host.resize(1200, 760);
    host.show();
    host.activateWindow();
    check(QTest::qWaitForWindowActive(&host), "workspace did not activate");
    auto &tabs = *host.findChild<QTabWidget *>("projectTabs");
    auto *first = host.activeProject();
    const QString firstId = host.idFor(first);
    auto *canvas = first->findChild<fv::VideoCanvas *>();
    check(canvas && !firstId.isEmpty() && host.projects().size() == 1, "initial project missing");
    first->addMedia({video});
    check(QTest::qWaitFor([&] { return first->presentedFrame() == 0; }), "initial frame unavailable");
    check(tabs.tabText(0).contains(QFileInfo(video).completeBaseName()) && host.isWindowModified(),
          "unsaved preview lacks identifying title");
    canvas->setFocus();
    QTest::keyClick(canvas, Qt::Key_V);
    check(canvas->tool() == fv::ViewportTool::Transform, "active menu shortcut did not reach the editor");
    QTest::keyClick(canvas, Qt::Key_Space);
    check(QTest::qWaitFor([&] { return first->currentFrame() > 2; }), "space did not start playback");

    QTest::keyClick(canvas, Qt::Key_T, Qt::ControlModifier);
    auto *second = host.activeProject();
    check(first != second && host.projects().size() == 2, "new tab shortcut failed");
    const int stoppedAt = first->currentFrame();
    QTest::qWait(150);
    check(first->currentFrame() == stoppedAt && !host.isWindowModified(), "inactive transport advanced");
    auto *secondCanvas = second->findChild<fv::VideoCanvas *>();
    second->addMedia({video});
    check(QTest::qWaitFor([&] { return second->presentedFrame() == 0; }), "second tab not ready");
    secondCanvas->setFocus();
    QTest::keyClick(secondCanvas, Qt::Key_B);
    check(secondCanvas->tool() == fv::ViewportTool::Pencil && canvas->tool() == fv::ViewportTool::Transform,
          "shortcut reached the wrong project");

    QTemporaryDir dir;
    QString error;
    const auto path = dir.filePath("timing.frameview");
    check(second->writeProject(path, error) && tabs.tabText(1) == "timing" && !host.isWindowModified(),
          "saving did not clear tab dirty state");
    auto *background = host.newTab(false);
    const auto backgroundId = host.idFor(background);
    background->addMedia({video});
    check(QTest::qWaitFor([&] { return background->presentedFrame() == 0; }), "background tab not ready");
    host.resize(1340, 820);
    QApplication::processEvents();
    background->prepareCaptureLayout();
    auto *hiddenCanvas = background->findChild<fv::VideoCanvas *>();
    check(hiddenCanvas && hiddenCanvas->size() == secondCanvas->size(), "background canvas has stale size");
    check(host.activeProject() == second && secondCanvas->hasFocus(), "background import stole focus");

    constexpr qint64 limit = 4ll << 30;
    auto *cache = second->findChild<QComboBox *>("cacheBudget");
    cache->setCurrentIndex(cache->findData(limit));
    check(host.cacheAllowance(second) == limit * 3 / 4 && host.cacheAllowance(first) == limit / 8 &&
              host.cacheAllowance(background) == limit / 8 &&
              background->findChild<QComboBox *>("cacheBudget")->currentData().toLongLong() == limit,
          "open projects did not share the selected cache limit");

    tabs.tabBar()->moveTab(2, 0);
    check(host.projects().front() == background && host.findProject(backgroundId) == background,
          "tab reorder changed stable IDs");
    check(!host.closeTab(backgroundId, false, error) && !error.isEmpty() && host.activeProject() == second,
          "noninteractive close lost unsaved changes or stole focus");
    check(host.closeTab(backgroundId, true, error), "explicitly discarded tab remained");
    check(host.activateTab(firstId) && first->currentFrame() == stoppedAt, "playhead was lost on activation");
    check(host.cacheAllowance(first) == limit * 3 / 4 && host.cacheAllowance(second) == limit / 4,
          "activation and closure did not reassign cache");

    // A cancelled window close keeps every document. No edits are discarded while
    // checking subsequent tabs in the native close flow.
    QTimer::singleShot(0, [] {
        if (auto *prompt = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            prompt->button(QMessageBox::Cancel)->click();
    });
    check(!host.close() && host.isVisible() && host.findProject(firstId) == first, "cancelled close lost a document");
    first->openPaths({path});
    check(host.activeProject() == second && host.projects().size() == 2, "open did not select existing project");
    secondCanvas->setFocus();
    host.activateWindow();
    check(QTest::qWaitForWindowActive(&host), "host did not reactivate after dirty prompt");
    QTest::keyClick(secondCanvas, Qt::Key_W, Qt::ControlModifier);
    check(host.activeProject() == first && host.projects().size() == 1, "close tab shortcut failed");
    check(host.cacheAllowance(first) == limit && QSettings().value("cacheGiB").toInt() == 4,
          "closing other tabs lost the full cache or modified preferences");

    host.openPaths({path});
    check(host.projects().size() == 2 && host.activeProject()->projectPath() == path && first->isDirty(),
          "opening a project replaced the dirty tab");
    check(host.closeTab(host.idFor(host.activeProject()), false, error) && host.closeTab(firstId, true, error),
          "failed to close saved and discarded tabs");
    check(host.projects().size() == 1 && host.activeProject()->scene().clips.isEmpty() &&
              !host.activeProject()->isDirty() && host.idFor(host.activeProject()) != firstId,
          "last close did not leave a fresh blank project");
}
} // namespace

int main(int argc, char **argv) {
    fv::VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QApplication::setApplicationName("ProjectTabsTest");
    QApplication::setOrganizationName("FrameViewerTests");
    if (argc != 2)
        return 2;
    try {
        run(QString::fromLocal8Bit(argv[1]));
    } catch (const std::exception &error) {
        std::fprintf(stderr, "Project tab test: %s\n", error.what());
        return 1;
    }
    return 0;
}
