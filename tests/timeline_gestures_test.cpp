#include "app/Timeline.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QNativeGestureEvent>
#include <QSignalSpy>
#include <QTest>
#include <QWheelEvent>

#include <stdexcept>

using namespace fv;

namespace {
void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

void checkTimeline() {
    Timeline timeline;
    timeline.resize(551, 100); // Ruler spans 500 logical pixels, from x=35 to x=535.
    timeline.setExtent(-100, 300, {{-100, 300}}, 0);
    timeline.setFrame(80);
    timeline.show();
    QApplication::processEvents();
    const QPoint center(285, 12);
    QSignalSpy scrub(&timeline, &Timeline::scrubbed);
    QSignalSpy focus(&timeline, &Timeline::focusRangeChanged);
    QSignalSpy menu(&timeline, &Timeline::speedMenuRequested);

    auto drag = [&](Qt::MouseButton button, Qt::KeyboardModifiers modifier, QPoint from, QPoint to) {
        QTest::mousePress(&timeline, button, modifier, from);
        QTest::mouseMove(&timeline, to);
        QTest::mouseRelease(&timeline, button, modifier, to);
    };
    auto popup = [&](QPoint p) {
        QContextMenuEvent event(QContextMenuEvent::Mouse, p, timeline.mapToGlobal(p));
        QApplication::sendEvent(&timeline, &event);
    };
    auto wheel = [&](QPoint pixels, QPoint angles, Qt::ScrollPhase phase, Qt::KeyboardModifiers mods = {}) {
        QWheelEvent event(center, timeline.mapToGlobal(center), pixels, angles, Qt::NoButton, mods, phase, false);
        QApplication::sendEvent(&timeline, &event);
        require(event.isAccepted(), "Wheel escaped timeline");
    };
    auto gesture = [&](Qt::NativeGestureType type, double value, QPointF delta = {}) {
        QNativeGestureEvent event(type, QPointingDevice::primaryPointingDevice(), 2, center, center,
                                  timeline.mapToGlobal(center), value, delta);
        QApplication::sendEvent(&timeline, &event);
        require(event.isAccepted(), "Native gesture escaped timeline");
    };
    timeline.setFocusRange(0, 100);
    const auto start = timeline.focusRange();
    drag(Qt::MiddleButton, Qt::ShiftModifier, center, center + QPoint(100, 0));
    require(timeline.focusRange() == start, "Shift-middle should not pan the timeline");
    drag(Qt::RightButton, Qt::ShiftModifier, center, center + QPoint(180, 0));
    require(timeline.focusRange() == start, "Shift-right should not zoom the timeline");
    menu.clear();
    drag(Qt::RightButton, Qt::AltModifier, center, center + QPoint(180, 0));
    require(timeline.focusRange() == Lane{25, 75}, "RMB zoom lost its anchor");
    popup(center); // Windows sends this after the button release.
    require(menu.isEmpty(), "RMB navigation triggered speed menu");
    drag(Qt::RightButton, Qt::AltModifier, center, center - QPoint(180, 0));
    require(timeline.focusRange() == start, "RMB inverse zoom did not restore exact range");
    drag(Qt::MiddleButton, Qt::AltModifier, center, center + QPoint(100, 0));
    require(timeline.focusRange() == Lane{-20, 80}, "MMB pan changed range width");
    const auto end = focus.last();
    require(end[0].value<Lane>() == start && end[1].value<Lane>() == Lane{-20, 80} && end[2].toBool(),
            "Focus controls received the wrong pan interval");
    timeline.setFocusRange(0, 100);
    wheel({}, {}, Qt::ScrollBegin);
    wheel({0, 25}, {}, Qt::ScrollUpdate);
    wheel({-10, 32}, {}, Qt::ScrollUpdate);
    wheel({0, -5}, {}, Qt::ScrollMomentum);
    wheel({}, {}, Qt::ScrollEnd);
    wheel({0, 6}, {}, Qt::NoScrollPhase);
    wheel({}, {0, -15}, Qt::NoScrollPhase);
    wheel({}, {0, -120}, Qt::ScrollUpdate);
    wheel({}, {}, Qt::ScrollEnd);
    QPointingDevice pad("Trackpad", 121, QInputDevice::DeviceType::TouchPad,
                        QPointingDevice::PointerType::Finger, QInputDevice::Capability::Scroll, 5, 0);
    QWheelEvent padWheel(center, timeline.mapToGlobal(center), {}, {0, 120}, Qt::NoButton, {},
                         Qt::NoScrollPhase, false, Qt::MouseEventNotSynthesized, &pad);
    QApplication::sendEvent(&timeline, &padWheel);
    QWheelEvent smooth(center, timeline.mapToGlobal(center), {0, 60}, {0, 120}, Qt::NoButton, {},
                       Qt::NoScrollPhase, false, Qt::MouseEventSynthesizedBySystem);
    QApplication::sendEvent(&timeline, &smooth);
    require(scrub.isEmpty(), "Vertical or diagonal two-finger scroll moved the playhead");
    require(timeline.focusRange() == Lane{2, 102}, "Diagonal scroll did not pan by its horizontal component");
    timeline.setFocusRange(0, 100);
    wheel({}, {}, Qt::ScrollBegin);
    for (int i = 0; i < 10; ++i) wheel({-1, 0}, {}, Qt::ScrollUpdate);
    wheel({0, 1}, {}, Qt::ScrollMomentum);
    wheel({}, {}, Qt::ScrollEnd);
    require(timeline.focusRange() == Lane{2, 102}, "Subframe horizontal scroll lost its accumulated distance");
    gesture(Qt::BeginNativeGesture, 0);
    gesture(Qt::ZoomNativeGesture, 1.);
    require(timeline.focusRange() == Lane{27, 77}, "Native pinch failed to zoom around the pointer");
    gesture(Qt::ZoomNativeGesture, -.5);
    gesture(Qt::PanNativeGesture, 0., QPointF(10., 0.));
    gesture(Qt::EndNativeGesture, 0);
    require(timeline.focusRange() == Lane{0, 100}, "Pinch or native pan did not return to original view");
    wheel({}, {0, 120}, Qt::NoScrollPhase, Qt::ControlModifier);
    require(timeline.focusRange() == Lane{10, 90}, "Ctrl-wheel no longer zooms");
    require(scrub.isEmpty(), "Navigation or momentum moved the playhead");
    wheel({}, {0, 120}, Qt::NoScrollPhase);
    require(scrub.size() == 1 && scrub.takeFirst()[0].toInt() == 81, "Plain wheel failed to step one frame");
    wheel({0, -20}, {0, -120}, Qt::NoScrollPhase);
    require(scrub.size() == 1 && scrub.takeFirst()[0].toInt() == 79, "Cocoa mouse wheel failed to step back");
    timeline.setFrame(125);
    timeline.setExtent(-100, 500, {{-100, 500}}, 0);
    require(timeline.focusRange() == Lane{10, 90}, "External seek or growing media moved the focused range");
    drag(Qt::MiddleButton, Qt::AltModifier, center, center + QPoint(1200, 0));
    require(timeline.focusRange() == Lane{-100, -20}, "Pan exceeded the timeline start");
    wheel({-5000, 0}, {}, Qt::NoScrollPhase);
    require(timeline.focusRange() == Lane{420, 500}, "Pan exceeded the timeline end");

    timeline.setFocusRange(25, 75);
    drag(Qt::LeftButton, Qt::ShiftModifier, {135, 12}, center);
    popup(center);
    require(menu.size() == 1 && menu.first()[0].toInt() == 35 && menu.first()[1].toInt() == 50,
            "Shift-left or normal right-click lost speed range mapping");
    timeline.setAnnotationFrames({35, 60});
    QTest::mouseClick(&timeline, Qt::LeftButton, {}, {137, timeline.height() - 29});
    require(scrub.takeLast()[0].toInt() == 35, "Annotation marker used unfocused time");
    QTest::mouseDClick(&timeline, Qt::LeftButton, {}, center);
    require(timeline.focusRange() == Lane{-100, 500}, "Left double click did not reset focus");

    timeline.setExtent(-100000000, 1000000000, {{-100000000, 1000000000}}, 0);
    timeline.setFrame(1000000000);
    timeline.setFocusRange(-100, -100);
    timeline.setPlaybackRange(true, -100, -100);
    require(!timeline.grab().isNull(), "Single-frame focus failed to draw on a long timeline");
    QTest::mouseClick(&timeline, Qt::LeftButton, {}, {533, 14});
    require(scrub.takeLast()[0].toInt() == -100, "Single-frame focus escaped its bounds");
    gesture(Qt::ZoomNativeGesture, -.75);
    require(timeline.focusRange().last - timeline.focusRange().first == 3, "Could not zoom out of a single frame");
    timeline.resetView();
    timeline.setExtent(0, 0, {{0, 0}}, 0);
    require(timeline.focusRange() == Lane{0, 0}, "Reset to a still image showed a phantom frame");
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    try {
        checkTimeline();
        return 0;
    } catch (const std::exception &failure) {
        qCritical("%s", failure.what());
        return 1;
    }
}
