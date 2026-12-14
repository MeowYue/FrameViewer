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

void verifyDetails(const fv::VideoSource &source, const Fixture &fixture, const QString &ffprobe)
{
    const auto doc = QJsonDocument::fromJson(run(ffprobe, {"-v", "error", "-show_streams", "-show_format",
                                                         "-of", "json", fixture.path})).object();
    const auto format = doc["format"].toObject();
    const auto report = source.mediaDetails();
    require(report["formatName"] == format["format_name"] && report["formatLongName"] == format["format_long_name"],
            "Wrong container name for " + fixture.path);
    const auto tags = format["tags"].toObject();
    QString brands;
    for (const auto &brand : report["compatibleBrands"].toArray()) {
        require(brand.toString().size() == 4, "Incomplete compatible brand");
        brands += brand.toString();
    }
    require(report["majorBrand"] == tags["major_brand"] && brands == tags["compatible_brands"].toString(),
            "Container brand values lost their FourCC padding or order");
    require(report["fileSizeBytes"].toInteger() == QFileInfo(fixture.path).size(), "Wrong file size");
    require(std::abs(report["durationSeconds"].toDouble() - format["duration"].toString().toDouble()) < 1e-6,
            "Wrong container duration");
    const auto bps = report["bitRateBps"].toInteger();
    require(bps > 0 && (report["bitRateSource"] == "ffmpeg" || report["bitRateSource"] == "file_size/duration"),
            "Missing container bitrate provenance");
    if (report["bitRateSource"] == "file_size/duration")
        require(std::abs(bps - QFileInfo(fixture.path).size() * 8. / report["durationSeconds"].toDouble()) <= 1.,
                "Incorrect estimated average bitrate");

    const auto streams = doc["streams"].toArray(), tracks = report["streams"].toArray();
    require(tracks.size() == streams.size() && report["videoStreamIndex"] == 0, "Missing stream");
    for (qsizetype i = 0; i < streams.size(); ++i) {
        const auto ref = streams[i].toObject(), got = tracks[i].toObject();
        require(got["index"] == ref["index"] && got["type"] == ref["codec_type"] && got["codec"] == ref["codec_name"] &&
                    got["codecLongName"] == ref["codec_long_name"] && got["timeBase"] == ref["time_base"],
                "Incorrect stream identity in " + fixture.path);
        if (ref.contains("id"))
            require(got["id"].toInt(-1) == ref["id"].toString().toInt(nullptr, 0), "Wrong container track ID");
        if (ref.contains("profile") && ref["profile"] != "unknown")
            require(got["profile"] == ref["profile"], "Incorrect stream profile");
        require(got["bitRateBps"].toInteger() == ref["bit_rate"].toString().toLongLong(), "Wrong stream bitrate");
        if (got["type"] == "audio") {
            require(got["sampleRateHz"].toInt() == ref["sample_rate"].toString().toInt() &&
                        got["channels"] == ref["channels"] && got["channelLayout"] == ref["channel_layout"] &&
                        got["sampleFormat"] == ref["sample_fmt"] && got["language"] == ref["tags"].toObject()["language"],
                    "Incorrect audio track details");
            continue;
        }
        require(got["width"] == ref["width"] && got["height"] == ref["height"] && got["codedWidth"].toInt() > 0 &&
                    got["codedHeight"].toInt() > 0 && got["pixelFormat"] == ref["pix_fmt"] &&
                    got["reorderDepthFrames"] == ref["has_b_frames"] &&
                    got["nominalFrameRate"] == ref["r_frame_rate"] && got["averageFrameRate"] == ref["avg_frame_rate"],
                "Incorrect video dimensions, pixel format or rational rate for " + fixture.path);
        double sar = 1.;
        if (ref.contains("sample_aspect_ratio")) {
            const auto ratio = ref["sample_aspect_ratio"].toString().split(':');
            require(got["sampleAspectRatio"] == ratio.join('/'), "Incorrect pixel aspect ratio");
            sar = ratio.front().toDouble() / ratio.back().toDouble();
        }
        int displayWidth = qRound(ref["width"].toInt() * sar), displayHeight = ref["height"].toInt();
        if (fixture.rotation % 180) std::swap(displayWidth, displayHeight);
        require(got["displayWidth"] == displayWidth && got["displayHeight"] == displayHeight &&
                    got["rotationDegrees"].toInt() == fixture.rotation, "Incorrect rotated display size");
        for (auto [name, field] : {std::pair{"colorSpace", "color_space"}, {"colorRange", "color_range"},
                                   {"colorPrimaries", "color_primaries"}, {"colorTransfer", "color_transfer"}})
            require(got[name] == ref[field], "Incorrect video color metadata for " + fixture.path);
    }
}

void verifyUnavailable(const QString &path, bool missing, int audioTracks)
{
    fv::VideoSource source(path);
    auto start = Clock::now();
    while (source.info().error.isEmpty() && Clock::now() - start < 10s)
        std::this_thread::sleep_for(1ms);
    const auto info = source.info();
    require(!info.ready && !info.error.isEmpty() && info.fileMissing == missing, "Incorrect failed source status");
    const auto details = source.mediaDetails();
    require(!details.contains("videoStreamIndex") && details["streams"].toArray().size() == audioTracks,
            "Incorrect report for a source without playable video");
    if (audioTracks)
        require(details["streams"].toArray().first().toObject()["sampleRateHz"] == 48000, "Audio-only probe was lost");
}

void verifyPacketScanPrefetch(const QString &path)
{
    fv::VideoSource source(path, 32LL << 20);
    const auto deadline = Clock::now() + 30s;
    // A MOV/MP4 packet index does not itself produce any pictures. The other
    // reader must fill the playable head even when the user stays on frame zero.
    while (Clock::now() < deadline) {
        const auto info = source.info();
        require(info.error.isEmpty(), info.error);
        if (source.image(5) && !source.info().indexComplete) return;
        if (info.indexComplete) break;
        std::this_thread::sleep_for(200us);
    }
    require(false, "MOV/MP4 head prefetch waited for the packet scan to finish");
}

void verifyProgressive(const QString &path)
{
    // A repeated numbered source in Matroska takes the sequential decoded-index path.
    // Read the head and then an unrelated late time while that scan is still running.
    const auto start = Clock::now();
    constexpr qint64 budget = 48LL << 20;
    fv::VideoSource source(path, budget);
    auto wait = [&](auto predicate, const QString &what) {
        while (!predicate()) {
            const auto info = source.info();
            require(info.error.isEmpty(), info.error);
            require(Clock::now() - start < 90s, "Timeout: " + what);
            std::this_thread::sleep_for(200us);
        }
    };
    wait([&] { return source.info().ready && source.image(0); }, "first playable picture");
    const double firstMs = Milliseconds(Clock::now() - start).count();
    require(!source.info().indexComplete && source.info().durationSeconds > 600., "Long file waited for EOF");
    const double wanted = source.info().durationSeconds - 12.37;
    source.imageAtTime(wanted / 2);
    std::shared_ptr<const fv::VideoFrame> early;
    wait([&] { early = source.imageAtTime(wanted); return bool(early); }, "unindexed seek");
    const double seekMs = Milliseconds(Clock::now() - start).count() - firstMs;
    require(!source.info().indexComplete && source.frameAtTime(wanted) < 0 &&
            early->ordinal == -1, "Unindexed seek waited for or guessed a source ordinal");
    wait([&] {
        const auto ranges = source.cachedTimeRanges();
        return std::any_of(ranges.cbegin(), ranges.cend(), [&](const auto &r) {
            return r.first <= wanted - .15 && wanted + .3 < r.second;
        });
    }, "preloading both sides of an unindexed seek");
    // A stalled backward prefetch can appear to succeed when the background
    // indexer finally reaches the target just before EOF. Require the actual
    // random-access reader to fill both sides while the target is unindexed.
    require(source.frameAtTime(wanted) < 0 && source.peekImageAtTime(wanted - .15) &&
            source.peekImageAtTime(wanted + .3), "Remote neighbors waited for the sequential indexer");
    const auto reference = digest(*early);
    wait([&] { return source.info().indexComplete; }, "complete timeline index");
    require(source.frameAtTime(wanted) >= 0, "Missing exact ordinal after indexing");
    std::shared_ptr<const fv::VideoFrame> exact;
    wait([&] { exact = source.imageAtTime(wanted); return bool(exact); }, "indexed seek");
    require(exact->ordinal == source.frameAtTime(wanted) && early->pts == exact->pts &&
            std::abs(early->pts * .001 - source.timeAtFrame(exact->ordinal)) < 1.e-8 &&
            digest(*exact) == reference, "Progressive and fully indexed pixels disagree");
    require(source.cachedBytes() <= budget, "Progressive loading exceeded its frame budget");
    std::cout << "progressive: first_ms=" << firstMs << " far_seek_ms=" << seekMs
              << " full_index_ms=" << Milliseconds(Clock::now() - start).count() << std::endl;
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
    const auto probe = QJsonDocument::fromJson(run(ffprobe, {"-v", "error", "-select_streams", "v:0",
        "-show_entries", "frame=best_effort_timestamp:stream=time_base", "-of", "json", fixture.path})).object();
    const auto frames = probe.value("frames").toArray();
    const auto timeBase = probe.value("streams").toArray().first().toObject().value("time_base").toString().split('/');
    require(timeBase.size() == 2 && timeBase[0].toInt() > 0 && timeBase[1].toInt() > 0,
            "Invalid reference time base");
    const int num = timeBase[0].toInt(), den = timeBase[1].toInt();

    auto open = Clock::now();
    constexpr qint64 budget = 4ll << 20;
    fv::VideoSource source(fixture.path, budget);
    fv::VideoInfo info;
    while (!(info = source.info()).indexComplete && info.error.isEmpty() && Clock::now() - open < 10s)
        std::this_thread::sleep_for(100us);
    require(info.ready && info.indexComplete, "Open failed " + info.error);
    double openMs = Milliseconds(Clock::now() - open).count();
    require(info.frameCount > 0 && info.frameCount == hashes.size() && info.frameCount == frames.size(),
            "Frame count disagrees with sequential decode");
    require(info.hasAudio == fixture.audio, "Audio stream reporting differs");
    require(std::abs(info.mediaStartSeconds - fixture.mediaStart) < 0.001, "Container playback origin differs");
    const qint64 first = frames.first().toObject().value("best_effort_timestamp").toInteger();
    for (int i = 0; i < info.frameCount; ++i) {
        const qint64 pts = frames[i].toObject().value("best_effort_timestamp").toInteger();
        const double expected = double(pts - first) * num / den;
        double actual = source.timeAtFrame(i);
        require(std::abs(expected - actual) < 1e-10 && source.frameAtTime(expected) == i,
                "Presentation timestamp mismatch at frame " + QString::number(i));
        if (i > 0) {
            require(source.frameAtTime((actual + source.timeAtFrame(i - 1)) * 0.5) == i - 1,
                    "Incorrect frame between presentation timestamps");
            require(source.frameAtTime(expected - 0.5e-9) == i - 1,
                    "Next frame was shown before its presentation timestamp");
        }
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
        require(frame->ordinal == i && frame->pts == frames[i].toObject()["best_effort_timestamp"].toInteger(),
                "Cached frame identity differs from sequential decode at " + QString::number(i));
        require(digest(*frame) == hashes[i], "Wrong pixels at frame " + QString::number(i));
        require(source.cachedBytes() <= std::max(budget, frame->bytes), "Cache exceeds budget");
    }
    verifyDetails(source, fixture, ffprobe);
    const auto video = source.mediaDetails()["streams"].toArray().first().toObject();
    std::vector<double> ptsGaps;
    for (qsizetype i = 1; i < frames.size(); ++i) {
        const qint64 pts = frames[i].toObject()["best_effort_timestamp"].toInteger();
        const qint64 previousPts = frames[i-1].toObject()["best_effort_timestamp"].toInteger();
        if (pts > previousPts) ptsGaps.push_back(double(pts - previousPts) * num / den);
    }
    const auto [minGap, maxGap] = std::minmax_element(ptsGaps.begin(), ptsGaps.end());
    require(!ptsGaps.empty() && video["ptsIntervalSamples"].toInt() == int(ptsGaps.size()) &&
                std::abs(video["minPtsIntervalSeconds"].toDouble() - *minGap) < 1e-9 &&
                std::abs(video["maxPtsIntervalSeconds"].toDouble() - *maxGap) < 1e-9, "Wrong measured PTS interval range");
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
        std::cerr << "Usage: decoder_reference <ffmpeg> <ffprobe> <test media directory>\n";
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
        verifyPacketScanPrefetch(generate("long-progressive.mp4", {"-stream_loop", "359", "-i", source,
                                                                   "-map", "0:v:0", "-c:v", "copy"}));
        verifyProgressive(generate("long-progressive.mkv", {"-stream_loop", "71", "-i", source,
                                                               "-map", "0:v:0", "-c:v", "copy"}));
        fixtures.push_back({generate("comparison.mkv", {"-i", source, "-map", "0:v:0", "-c", "copy"})});
        fixtures.push_back({generate("audio.mp4", {"-i", source, "-filter_complex",
            "sine=frequency=440:sample_rate=48000:duration=5.17[a];sine=frequency=220:sample_rate=44100:duration=5.17[b]",
            "-map", "0:v:0", "-map", "[a]", "-map", "[b]", "-c:v", "copy", "-c:a", "aac", "-ac:a:1", "2",
            "-metadata:s:a:0", "language=eng", "-metadata:s:a:1", "language=jpn"}), false, true});
        verifyUnavailable(generate("audio-only.mp4", {"-i", fixtures.back().path, "-map", "0:a:0", "-c", "copy"}), false, 1);
        verifyUnavailable(temp.filePath("missing.mp4"), true, 0);
        fixtures.push_back({generate("delayed.mp4", {"-itsoffset", "1.25", "-i", source, "-filter_complex",
            "sine=frequency=440:sample_rate=48000:duration=6.42[a]", "-map", "0:v:0", "-map", "[a]",
            "-c:v", "copy", "-c:a", "aac"}), false, true, 0, 1.25});
        fixtures.push_back({generate("rotation.mov", {"-display_rotation", "90", "-i", source,
            "-map", "0:v:0", "-c", "copy"}), false, false, 270});
        fixtures.push_back({generate("anamorphic.mp4", {"-i", source, "-frames:v", "15",
            "-vf", "scale=160:100", "-aspect", "32:15", "-color_range", "tv", "-colorspace", "bt709", "-color_primaries",
            "bt709", "-color_trc", "bt709", "-c:v", "mpeg4"})});
        fixtures.push_back({generate("prores.mov", {"-i", source, "-vf", "scale=513:289",
            "-frames:v", "45", "-c:v", "prores_ks", "-profile:v", "2", "-pix_fmt", "yuv422p10le"}), true});
        fixtures.push_back({generate("variable.mp4", {"-i", samples.absoluteFilePath("frame60.mp4"),
            "-vf", "select='if(lt(n,80),not(mod(n,3)),if(lt(n,160),not(mod(n,2)),1))',scale=512:288",
            "-fps_mode", "vfr", "-c:v", "mpeg4", "-bf", "2", "-g", "24", "-q:v", "2"})});
        verifyProgressive(generate("long-progressive-vfr.mkv", {"-stream_loop", "71", "-i", fixtures.back().path,
                                                                   "-map", "0:v:0", "-c:v", "copy"}));
        // Fractional B-frame track with a large recording clock and a two-hour
        // VFR hold. Covers exact boundaries at both ends without a huge fixture.
        fixtures.push_back({generate("fractional-clock.mov", {"-r", "24000/1001", "-i", source,
            "-vf", "scale=64:48,setpts='PTS+if(gte(N,4),7200/TB,0)'", "-frames:v", "12",
            "-fps_mode", "passthrough", "-c:v", "mpeg4", "-bf", "2", "-g", "8",
            "-output_ts_offset", "1000000000"})});
        for (const auto &fixture : fixtures)
            verify(fixture, ffmpeg, ffprobe);
    } catch (const std::exception &e) {
        std::cerr << e.what() << std::endl;
        return 1;
    }
}
