#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>
#include <utility>

#include <cstdint>
#include <limits>
#include <memory>

namespace fv {

class FrameCacheStream;

enum class PixelLayout { Yuv420p, Nv12, Rgba };
enum class YuvMatrix { Bt601, Bt709, Bt2020 };

// Plane pointers stay valid for the lifetime of the shared frame.
// All strides are positive bytes per row. RGBA is in R, G, B, A byte order.
struct VideoFrame {
    int ordinal = -1;
    qint64 pts = std::numeric_limits<qint64>::min(); // FFmpeg stream ticks, if available.
    PixelLayout layout = PixelLayout::Rgba;
    int width = 0;
    int height = 0;
    const std::uint8_t *data[3]{};
    int stride[3]{};
    bool fullRange = false;
    bool hasAlpha = false;
    YuvMatrix matrix = YuvMatrix::Bt709;
    double pixelAspect = 1.0;
    int rotation = 0; // Clockwise degrees.
    qint64 bytes = 0;
    std::shared_ptr<const void> storage;
};

struct VideoInfo {
    bool ready = false; // The first picture and media clock are available.
    bool indexComplete = false;
    bool stillImage = false; // One picture from an image container, held across the project.
    int indexedFrames = 0; // Authoritative presentation-order prefix.
    bool fileMissing = false;
    quint64 indexRevision = 0;
    QString error;
    int width = 0;
    int height = 0;
    int frameCount = 0;
    double fps = 0.0;
    double durationSeconds = 0.0;
    double mediaStartSeconds = 0.0; // First video picture on the container playback clock.
    bool hasAudio = false;
    QString codec;
};

class VideoSource {
public:
    explicit VideoSource(const QString &path, qint64 cacheBytes = 256ll << 20);
    VideoSource(const QString &path, std::shared_ptr<FrameCacheStream> cache);
    ~VideoSource();
    VideoSource(const VideoSource &) = delete;
    VideoSource &operator=(const VideoSource &) = delete;

    VideoInfo info() const;
    // Snapshot from the decoder worker; missing fields were unavailable when probed.
    QJsonObject mediaDetails() const;
    bool hasIndex(quint64 revision) const;
    void request(int frame, int direction = 0);
    std::shared_ptr<const VideoFrame> image(int frame) const;
    // Source-relative seconds. A seek can resolve exact pixels before their ordinal is indexed.
    std::shared_ptr<const VideoFrame> imageAtTime(double seconds, int direction = 0);
    std::shared_ptr<const VideoFrame> peekImageAtTime(double seconds) const;
    // An unknown time / ordinal returns -1 / NaN until that part is indexed.
    int frameAtTime(double seconds) const;
    double timeAtFrame(int frame) const;
    quint64 cacheRevision() const;
    QVector<std::pair<double, double>> cachedTimeRanges() const; // half-open source seconds
    qint64 cachedBytes() const;
    int cachedFrames() const;
    void setCacheBudget(qint64 bytes);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace fv
