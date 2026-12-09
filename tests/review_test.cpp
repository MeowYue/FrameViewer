#include "app/Diagnostics.h"
#include "app/ReviewWindow.h"
#include "app/Theme.h"
#include "app/Timeline.h"

#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHelpEvent>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QMimeData>
#include <QOpenGLWidget>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QToolTip>
#include <QWheelEvent>
#include <QWindow>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

using namespace fv;

namespace {

void require(bool condition, const QString &message) {
    if (!condition) throw std::runtime_error(message.toStdString());
}

template<typename Predicate>
void waitFor(Predicate done, const QString &operation, int timeoutMs = 15000) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        QApplication::processEvents();
        if (done()) return;
        require(timer.elapsed() < timeoutMs, "Timed out: " + operation);
        QThread::msleep(1);
    }
}

template<typename Widget>
Widget *control(ReviewWindow &window, const QString &name) {
    auto *widget = window.findChild<Widget *>(name);
    require(widget, "Missing control: " + name);
    return widget;
}

void awaitMedia(ReviewWindow &window, int count) {
    waitFor([&] {
        for (int i = 0; i < count; ++i) {
            const auto *source = window.source(i);
            if (!source) return false;
            const auto info = source->info();
            require(info.error.isEmpty(), info.error);
            if (!info.ready) return false;
        }
        return true;
    }, "indexing input files", 90000);
}

struct FrameTimes {
    double commitMs;
    double drawMs;
};

class Monitor final : public QObject {
public:
    explicit Monitor(ReviewWindow &window) : window_(window), canvas_(control<VideoCanvas>(window, "videoCanvas")) {
        gpu_ = canvas_->findChild<QOpenGLWidget *>();
        if (gpu_)
            connect(gpu_, &QOpenGLWidget::frameSwapped, this, [this] {
                const int f = window_.presentedFrame();
                if (f != lastSwap_) ++distinctSwaps_;
                lastSwap_ = f;
                ++swaps_;
            });
        std::printf("Renderer: %s, canvas %d x %d logical pixels, DPR %.2f\n",
                    gpu_ ? "OpenGL" : "raster", canvas_->width(), canvas_->height(), canvas_->devicePixelRatioF());
    }

    FrameTimes seek(int target) {
        QApplication::processEvents();
        const int previous = window_.presentedFrame(), before = swaps_;
        QElapsedTimer timer;
        timer.start();
        window_.seek(target);
        waitFor([&] { return window_.presentedFrame() == target; }, QString("presenting %1").arg(target));
        double commit = timer.nsecsElapsed() / 1e6;
        if (gpu_ && previous != target)
            waitFor([&] { return swaps_ > before && lastSwap_ == target; },
                    QString("window swap at frame %1").arg(target));
        else if (!gpu_)
            canvas_->repaint();
        return {commit, timer.nsecsElapsed() / 1e6};
    }

    void awaitDraw(int target) {
        if (gpu_) waitFor([&] { return lastSwap_ == target; }, "final playback swap");
    }
    int distinctSwaps() const { return distinctSwaps_; }
    bool gpu() const { return gpu_ != nullptr; }
    QSize size() const { return canvas_->size(); }
    QImage capture() const { return gpu_ ? gpu_->grabFramebuffer() : canvas_->grab().toImage(); }

private:
    ReviewWindow &window_;
    VideoCanvas *canvas_;
    QOpenGLWidget *gpu_ = nullptr;
    int swaps_ = 0, lastSwap_ = -2, distinctSwaps_ = 0;
};

void setProjectRate(ReviewWindow &window, double rate) {
    auto *selector = control<QComboBox>(window, "fps");
    const int option = selector->findData(rate);
    require(option >= 0, "Missing fps option");
    selector->setCurrentIndex(option);
    require(window.scene().fps == rate, "Project fps did not update");
}

// Compare luma in the rendered cells against the actual decoded Y planes at the
// expected source ordinals. Positions are computed separately from the renderer.
double bilinearLuma(const VideoFrame &f, double x, double y) {
    x = std::clamp(x, 0.0, double(f.width - 1));
    y = std::clamp(y, 0.0, double(f.height - 1));
    const int x0 = int(x), y0 = int(y);
    const int x1 = std::min(x0 + 1, f.width - 1), y1 = std::min(y0 + 1, f.height - 1);
    const auto *top = f.data[0] + y0 * f.stride[0], *bottom = f.data[0] + y1 * f.stride[0];
    const double tx = x - x0, ty = y - y0;
    return (top[x0] * (1 - tx) + top[x1] * tx) * (1 - ty) +
           (bottom[x0] * (1 - tx) + bottom[x1] * tx) * ty;
}

void verifyTiles(ReviewWindow &window, Monitor &monitor, int projectFrame, const std::vector<int> &ordinals,
                 double zoom = 0, const QPointF &pan = {}) {
    monitor.seek(projectFrame);
    const QImage output = monitor.capture();
    require(!output.isNull(), "Unable to read the displayed canvas");
    const int count = int(ordinals.size()), rows = count / 2;
    const auto viewport = monitor.size();
    const double scaleX = double(output.width()) / viewport.width();
    const double scaleY = double(output.height()) / viewport.height();
    const double cellWidth = (viewport.width() - 1.) / 2.;
    const double cellHeight = (viewport.height() - rows + 1.) / rows;
    for (int i = 0; i < count; ++i) {
        const auto f = window.source(i)->image(ordinals[i]);
        require(bool(f), QString("Expected frame %1 of clip %2 is missing").arg(ordinals[i]).arg(i));
        require(f->layout == PixelLayout::Yuv420p || f->layout == PixelLayout::Nv12, "Expected a YUV sample");
        const auto &crop = window.scene().clips[i].crop;
        const int width = f->width - crop.left() - crop.right();
        const int height = f->height - crop.top() - crop.bottom();
        const double fit = zoom > 0 ? zoom / scaleX : std::min(cellWidth / width, cellHeight / height);
        const QRectF cell((i % 2) * (cellWidth + 1.), (i / 2) * (cellHeight + 1.), cellWidth, cellHeight);
        auto x0 = cell.center().x() - width * fit / 2. + pan.x();
        auto y0 = cell.center().y() - height * fit / 2. + pan.y();
        if (zoom > 0) {
            x0 = std::round(x0 * scaleX) / scaleX;
            y0 = std::round(y0 * scaleY) / scaleY;
        }
        const auto visible = cell.adjusted(0, 32, 0, 0).intersected(QRectF(x0, y0, width * fit, height * fit));
        require(!visible.isEmpty(), "The fixture does not intersect the test viewport");
        const double kr = f->matrix == YuvMatrix::Bt601 ? .299 : .2126;
        const double kb = f->matrix == YuvMatrix::Bt601 ? .114 : .0722;
        double error = 0;
        int samples = 0;
        for (int gy = 4; gy < 31; ++gy) for (int gx = 2; gx < 60; ++gx) {
            const int x = int((visible.left() + (gx + .5) / 64 * visible.width()) * scaleX);
            const int y = int((visible.top() + (gy + .5) / 32 * visible.height()) * scaleY);
            const QColor c = output.pixelColor(x, y);
            const double actual = kr * c.red() + (1 - kr - kb) * c.green() + kb * c.blue();
            double expected = bilinearLuma(*f, crop.left() + ((x + .5) / scaleX - x0) / fit - .5,
                                           crop.top() + ((y + .5) / scaleY - y0) / fit - .5);
            if (!f->fullRange) expected = (expected - 16) * 255.0 / 219;
            error += std::abs(actual - std::clamp(expected, 0.0, 255.0));
            ++samples;
        }
        // QPainter minification averages a wider footprint than GL bilinear filtering.
        const double tolerance = monitor.gpu() || fit * scaleX >= 1.0 ? 3.0 : 5.0;
        require(error / samples < tolerance, QString("Rendered tile %1 differs from source frame %2 at project %3, zoom %4, pan %5/%6: mean luma error %7")
                .arg(i).arg(ordinals[i]).arg(projectFrame).arg(zoom).arg(pan.x()).arg(pan.y()).arg(error / samples));
    }
}

double percentile(std::vector<double> values, double fraction) {
    std::sort(values.begin(), values.end());
    return values[size_t(std::ceil(fraction * values.size())) - 1];
}

void benchmarkSeeks(ReviewWindow &window, Monitor &monitor, int count) {
    const std::array targets = {2, 8, 30, 39, 54, 71, 43, 12, 3, 56, 64, 22, 15, 28, 67, 41};
    for (auto target : targets) monitor.seek(target);
    std::vector<double> commit, draw;
    for (int pass = 0; pass < 2; ++pass) {
        for (int n = 0; n < int(targets.size()); ++n) {
            int target = targets[(n + pass * 5) % targets.size()];
            for (int track = 0; track < count; ++track) {
                const auto *src = window.source(track);
                int ordinal = src->frameAtTime(target / window.scene().fps);
                require(bool(src->image(ordinal)), "Cache miss in measured hot seek set");
            }
            const auto result = monitor.seek(target);
            commit.push_back(result.commitMs);
            draw.push_back(result.drawMs);
        }
    }
    std::printf("%d-source hot mixed-direction seeks, n=%zu: commit median/p95 %.2f/%.2f ms; %s median/p95 %.2f/%.2f ms\n",
                count, draw.size(), percentile(commit, .5), percentile(commit,.95),
                monitor.gpu() ? "window swap" : "raster repaint", percentile(draw,.5), percentile(draw,.95));
}

void benchmarkPlayback(ReviewWindow &window, Monitor &monitor, int count, int rate, int direction) {
    setProjectRate(window, rate);
    const int start = direction > 0 ? 4 : rate + 5;
    monitor.seek(start);
    int previous = start, presented = 0;
    const int firstSwap = monitor.distinctSwaps();
    QElapsedTimer t; t.start();
    window.setPlayback(direction);
    waitFor([&] {
        const int now = window.presentedFrame();
        if (now != previous) {
            require((now - previous) * direction > 0, "Playback reversed direction unexpectedly");
            ++presented;
            previous = now;
        }
        return (now - start) * direction >= rate;
    }, "one second of playback", 25000);
    const double elapsed = t.nsecsElapsed() / 1e9;
    window.setPlayback(0);
    monitor.awaitDraw(previous);
    const double swapElapsed = t.nsecsElapsed() / 1e9;
    std::printf("%d-source %d fps %s: %d project frames in %.3f s, %.2f observed presented fps",
                count, rate, direction > 0 ? "forward" : "reverse",
                std::abs(previous - start), elapsed, presented / elapsed);
    if (monitor.gpu()) std::printf(", %.2f distinct swapped fps", (monitor.distinctSwaps() - firstSwap) / swapElapsed);
    std::puts("");
}

void checkPlaybackAfterTimerDelay(ReviewWindow &window, Monitor &monitor, int direction) {
    constexpr int rate = 24;
    constexpr int start = 20;
    setProjectRate(window, rate);
    monitor.seek(start + direction * 2);
    monitor.seek(start);
    window.setPlayback(direction);

    // Resume the event loop late in the interval before the second frame is due.
    QThread::msleep(70);
    const int first = start + direction;
    waitFor([&] { return window.presentedFrame() == first; }, "presenting the delayed playback frame");
    QElapsedTimer hold;
    hold.start();
    waitFor([&] { return window.presentedFrame() != first; }, "presenting the frame after the delay");
    const double elapsedMs = hold.nsecsElapsed() / 1.e6;
    window.setPlayback(0);
    require(window.presentedFrame() == start + direction * 2, "Playback skipped a frame after a timer delay");
    require(elapsedMs >= 500. / rate, QString("Playback held a late frame for only %1 ms").arg(elapsedMs));
}

void checkPlaybackSpeedClock(const Scene &project, const QString &directory, int lastFrame) {
    Scene scene = project;
    scene.playbackSpeed = {.5, {{5, 12, 8.}, {13, 15, .1}, {16, 23, 8.}}};
    const auto path = QDir(directory).filePath("playback-speed.frameview");
    QString error;
    ReviewWindow window;
    require(saveScene(path, scene, error) && window.openProject(path, error), error);
    window.resize(900, 600);
    window.show();
    awaitMedia(window, scene.clips.size());
    waitFor([&] { return window.lastFrame() == lastFrame; }, "indexing the reopened timeline extent");
    Monitor monitor(window);
    auto *global = control<QComboBox>(window, "globalPlaybackSpeed");
    const int initial = global->findData(.5);
    const int fast = global->findData(8.);
    require(initial >= 0 && fast >= 0 && window.scene().playbackSpeed == scene.playbackSpeed,
            "Playback speed controls or speed regions failed to load");
    for (int frame : {9, 13, 14, 15, 19})
        monitor.seek(frame);

    for (int direction : {1, -1}) {
        global->setCurrentIndex(initial);
        const int start = direction == 1 ? 9 : 19;
        const int boundary = direction == 1 ? 13 : 15;
        monitor.seek(start);
        window.setPlayback(direction);
        QThread::msleep(130); // More than four 4x frames, less than one 0.05x frame.
        waitFor([&] { return window.presentedFrame() != start; }, "fast section advancement");
        require(window.presentedFrame() == boundary, "Late fast playback skipped the first slow frame");
        QThread::msleep(90);
        QApplication::processEvents();
        require(window.presentedFrame() == boundary, "Slow frame did not hold on screen");
        global->setCurrentIndex(fast);
        require(window.currentFrame() == boundary && window.isDirty()
                    && std::abs(window.scene().playbackSpeed.effectiveAt(boundary) - .8) < 1.e-9,
                "Changing the global speed altered the playhead or failed to multiply the local rate");
        waitFor([&] { return window.presentedFrame() != boundary; }, "live playback speed change", 400);
        require(window.presentedFrame() == boundary + direction, "Live speed change lost playback direction");
        window.setPlayback(0);
    }
}

void selectMode(ReviewWindow &window, CompareMode mode, const QString &label) {
    const auto buttons = window.findChildren<QPushButton *>();
    const auto it = std::find_if(buttons.begin(), buttons.end(), [&](auto *b) {
        return b->property("role").toString() == "mode" && b->text() == label;
    });
    require(it != buttons.end(), "Missing comparison button");
    (*it)->click();
    require(window.scene().mode == int(mode) && control<VideoCanvas>(window, "videoCanvas")->mode() == mode,
            "Comparison mode did not reach the canvas");
}

void canvasMouse(VideoCanvas &canvas, QEvent::Type type, QPointF position, Qt::MouseButton button,
                 Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QMouseEvent event(type, position, QPointF(canvas.mapToGlobal(position.toPoint())),
                      button, buttons, modifiers);
    QApplication::sendEvent(&canvas, &event);
}

void leftDrag(VideoCanvas &canvas, QPointF from, QPointF to, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    canvasMouse(canvas, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton, modifiers);
    canvasMouse(canvas, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton, modifiers);
    canvasMouse(canvas, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton, modifiers);
}

void dragNumber(QAbstractSpinBox *spin, QPoint delta) {
    auto *editor = spin->findChild<QLineEdit *>();
    require(editor, "Numeric control has no text field");
    const auto from = editor->rect().center();
    auto send = [&](QEvent::Type type, QPoint position, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, QPointF(position), QPointF(editor->mapToGlobal(position)), button, buttons, {});
        QApplication::sendEvent(editor, &event);
    };
    send(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseMove, from + delta, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, from + delta, Qt::LeftButton, Qt::NoButton);
}

void checkInspectorNumbers(ReviewWindow &window) {
    auto *in = control<QSpinBox>(window, "clipIn");
    auto *out = control<QSpinBox>(window, "clipOut");
    const int originalOut = out->value();
    dragNumber(in, {0, -18});
    dragNumber(out, {0, 12});
    require(window.scene().clips[0].in == 3 && window.scene().clips[0].out == originalOut - 2,
            "Vertical numeric dragging did not edit both trim points");
    dragNumber(in, {25, -1});
    require(in->value() == 3, "Horizontal text selection altered the number");
    in->setValue(0);
    out->setValue(originalOut);

    auto *x = control<QDoubleSpinBox>(window, "transformX");
    auto *y = control<QDoubleSpinBox>(window, "transformY");
    auto *rotation = control<QDoubleSpinBox>(window, "transformRotation");
    auto *scale = control<QDoubleSpinBox>(window, "transformScale");
    require(x->isVisible() && control<QPushButton>(window, "scrubTool")->isChecked(),
            "Inspector Transform fields should be available with the scrub tool");
    x->setValue(12.5);
    y->setValue(-7.75);
    rotation->setValue(-45.5);
    dragNumber(scale, {0, -30});
    const auto &t = window.scene().clips[0].transform;
    require(t.translation == QPointF(.125, -.0775) && t.rotation == -45.5 && t.scale == 1.05,
            "Numeric transform fields did not update the selected clip");
    auto *list = control<QListWidget>(window, "sources");
    list->setCurrentRow(1);
    require(x->value() == 0. && y->value() == 0. && rotation->value() == 0. && scale->value() == 100.,
            "Inspector showed another clip's transform");
    list->setCurrentRow(0);
    require(x->value() == 12.5 && y->value() == -7.75 && scale->value() == 105.,
            "Reselecting the clip lost its numeric transform");
    control<QPushButton>(window, "resetTransform")->click();
    require(t == ClipTransform{} && x->value() == 0. && rotation->value() == 0. && scale->value() == 100.,
            "Reset did not update the clip and its transform fields together");
}

void checkViewportScrub(ReviewWindow &window) {
    auto *canvas = control<VideoCanvas>(window, "videoCanvas");
    auto *offset = control<QSpinBox>(window, "clipOffset");
    const int oldOffset = offset->value();
    const int originalLast = window.lastFrame();
    const QPointF start = canvas->rect().center();
    for (const int extension : {0, 20000}) {
        offset->setValue(oldOffset + extension);
        require(window.lastFrame() >= originalLast + extension - 1, "Fixture failed to extend the timeline");
        window.seek(22);
        canvasMouse(*canvas, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        const std::pair<int, int> steps[] = {{7,22}, {8,23}, {41,27}, {-7,22}, {-17,20}, {0,22}};
        for (const auto &[dx, expected] : steps) {
            canvasMouse(*canvas, QEvent::MouseMove, start + QPointF(dx, 27), Qt::NoButton, Qt::LeftButton);
            require(window.currentFrame() == expected,
                    QString("Scrub at %1 DIP on %2-frame timeline reached %3, expected %4")
                        .arg(dx).arg(window.lastFrame() + 1).arg(window.currentFrame()).arg(expected));
        }
        canvasMouse(*canvas, QEvent::MouseButtonRelease, start, Qt::LeftButton, Qt::NoButton);
    }
    offset->setValue(oldOffset);
    window.seek(0);
    canvasMouse(*canvas, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    canvasMouse(*canvas, QEvent::MouseMove, start - QPointF(40, 0), Qt::NoButton, Qt::LeftButton);
    require(window.currentFrame() == 0, "Scrubbing escaped the start of the timeline");
    canvasMouse(*canvas, QEvent::MouseButtonRelease, start + QPointF(16, 0), Qt::LeftButton, Qt::NoButton);
    require(window.currentFrame() == 2, "Scrub failed to recover from the lower bound at the final cursor position");

    window.seek(20);
    window.setPlayback(1);
    waitFor([&] { return window.presentedFrame() >= 22; }, "playing before the viewport drag");
    const int anchor = window.currentFrame();
    canvasMouse(*canvas, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    for (int offset : {1, 8, 17}) {
        canvasMouse(*canvas, QEvent::MouseMove, start + QPointF(offset * 8, 0), Qt::NoButton, Qt::LeftButton);
        require(window.currentFrame() == anchor + offset, "Fast dragging lost its playback handoff position");
    }
    canvasMouse(*canvas, QEvent::MouseButtonRelease, start + QPointF(160, 0), Qt::LeftButton, Qt::NoButton);
    const int target = anchor + 20;
    waitFor([&] { return window.presentedFrame() == target; }, "showing the final frame of the fast drag");
    QTest::qWait(75);
    require(window.currentFrame() == target && window.presentedFrame() == target,
            "Playback moved the playhead after the viewport drag");
}

void checkProjectTime(ReviewWindow &window) {
    auto *units = control<QPushButton>(window, "projectTimeUnit");
    auto *frame = control<QSpinBox>(window, "projectFrame");
    auto *input = frame->findChild<QLineEdit *>();
    auto *global = control<QComboBox>(window, "globalPlaybackSpeed");
    const int playhead = window.currentFrame();
    window.seek(120);
    units->click();
    require(frame->text() == "00:00:05.000" && frame->value() == 120, "Time mode did not preserve the frame");
    require(control<QLabel>(window, "projectRange")->text() == "/  00:00:09.958", "End label did not switch units");
    global->setCurrentIndex(global->findData(2.));
    require(frame->text() == "00:00:05.000", "Global speed altered project time");
    global->setCurrentIndex(global->findData(1.));
    setProjectRate(window, 30000. / 1001.);
    window.seek(30);
    require(frame->text() == "00:00:01.001", "Fractional frame rate did not yield project time");
    input->setFocus();
    input->selectAll();
    QTest::keyClicks(input, "00:00:0");
    auto *scope = control<QPushButton>(window, "overlapScope");
    scope->click();
    scope->click();
    require(input->text() == "00:00:0", "A timeline refresh replaced an unfinished timestamp");
    QTest::keyClicks(input, "2.002");
    QTest::keyClick(input, Qt::Key_Return);
    require(window.currentFrame() == 60, "Entering a timestamp did not seek to its nearest frame");
    frame->stepUp();
    require(window.currentFrame() == 61 && frame->text() == "00:00:02.035",
            "The time editor no longer steps by a single frame");
    units->click();
    require(frame->text() == "61", "Switching back to frames changed the playhead");
    setProjectRate(window, 24.);
    window.seek(playhead);
}

void checkReadyTrack() {
    Timeline timeline;
    timeline.resize(551, 90);
    timeline.setExtent(0, 100, {{0,100}, {0,100}}, 0);
    timeline.setReadyRanges({{{0,4}, {8,12}}, {{5,7}}});
    auto at = [](const QImage &image, int frame, int lane) {
        return image.pixelColor(qRound((35 + 5 * frame) * image.devicePixelRatio()),
                                qRound((33 + lane * 14) * image.devicePixelRatio()));
    };
    auto image = timeline.grab().toImage();
    const QColor ready = at(image, 2, 0);
    require(at(image, 6, 0) != ready && at(image, 10, 0) == ready
            && at(image, 6, 1) == ready && at(image, 10, 1) != ready,
            "Ready strips did not distinguish disjoint ranges and tracks");
    timeline.setReadyRanges({{{8,12}}, {}});
    image = timeline.grab().toImage();
    require(at(image, 2, 0) != ready && at(image, 10, 0) == ready && at(image, 6, 1) != ready,
            "Evicted ranges remained visible on the timeline");
    QWheelEvent wheel(QPointF(285, 12), QPointF(285, 12), {}, QPoint(0,120),
                      Qt::NoButton, Qt::ControlModifier, Qt::ScrollUpdate, false);
    QApplication::sendEvent(&timeline, &wheel);
    int scrub = -1;
    QObject::connect(&timeline, &Timeline::scrubbed, &timeline, [&](int value) { scrub = value; });
    QTest::mouseClick(&timeline, Qt::LeftButton, {}, {285, 12});
    const int center = scrub;
    timeline.setExtent(0, 200, {{0,200}, {0,200}}, 0);
    QTest::mouseClick(&timeline, Qt::LeftButton, {}, {285, 12});
    require(center == 50 && scrub == center, "Growing media extent reset the user's zoom");
    timeline.resetView();
    QTest::mouseClick(&timeline, Qt::LeftButton, {}, {285, 12});
    require(scrub == 100, "New project did not reset the timeline zoom");
}

void checkRangeSpeedUi(ReviewWindow &window) {
    auto *timeline = control<Timeline>(window, "timeline");
    auto *global = control<QComboBox>(window, "globalPlaybackSpeed");
    auto *counter = control<QSpinBox>(window, "projectFrame");
    const int playhead = window.currentFrame(), last = window.lastFrame();
    require(last > 40 && window.scene().timelineStart == 0, "Unexpected speed test timeline");
    // This fixture is zoomed to its full length, with frame centers at both ruler ends.
    auto point = [&](int frame, bool lane) {
        const int origin = counter->minimum();
        return QPoint(qRound(35. + (frame - origin) * (timeline->width() - 51.) / (window.lastFrame() - origin)),
                      lane ? timeline->height() - 10 : 12);
    };
    auto select = [&](int from, int to, bool lane) {
        const auto modifier = lane ? Qt::NoModifier : Qt::ShiftModifier;
        QTest::mousePress(timeline, Qt::LeftButton, modifier, point(from, lane));
        QTest::mouseMove(timeline, point(to, lane));
        QTest::mouseRelease(timeline, Qt::LeftButton, modifier, point(to, lane));
    };
    auto context = [&](int frame) {
        const auto position = point(frame, true);
        QContextMenuEvent event(QContextMenuEvent::Mouse, position, timeline->mapToGlobal(position));
        QApplication::sendEvent(timeline, &event);
        const auto menus = window.findChildren<QMenu *>("timelineSpeedMenu");
        require(!menus.isEmpty() && menus.back()->isVisible(), "Timeline did not open its speed menu");
        return menus.back();
    };
    auto setRate = [&](QMenu *menu, double rate) {
        auto actions = menu->findChildren<QAction *>("setRangeSpeed");
        const auto it = std::find_if(actions.cbegin(), actions.cend(),
                                     [rate](QAction *action) { return action->data().toDouble() == rate; });
        require(it != actions.cend(), "Missing speed action for selected project frames");
        (*it)->trigger();
        menu->close();
    };
    auto sampleColor = [&](int frame) {
        const auto image = timeline->grab().toImage();
        return image.pixelColor(qRound(point(frame, true).x() * image.devicePixelRatio()),
                                qRound((timeline->height() - 18) * image.devicePixelRatio()));
    };
    const auto &speed = window.scene().playbackSpeed;
    const int customRow = global->count() - 1;
    global->setCurrentIndex(customRow);
    global->activated(customRow);
    auto *dialog = control<QInputDialog>(window, "customPlaybackSpeedDialog");
    dialog->setDoubleValue(1.125);
    dialog->accept();
    require(speed.global == 1.125 && global->currentData().toDouble() == 1.125,
            "Custom global playback rate did not reach both scene and selector");

    select(20, 10, true);
    setRate(context(13), .5);
    require(speed.ranges == QVector<SpeedRange>{{10,20,.5}} && speed.effectiveAt(20) == .5625,
            "Reverse speed-lane drag did not create the inclusive range");
    const auto slowColor = sampleColor(12);
    setRate(context(14), .25);
    require(speed.ranges == QVector<SpeedRange>{{10,20,.25}} && sampleColor(12) != slowColor,
            "Editing an existing range did not update its rate and intensity");
    select(20, 30, false);
    auto *conflict = context(24);
    require(conflict->findChildren<QAction *>("setRangeSpeed").isEmpty() && speed.ranges.size() == 1,
            "A selection sharing an endpoint allowed a second rate");
    conflict->close();
    select(21, 30, false);
    setRate(context(24), 2.);
    require(speed.ranges == QVector<SpeedRange>{{10,20,.25}, {21,30,2.}} &&
            sampleColor(12) != sampleColor(23) && window.lastFrame() == last && window.currentFrame() == playhead,
            "Adjacent speed ranges changed frame geometry, playhead, or color encoding");
    QTest::mouseClick(timeline, Qt::LeftButton, Qt::NoModifier, point(16, false));
    require(window.currentFrame() == 16, "Ruler scrubbing changed under the local speed strip");

    auto *editing = context(12);
    auto *remove = editing->findChild<QAction *>("removeRangeSpeed");
    require(remove, "Existing range missing its removal action");
    remove->trigger();
    editing->close();
    setRate(context(21), 1.);
    auto *offsetMode = control<QComboBox>(window, "offsetMode");
    auto *offset = control<QSpinBox>(window, "clipOffset");
    const int oldMode = offsetMode->currentIndex();
    offsetMode->setCurrentIndex(1);
    const int oldOffset = offset->value();
    offset->setValue(-10);
    require(counter->minimum() == -10, "Expected negative timeline origin");
    select(-4, -4, true);
    setRate(context(-4), 1.5);
    require(speed.ranges == QVector<SpeedRange>{{-4,-4,1.5}}, "Single negative-frame rate was lost");
    setRate(context(-4), 1.);
    offset->setValue(oldOffset);
    offsetMode->setCurrentIndex(oldMode);
    global->setCurrentIndex(global->findData(1.));
    require(speed == PlaybackSpeed{}, "Resetting rates left a review speed override");
    window.seek(playhead);

    const auto fullSize = window.size();
    auto *transport = control<QWidget>(window, "transport");
    auto *inspector = control<QPushButton>(window, "toggleInspector");
    auto *fps = control<QComboBox>(window, "fps");
    auto checkLayout = [&](bool wrapped) {
        waitFor([&] {
            if ((fps->y() > global->geometry().bottom()) != wrapped)
                return false;
            QRegion occupied;
            for (auto *child : transport->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
                if (!transport->rect().contains(child->geometry()) || occupied.intersects(child->geometry()))
                    return false;
                occupied += child->geometry();
            }
            return true;
        }, "fitting speed and playback controls into the transport", 2500);
    };
    window.resize(805, fullSize.height());
    checkLayout(true);
    global->setStyleSheet("font-size: 19px");
    checkLayout(true);
    inspector->click();
    checkLayout(false);
    inspector->click();
    checkLayout(true);
    global->setStyleSheet({});
    window.resize(fullSize);
    checkLayout(false);
}

void checkViewportTransform(ReviewWindow &window) {
    window.raise();
    window.activateWindow();
    QApplication::setActiveWindow(&window);
    auto *list = control<QListWidget>(window, "sources");
    auto *canvas = control<VideoCanvas>(window, "videoCanvas");
    list->setFocus();
    QTest::keyClick(window.windowHandle(), Qt::Key_V);
    require(control<QPushButton>(window, "transformTool")->isChecked(), "V did not activate the transform tool");
    selectMode(window, CompareMode::Tiles, "并排");
    const int frame = window.currentFrame();
    waitFor([&] { return window.presentedFrame() == frame; }, "showing four tiles for viewport selection");
    const QPointF tileCenter(canvas->width() * .75, canvas->height() * .75);
    const QPointF delta(-24, 12), moved = tileCenter + delta;
    leftDrag(*canvas, tileCenter, moved);
    require(window.scene().primary == 3 && list->currentRow() == 3, "Tile selection missed bottom right clip");
    QTest::keyClick(canvas, Qt::Key_R);
    leftDrag(*canvas, moved, moved - QPointF(160, 0));
    QTest::keyClick(canvas, Qt::Key_E);
    leftDrag(*canvas, moved, moved + QPointF(31, 0));
    QTest::keyClick(canvas, Qt::Key_W);
    const auto &transform = window.scene().clips[3].transform;
    require(control<QDoubleSpinBox>(window, "transformRotation")->value() == 31. &&
            control<QDoubleSpinBox>(window, "transformScale")->value() == 50. &&
            std::abs(control<QDoubleSpinBox>(window, "transformX")->value() - transform.translation.x() * 100.) <= .0051,
            "Viewport transform did not synchronize the Inspector fields");
    require(std::abs(transform.translation.x() * canvas->width() - delta.x()) < 1e-6 &&
            std::abs(transform.translation.y() * canvas->height() - delta.y()) < 1e-6 &&
            std::abs(transform.scale - .5) < 1e-6 && std::abs(transform.rotation - 31) < 1e-6,
            QString("Independent drag, scale or rotation failed: x=%1 y=%2 scale=%3 angle=%4")
                .arg(transform.translation.x()).arg(transform.translation.y()).arg(transform.scale).arg(transform.rotation));
    require(window.currentFrame() == frame, "Transform gestures scrubbed the timeline");
    for (int i = 0; i < 3; ++i) {
        const auto &other = window.scene().clips[i].transform;
        require(other.translation.isNull() && other.scale == 1 && other.rotation == 0,
                "Transforming the selected clip modified another clip");
    }
    list->setCurrentRow(1);
    selectMode(window, CompareMode::Wipe, "擦除");
    waitFor([&] { return window.presentedFrame() == frame; }, "showing both wipe sources for selection");
    const auto primary = window.scene().primary, reference = window.scene().reference;
    const QPointF right(canvas->width() * .7, canvas->height() * .5);
    leftDrag(*canvas, right, right);
    require(list->currentRow() == reference && window.scene().primary == primary && window.scene().reference == reference,
            "Picking the right-hand wipe layer changed the compared pair");
    const int leftCrop = window.scene().clips[reference].crop.left();
    auto *crop = control<QSpinBox>(window, "crop0");
    crop->setValue(leftCrop + 1);
    require(window.scene().clips[reference].crop.left() == leftCrop + 1,
            "Inspector crop did not edit the selected wipe layer");
    crop->setValue(leftCrop);
    list->setFocus();
    QTest::keyClick(window.windowHandle(), Qt::Key_A);
    require(control<QPushButton>(window, "scrubTool")->isChecked(), "A did not restore the scrub tool");
    leftDrag(*canvas, right, right + QPointF(8, 0));
    require(window.currentFrame() == frame + 1, "Scrub in wipe mode could not advance a frame away from the divider");
    window.seek(frame);
    list->setCurrentRow(1);
}

QDialog *openRateDialog(ReviewWindow &window) {
    auto *selector = control<QComboBox>(window, "fps");
    const int index = selector->count() - 1;
    require(!selector->itemData(index).isValid(), "Missing custom rate option");
    selector->setCurrentIndex(index);
    selector->activated(index);
    for (auto *dialog : window.findChildren<QDialog *>())
        if (dialog->isVisible() && dialog->findChild<QLineEdit *>("customFpsInput"))
            return dialog;
    throw std::runtime_error("Custom rate dialog did not open");
}

void enterProjectRate(ReviewWindow &window, const QString &inputText) {
    auto *dialog = openRateDialog(window);
    dialog->findChild<QLineEdit *>("customFpsInput")->setText(inputText);
    auto *ok = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
    require(ok->isEnabled(), "Custom project rate rejected: " + inputText);
    ok->click();
}

void checkCustomRates() {
    ReviewWindow window;
    window.show();
    auto *dialog = openRateDialog(window);
    auto *input = dialog->findChild<QLineEdit *>("customFpsInput");
    auto *buttons = dialog->findChild<QDialogButtonBox *>();
    for (const auto *invalid : {"", "1/0", "-10", "24/1/1", "1001", "words"}) {
        input->setText(invalid);
        require(!buttons->button(QDialogButtonBox::Ok)->isEnabled(), "Accepted invalid project rate");
    }
    buttons->button(QDialogButtonBox::Cancel)->click();
    require(window.scene().fps == 24., "Cancelling a custom rate changed the project");
    for (const auto &[entry, expected] : std::initializer_list<std::pair<const char *, double>>{
             {"58.73", 58.73}, {"29.97", 29.97}, {"30000/1001", 30000./1001}, {"1/2", .5},
             {"24.00000001", 24.00000001}}) {
        enterProjectRate(window, entry);
        require(window.scene().fps == expected &&
                control<QComboBox>(window, "fps")->currentData().toDouble() == expected,
                QString("Selected project rate lost precision: ") + entry);
    }
    require(control<QComboBox>(window, "fps")->currentText() == "24.00000001 fps",
            "Different custom and preset rates have indistinguishable labels");
}

void checkTransformedPixels() {
    // Four horizontal color bands. Cropping to the middle half leaves red
    // above blue; a clockwise quarter turn should show blue left of red.
    auto makeSource = [](std::array<Qt::GlobalColor, 4> bands, int index) {
        auto image = std::make_shared<QImage>(32, 32, QImage::Format_RGBA8888);
        for (int y = 0; y < image->height(); ++y)
            for (int x = 0; x < image->width(); ++x) image->setPixelColor(x, y, bands[y / 8]);
        auto frame = std::make_shared<VideoFrame>();
        frame->width = image->width();
        frame->height = image->height();
        frame->data[0] = image->constBits();
        frame->stride[0] = int(image->bytesPerLine());
        frame->storage = image;
        CanvasSource source;
        source.frame = frame;
        source.projectIndex = index;
        return source;
    };
    auto background = makeSource({Qt::green, Qt::green, Qt::green, Qt::green}, 0);
    auto foreground = makeSource({Qt::yellow, Qt::red, Qt::blue, Qt::cyan}, 1);
    foreground.crop = {0., .25, 1., .5};
    VideoCanvas canvas;
    canvas.resize(400, 300);
    canvas.setMode(CompareMode::Tiles);
    canvas.setSources({background, foreground});
    canvas.show();
    QApplication::processEvents();
    // Update placement while keeping the same decoded frame and the same
    // crop. This also checks the paused-frame invalidation path.
    foreground.transform.translation = {-.5, 0.};
    foreground.transform.rotation = 90;
    foreground.transform.scale = .5;
    canvas.setSources({background, foreground});
    auto *gpu = canvas.findChild<QOpenGLWidget *>();
    const QImage output = gpu ? gpu->grabFramebuffer() : canvas.grab().toImage();
    require(!output.isNull(), "Cannot capture transformed tiles");
    auto checkColor = [&](int x, int y, Qt::GlobalColor expected) {
        const auto actual = output.pixelColor(x * output.width() / canvas.width(), y * output.height() / canvas.height());
        require(actual.rgb() == QColor(expected).rgb(),
                QString("Transformed pixel at %1,%2 was %3, expected %4")
                    .arg(x).arg(y).arg(actual.name(), QColor(expected).name()));
    };
    checkColor(90, 150, Qt::blue);
    checkColor(110, 150, Qt::red);
    checkColor(138, 150, Qt::green);
    checkColor(100, 210, Qt::green);

    // In Single the uncropped square fits at (50,0) to (350,300).
    foreground.crop = {0, 0, 1, 1};
    foreground.transform = {};
    canvas.setMode(CompareMode::Single);
    canvas.setSources({foreground});
    canvas.setTool(ViewportTool::Transform);
    canvas.setSelectedSource(1);
    ClipTransform edited;
    QObject::connect(&canvas, &VideoCanvas::sourceTransformChanged, &canvas,
                     [&](int index, const ClipTransform &value) {
        require(index == 1, "A transform handle targeted a different source");
        edited = value;
        canvas.setSourceTransform(index, value);
    });
    canvas.setTransformMode(TransformMode::Scale);
    leftDrag(canvas, {254, 150}, {227, 150});
    require(std::abs(edited.scale - .5) < .005 && edited.translation.isNull() && edited.rotation == 0,
            "R radial drag should halve size around the pivot");
    canvas.setTransformMode(TransformMode::Rotate);
    leftDrag(canvas, {238, 150}, {200, 188});
    require(std::abs(edited.rotation - 90) < .01 && std::abs(edited.scale - .5) < .005,
            "E ring drag did not rotate the image around its center");

    auto clean = [&] {
        canvas.setTool(ViewportTool::Scrub);
        const auto shot = canvas.captureFrame(false);
        canvas.setTool(ViewportTool::Transform);
        return shot;
    };
    const auto beforePivot = clean();
    canvas.togglePivotEdit();
    const QPointF pivot(227, 138);
    leftDrag(canvas, {200, 150}, pivot);
    const QPointF ringPoint(27, 27);
    leftDrag(canvas, pivot + ringPoint, pivot + QPointF(-27, 27));
    canvas.togglePivotEdit();
    require(!canvas.pivotEditing() && std::abs(edited.pivotAngle - 90) < .001 &&
            QLineF(edited.pivot, QPointF(-12./150., -27./150.)).length() < 1.e-6,
            "D did not move and orient a pivot on a rotated and scaled image");
    require(beforePivot == clean(), "Editing the pivot changed actual video pixels");
    canvas.setTransformMode(TransformMode::Move);
    leftDrag(canvas, pivot - QPointF(32, 0), pivot - QPointF(52, -16));
    require(std::abs(edited.translation.x() * canvas.width() + 20.) < .001 &&
            std::abs(edited.translation.y()) < 1.e-8, "W axis constraint ignored the edited pivot orientation");
    const auto relocated = pivot - QPointF(20, 0);
    // Color bands run vertically after the quarter turn. The boundary 10.5 px
    // right of the relocated pivot must move to 21 px right at double scale.
    canvas.setTransformMode(TransformMode::Scale);
    leftDrag(canvas, relocated - QPointF(54, 0), relocated - QPointF(108, 0));
    require(std::abs(edited.scale - 1.) < .001, "Scaling about the edited pivot failed");
    const auto afterScale = clean();
    auto pixel = [&](int x, int y) {
        return afterScale.pixelColor(x * afterScale.width() / canvas.width(), y * afterScale.height() / canvas.height()).rgb();
    };
    require(pixel(int(relocated.x()) + 12, int(relocated.y())) == QColor(Qt::red).rgb() &&
            pixel(int(relocated.x()) + 27, int(relocated.y())) == QColor(Qt::yellow).rgb(),
            "Scaled image did not keep the edited pivot stationary");

    Scene saved, reopened;
    QTemporaryDir temp;
    saved.clips.push_back(ClipSettings{});
    saved.clips.back().path = temp.filePath("source.png");
    saved.clips.back().transform = edited;
    QString error;
    auto project = temp.filePath("pivot.frameview");
    require(saveScene(project, saved, error) && loadScene(project, reopened, error) &&
            reopened.clips[0].transform == edited, "Project round-trip lost the pivot position or orientation");

    QFile file(project);
    require(file.open(QIODevice::ReadOnly), "Could not read test project");
    const auto original = QJsonDocument::fromJson(file.readAll()).object();
    for (const auto key : {"pivot", "pivotAnchor"}) {
        auto doc = original;
        auto clips = doc["clips"].toArray();
        auto clip = clips[0].toObject();
        auto placement = clip["transform"].toObject();
        placement.insert(key, QJsonArray{0., 1.e300});
        clip.insert("transform", placement);
        clips.replace(0, clip); doc.insert("clips", clips);
        require(!readSceneDocument(doc, project, reopened, error), "Extreme project pivot reached renderer geometry");
    }

    canvas.setMode(CompareMode::Tiles);
    foreground.transform = {};
    canvas.setSources({background, foreground});
    canvas.setSelectedSource(0);
    canvas.togglePivotEdit();
    int writes = 0;
    QObject::connect(&canvas, &VideoCanvas::sourceTransformChanged, [&](int, const ClipTransform &) { ++writes; });
    leftDrag(canvas, {300, 145}, {320, 160});
    require(!canvas.pivotEditing() && writes == 0, "Selecting a second clip during pivot edit moved it or its pivot");

}

void checkTooltip(ReviewWindow &window) {
    window.show();
    QApplication::processEvents();
    auto *button = control<QPushButton>(window, "transformTool");
    const QPoint pos = button->rect().center();
    QHelpEvent hover(QEvent::ToolTip, pos, button->mapToGlobal(pos));
    QApplication::sendEvent(button, &hover);
    waitFor([] { return QToolTip::isVisible(); }, "opening the hover tooltip");
    require(QToolTip::text() == button->toolTip(), "Tooltip text did not match the hovered tool");
    for (auto *widget : QApplication::topLevelWidgets()) {
        if (widget->windowType() != Qt::ToolTip || !widget->isVisible()) continue;
        const QImage image = widget->grab().toImage().convertToFormat(QImage::Format_RGB32);
        const int margin = qCeil(3 * widget->devicePixelRatioF());
        int bright = 0, dark = 0;
        for (int y = margin; y < image.height() - margin; ++y) {
            const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
            for (int x = margin; x < image.width() - margin; ++x) {
                const int luma = qGray(row[x]);
                bright += luma >= 170;
                dark += luma < 90;
            }
        }
        require(dark > 40 && bright > dark, "Tooltip did not paint dark text on its light background");
        return;
    }
    require(false, "Tooltip surface was missing");
}

void checkInspectorToggle(ReviewWindow &window) {
    auto *toggle = control<QPushButton>(window, "toggleInspector");
    auto *side = control<QWidget>(window, "sidebar");
    auto *canvas = control<VideoCanvas>(window, "videoCanvas");
    const int original = canvas->width(), frame = window.currentFrame();
    toggle->click();
    waitFor([&] { return !side->isVisible() && canvas->width() > original; }, "collapsing the Inspector");
    require(toggle->isVisible(), "Inspector toggle disappeared with the panel");
    toggle->click();
    waitFor([&] { return side->isVisible() && canvas->width() == original; }, "restoring the Inspector");
    require(window.currentFrame() == frame, "Inspector toggle moved the playhead");
}

void inspectZoom(ReviewWindow &window, Monitor &monitor) {
    auto *canvas = control<VideoCanvas>(window, "videoCanvas");
    const std::vector<int> ordinals{28,50,20,20};
    auto *zoom = control<QComboBox>(window, "zoom");
    for (double scale : {.5, 1., 2.}) {
        zoom->setCurrentIndex(zoom->findData(scale));
        require(canvas->zoom() == scale, "Zoom selector did not update the canvas");
        verifyTiles(window, monitor, 20, ordinals, scale);
    }
    zoom->setCurrentIndex(zoom->findData(1.));
    auto drag = [&](Qt::MouseButton button, Qt::KeyboardModifiers modifiers, QPoint delta) {
        const QPointF start(canvas->rect().center());
        canvasMouse(*canvas, QEvent::MouseButtonPress, start, button, button, modifiers);
        canvasMouse(*canvas, QEvent::MouseMove, start + delta, Qt::NoButton, button, modifiers);
        canvasMouse(*canvas, QEvent::MouseButtonRelease, start + delta, button, Qt::NoButton, modifiers);
    };
    drag(Qt::MiddleButton, Qt::NoModifier, {45,-26});
    verifyTiles(window, monitor, 20, ordinals, 1, {45,-26});
    drag(Qt::LeftButton, Qt::AltModifier, {-12,15});
    verifyTiles(window, monitor, 20, ordinals, 1, {33,-11});
    canvasMouse(*canvas, QEvent::MouseButtonDblClick, canvas->rect().center(), Qt::LeftButton, Qt::LeftButton);
    require(canvas->zoom() == 0 && zoom->currentData().toDouble() == 0, "Double click did not reset inspection zoom");
    verifyTiles(window, monitor, 20, ordinals);
    canvas->setFocus();
    QApplication::processEvents();
    QTest::keyPress(canvas, Qt::Key_Space);
    require(canvas->panKeyDown(), "Holding Space did not enable the hand tool");
    drag(Qt::LeftButton, Qt::NoModifier, {24, 16});
    QTest::keyRelease(canvas, Qt::Key_Space);
    require(!canvas->panKeyDown() && window.currentFrame() == 20, "Space-drag interfered with scrubbing");
    verifyTiles(window, monitor, 20, ordinals, 0., {24,16});
    canvasMouse(*canvas, QEvent::MouseButtonDblClick, canvas->rect().center(), Qt::LeftButton, Qt::LeftButton);
    verifyTiles(window, monitor, 20, ordinals);
    QTest::keyClick(canvas, Qt::Key_Space);
    waitFor([&] { return window.currentFrame() > 20; }, "tapping Space for playback");
    QTest::keyClick(canvas, Qt::Key_Space);
    monitor.seek(20);
}

int selectedSourceOrdinal(ReviewWindow &window) {
    for (const auto *label : window.findChildren<QLabel *>()) {
        const auto text = label->text().simplified();
        if (text.startsWith("当前素材帧 ")) return text.section(' ', -1).toInt();
    }
    return -1;
}

bool hasStatus(ReviewWindow &window, const QString &text) {
    for (const auto *label : window.findChildren<QLabel *>())
        if (label->text() == text) return true;
    return false;
}

void checkIntervalsAndShortcuts(ReviewWindow &window) {
    auto *list = control<QListWidget>(window, "sources");
    list->setCurrentRow(0);
    selectMode(window, CompareMode::Tiles, "并排");
    auto *offset = control<QSpinBox>(window, "clipOffset");
    control<QComboBox>(window, "offsetMode")->setCurrentIndex(1);
    const int originalOffset = offset->value();
    window.raise();
    window.activateWindow();
    // Qt's synthetic key events stay inside this process. Select the test
    // window explicitly even when another macOS app owns the menu bar.
    QApplication::setActiveWindow(&window);
    offset->setFocus();
    offset->selectAll();
    QTest::keyClicks(offset, "1234");
    require(offset->text() == "1234" && window.scene().mode == int(CompareMode::Tiles),
            "View shortcuts consumed digits inside an active spin box");
    QTest::keyClick(offset, Qt::Key_Return);
    require(window.scene().clips[0].offset == 1234, "The typed offset was not committed");
    offset->setValue(originalOffset);
    list->setFocus();

    Monitor monitor(window);
    checkInspectorToggle(window);
    monitor.seek(46);
    QTest::keyClick(window.windowHandle(), Qt::Key_I);
    require(window.scene().clips[0].in == 55 && window.scene().clips[0].offset == 46,
            QString("I shortcut did not trim: in=%1 offset=%2 primary=%3 source=%4 focusWidget=%5 active=%6")
                .arg(window.scene().clips[0].in).arg(window.scene().clips[0].offset).arg(window.scene().primary)
                .arg(selectedSourceOrdinal(window)).arg(QApplication::focusWidget() ? QApplication::focusWidget()->objectName() : "-")
                .arg(window.isActiveWindow()));
    monitor.seek(48);
    QTest::keyClick(window.windowHandle(), Qt::Key_O);
    require(window.scene().clips[0].out == 57, "O shortcut failed to set the inclusive out point");
    auto *scope = control<QPushButton>(window, "overlapScope");
    scope->click();
    require(window.scene().overlapOnly, "Overlap range control did not toggle");
    QPushButton *loop = nullptr;
    for (auto *b : window.findChildren<QPushButton *>())
        if (b->accessibleName() == "循环播放") loop = b;
    require(loop, "Missing loop control");
    if (!loop->isChecked()) loop->click();
    monitor.seek(29);
    window.setPlayback(1);
    require(window.currentFrame() == 46, "Overlap playback did not start at the intersection");
    bool sawLast = false;
    waitFor([&] {
        const int f = window.currentFrame();
        require(f >= 46 && f <= 48, "Loop playback escaped its inclusive intersection");
        sawLast |= f == 48;
        return sawLast && f == 46;
    }, "looping across the overlap end");
    window.setPlayback(0);
    loop->click();
    monitor.seek(47);
    window.setPlayback(1);
    waitFor([&] { return window.presentedFrame() == 48 && hasStatus(window, "已暂停"); },
            "stopping at inclusive overlap end");
    offset->setValue(1000);
    const int before = window.currentFrame();
    window.setPlayback(1);
    require(window.currentFrame() == before && hasStatus(window, "当前素材没有公共播放区间"),
            "Empty overlap did not leave the transport stopped");
}

void checkRelativeOffset(ReviewWindow &window, const QString &projectPath) {
    auto *position = control<QSpinBox>(window, "clipOffset");
    auto *mode = control<QComboBox>(window, "offsetMode");
    mode->setCurrentIndex(1);
    position->setValue(-10);
    mode->setCurrentIndex(0);
    require(position->value() == 0, "Earliest negative clip must start at relative zero");
    position->setValue(6);
    require(position->value() == 6 && window.scene().clips[0].offset == -4 &&
            window.scene().timelineStart == -10, "Moving the earliest clip shifted its timeline origin");
    window.seek(-9);
    auto *units = control<QPushButton>(window, "projectTimeUnit");
    units->click();
    const auto time = control<QSpinBox>(window, "projectFrame")->text();
    require(time.startsWith("-00:00:") && !time.endsWith(".000"), "Negative frames lost their signed project time");
    units->click();
    waitFor([&] { return window.presentedFrame() == -9; }, "presenting a held frame on a negative timeline");
    const auto before = window.scene().clips[0];
    auto *list = control<QListWidget>(window, "sources");
    list->setFocus();
    QTest::keyClick(window.windowHandle(), Qt::Key_I);
    QTest::keyClick(window.windowHandle(), Qt::Key_O);
    const auto &after = window.scene().clips[0];
    require(after.in == before.in && after.out == before.out && after.offset == before.offset,
            "A held frame was treated as a playing frame during trim");
    QString error;
    Scene reopened;
    require(window.writeProject(projectPath, error) && loadScene(projectPath, reopened, error), error);
    require(reopened.timelineStart == -10 && reopened.clips[0].offset == -4,
            "A saved project lost its lead-in before the earliest clip");
    setProjectRate(window, window.scene().fps * 2);
    require(window.scene().timelineStart == -20 && position->value() == 12,
            "Frame-rate change did not preserve the duration of the lead-in");
}

void checkTimelinePrecision(ReviewWindow &window, const QString &path, const QString &sourcePath) {
    Scene scene;
    scene.fps = 1.;
    scene.frame = 49999999;
    ClipSettings clip;
    clip.path = sourcePath;
    clip.offset = scene.frame;
    clip.phaseSeconds = 2. / 60.;
    scene.clips.append(clip);
    QString error;
    require(saveScene(path, scene, error) && window.openProject(path, error), error);
    waitFor([&] { return window.presentedFrame() == scene.frame; }, "showing the distant source anchor");
    require(selectedSourceOrdinal(window) == 2, "Invalid 60 fps source anchor");
    enterProjectRate(window, "2");
    require(window.scene().fps == 2. && window.currentFrame() == 2 * scene.frame &&
            window.scene().clips[0].offset == 2 * scene.frame && selectedSourceOrdinal(window) == 2,
            "Rate change lost the source anchor on a long timeline");
    enterProjectRate(window, "3");
    require(window.scene().fps == 2. && window.currentFrame() == 2 * scene.frame &&
            window.scene().clips[0].offset == 2 * scene.frame && selectedSourceOrdinal(window) == 2 &&
            control<QComboBox>(window, "fps")->currentData().toDouble() == 2.,
            "An unrepresentable rate change altered the existing project");

    // The first 60 frames occupy [0, 1). A tick five nanoseconds before the cut is still visible.
    scene.frame = 0;
    scene.clips[0].offset = 0;
    scene.clips[0].phaseSeconds = 0.;
    scene.clips[0].out = 59;
    require(saveScene(path, scene, error) && window.openProject(path, error), error);
    waitFor([&] { return window.presentedFrame() == 0; }, "loading the one-second source trim");
    require(window.lastFrame() == 0, "The exact exclusive out-point was included");
    enterProjectRate(window, "1.000000005");
    require(window.lastFrame() == 1, "The final tick just inside the trimmed source interval was excluded");
}

void checkInvalidInput(ReviewWindow &window, QTemporaryDir &temp) {
    const auto before = window.scene();
    const auto *first = window.source(0);
    const auto badProject = temp.filePath("invalid.frameview");
    QFile file(badProject);
    require(file.open(QIODevice::WriteOnly) && file.write("invalid") == 7, "Could not write invalid fixture");
    file.close();
    QString error;
    require(!window.openProject(badProject, error) && !error.isEmpty(), "Invalid project was accepted");
    require(window.source(0) == first && window.scene().frame == before.frame &&
            window.scene().clips.size() == before.clips.size() &&
            window.scene().clips[0].offset == before.clips[0].offset, "Invalid project replaced the open scene");
    const QString missing = temp.filePath("missing.mp4");
    window.addMedia({missing, badProject});
    waitFor([&] {
        return !window.source(4)->info().error.isEmpty() && !window.source(5)->info().error.isEmpty();
    }, "reporting missing and unreadable media");
    require(window.source(0) == first && first->info().ready, "Broken media interrupted valid source tracks");
}

void dropVideoFiles(ReviewWindow &window, QWidget *viewport, const QStringList &paths,
                    Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QList<QUrl> urls;
    for (const auto &path : paths) urls.append(QUrl::fromLocalFile(path));
    QMimeData files;
    files.setUrls(urls);
    // Start at the native window, so Qt must resolve the drop site beneath the cursor.
    const auto point = viewport->mapTo(&window, viewport->rect().center());
    const auto actions = Qt::CopyAction | Qt::MoveAction;
    QDragEnterEvent enter(point, actions, &files, Qt::LeftButton, modifiers);
    QGuiApplication::sendEvent(window.windowHandle(), &enter);
    require(enter.isAccepted() && enter.dropAction() == Qt::CopyAction, "Viewport rejected the file drag");
    QDragMoveEvent move(point, actions, &files, Qt::LeftButton, modifiers);
    QGuiApplication::sendEvent(window.windowHandle(), &move);
    require(move.isAccepted() && move.dropAction() == Qt::CopyAction, "Viewport lost the active file drag");
    QDropEvent drop(point, actions, &files, Qt::LeftButton, modifiers);
    QGuiApplication::sendEvent(window.windowHandle(), &drop);
    require(drop.isAccepted() && drop.dropAction() == Qt::CopyAction, "Viewport did not import a copy");
}

void review(ReviewWindow &window, const QString &mediaDirectory) {
    QDir media(mediaDirectory);
    QStringList paths;
    for (const auto &filename : {"frame24.mp4", "frame60.mp4", "reference24.mp4",
                                 "long24.mp4"}) {
        const auto path = media.absoluteFilePath(filename);
        require(QFileInfo(path).isFile(), "Missing sample: " + path);
        paths.append(path);
    }
    QTemporaryDir temp;
    require(temp.isValid(), "Could not create temporary project directory");
    window.resize(1240, 760);
    window.show();
    QElapsedTimer open; open.start();
    dropVideoFiles(window, control<QWidget>(window, "empty"), {paths[0]});
    require(window.scene().clips.size() == 1 && window.scene().clips[0].path == paths[0],
            "Dropping a video onto the empty viewport did not open it immediately");
    auto *canvas = control<VideoCanvas>(window, "videoCanvas");
    const auto *first = window.source(0);
    window.setMode(CompareMode::Single);
    dropVideoFiles(window, canvas, {paths[1]}, Qt::ControlModifier);
    require(window.source(0) == first && window.scene().clips.size() == 2 &&
            window.scene().clips[1].path == paths[1] && window.scene().primary == 1,
            "Single view did not show the newly dropped video alongside the preserved project sources");
    control<QListWidget>(window, "sources")->setCurrentRow(0);
    awaitMedia(window, 2);
    waitFor([&] { return window.presentedFrame() == 0; }, "first frame");
    std::printf("Two-source open to first committed frame: %.1f ms\n", open.nsecsElapsed()/1e6);
    Monitor monitor(window);
    selectMode(window, CompareMode::Tiles, "并排");
    setProjectRate(window, 24);
    checkProjectTime(window);
    checkInspectorNumbers(window);
    checkViewportScrub(window);
    checkRangeSpeedUi(window);
    require(window.source(0)->info().frameCount == 240 && window.source(1)->info().frameCount == 600,
            "Unexpected 24/60 fps sample frame counts");
    auto *start = control<QSpinBox>(window, "clipOffset");
    auto *inPoint = control<QSpinBox>(window, "clipIn");
    require(control<QComboBox>(window, "offsetMode")->currentIndex() == 0, "Expected a timeline-relative offset");
    inPoint->setValue(5);
    start->setValue(12);
    verifyTiles(window, monitor, 0, {5, 0});
    verifyTiles(window, monitor, 11, {5, 27});
    verifyTiles(window, monitor, 12, {5, 30});
    verifyTiles(window, monitor, 13, {6, 32});
    start->setValue(0);
    inPoint->setValue(0);
    verifyTiles(window, monitor, 17, {17, 42});
    verifyTiles(window, monitor, 42, {42, 105});
    checkPlaybackAfterTimerDelay(window, monitor, 1);
    checkPlaybackAfterTimerDelay(window, monitor, -1);
    checkPlaybackSpeedClock(window.scene(), temp.path(), window.lastFrame());
    benchmarkSeeks(window, monitor, 2);
    benchmarkPlayback(window, monitor, 2, 24, 1);
    benchmarkPlayback(window, monitor, 2, 60, 1);
    benchmarkPlayback(window, monitor, 2, 24, -1);
    setProjectRate(window, 24);

    window.setMode(CompareMode::Wipe);
    const auto pair = window.scene();
    dropVideoFiles(window, canvas, paths.mid(2));
    require(window.scene().clips.size() == 4 && window.scene().clips[2].path == paths[2] &&
            window.scene().clips[3].path == paths[3] && window.source(0) == first &&
            window.scene().mode == pair.mode && window.scene().primary == pair.primary &&
            window.scene().reference == pair.reference && window.currentFrame() == pair.frame,
            "A multi-file viewport drop changed the comparison or the playhead");
    awaitMedia(window, 4);
    require(window.source(2)->info().frameCount == 120 && window.source(3)->info().frameCount == 480,
            "Unexpected reference clip frame counts");
    selectMode(window, CompareMode::Tiles, "并排");
    verifyTiles(window, monitor, 59, {59,147,59,59});
    verifyTiles(window, monitor, 7, {7,17,7,7});
    benchmarkSeeks(window, monitor, 4);
    benchmarkPlayback(window, monitor, 4, 24, 1);
    benchmarkPlayback(window, monitor, 4, 60, 1);
    setProjectRate(window, 24);

    auto *list = control<QListWidget>(window, "sources");
    list->setCurrentRow(0);
    control<QSpinBox>(window, "clipIn")->setValue(5);
    control<QSpinBox>(window, "clipOut")->setValue(69);
    control<QComboBox>(window, "offsetMode")->setCurrentIndex(1);
    control<QSpinBox>(window, "clipOffset")->setValue(-3);
    control<QSpinBox>(window, "crop0")->setValue(150);
    control<QSpinBox>(window, "crop1")->setValue(24);
    control<QSpinBox>(window, "crop2")->setValue(180);
    control<QSpinBox>(window, "crop3")->setValue(12);
    verifyTiles(window, monitor, 20, {28,50,20,20});
    inspectZoom(window, monitor);
    control<QSpinBox>(window, "anchorFrame")->setValue(29);
    control<QPushButton>(window, "alignFrame")->click();
    require(window.scene().clips[0].offset == -4, "Align to playhead produced the wrong offset");
    verifyTiles(window, monitor, 21, {30,52,21,21});
    list->setCurrentRow(1);
    monitor.seek(40);
    control<QSpinBox>(window, "anchorFrame")->setValue(1);
    control<QPushButton>(window, "alignFrame")->click();
    verifyTiles(window, monitor, 40, {49,1,40,40});
    require(selectedSourceOrdinal(window) == 1, "60 fps source anchor missed frame 1 on a 24 fps timeline");
    checkViewportTransform(window);
    selectMode(window, CompareMode::Single, "单画面");
    selectMode(window, CompareMode::Wipe, "擦除");
    selectMode(window, CompareMode::Overlay, "叠化");
    control<QSlider>(window, "")->setValue(37);
    const QString path = temp.filePath("对比.frameview");
    QString error;
    require(window.writeProject(path, error), error);
    const Scene saved = window.scene();
    ReviewWindow reopened;
    reopened.resize(window.size());
    reopened.show();
    require(reopened.openProject(path, error), error);
    awaitMedia(reopened, 4);
    waitFor([&] { return reopened.presentedFrame() == saved.frame; }, "project reopen");
    const auto &restored = reopened.scene();
    require(restored.clips.size() == 4 && restored.clips[0].path == paths[0] &&
            restored.clips[0].in == 5 && restored.clips[0].out == 69 && restored.clips[0].offset == -4 &&
            restored.clips[0].crop == QMargins(150,24,180,12) && restored.frame == saved.frame &&
            restored.fps == saved.fps && restored.mode == int(CompareMode::Overlay) &&
            std::abs(restored.mix - .37) < 1e-8, "Project round-trip lost review settings");
    require(restored.primary == 1 && selectedSourceOrdinal(reopened) == 1,
            "Project reopen lost the sub-frame alignment of the 60 fps source");
    require(restored.clips[3].transform == saved.clips[3].transform,
            "Project round-trip changed the translated, scaled and rotated tile");
    Scene legacy;
    require(loadScene(media.filePath("compare.frameview"), legacy, error), error);
    require(legacy.clips.size() == 2 && legacy.clips[0].transform == ClipTransform{} &&
            legacy.clips[1].transform == ClipTransform{}, "Legacy project must preserve default layout");
    const auto screenshot = qEnvironmentVariable("FRAMEVIEWER_TEST_SCREENSHOT");
    if (!screenshot.isEmpty()) {
        selectMode(reopened, CompareMode::Tiles, "并排");
        Monitor capture(reopened);
        capture.seek(52);
        require(reopened.grab().save(screenshot), "Could not write requested screenshot");
    }
    selectMode(reopened, CompareMode::Tiles, "并排");
    control<QPushButton>(reopened, "transformTool")->click();
    control<QListWidget>(reopened, "sources")->setCurrentRow(3);
    control<QPushButton>(reopened, "resetTransform")->click();
    require(reopened.scene().clips[3].transform == ClipTransform{} &&
            reopened.scene().clips[0].crop == saved.clips[0].crop, "Inspector reset did not restore the default tile");
    control<QPushButton>(reopened, "scrubTool")->click();
    checkIntervalsAndShortcuts(reopened);
    checkRelativeOffset(reopened, temp.filePath("negative-start.frameview"));
    checkInvalidInput(reopened, temp);
    checkTimelinePrecision(reopened, temp.filePath("precision.frameview"), paths[1]);
}

} // namespace

int main(int argc, char **argv) {
    VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    applyTheme(app);
    try {
        const auto args = app.arguments();
        require(args.size() == 2, "Usage: review_test <test media directory>");
        QTemporaryDir settingsDir;
        require(settingsDir.isValid(), "Could not create temporary preferences directory");
        app.setOrganizationName("FrameViewerTests");
        app.setApplicationName("ReviewIntegration");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        QFile oldLog(settingsDir.filePath("FrameViewer.log"));
        require(oldLog.open(QIODevice::WriteOnly) && oldLog.write("previous session") == 16 &&
                oldLog.resize(2 * 1024 * 1024), "Could not prepare log rotation fixture");
        oldLog.close();
        Diagnostics logging(settingsDir.path());
        qWarning("review log smoke check");
        ReviewWindow window;
        if (args[1] == "--tooltip") {
            checkTooltip(window);
            return 0;
        }
        checkCustomRates();
        checkTransformedPixels();
        checkReadyTrack();
        review(window, args.at(1));
        QFile currentLog(settingsDir.filePath("FrameViewer.log"));
        require(currentLog.open(QIODevice::ReadOnly), "Missing current diagnostic log");
        const auto entries = currentLog.readAll();
        require(entries.contains("[WARN]") && entries.contains("review log smoke check") &&
                entries.contains("[ERROR] [frameviewer.project]") && entries.contains("invalid.frameview") &&
                entries.contains("[ERROR] [frameviewer.decoder]") && entries.contains("missing.mp4"),
                "Diagnostic log did not capture Qt and project/media failures");
        QFile rotatedLog(settingsDir.filePath("FrameViewer.log.1"));
        require(rotatedLog.open(QIODevice::ReadOnly) && rotatedLog.read(16) == "previous session",
                "Previous diagnostic log lost on rotation");
        std::puts("FrameViewer review integration checks passed.");
        return 0;
    } catch (const std::exception &ex) {
        std::fprintf(stderr, "FrameViewer integration failure: %s\n", ex.what());
        return 1;
    }
}
