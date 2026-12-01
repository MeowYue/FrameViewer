#pragma once

#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <limits>
#include <memory>

namespace fv {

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
    YuvMatrix matrix = YuvMatrix::Bt709;
    double pixelAspect = 1.0;
    int rotation = 0; // Clockwise degrees.
    qint64 bytes = 0;
    std::shared_ptr<const void> storage;
};

struct VideoInfo {
    bool ready = false;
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
    ~VideoSource();
    VideoSource(const VideoSource &) = delete;
    VideoSource &operator=(const VideoSource &) = delete;

    VideoInfo info() const;
    // Snapshot from the decoder worker; missing fields were unavailable when probed.
    QJsonObject mediaDetails() const;
    bool hasIndex(quint64 revision) const;
    void request(int frame, int direction = 0);
    std::shared_ptr<const VideoFrame> image(int frame) const;
    // Source-relative presentation time; out-of-range queries clamp at each end.
    int frameAtTime(double seconds) const;
    double timeAtFrame(int frame) const;
    qint64 cachedBytes() const;
    int cachedFrames() const;
    void setCacheBudget(qint64 bytes);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace fv
