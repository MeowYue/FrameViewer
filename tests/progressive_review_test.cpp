#include "app/ReviewWindow.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <cstdio>
#include <stdexcept>

namespace {
void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}
void awaitFrame(fv::ReviewWindow &w, int frame) {
    check(QTest::qWaitFor([&] { return w.presentedFrame() == frame; }, 15000), "Target frame did not appear");
}
QImage picture(fv::ReviewWindow &w) {
    const auto image = w.findChild<fv::VideoCanvas *>()->captureFrame(false);
    // Exclude the source filename / ordinal label from the pixel comparison.
    return image.copy(image.width() / 4, image.height() / 4, image.width() / 2, image.height() / 2);
}
void useMatchingCanvas(fv::ReviewWindow &window) {
    // Native styles may wrap the transport at different widths as the total
    // duration changes. Give both captures the same viewport and sampling grid.
    window.findChild<fv::VideoCanvas *>()->setFixedSize(640, 360);
}
}

int main(int argc, char **argv) {
    qputenv("FRAMEVIEWER_SOFTWARE_RENDER", "1");
    fv::VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    try {
        check(argc == 3, "Expected ffmpeg and a ten-second 24 fps diagnostic clip");
        QTemporaryDir work;
        check(work.isValid(), "Cannot create test directory");
        app.setOrganizationName("FrameViewerTests");
        app.setApplicationName("ProgressiveReview");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, work.path());
        QSettings().setValue("cache/fileMiB", 64);
        const QString shortClip = app.arguments()[2];
        const QString longClip = work.filePath("long.mkv");
        QProcess mux;
        mux.start(app.arguments()[1], {"-v", "error", "-stream_loop", "89", "-i", shortClip,
                                     "-map", "0:v:0", "-c:v", "copy", longClip});
        check(mux.waitForFinished(60000) && mux.exitCode() == 0, "Could not generate 15-minute MKV");

        QImage expected;
        constexpr int offset = 3 * 24;
        {
            fv::ReviewWindow reference;
            useMatchingCanvas(reference);
            reference.resize(1000, 700);
            reference.show();
            reference.addMedia({shortClip});
            check(QTest::qWaitFor([&] { return reference.lastFrame() >= offset; }), "Missing short clip timeline");
            reference.seek(offset);
            awaitFrame(reference, offset);
            expected = picture(reference);
            reference.seek(0);
            awaitFrame(reference, 0);
            check(expected != picture(reference), "Fixture must distinguish a far seek from the opening picture");
        }

        fv::ReviewWindow review;
        useMatchingCanvas(review);
        review.resize(1000, 700);
        review.show();
        QElapsedTimer elapsed;
        elapsed.start();
        review.addMedia({longClip});
        awaitFrame(review, 0);
        const auto *source = review.source(0);
        check(source && source->info().ready && !source->info().indexComplete,
              "Opening picture was held until the whole long file was indexed");
        const auto firstMs = elapsed.elapsed();
        review.setPlayback(1);
        check(QTest::qWaitFor([&] { return review.presentedFrame() >= 3; }, 8000), "Could not play the available prefix");
        review.setPlayback(0);
        check(QTest::qWaitFor([&] { return source->cachedBytes() >= (56LL << 20); }, 8000),
              "Idle preloading did not use the available single-file budget at the head");

        constexpr int target = 12 * 60 * 24 + offset;
        check(review.lastFrame() >= target, "Full-duration scrub bar unavailable while indexing");
        elapsed.restart();
        review.seek(target - 2400);
        review.seek(target);
        awaitFrame(review, target);
        const auto seekMs = elapsed.elapsed();
        check(!source->info().indexComplete, "Far seek waited for full-file indexing");
        const auto image = picture(review);
        if (image != expected) {
            const auto decoded = source->peekImageAtTime(target / 24.);
            std::fprintf(stderr, "Far seek canvas %dx%d, reference %dx%d, decoded PTS %lld\n",
                         image.width(), image.height(), expected.width(), expected.height(),
                         decoded ? static_cast<long long>(decoded->pts) : -1LL);
        }
        check(image == expected, "Far seek presented a different timestamp or a stale picture");
        // The old opening island already fills this file's budget. A cold seek must
        // reclaim it for both sides of the *same* clip, even during indexing.
        constexpr double seconds = target / 24.;
        check(QTest::qWaitFor([&] {
            if (source->info().indexComplete) return true;
            for (const auto &[begin, end] : source->cachedTimeRanges())
                if (begin <= seconds - .83 && end >= seconds + 1.75) return true;
            return false;
        }, 10000) && !source->info().indexComplete, "Cold seek did not refill both sides of its budget before EOF");
        check(source->peekImageAtTime(seconds - .83) && source->peekImageAtTime(seconds + 1.75),
              "Ready intervals around an unindexed seek contained a gap");
        check(source->cachedBytes() <= (64LL << 20), "Decoded frames exceeded the single-file budget");
        std::printf("15-minute MKV: first frame %lld ms, far seek %lld ms, %lld MiB cached.\n",
                    static_cast<long long>(firstMs), static_cast<long long>(seekMs),
                    static_cast<long long>(source->cachedBytes() >> 20));
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
