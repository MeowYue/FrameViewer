#include "media/VideoSource.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::duration<double, std::milli>;
using namespace std::chrono_literals;

void require(bool condition, const QString &message)
{
    if (!condition)
        throw std::runtime_error(message.toStdString());
}

QByteArray run(const QString &program, const QStringList &args)
{
    QProcess child;
    child.start(program, args);
    require(child.waitForStarted(), program + " " + child.errorString());
    require(child.waitForFinished(120000), program + " timed out");
    require(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
            program + " " + QString::fromUtf8(child.readAllStandardError()));
    return child.readAllStandardOutput();
}

struct Fixture {
    QString path;
    bool rgba = false;
    bool audio = false;
    int rotation = 0;
    double mediaStart = 0;
};

QByteArray digest(const fv::VideoFrame &frame)
{
    using fv::PixelLayout;
    QCryptographicHash md5(QCryptographicHash::Md5);
    int planes = frame.layout == PixelLayout::Rgba ? 1 : 3;
    for (int p = 0; p < planes; ++p) {
        int bytes = p ? (frame.width + 1) / 2 : frame.width;
        if (frame.layout == PixelLayout::Rgba)
            bytes *= 4;
        int rows = p ? (frame.height + 1) / 2 : frame.height;
        for (int y = 0; y < rows; ++y) {
            const auto *row = reinterpret_cast<const char *>(frame.data[p] + y * frame.stride[p]);
            md5.addData(QByteArrayView(row, bytes));
        }
    }
    return md5.result().toHex();
}

void verify(const Fixture &fixture, const QString &ffmpeg, const QString &ffprobe)
{
    // The CLI decodes linearly. Its presentation-order output is the oracle
    // for independent random-access requests under substantial cache eviction.
    QStringList args{"-v", "error", "-noautorotate", "-i", fixture.path, "-map", "0:v:0"};
    if (fixture.rgba)
        args << "-vf" << "scale=flags=bilinear:in_color_matrix=bt601:in_range=limited:out_range=full";
    args << "-fps_mode" << "passthrough" << "-pix_fmt" << (fixture.rgba ? "rgba" : "yuv420p")
         << "-c:v" << "rawvideo" << "-f" << "framemd5" << "pipe:1";
    QList<QByteArray> hashes;
    for (const auto &line : run(ffmpeg, args).split('\n')) {
        if (!line.isEmpty() && !line.startsWith('#'))
            hashes.push_back(line.mid(line.lastIndexOf(',') + 1).trimmed());
    }
    auto frames = QJsonDocument::fromJson(run(ffprobe, {"-v", "error", "-select_streams", "v:0",
        "-show_entries", "frame=best_effort_timestamp_time", "-of", "json", fixture.path}))
                   .object().value("frames").toArray();

    auto open = Clock::now();
    constexpr qint64 budget = 4ll << 20;
    fv::VideoSource source(fixture.path, budget);
    fv::VideoInfo info;
    while (!(info = source.info()).ready && info.error.isEmpty() && Clock::now() - open < 10s)
        std::this_thread::sleep_for(100us);
    require(info.ready, "Open failed " + info.error);
    double openMs = Milliseconds(Clock::now() - open).count();
    require(info.frameCount > 0 && info.frameCount == hashes.size() && info.frameCount == frames.size(),
            "Frame count disagrees with sequential decode");
    require(info.hasAudio == fixture.audio, "Audio stream reporting differs");
    require(std::abs(info.mediaStartSeconds - fixture.mediaStart) < 0.001, "Container playback origin differs");
    double first = frames.first().toObject().value("best_effort_timestamp_time").toString().toDouble();
    for (int i = 0; i < info.frameCount; ++i) {
        double expected = frames[i].toObject().value("best_effort_timestamp_time").toString().toDouble() - first;
        double actual = source.timeAtFrame(i);
        require(std::abs(expected - actual) < 0.000002 && source.frameAtTime(actual) == i,
                "Presentation timestamp mismatch at frame " + QString::number(i));
        if (i > 0)
            require(source.frameAtTime((actual + source.timeAtFrame(i - 1)) * 0.5) == i - 1,
                    "Incorrect frame between presentation timestamps");
    }

    std::mt19937 generator(4241);
    std::vector<int> ordinals{0, info.frameCount - 1, info.frameCount / 2, 0};
    for (int i = 0; i < 44; ++i)
        ordinals.push_back(int(generator() % info.frameCount));
    std::vector<double> latencies;
    int previous = 0;
    for (int i : ordinals) {
        auto start = Clock::now();
        source.request(i, i < previous ? -1 : 1);
        previous = i;
        std::shared_ptr<const fv::VideoFrame> frame;
        while (!(frame = source.image(i)) && source.info().error.isEmpty() && Clock::now() - start < 5s)
            std::this_thread::sleep_for(100us);
        require(bool(frame), "No frame " + QString::number(i) + " " + source.info().error);
        latencies.push_back(Milliseconds(Clock::now() - start).count());
        require(frame->layout == (fixture.rgba ? fv::PixelLayout::Rgba : fv::PixelLayout::Yuv420p),
                "Unexpected pixel layout");
        require(frame->rotation == fixture.rotation, "Incorrect display rotation");
        require(digest(*frame) == hashes[i], "Wrong pixels at frame " + QString::number(i));
        require(source.cachedBytes() <= std::max(budget, frame->bytes), "Cache exceeds budget");
    }
    std::sort(latencies.begin(), latencies.end());
    std::cout << QFileInfo(fixture.path).fileName().toStdString() << "  frames=" << info.frameCount
              << "  index_ms=" << openMs << "  seek_p50_ms=" << latencies[latencies.size() / 2]
              << "  seek_p95_ms=" << latencies[latencies.size() * 95 / 100] << std::endl;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 4) {
        std::cerr << "Usage: decoder_reference <ffmpeg> <ffprobe> <ExampleVideos directory>\n";
        return 2;
    }
    try {
        const QString ffmpeg = args[1], ffprobe = args[2];
        QDir samples(args[3]);
        QTemporaryDir temp;
        require(temp.isValid(), "Cannot create temporary fixture directory");
        auto source = samples.absoluteFilePath("frame24.mp4");
        std::vector<Fixture> fixtures;
        for (const auto &name : samples.entryList({"*.mp4"}, QDir::Files, QDir::Name))
            fixtures.push_back({samples.absoluteFilePath(name)});
        require(!fixtures.empty(), "Sample directory is empty");

        auto generate = [&](const QString &name, const QStringList &options) {
            auto path = temp.filePath(name);
            run(ffmpeg, QStringList{"-v", "error", "-y"} + options + QStringList{path});
            return path;
        };
        fixtures.push_back({generate("comparison.mkv", {"-i", source, "-map", "0:v:0", "-c", "copy"})});
        fixtures.push_back({generate("audio.mp4", {"-i", source, "-filter_complex",
            "sine=frequency=440:sample_rate=48000:duration=5.17[a]", "-map", "0:v:0", "-map", "[a]",
            "-c:v", "copy", "-c:a", "aac"}), false, true});
        fixtures.push_back({generate("delayed.mp4", {"-itsoffset", "1.25", "-i", source, "-filter_complex",
            "sine=frequency=440:sample_rate=48000:duration=6.42[a]", "-map", "0:v:0", "-map", "[a]",
            "-c:v", "copy", "-c:a", "aac"}), false, true, 0, 1.25});
        fixtures.push_back({generate("rotation.mov", {"-display_rotation", "90", "-i", source,
            "-map", "0:v:0", "-c", "copy"}), false, false, 270});
        fixtures.push_back({generate("prores.mov", {"-i", source, "-vf", "scale=513:289",
            "-frames:v", "45", "-c:v", "prores_ks", "-profile:v", "2", "-pix_fmt", "yuv422p10le"}), true});
        fixtures.push_back({generate("variable.mp4", {"-i", samples.absoluteFilePath("frame60.mp4"),
            "-vf", "select='if(lt(n,80),not(mod(n,3)),if(lt(n,160),not(mod(n,2)),1))',scale=512:288",
            "-fps_mode", "vfr", "-c:v", "mpeg4", "-bf", "2", "-g", "24", "-q:v", "2"})});
        for (const auto &fixture : fixtures)
            verify(fixture, ffmpeg, ffprobe);
    } catch (const std::exception &e) {
        std::cerr << e.what() << std::endl;
        return 1;
    }
}
