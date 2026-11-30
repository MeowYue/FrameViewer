#include "app/ReviewWindow.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QMouseEvent>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace {
constexpr int frameCount = 48;
constexpr int ticksPerSecond = 570000; // Common multiple of 19000, 30000 and 1000.
constexpr int anchorProjectFrame = 10, anchorSourceFrame = 3, sourceIn = 2;
const int variableGaps[] = {0, 17, 130, 347};

void require(bool ok, const QString &message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}

QByteArray run(const QString &program, const QStringList &args) {
    QProcess process;
    process.start(program, args);
    require(process.waitForStarted() && process.waitForFinished(30000), process.errorString());
    require(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            program + " " + QString::fromUtf8(process.readAllStandardError()));
    return process.readAllStandardOutput();
}

int timestamp(int i, bool variable) {
    return variable ? 400 * (i / 4) + variableGaps[i % 4] : i * 1001;
}

int luma(int i, bool variable) {
    return 40 + (47 * i + (variable ? 75 : 0)) % 155;
}

QString makeFixture(const QTemporaryDir &dir, const QString &ffmpeg, const QString &ffprobe, bool variable) {
    const auto path = dir.filePath(variable ? "irregular.mp4" : "fractional.mp4");
    QFile raw(path + ".yuv");
    require(raw.open(QIODevice::WriteOnly), raw.errorString());
    for (int i = 0; i < frameCount; ++i) {
        QByteArray pixels(64 * 64, char(luma(i, variable)));
        pixels.append(QByteArray(64 * 64 / 2, char(128)));
        require(raw.write(pixels) == pixels.size(), raw.errorString());
    }
    raw.close();
    const QString clock = variable ? "1000" : "19000";
    QStringList args{"-v", "error", "-f", "rawvideo", "-framerate", variable ? "1000" : "19000/1001",
                     "-pixel_format", "yuv420p", "-video_size", "64x64", "-i", raw.fileName()};
    if (variable)
        args << "-vf" << "setpts='floor(N/4)*400+if(eq(mod(N,4),0),0,if(eq(mod(N,4),1),17,if(eq(mod(N,4),2),130,347)))'"
             << "-enc_time_base" << "1:1000";
    args << "-fps_mode" << "passthrough" << "-c:v" << "mpeg4" << "-g" << (variable ? "1" : "12");
    if (!variable) args << "-bf" << "2";
    args << "-q:v" << "1"
         << "-video_track_timescale" << clock << path;
    run(ffmpeg, args);
    const auto probe = QJsonDocument::fromJson(run(ffprobe, {"-v", "error", "-select_streams", "v:0",
        "-show_entries", "frame=best_effort_timestamp:stream=time_base", "-of", "json", path})).object();
    const auto frames = probe["frames"].toArray(), streams = probe["streams"].toArray();
    require(frames.size() == frameCount && streams.size() == 1 &&
                streams.first().toObject()["time_base"].toString() == "1/" + clock, "Unexpected fixture time base or length");
    for (int i = 0; i < frameCount; ++i)
        require(frames[i].toObject()["best_effort_timestamp"].toInt(-1) == timestamp(i, variable),
                QString("Unexpected authored PTS at frame %1 in %2").arg(i).arg(path));
    return path;
}

template<class T>
T *control(fv::ReviewWindow &window, const char *name) {
    auto *w = window.findChild<T *>(name);
    require(w != nullptr, QString("Missing control: ") + name);
    return w;
}

void awaitFrame(fv::ReviewWindow &window, int frame) {
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        QApplication::processEvents();
        bool ready = true;
        for (int i : {0, 1}) {
            const auto *source = window.source(i);
            require(source != nullptr, "Missing clip");
            const auto info = source->info();
            require(info.error.isEmpty(), info.error);
            ready &= info.ready;
        }
        if (ready && window.presentedFrame() == frame) return;
        require(timer.elapsed() < 10000, QString("Timed out awaiting project frame %1").arg(frame));
        QThread::msleep(1);
    }
}

// Compare actual tile pixels against authored source PTS, using integer clocks.
// The VFR in-point holds before placement. At project frame 10 (19000/1001),
// source frame 3 was aligned exactly, with an in-point offset between project ticks.
void verifyPixels(fv::ReviewWindow &window, int frame, int rateNumerator) {
    auto *canvas = control<fv::VideoCanvas>(window, "videoCanvas");
    const QImage image = canvas->grab().toImage();
    require(!image.isNull(), "Failed to capture both presented tiles");
    const int time = frame * 1001 * (ticksPerSecond / rateNumerator);
    const int cfr = time / (1001 * (ticksPerSecond / 19000));
    const int vfrTime = time - anchorProjectFrame * 1001 * (ticksPerSecond / 19000)
                        + timestamp(anchorSourceFrame, true) * (ticksPerSecond / 1000);
    int vfr = sourceIn;
    while (vfr + 1 < frameCount && timestamp(vfr + 1, true) * (ticksPerSecond / 1000) <= vfrTime) ++vfr;
    for (int track : {0, 1}) {
        const int ordinal = track == 0 ? cfr : vfr;
        const int expected = qRound((luma(ordinal, track == 1) - 16) * 255. / 219.);
        const int actual = image.pixelColor((2 * track + 1) * image.width() / 4, image.height() / 2).red();
        require(std::abs(actual - expected) <= 3,
                QString("Project %1 at %2/1001 fps: tile %3 expected source %4 (gray %5), got %6")
                    .arg(frame).arg(rateNumerator).arg(track).arg(ordinal).arg(expected).arg(actual));
    }
}

void checkTransportOrder(fv::ReviewWindow &window) {
    auto *canvas = control<fv::VideoCanvas>(window, "videoCanvas");
    auto waitFor = [](auto done) {
        QElapsedTimer timer;
        timer.start();
        while (!done()) {
            QApplication::processEvents();
            require(timer.elapsed() < 10000, "Timed out awaiting transport paint");
            QThread::msleep(1);
        }
    };
    window.seek(4);
    awaitFrame(window, 4);
    waitFor([&] { return !canvas->awaitingVideoPresentation(); });
    std::printf("Playback order on %s (%s)\n", qPrintable(QGuiApplication::platformName()),
                canvas->graphicsInfo().backend == fv::GraphicsBackend::OpenGL ? "OpenGL" : "raster");
    // Delay the actual surface while timers and decoding keep running, like a
    // busy remote Windows desktop. A scheduled QWidget update is not a paint.
    canvas->setUpdatesEnabled(false);
    window.setPlayback(1);
    QElapsedTimer blocked;
    blocked.start();
    waitFor([&] { return blocked.elapsed() >= 330; });
    require(window.currentFrame() == 5 && window.presentedFrame() == 5,
            "Transport advanced past a frame whose video surface was still blocked");
    window.setPlayback(0);
    canvas->setUpdatesEnabled(true);
    waitFor([&] { return !canvas->awaitingVideoPresentation(); });
    verifyPixels(window, 5, 19000);

    for (int direction : {1, -1}) {
        int previous = window.currentFrame();
        const int stop = previous + 14 * direction;
        window.setPlayback(direction);
        waitFor([&] {
            const int frame = window.presentedFrame();
            if (frame == previous || canvas->awaitingVideoPresentation()) return false;
            require(frame == previous + direction, "An out-of-order frame appeared during playback");
            verifyPixels(window, frame, 19000);
            previous = frame;
            return frame == stop;
        });
        window.setPlayback(0);
    }

    // Deliver batches of native-coordinate scrub moves before the next paint.
    // A reversal must supersede all earlier targets, including across GOPs.
    const int start = window.currentFrame();
    const QPointF origin(30, canvas->height() / 2.);
    auto mouse = [&](QEvent::Type type, int delta) {
        const QPointF pos = origin + QPointF(delta * 8., 0);
        QMouseEvent event(type, pos, QPointF(canvas->mapToGlobal(pos.toPoint())),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, {});
        QApplication::sendEvent(canvas, &event);
    };
    mouse(QEvent::MouseButtonPress, 0);
    int previous = 0;
    for (int delta : {9, 21, 30, 15, 2}) {
        const int step = delta > previous ? 1 : -1;
        while (previous != delta) {
            previous += step;
            mouse(QEvent::MouseMove, previous);
        }
        awaitFrame(window, start + delta);
        waitFor([&] { return !canvas->awaitingVideoPresentation(); });
        verifyPixels(window, start + delta, 19000);
    }
    mouse(QEvent::MouseButtonRelease, previous);
}

void stepSequence(fv::ReviewWindow &window, int from, int to, int rateNumerator) {
    const int step = to > from ? 1 : -1;
    const QKeySequence shortcut(step > 0 ? Qt::Key_Right : Qt::Key_Left);
    auto actions = window.findChildren<QAction *>();
    auto action = std::find_if(actions.begin(), actions.end(), [&](auto *a) { return a->shortcut() == shortcut; });
    require(action != actions.end(), "Missing step action");
    window.seek(from);
    for (int frame = from; ; frame += step) {
        require(window.currentFrame() == frame, "Stepping skipped an integer project frame");
        awaitFrame(window, frame);
        verifyPixels(window, frame, rateNumerator);
        if (frame == to) break;
        (*action)->trigger();
    }
}
} // namespace

int main(int argc, char **argv) {
    fv::VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    try {
        const auto args = app.arguments();
        require(args.size() == 3, "Usage: mixed_timing_test ffmpeg ffprobe");
        QTemporaryDir dir;
        require(dir.isValid(), "Cannot create fixture directory");
        app.setOrganizationName("FrameViewerTests");
        app.setApplicationName("MixedTiming");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        const auto cfr = makeFixture(dir, args[1], args[2], false);
        const auto vfr = makeFixture(dir, args[1], args[2], true);
        fv::ReviewWindow window;
        window.resize(960, 640);
        window.show();
        window.openPaths({cfr, vfr});
        awaitFrame(window, 0);
        require(std::abs(window.scene().fps - 19000./1001) < 1e-9, "Project did not inherit the unusual fractional source rate");
        control<QListWidget>(window, "sources")->setCurrentRow(1);
        control<QSpinBox>(window, "clipIn")->setValue(sourceIn);
        window.seek(anchorProjectFrame);
        control<QSpinBox>(window, "anchorFrame")->setValue(anchorSourceFrame);
        control<QPushButton>(window, "alignFrame")->click();
        checkTransportOrder(window);
        stepSequence(window, 0, 22, 19000);

        auto *fps = control<QComboBox>(window, "fps");
        const int ntsc = fps->findData(30000. / 1001);
        require(ntsc >= 0, "Missing NTSC project rate");
        fps->setCurrentIndex(ntsc);
        stepSequence(window, 35, 0, 30000);
        const auto saved = dir.filePath("mixed.frameview");
        QString error;
        require(window.writeProject(saved, error), error);
        require(window.openProject(saved, error), error);
        stepSequence(window, 0, 35, 30000);
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
