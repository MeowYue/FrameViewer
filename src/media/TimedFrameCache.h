#pragma once
#include "FrameCache.h"
#include <map>
#include <functional>
#include <optional>

namespace fv {

// Exact source-time intervals seen on an independent keyframe seek. Pool slots express
// approximate locality for eviction only. Their numbers must never escape as source ordinals.
class TimedFrameCache {
public:
    explicit TimedFrameCache(std::shared_ptr<FrameCacheStream> stream);
    void focus(double seconds, double fps, int count);
    std::shared_ptr<const VideoFrame> image(double seconds, bool viewed) const;
    void store(double first, double end, std::shared_ptr<const VideoFrame> image, double interest,
               double fps, int count);
    std::pair<double,double> timeWindow(double interest, double fps, int count, qint64 frameBytes) const;
    struct Batch {
        double seek;
        double until; // For backward prefetch, decode up to the existing span.
    };
    std::optional<Batch> nextBatch(double interest, double fps, double duration, int count, qint64 frameBytes);
    QVector<std::pair<double,double>> ranges();
    void promote(FrameCacheStream &destination, const std::function<int(const VideoFrame &)> &identify);
    qint64 bytes() const { return stream->bytes(); }
    int count() const { return stream->count(); }
    quint64 revision() const { return stream->revision(); }

private:
    struct Sample { double end; int slot; };
    int slotAt(double time, double fps, int count) const;
    int availableSlot(double time, double fps, int count) const;
    void refresh();
    void extend(double first, double end);
    std::shared_ptr<FrameCacheStream> stream;
    std::map<double,Sample> samples;
    std::map<int,double> slotStarts;
    std::map<double,double> spans;
    quint64 spanRevision = 0;
    double targetTime = -1.;
};
} // namespace fv
