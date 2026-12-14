#include "app/ProjectTabs.h"
#include "app/ReviewControl.h"
#include "app/ReviewInbox.h"
#include "app/ReviewPackage.h"
#include "app/ReviewWindow.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QSpinBox>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QWheelEvent>

#include <cstdio>
#include <stdexcept>

namespace {
void check(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

void checkTabStrip(fv::ProjectTabs &host, QTabBar &tabs) {
    auto *add = host.findChild<QToolButton *>("newProjectTab");
    auto *inbox = host.findChild<QToolButton *>("reviewInboxButton");
    check(add && inbox, "missing tab strip buttons");
    const int addLeft = add->mapTo(&host, QPoint{}).x();
    const int tabsEnd = tabs.mapTo(&host, tabs.tabRect(tabs.count() - 1).topRight()).x();
    const int inboxLeft = inbox->mapTo(&host, QPoint{}).x();
    check(addLeft >= tabsEnd && addLeft - tabsEnd <= 12 && inboxLeft > host.width() - 65,
          "plus is not adjacent to last tab or inbox is not right-aligned");
    auto *original = host.activeProject();
    QTest::mouseClick(add, Qt::LeftButton);
    QString error;
    check(host.activeProject() != original && host.closeTab(host.idFor(host.activeProject()), false, error),
          "clicking the adjacent plus did not open a fresh tab");
    QScrollArea *scroll = nullptr;
    for (auto *parent = tabs.parentWidget(); parent && !scroll; parent = parent->parentWidget())
        scroll = qobject_cast<QScrollArea *>(parent);
    check(scroll, "tab bar has no scroll viewport");
    QList<QString> extras;
    for (int i = 0; i < 12; ++i) {
        auto *extra = host.newTab(false);
        extra->renameProject(QStringLiteral("Review animation pass %1").arg(i));
        extras << host.idFor(extra);
    }
    auto *bar = scroll->horizontalScrollBar();
    check(QTest::qWaitFor([&] { return bar->maximum() > 0; }), "overflowing tabs did not become scrollable");
    bar->setValue(0);
    const auto point = tabs.tabRect(0).center();
    const auto wheel = [&](int ticks) {
        QWheelEvent event(point, tabs.mapToGlobal(point), {}, QPoint(0, ticks), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(&tabs, &event);
    };
    wheel(-120);
    check(bar->value() > 0 && host.activeProject() == original, "vertical wheel did not pan the tab strip");
    wheel(120);
    check(bar->value() == 0 && host.activeProject() == original, "reverse wheel did not return to the first tab");
    wheel(-12000);
    check(scroll->viewport()->rect().contains(add->mapTo(scroll->viewport(), add->rect().center())) &&
          inbox->mapTo(&host, QPoint{}).x() == inboxLeft, "last plus unreachable or inbox scrolled away");
    for (const auto &id : extras)
        check(host.closeTab(id, true, error), "could not clean up overflow test tabs");
}

void checkInboxUi(fv::ProjectTabs &host, const QString &video, const QString &folder) {
    auto *button = host.findChild<QToolButton *>("reviewInboxButton");
    auto *dock = host.findChild<QDockWidget *>("reviewInboxPanel");
    auto *badge = host.findChild<QLabel *>("reviewUnreadBadge");
    auto *items = host.findChild<QTreeWidget *>("reviewInboxItems");
    check(button && dock && badge && items && !dock->isVisible() && !badge->isVisible(), "initial inbox UI");
    auto *original = host.activeProject();
    original->renameProject(QStringLiteral("Work in progress"));
    const int originalCount = host.projects().size();
    fv::Scene scene;
    scene.title = QStringLiteral("Timing notes");
    scene.metadata.insert("note", "请检查 <hold> & 收尾 🐈");
    scene.clips.append(fv::ClipSettings{video});
    QString error;
    const auto path = folder + "/review.frameviewpkg";
    check(fv::saveReviewPackage(path, scene, error), "could not create UI test review package");
    QFile package(path);
    check(package.open(QIODevice::ReadOnly), "could not open test package");
    const auto bytes = package.readAll();
    auto &inbox = host.inbox();
    QSignalSpy deliveries(&inbox, &fv::ReviewInbox::reviewReceived);
    QTest::mouseClick(button, Qt::LeftButton);
    check(dock->isVisible() && button->isChecked(), "inbox button did not show the list");
    for (int i = 0; i < 2; ++i) {
        const auto title = QStringLiteral("Walk cycle %1").arg(i);
        const auto id = i == 0 ? inbox.reserve(title, bytes.size(), error, "http://127.0.0.1:45782",
                                               "45ed1411-f571-4e76-91db-c113c87cb014", 1541668123)
                               : inbox.reserve(title, bytes.size(), error);
        check(!id.isEmpty() && inbox.start(id, bytes.size(), error), "could not start inbox transfer");
        const auto partial = bytes.size() / 2;
        if (!i) {
            QTest::qWait(120); // Progress notifications are coalesced at 10 Hz.
            check(inbox.append(id, QByteArrayView(bytes).first(partial), error), "partial package rejected");
            check(items->topLevelItemCount() == 1 && items->topLevelItem(0)->text(1) ==
                  QString("%1%").arg(100 * partial / bytes.size()) && !badge->isVisible(),
                  "open review list did not show transfer percentage");
            QTest::mouseClick(button, Qt::LeftButton);
            host.showMinimized();
            check(inbox.append(id, QByteArrayView(bytes).sliced(partial), error), "remaining package rejected");
        } else {
            check(inbox.append(id, bytes, error), "second package rejected");
        }
        bool done = false, delivered = false;
        inbox.finish(id, [&](bool ok, const QString &) { delivered = ok; done = true; });
        check(QTest::qWaitFor([&] { return done; }, 10000) && delivered, "inbox delivery failed");
        check(host.isMinimized() && !dock->isVisible() && !QApplication::activeModalWidget() &&
              host.activeProject() == original && host.projects().size() == originalCount,
              "silent arrival raised a window, opened a tab, or asked for confirmation");
    }
    check(deliveries.count() == 2 && inbox.unreadCount() == 2, "completion notification should fire once per review");
    host.showNormal();
    check(QTest::qWaitFor([&] { return badge->isVisible(); }), "new reviews did not show the unread badge");
    QTest::mouseClick(button, Qt::LeftButton);
    check(items->isVisible() && items->topLevelItemCount() == 2 && inbox.unreadCount() == 2,
          "opening the list marked unopened entries as read");
    for (int i = 0; i < 2; ++i) {
        auto *row = items->topLevelItem(i);
        check(row->text(1) == QStringLiteral("未读"), "unopened row already marked read");
        auto submittedAt = QDateTime::fromString(row->toolTip(2), Qt::ISODate);
        check(submittedAt.isValid() && row->text(2) == submittedAt.toLocalTime().toString("yyyy-MM-dd HH:mm:ss"),
              "inbox did not show the local submission time and precise UTC tooltip");
        if (row->text(0) == "Walk cycle 0")
            check(submittedAt.toSecsSinceEpoch() == 1541668123, "local arrival replaced the server submission time");
        const auto project = row->data(0, Qt::UserRole + 1).toString();
        QTest::mouseClick(items->viewport(), Qt::LeftButton, Qt::NoModifier, items->visualItemRect(row).center());
        check(host.activeProject()->projectPath() == project && row->text(1) == QStringLiteral("已读") &&
              inbox.unreadCount() == 1 - i && badge->isVisible() == (i == 0),
              "opening a review did not update just that entry and its badge");
        auto *bar = host.findChild<QTabBar *>("projectTabs");
        QTextDocument tip;
        tip.setHtml(bar->tabToolTip(bar->currentIndex()));
        check(tip.toPlainText().contains(scene.note()), "received review note not visible on the tab as plain text");
    }
}

void checkNoteEditor(fv::ProjectTabs &host, QTabBar &bar, const QString &folder) {
    auto *project = host.newTab();
    const int index = bar.currentIndex();
    const QString note = QStringLiteral("抬手 <b>hold</b> & 🐈\n停两帧");
    auto edit = [&] {
        bar.customContextMenuRequested(bar.tabRect(index).center());
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        check(menu && !menu->actions().isEmpty(), "tab context menu missing");
        auto *action = menu->actions().front();
        check(action->text().contains("工程备注"), "note edit action missing");
        menu->close();
        action->trigger();
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        check(dialog, "note edit dialog missing");
        return dialog;
    };
    auto *dialog = edit();
    auto *editor = dialog->findChild<QPlainTextEdit *>("projectNoteEditor");
    auto *save = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    check(editor && save, "note editor controls missing");
    editor->setPlainText(QStringLiteral("🐈").repeated(fv::Scene::maxNoteLength / 2) + "x");
    check(!save->isEnabled(), "note editor accepted excess UTF-16 units");
    editor->setPlainText(note);
    save->click();
    QTextDocument tooltip;
    tooltip.setHtml(bar.tabToolTip(index));
    check(project->isDirty() && project->scene().note() == note && tooltip.toPlainText().contains(note),
          "saved note, dirty indicator or plain-text hover incorrect");
    QString error;
    const auto path = QDir(folder).filePath("note.frameview");
    check(project->writeProject(path, error), "could not save project note");
    fv::Scene saved;
    check(fv::loadScene(path, saved, error) && saved.note() == note, "saved project lost note");
    dialog = edit();
    editor = dialog->findChild<QPlainTextEdit *>("projectNoteEditor");
    check(editor->toPlainText() == note, "edit did not restore note");
    editor->clear();
    dialog->reject();
    check(!project->isDirty() && project->scene().note() == note, "cancel changed project note");
    dialog = edit();
    dialog->findChild<QPlainTextEdit *>("projectNoteEditor")->clear();
    dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    check(project->isDirty() && project->scene().note().isEmpty(), "saving an empty note did not clear it");
    check(host.closeTab(host.idFor(project), true, error), "could not close note test tab");
}

void checkPackageSnapshot(fv::ProjectTabs &host, const QString &video, const QString &folder) {
    auto *project = host.newTab(false);
    project->addMedia({video});
    project->renameProject("First version");
    auto *other = host.activeProject();
    const auto path = QDir(folder).filePath("first.frameviewpkg");
    QObject request;
    fv::ReviewControl control(host);
    QJsonObject reply;
    control.dispatch(request, "save_project", {{"tab_id", host.idFor(project)}, {"path", path}},
                     [&](const QJsonObject &result) { reply = result; });
    check(reply.isEmpty(), "package write blocked the interface");
    QString error;
    check(!other->writeProject(path, error), "two tabs could save to the same package concurrently");
    project->renameProject("Second version");
    check(QTest::qWaitFor([&] { return !reply.isEmpty(); }, 10000) && reply["ok"].toBool(), "package write failed");
    check(project->isDirty() && project->projectName() == "Second version" && project->projectPath() == path &&
          QFileInfo(project->suggestedProjectPath()).fileName() == "Second version.frameviewpkg",
          "in-flight edits lost their dirty state or the next suggested filename");
    QTemporaryDir directory;
    const auto scenePath = directory.filePath("review.frameview");
    QByteArray digest;
    fv::Scene snapshot;
    check(fv::extractReviewPackage(path, scenePath, digest, error) && fv::loadScene(scenePath, snapshot, error) &&
          snapshot.title == "First version" && snapshot.clips.size() == 1, "archive did not contain the requested snapshot");
    check(!other->writeProject(path, error), "a tab overwrote another open tab's package");
}

void checkNarrowInbox(fv::ProjectTabs &host) {
    auto *button = host.findChild<QToolButton *>("reviewInboxButton");
    auto *panel = host.findChild<QDockWidget *>("reviewInboxPanel");
    auto *items = host.findChild<QTreeWidget *>("reviewInboxItems");
    auto *project = host.activeProject();
    auto *sidebar = project->findChild<QWidget *>("sidebar");
    auto *toggle = project->findChild<QAbstractButton *>("toggleInspector");
    check(button && panel && items && sidebar && toggle && items->topLevelItemCount() > 0,
          "narrow inbox test requires a review and a visible project");
    if (button->isChecked()) QTest::mouseClick(button, Qt::LeftButton);
    check(QTest::qWaitFor([&] { return host.minimumWidth() < 900; }),
          "closing the wide inbox did not release the window's extra minimum width");
    host.resize(800, 600);
    QApplication::processEvents();
    const int narrowWidth = host.width(); // Some renderers clamp 800 to the workspace's minimum width.
    check(narrowWidth < 900, "could not configure a narrow review workspace");

    for (const bool showInspector : {true, false}) {
        if (toggle->isChecked() != showInspector) QTest::mouseClick(toggle, Qt::LeftButton);
        QApplication::processEvents();
        const auto pageSize = project->size();
        QTest::mouseClick(button, Qt::LeftButton);
        QApplication::processEvents();
        check(host.width() == narrowWidth && project->size() == pageSize,
              "opening the narrow inbox grew the window or displaced the playback layout");
        check(items->isVisible() && items->columnWidth(0) > 170 && button->isChecked(),
              "narrow review list did not leave a readable project title");
        const QRect panelRect(panel->mapTo(&host, QPoint{}), panel->size());
        const QRect pageRect(project->mapTo(&host, QPoint{}), pageSize);
        check(host.rect().contains(panelRect) && pageRect.intersects(panelRect),
              "narrow review list did not overlay the project inside the window");
        host.showMinimized();
        QApplication::processEvents();
        host.showNormal();
        check(QTest::qWaitFor([&] { return !host.isMinimized() && panel->isVisible() && items->isVisible(); }) &&
              button->isChecked(), "restoring the window lost the open review list");
        QTest::mouseClick(button, Qt::LeftButton);
        QApplication::processEvents();
        check(!panel->isVisible() && host.width() == narrowWidth && project->size() == pageSize &&
              sidebar->isVisible() == showInspector && toggle->isChecked() == showInspector,
              "closing the narrow inbox changed the Inspector or playback geometry");
    }
}

void checkUndoOnActiveTab(const QString &video) {
    fv::ProjectTabs host;
    host.show();
    host.activateWindow();
    check(QTest::qWaitForWindowActive(&host), "workspace is not active for annotation undo");
    const auto addDot = [&](fv::ReviewWindow *page) {
        page->addMedia({video});
        check(QTest::qWaitFor([&] { return page->presentedFrame() == 0; }), "annotation video did not load");
        auto *canvas = page->findChild<fv::VideoCanvas *>();
        const QSize image = canvas->captureFrame(false).size();
        QString error;
        check(page->addAnnotation("add_stroke_annotation",
                                  {{"frame", 0}, {"image_width", image.width()}, {"image_height", image.height()},
                                   {"points", QJsonArray{image.width() / 2, image.height() / 2}}}, error),
              "could not add annotation for shortcut test");
    };
    auto *first = host.activeProject();
    addDot(first);
    auto *second = host.newTab();
    addDot(second);
    auto *undo = second->findChild<QPushButton *>("viewportPencilUndo");
    check(undo && undo->isEnabled(), "active tab cannot undo its annotation");
    undo->setFocus();
    QTest::keySequence(undo, QKeySequence(QKeySequence::Undo));
    check(first->scene().annotations.frames.value(0).size() == 1 && !second->scene().annotations.frames.contains(0),
          "Undo shortcut did not affect only the visible project");

    auto *canvas = second->findChild<fv::VideoCanvas *>();
    canvas->setFocus();
    QTest::keyClick(canvas, Qt::Key_B);
    second->findChild<QPushButton *>("pencilText")->click();
    QTest::mouseClick(canvas, Qt::LeftButton, {}, canvas->rect().center());
    auto *editor = canvas->findChild<QWidget *>("pencilTextEditor");
    check(editor && editor->isVisible(), "active tab did not allow text editing");
    QTest::keyClicks(editor, "first draft");
    check(host.activateTab(host.idFor(first)) && !canvas->editingText() &&
              std::get<fv::PencilText>(second->scene().annotations.frames.value(0).at(0)).text == "first draft",
          "switching projects lost an inline edit");
    QTimer::singleShot(0, &host, [] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            box->reject();
    });
    check(!host.close() && host.isVisible() && host.projects().size() == 2 && second->isDirty(),
          "cancelling close lost a draft or a project");
}

void run(const QString &video) {
    fv::ProjectTabs host;
    host.resize(1200, 760);
    host.show();
    host.activateWindow();
    check(QTest::qWaitForWindowActive(&host), "workspace did not activate");
    auto &tabs = *host.findChild<QTabBar *>("projectTabs");
    auto *automatic = host.findChild<QAction *>("automaticUpdates");
    auto *manual = host.findChild<QAction *>("checkUpdates");
    check(automatic && manual && automatic->isChecked() &&
              host.findChild<QPushButton *>("updateIndicator")->isHidden(), "unexpected initial update controls");
    automatic->trigger();
    check(!QSettings().value("updates/automatic").toBool(), "automatic update preference was not saved");
    automatic->trigger();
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
    QTest::mouseDClick(&tabs, Qt::LeftButton, Qt::NoModifier, tabs.tabRect(1).center());
    auto *edit = tabs.findChild<QLineEdit *>("tabNameEditor");
    check(edit && edit->hasFocus(), "double-click did not start an inline rename");
    edit->selectAll();
    QTest::keyClicks(edit, "Walk cycle 03");
    QTest::keyClick(edit, Qt::Key_Return);
    check(second->projectName() == "Walk cycle 03" && second->isDirty() && secondCanvas->hasFocus(),
          "tab rename not committed or focus not returned to the canvas");
    auto showEditor = [&]() -> QLineEdit * {
        QTest::mouseDClick(&tabs, Qt::LeftButton, Qt::NoModifier, tabs.tabRect(1).center());
        for (auto *candidate : tabs.findChildren<QLineEdit *>("tabNameEditor"))
            if (candidate->isVisible()) return candidate;
        throw std::runtime_error("inline editor not shown");
    };
    auto *cancelled = showEditor();
    cancelled->setText("Discard this change");
    QTest::keyClick(cancelled, Qt::Key_Escape);
    check(second->projectName() == "Walk cycle 03", "Escape incorrectly committed the rename");
    check(secondCanvas->hasFocus(), "Escape failed to restore focus to the canvas");
    auto *unchanged = showEditor();
    secondCanvas->setFocus(Qt::MouseFocusReason);
    check(!unchanged->isVisible() && second->projectName() == "Walk cycle 03", "unchanged editor did not close on blur");
    check(QFileInfo(second->suggestedProjectPath()).fileName() == "Walk cycle 03.frameview",
          "default filename did not use the edited name");
    QString inSaveDialog;
    QTimer::singleShot(0, [&] {
        if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
            inSaveDialog = QFileInfo(dialog->selectedFiles().value(0)).fileName();
            dialog->reject();
        }
    });
    QTest::keySequence(secondCanvas, QKeySequence::Save);
    check(inSaveDialog == "Walk cycle 03.frameview" && second->isDirty() && second->projectPath() == path,
          "Save dialog did not propose the renamed filename or cancel changed the project");
    check(second->writeProject(path, error), "could not save renamed project");
    fv::Scene saved;
    check(fv::loadScene(path, saved, error) && saved.title == "Walk cycle 03", "tab name did not round trip");
    host.activateWindow();
    check(QTest::qWaitForWindowActive(&host), "workspace did not reactivate after the save dialog");
    secondCanvas->setFocus();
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

    auto cacheSettings = [](fv::ReviewWindow *page, bool apply) {
        auto *button = page->findChild<QPushButton *>("cacheSettings");
        check(button, "missing cache settings button");
        button->click();
        auto *dialog = page->findChild<QDialog *>("cacheSettingsDialog");
        check(dialog, "cache settings did not open");
        auto *app = dialog->findChild<QSpinBox *>("applicationCacheMiB");
        auto *project = dialog->findChild<QSpinBox *>("projectCacheMiB");
        auto *file = dialog->findChild<QSpinBox *>("fileCacheMiB");
        auto *ratio = dialog->findChild<QSpinBox *>("cacheBeforePercent");
        check(app && project && file && ratio, "missing cache limits");
        if (apply) {
            app->setValue(4096);
            project->setValue(800);
            file->setValue(400);
            ratio->setValue(40);
            dialog->accept();
        } else {
            check(app->value() == 4096 && project->value() == 800 && file->value() == 400 && ratio->value() == 40,
                  "cache settings differed between tabs");
            dialog->reject();
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    cacheSettings(second, true);
    cacheSettings(background, false);

    tabs.moveTab(2, 0);
    check(host.projects().front() == background && host.findProject(backgroundId) == background,
          "tab reorder changed stable IDs");
    check(!host.closeTab(backgroundId, false, error) && !error.isEmpty() && host.activeProject() == second,
          "noninteractive close lost unsaved changes or stole focus");
    check(host.closeTab(backgroundId, true, error), "explicitly discarded tab remained");
    check(host.activateTab(firstId) && first->currentFrame() == stoppedAt, "playhead was lost on activation");
    cacheSettings(first, false);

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
    check(QSettings().value("cache/applicationMiB").toInt() == 4096 &&
              QSettings().value("cache/fileMiB").toInt() == 400 && QSettings().value("cache/beforePercent").toInt() == 40,
          "cache settings did not persist after closing tabs");

    host.openPaths({path});
    check(host.projects().size() == 2 && host.activeProject()->projectPath() == path && first->isDirty(),
          "opening a project replaced the dirty tab");
    check(host.closeTab(host.idFor(host.activeProject()), false, error) && host.closeTab(firstId, true, error),
          "failed to close saved and discarded tabs");
    check(host.projects().size() == 1 && host.activeProject()->scene().clips.isEmpty() &&
              !host.activeProject()->isDirty() && host.idFor(host.activeProject()) != firstId,
          "last close did not leave a fresh blank project");
    QApplication::processEvents();
    checkTabStrip(host, tabs);
    checkNoteEditor(host, tabs, dir.path());
    checkInboxUi(host, video, dir.path());
    checkNarrowInbox(host);
    checkPackageSnapshot(host, video, dir.path());
    checkUndoOnActiveTab(video);
}
} // namespace

int main(int argc, char **argv) {
    fv::VideoCanvas::configureGraphics();
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QTemporaryDir settings;
    qputenv("FRAMEVIEWER_INBOX_DIR", settings.filePath("inbox").toUtf8());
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
