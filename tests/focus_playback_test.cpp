#include "app/ReviewWindow.h"
#include "app/Theme.h"
#include "app/Timeline.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QRegion>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QWheelEvent>
#include <QWindow>
#include <stdexcept>

using namespace fv;

namespace {
void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

template<class T>
T *control(QWidget &window, const char *id) {
    auto *widget = window.findChild<T *>(id);
    check(widget, id);
    return widget;
}

void exercise(const QString &video, const QString &project) {
    // The second clip has a seven-frame overlap with the ten-second 24 fps fixture.
    Scene scene;
    scene.clips = {ClipSettings{video}, ClipSettings{video}};
    scene.clips[1].offset = 20;
    scene.clips[1].out = 6;
    scene.sound = false;
    QString error;
    check(saveScene(project, scene, error), "Could not create project");

    ReviewWindow window;
    window.resize(1120, 740);
    window.show();
    window.activateWindow();
    auto *canvas = control<VideoCanvas>(window, "videoCanvas");
    auto *timeline = control<Timeline>(window, "timeline");
    auto *first = control<QSpinBox>(window, "focusFirst");
    auto *last = control<QSpinBox>(window, "focusLast");
    auto *reset = control<QPushButton>(window, "resetFocus");
    auto *units = control<QPushButton>(window, "projectTimeUnit");
    auto *frame = control<QSpinBox>(window, "projectFrame");
    auto *fps = control<QComboBox>(window, "fps");
    auto *scope = control<QPushButton>(window, "overlapScope");
    auto load = [&] {
        check(window.openProject(project, error), "Could not reopen project");
        check(QTest::qWaitFor([&] {
            return window.presentedFrame() == 0 && window.lastFrame() == 239 &&
                   window.source(0)->info().indexComplete && window.source(1)->info().indexComplete;
        }, 10000), "Missing or incomplete test clip");
    };
    auto expect = [&](int a, int b) {
        check(timeline->focusRange() == Lane{a, b} && first->value() == a && last->value() == b,
              "Timeline and Focus fields disagree");
    };
    load();
    expect(0, 239);
    first->setValue(24);
    last->setValue(47);
    expect(24, 47);
    check(window.lastFrame() == 239 && !window.isDirty(), "Focus trimmed or modified the project");
    window.seek(30);
    timeline->setFocusRange(60, 83);
    expect(60, 83);
    check(window.currentFrame() == 30, "Moving the view scrubbed the paused playhead");
    const QPoint pos = timeline->rect().center();
    QWheelEvent pan(pos, timeline->mapToGlobal(pos), {-100, 220}, {0, 120}, Qt::NoButton, {},
                    Qt::ScrollUpdate, false);
    QApplication::sendEvent(timeline, &pan);
    check(window.currentFrame() == 30 && first->value() > 60 && last->value() - first->value() == 23,
          "Two-finger pan should move only the view when the current frame is outside Focus");
    timeline->setFocusRange(24, 47);
    units->click();
    check(first->cleanText() == "00:00:01.000" && last->cleanText() == "00:00:01.958",
          "Focus did not follow the project time unit");

    window.resize(805, 670);
    auto *footer = control<QWidget>(window, "footer");
    check(QTest::qWaitFor([&] {
        QRegion occupied;
        for (QWidget *item : QList<QWidget *>{first, last, reset}) {
            if (!footer->isAncestorOf(item) || !item->isVisibleTo(footer)) return false;
            const QRect bounds(item->mapTo(footer, QPoint()), item->size());
            if (!footer->rect().contains(bounds) || occupied.intersects(bounds)) return false;
            occupied += bounds;
        }
        return true;
    }), "Focus controls are clipped or overlapping in the narrow footer");
    auto *editor = first->findChild<QLineEdit *>();
    check(editor, "Missing Focus time editor");
    editor->setFocus();
    editor->selectAll();
    QTest::keyClicks(editor, "00:00:01.250");
    QTest::keyClick(editor, Qt::Key_Return);
    expect(30, 47);
    units->click();
    check(first->cleanText() == "30" && last->cleanText() == "47", "Frame units were not restored");
    fps->setCurrentIndex(fps->findData(48.));
    expect(60, 95);
    fps->setCurrentIndex(fps->findData(24.));
    expect(30, 47);
    reset->click();
    expect(0, 239);

    // Use the actual range selection and right-click menu, including reverse drag.
    const auto point = [&](int f) { return QPoint(qRound(35. + f * (timeline->width() - 51.) / 239.), 11); };
    QTest::mousePress(timeline, Qt::LeftButton, Qt::ShiftModifier, point(22));
    QTest::mouseRelease(timeline, Qt::LeftButton, Qt::ShiftModifier, point(18));
    const auto position = point(20);
    QContextMenuEvent context(QContextMenuEvent::Mouse, position, timeline->mapToGlobal(position));
    QApplication::sendEvent(timeline, &context);
    auto *menu = control<QMenu>(window, "timelineSpeedMenu");
    auto *focus = control<QAction>(*menu, "focusSelection");
    check(focus->isEnabled(), "No Focus action for the timeline selection");
    focus->trigger();
    menu->close();
    expect(18, 22);
    check(window.scene().playbackSpeed.ranges.isEmpty(), "Focusing a selection created a speed range");

    window.activateWindow();
    canvas->setFocus();
    check(QTest::qWaitFor([&] { return window.isActiveWindow(); }), "Inactive review window");
    auto key = [&](Qt::Key k) { QTest::keyClick(window.windowHandle(), k); };
    key(Qt::Key_Home);
    check(window.currentFrame() == 18, "Home missed the Focus start");
    key(Qt::Key_Left);
    check(window.currentFrame() == 18, "Stepped before the Focus start");
    key(Qt::Key_End);
    check(window.currentFrame() == 22, "End missed the Focus end");
    key(Qt::Key_Right);
    check(window.currentFrame() == 22, "Stepped past the Focus end");

    // Move the visible window completely past the playing loop, then keep panning.
    window.seek(20);
    window.setPlayback(1);
    for (const auto phase : {Qt::ScrollUpdate, Qt::ScrollMomentum}) {
        QWheelEvent scroll(pos, timeline->mapToGlobal(pos), {-timeline->width(), 1}, {}, Qt::NoButton,
                           {}, phase, false);
        QApplication::sendEvent(timeline, &scroll);
    }
    const int nextStart = first->value();
    check(nextStart > 22 && window.currentFrame() == 20, "Pan sought during playback");
    check(QTest::qWaitFor([&] { return window.currentFrame() == 18; }, 3000),
          "Panning replaced the active loop on a later playback tick");
    window.setPlayback(0);
    window.setPlayback(1);
    check(window.currentFrame() == nextStart, "Restarting playback did not use the panned range");
    window.setPlayback(0);
    timeline->setFocusRange(18, 22);

    // Observe the actual stepped values instead of relying on a fixed sleep or frame rate.
    scope->click();
    check(window.scene().overlapOnly, "Could not enable overlap playback");
    auto checkLoop = [&](int direction, const QList<int> &expected) {
        window.seek(21);
        QList<int> visited;
        const auto listener = QObject::connect(frame, &QSpinBox::valueChanged, &window,
                                               [&](int value) { visited.append(value); });
        window.setPlayback(direction);
        const bool cycled = QTest::qWaitFor([&] { return visited.size() >= expected.size(); }, 5000);
        window.setPlayback(0);
        QObject::disconnect(listener);
        check(cycled && visited.first(expected.size()) == expected, "Loop escaped the Focus/overlap intersection");
    };
    checkLoop(1, {22, 20, 21});
    checkLoop(-1, {20, 22, 21});
    expect(18, 22);
    load();
    expect(0, 239);
    check(!window.isDirty(), "Temporary Focus leaked into the saved project");
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    if (argc != 2) return 2;
    QTemporaryDir folder;
    if (!folder.isValid()) return 2;
    app.setOrganizationName("FrameViewerTest");
    app.setApplicationName("FocusPlayback");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, folder.path());
    applyTheme(app);
    try {
        exercise(QFileInfo(app.arguments().at(1)).absoluteFilePath(), folder.filePath("focus.frameview"));
    } catch (const std::exception &e) {
        qCritical("%s", e.what());
        return 1;
    }
    return 0;
}
