#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>
#include <memory>
#include <utility>

namespace fv {
struct VideoFrame;

struct FrameCacheLimits {
    qint64 applicationBytes = 2LL << 30;
    qint64 projectBytes = 2LL << 30;
    qint64 fileBytes = 2LL << 30;
    int beforePercent = 33;
    bool operator==(const FrameCacheLimits &) const = default;
};

class FrameCacheState;
class FrameCacheStream;

// One pool for the desktop process. Project and file limits are independent
// ceilings; unused space is available to the sources currently being reviewed.
class FrameCachePool {
public:
    explicit FrameCachePool(FrameCacheLimits limits = {});
    void setLimits(FrameCacheLimits limits);
    FrameCacheLimits limits() const;
    void setActiveProject(quint64 project);
    std::shared_ptr<FrameCacheStream> open(quint64 project, const QString &path);
    qint64 cachedBytes() const;
    qint64 processBytes() const;
    qint64 projectBytes(quint64 project) const;

private:
    std::shared_ptr<FrameCacheState> state;
};

class FrameCacheStream {
public:
    ~FrameCacheStream();
    FrameCacheStream(const FrameCacheStream &) = delete;
    FrameCacheStream &operator=(const FrameCacheStream &) = delete;

    static std::shared_ptr<FrameCacheStream> standalone(const QString &path, qint64 bytes);
    // A provisional PTS index must not collide with verified source ordinals.
    // Its storage is charged to the same application, project and file.
    std::shared_ptr<FrameCacheStream> sibling() const;
    void setStandaloneBudget(qint64 bytes);
    // Select the namespace serving the current seek (exact ordinals or sparse PTS).
    void prefer();
    void setTarget(int frame);
    bool contains(int frame) const;
    std::shared_ptr<const VideoFrame> image(int frame) const;
    std::shared_ptr<const VideoFrame> peek(int frame) const;
    std::shared_ptr<const VideoFrame> take(int frame);
    bool put(int frame, std::shared_ptr<const VideoFrame> image);
    // The decoder may ask for an admission hint before allocating frame planes.
    bool wants(int frame, int target, int count, qint64 bytesPerFrame) const;
    int nextMissing(int target, int count, qint64 bytesPerFrame) const;
    std::pair<int, int> window(int target, int count, qint64 bytesPerFrame) const;
    void clear();
    qint64 bytes() const;
    int count() const;
    quint64 revision() const;
    QVector<std::pair<int, int>> ranges() const;

private:
    friend class FrameCachePool;
    FrameCacheStream(std::shared_ptr<FrameCacheState> state, quint64 id);
    std::shared_ptr<FrameCacheState> state;
    quint64 id;
};
} // namespace fv
