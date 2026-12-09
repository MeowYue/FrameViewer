#include "app/ReviewWindow.h"
#include "app/ReviewPackage.h"
#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMimeData>
#include <QOpenGLWidget>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QWindow>
#include <algorithm>
#include <cstdio>
#include <stdexcept>

using namespace fv;
namespace {
void check(bool condition, const QString &message) {
    if (!condition)
        throw std::runtime_error(message.toStdString());
}
void write(const QString &path, const QByteArray &data) {
    QFile f(path);
    check(f.open(QIODevice::WriteOnly) && f.write(data) == data.size(), "fixture write failed");
}
// Windows headers may define near as a legacy pointer qualifier.
#ifdef near
#undef near
#endif
bool near(QColor a, QColor b, int tolerance = 3) {
    return std::abs(a.red() - b.red()) <= tolerance && std::abs(a.green() - b.green()) <= tolerance &&
           std::abs(a.blue() - b.blue()) <= tolerance;
}
void classify(const QString &path, int count, bool still) {
    auto cache = FrameCacheStream::standalone(path, 8LL << 20);
    VideoSource source(path, cache);
    check(QTest::qWaitFor(
              [&] {
                  const auto i = source.info();
                  return i.indexComplete || !i.error.isEmpty();
              },
              10000),
          "waiting for " + path);
    const auto i = source.info();
    check(i.ready && i.frameCount == count && i.stillImage == still, path + " misclassified: " + i.error);
    if (still) {
        cache->clear();
        source.request(0);
        check(QTest::qWaitFor([&] { return source.cachedFrames() == 1 && bool(source.image(0)); }, 3000),
              "still was not restored after cache eviction");
    }
}
void inspect(ReviewWindow &w, int imageIndex) {
    auto *canvas = w.findChild<VideoCanvas *>();
    check(QTest::qWaitFor([&] { return w.lastFrame() > 20 && w.source(imageIndex)->info().indexComplete; },
                          10000),
          "timeline never reached movie length");
    const int last = w.lastFrame();
    const auto source = w.source(imageIndex);
    check(source->info().stillImage && source->info().frameCount == 1 && w.scene().fps == 60.,
          "image changed project clock");
    auto *gl = canvas->findChild<QOpenGLWidget *>();
    const auto sample = [&](const QImage &image, double x) {
        return image.pixelColor(int(image.width() * x), image.height() / 2);
    };
    for (int frame : {0, last, last / 3, 1, last - 1}) {
        w.seek(frame);
        check(QTest::qWaitFor([&] { return w.presentedFrame() == frame; }, 5000), "mixed seek stalled");
        const auto checkPixels = [&](const QImage &pixels) {
            if (pixels.isNull())
                return false;
            const double cell = imageIndex == 0 ? 0. : .5;
            // In the center of its tile the plate is opaque. To the right,
            // a fully transparent red texel must show the canvas background.
            return near(sample(pixels, cell + .25), QColor(12, 190, 59)) &&
                   !near(sample(pixels, cell + .33), QColor(255, 0, 0));
        };
        const auto capture = canvas->captureFrame(false);
        if (!checkPixels(capture))
            qWarning() << "frame" << frame << "image index" << imageIndex << capture.size()
                       << sample(capture, .25) << sample(capture, .33) << sample(capture, .75)
                       << sample(capture, .83) << "decoded alpha" << source->image(0)->hasAlpha;
        check(checkPixels(capture), "still is missing, incorrect, or lost transparency on capture");
        if (gl)
            check(QTest::qWaitFor([&] { return checkPixels(gl->grabFramebuffer()); }, 3000),
                  "wrong GPU image/alpha");
        check(source->cachedFrames() == 1 && source->cachedBytes() == source->image(0)->bytes,
              "duplicated cache during scrub");
    }
    auto *scope = w.findChild<QPushButton *>("overlapScope");
    if (!scope->isChecked())
        scope->click();
    w.seek(last / 2);
    w.setPlayback(1);
    check(QTest::qWaitFor([&] { return w.presentedFrame() > last / 2; }, 3000),
          "still limited common playback range");
    w.setPlayback(0);
}
} // namespace
int main(int argc, char **argv) {
    VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    try {
        QTemporaryDir dir;
        check(argc == 2 && dir.isValid(), "expected path to 60 fps test video");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        app.setOrganizationName("FrameViewerTest");
        app.setApplicationName("StillImages");
        const QString video = QFileInfo(QString::fromLocal8Bit(argv[1])).absoluteFilePath();
        const QString plate = dir.filePath("参考 %04d.png");
        QImage im(96, 64, QImage::Format_RGBA8888);
        im.fill(QColor(12, 190, 59));
        for (int y = 0; y < im.height(); ++y)
            for (int x = 58; x < im.width(); ++x)
                im.setPixelColor(x, y, QColor(255, 0, 0, 0));
        check(im.save(plate), "could not save test PNG");
        for (const auto &ext : {"bmp", "jpg"}) {
            const auto path = dir.filePath(QString("flat.") + ext);
            check(im.save(path), "could not write test " + QString(ext));
            classify(path, 1, true);
        }
        const QByteArray header = QByteArray::fromHex("47494638396101000100800000000000ffffff");
        const QByteArray descriptor = QByteArray::fromHex("21f904000a0000002c0000000001000100000202");
        write(dir.filePath("motion.gif"), header + descriptor + QByteArray::fromHex("440100") + descriptor +
                                              QByteArray::fromHex("4c01003b"));
        classify(dir.filePath("motion.gif"), 2, false);
        write(dir.filePath("one.y4m"),
              "YUV4MPEG2 W4 H4 F60:1 Ip A1:1 C420jpeg\nFRAME\n" + QByteArray(24, char(128)));
        classify(dir.filePath("one.y4m"), 1, false);
        const auto package = dir.filePath("review.frameviewpkg"), project = dir.filePath("review.frameview");
        for (bool imageFirst : {false, true}) {
            ReviewWindow w;
            w.resize(1152, 744);
            w.show();
            check(QTest::qWaitForWindowExposed(&w), "window not exposed");
            if (imageFirst) {
                w.openPaths({plate});
                check(QTest::qWaitFor([&] { return w.source(0)->info().ready && w.presentedFrame() == 0; },
                                      5000) &&
                          w.scene().fps == 24 && w.lastFrame() == 0,
                      "image-only project should be one editable frame");
                w.addMedia({video});
            } else {
                w.addMedia({video});
                auto *canvas = w.findChild<VideoCanvas *>();
                const QPoint point = canvas->mapTo(&w, canvas->rect().center());
                QMimeData mime;
                mime.setUrls({QUrl::fromLocalFile(plate)});
                QDragEnterEvent enter(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(w.windowHandle(), &enter);
                QDropEvent drop(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(w.windowHandle(), &drop);
                check(enter.isAccepted() && drop.isAccepted() && w.scene().clips.size() == 2,
                      "viewport rejected PNG drop");
            }
            w.setMode(CompareMode::Tiles);
            inspect(w, imageFirst ? 0 : 1);
            if (imageFirst) {
                QString error;
                check(w.writeProject(project, error) && w.writeProject(package, error), error);
            }
        }
        ReviewWindow reopened;
        reopened.resize(1152, 744);
        reopened.show();
        QString error;
        check(reopened.openProject(project, error), error);
        inspect(reopened, 0);
        check(QFile::remove(plate), "could not remove original test PNG");
        check(reopened.openProject(package, error), error);
        inspect(reopened, 0);
        qInfo("Verified still image import, drag/drop, alpha, source/cache identity, mixed-rate timeline and "
              "package reopen.");
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}
