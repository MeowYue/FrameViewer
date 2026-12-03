#include "FrameCache.h"
#include "VideoSource.h"

#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#if defined(Q_OS_MACOS)
#include <mach/mach.h>
#include <sys/stat.h>
#elif defined(Q_OS_WIN)
#include <windows.h>
#include <psapi.h>
#elif defined(Q_OS_LINUX)
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fv {
namespace {
using Clock = std::chrono::steady_clock;
using Image = std::shared_ptr<const VideoFrame>;
using Range = std::pair<int, int>;

qint64 processFootprint() {
#if defined(Q_OS_MACOS)
    task_vm_info_data_t usage{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&usage), &count) == KERN_SUCCESS
        && count >= TASK_VM_INFO_REV1_COUNT)
        return qint64(usage.phys_footprint);
#elif defined(Q_OS_WIN)
    PROCESS_MEMORY_COUNTERS usage{};
    usage.cb = sizeof(usage);
    if (GetProcessMemoryInfo(GetCurrentProcess(), &usage, sizeof(usage)))
        return qint64(usage.WorkingSetSize);
#elif defined(Q_OS_LINUX)
    std::ifstream stat("/proc/self/statm");
    qint64 totalPages, residentPages;
    if (stat >> totalPages >> residentPages) return residentPages * sysconf(_SC_PAGESIZE);
#endif
    return 0;
}

FrameCacheLimits normalized(FrameCacheLimits limits) {
    limits.applicationBytes = std::max<qint64>(1, limits.applicationBytes);
    limits.projectBytes = std::max<qint64>(1, limits.projectBytes);
    limits.fileBytes = std::max<qint64>(1, limits.fileBytes);
    limits.beforePercent = std::clamp(limits.beforePercent, 1, 99);
    return limits;
}

struct Entry {
    Image image;
    quint64 inserted;
    quint64 lastViewed = 0;
    std::list<int>::iterator order;
};

struct StoredFrames {
    std::map<int, Entry> entries;
    // Kept in frame order, so finding the next hole never scans a dense buffer.
    std::map<int, int> spans;
    std::list<int> unseen;
    std::list<int> watched;
    qint64 bytes = 0;
    qint64 minimumFrame = std::numeric_limits<qint64>::max(), maximumFrame = 0;
    // Sparse Fenwick tree over groups of 64 frame ordinals. This keeps byte
    // counts on either side of a moving cursor cheap even with varying resolution.
    std::unordered_map<unsigned, qint64> blockBytes;

    void adjustBytes(int frame, qint64 amount) {
        constexpr unsigned blockCount = 1u << 25; // All nonnegative int ordinals.
        for (unsigned i = unsigned(frame) / 64 + 1; i <= blockCount; i += i & -i) {
            auto &value = blockBytes[i];
            value += amount;
            if (value == 0) blockBytes.erase(i);
        }
        bytes += amount;
        if (amount > 0) {
            minimumFrame = std::min(minimumFrame, amount);
            maximumFrame = std::max(maximumFrame, amount);
        } else if (entries.empty()) {
            minimumFrame = std::numeric_limits<qint64>::max();
            maximumFrame = 0;
        }
    }

    qint64 bytesBefore(int frame) const {
        qint64 result = 0;
        for (unsigned i = unsigned(frame) / 64; i != 0; i -= i & -i) {
            auto it = blockBytes.find(i);
            if (it != blockBytes.end()) result += it->second;
        }
        for (auto it = entries.lower_bound(frame - frame % 64); it != entries.end() && it->first < frame; ++it)
            result += it->second.image->bytes;
        return result;
    }

    void extend(int frame) {
        auto next = spans.upper_bound(frame);
        auto left = next == spans.begin() ? spans.end() : std::prev(next);
        if (left != spans.end() && qint64(left->second) + 1 == frame) {
            left->second = frame;
            if (next != spans.end() && qint64(frame) + 1 == next->first) {
                left->second = next->second;
                spans.erase(next);
            }
        } else if (next != spans.end() && qint64(frame) + 1 == next->first) {
            auto node = spans.extract(next);
            node.key() = frame;
            spans.insert(std::move(node));
        } else {
            spans.emplace_hint(next, frame, frame);
        }
    }

    void cut(int frame) {
        auto span = std::prev(spans.upper_bound(frame));
        const auto [first, last] = *span;
        if (first == last) {
            spans.erase(span);
        } else if (first == frame) {
            auto node = spans.extract(span);
            node.key() = frame + 1;
            spans.insert(std::move(node));
        } else {
            span->second = frame - 1;
            if (frame < last) spans.emplace(frame + 1, last);
        }
    }
};

struct ProjectStats {
    quint64 activated = 0;
    qint64 bytes = 0;
    int streams = 0;
};

struct SourceUsage {
    quint64 preferred;
    int namespaces = 0;
    qint64 bytes = 0;
};

struct Source {
    quint64 id;
    quint64 owner;
    quint64 project;
    QString file;
    StoredFrames store;
    int target = 0;
    bool requested = true;
    quint64 revision = 0;
    qint64 estimate = 1;
    int frameCount = 1;
    Clock::time_point protectUntil{};
};

enum class Scope { All, Project, File };

QString fileKey(const QString &path) {
    const QFileInfo file(path);
    // Two cuts of the same movie may arrive through a symlink, hard link or a
    // differently cased path. They still share the one-physical-file ceiling.
#ifdef Q_OS_WIN
    const auto native = QDir::toNativeSeparators(file.absoluteFilePath());
    HANDLE handle = CreateFileW(reinterpret_cast<const wchar_t *>(native.utf16()), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION info{};
        const bool ok = GetFileInformationByHandle(handle, &info);
        CloseHandle(handle);
        if (ok && (info.nFileIndexHigh || info.nFileIndexLow))
            return QStringLiteral("win:%1:%2").arg(info.dwVolumeSerialNumber)
                    .arg((quint64(info.nFileIndexHigh) << 32) | info.nFileIndexLow);
    }
#elif defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    struct stat info{};
    if (::stat(QFile::encodeName(file.absoluteFilePath()).constData(), &info) == 0 && info.st_ino)
        return QStringLiteral("file:%1:%2").arg(quint64(info.st_dev)).arg(quint64(info.st_ino));
#endif
    QString key = file.canonicalFilePath();
    if (key.isEmpty()) key = QDir::cleanPath(file.absoluteFilePath());
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    return key;
}
} // namespace

class FrameCacheState {
public:
    explicit FrameCacheState(FrameCacheLimits config, bool sample = true)
        : limits(normalized(config)), trackProcess(sample), footprint(sample ? processFootprint() : 0),
          overhead(footprint), worker([this] { maintain(); }) {}
    ~FrameCacheState() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        worker.join();
    }

    mutable std::mutex mutex;
    FrameCacheLimits limits;
    const bool trackProcess;
    qint64 footprint = 0, overhead = 0, used = 0;
    std::map<quint64, Source> streams;
    std::map<quint64, SourceUsage> owners;
    std::map<quint64, ProjectStats> projects;
    std::map<QString, qint64> files;
    quint64 active = 0, serial = 0;
    std::condition_variable wake;
    bool stopping = false, trimRequested = false;
    std::deque<StoredFrames> detached;
    std::thread worker;

    qint64 available() const {
        return std::max<qint64>(0, limits.applicationBytes - overhead);
    }

    qint64 streamCeiling() const {
        return std::min({limits.projectBytes, limits.fileBytes, available()});
    }

    Range bounds(const Source &s, int target, int count, qint64 estimate) const {
        if (count <= 0) return {0, -1};
        target = std::clamp(target, 0, count - 1);
        const auto &store = s.store;
        const qint64 nominal = std::max<qint64>(1, store.entries.empty() ? estimate
                                                : store.bytes / qint64(store.entries.size()));
        qint64 leftSize = nominal, rightSize = nominal, centerSize = nominal;
        if (store.minimumFrame < store.maximumFrame) {
            auto it = store.spans.upper_bound(target);
            if (it != store.spans.begin() && std::prev(it)->second >= target) {
                const auto [first, last] = *std::prev(it);
                centerSize = store.entries.at(target).image->bytes;
                const qint64 prefix = store.bytesBefore(target);
                if (first < target) leftSize = (prefix - store.bytesBefore(first)) / (target - first);
                if (last > target) {
                    const qint64 end = store.bytesBefore(last) + store.entries.at(last).image->bytes;
                    rightSize = (end - prefix - centerSize) / (last - target);
                }
            }
        }
        // Reserve fractions of bytes, not a fixed number of frames or seconds.
        // Spill a side's unused quota to the other when the movie ends there.
        const qint64 sides = std::max<qint64>(0, streamCeiling() - centerSize);
        const qint64 beforeBytes = sides / 100 * limits.beforePercent
                                 + sides % 100 * limits.beforePercent / 100;
        qint64 before = std::min<qint64>(target, beforeBytes / leftSize);
        const qint64 after = std::min<qint64>(count - 1 - target, (sides - before * leftSize) / rightSize);
        before = std::min<qint64>(target, (sides - after * rightSize) / leftSize);
        return {int(target - before), int(target + after)};
    }

    quint64 add(quint64 project, const QString &key, quint64 owner = 0) {
        std::lock_guard lock(mutex);
        const auto id = ++serial;
        if (!owner) {
            owner = id;
            owners.emplace(owner, SourceUsage{id});
            ++projects[project].streams;
        }
        ++owners.at(owner).namespaces;
        files.try_emplace(key, 0);
        streams.emplace(id, Source{id, owner, project, key, {}});
        return id;
    }

    bool preferred(const Source &s) const { return owners.at(s.owner).preferred == s.id; }

    // Protect a frame held for immediate display. A background capture gets a
    // short hand-off even if another tab is under pressure at the same time.
    bool pinned(const Source &s, int frame) const {
        return frame == s.target && ((s.project == active && preferred(s)) || Clock::now() < s.protectUntil);
    }

    Image remove(Source &s, int frame) {
        auto &store = s.store;
        auto it = store.entries.find(frame);
        const qint64 bytes = it->second.image->bytes;
        auto image = std::move(it->second.image);
        auto &list = it->second.lastViewed ? store.watched : store.unseen;
        list.erase(it->second.order);
        store.entries.erase(it);
        store.cut(frame);
        store.adjustBytes(frame, -bytes);
        used -= bytes;
        owners.at(s.owner).bytes -= bytes;
        projects.at(s.project).bytes -= bytes;
        files.at(s.file) -= bytes;
        ++s.revision;
        return image;
    }

    void detach(Source &s) {
        if (s.store.entries.empty()) return;
        owners.at(s.owner).bytes -= s.store.bytes;
        projects.at(s.project).bytes -= s.store.bytes;
        files.at(s.file) -= s.store.bytes;
        used -= s.store.bytes;
        detached.push_back(std::move(s.store));
        s.store = {};
        ++s.revision;
        wake.notify_one();
    }

    std::optional<Scope> pressure(const Source &s, qint64 incoming) const {
        if (files.at(s.file) > limits.fileBytes - incoming) return Scope::File;
        if (projects.at(s.project).bytes > limits.projectBytes - incoming) return Scope::Project;
        if (used > available() - incoming) return Scope::All;
        return {};
    }

    // Both sides of a lease are weighted by the chosen before/after shares.
    qint64 distance(const Source &s, int frame) const {
        return frame < s.target ? (qint64(s.target) - frame) * (100 - limits.beforePercent)
                                : (qint64(frame) - s.target) * limits.beforePercent;
    }

    int oldest(const Source &s) const {
        for (auto list : {&s.store.unseen, &s.store.watched})
            for (int f : *list)
                if (!pinned(s, f)) return f;
        return -1;
    }

    int selfVictim(const Source &s, int incoming) const {
        const auto &entries = s.store.entries;
        if (entries.empty()) return -1;
        const auto [lo, hi] = bounds(s, s.target, s.frameCount, s.estimate);
        auto cold = [&](int frame) { return frame < lo || frame > hi; };
        // A seek leaves old islands outside the new window. Prefer the least
        // recently viewed of those, including never-viewed prefetched frames.
        if (cold(entries.begin()->first) || cold(entries.rbegin()->first)) {
            // During ordinary playback only one or two frames slide outside
            // the window. Walk those edges before touching a huge hot LRU list.
            int inspected = 0, best = -1;
            std::pair<bool, quint64> age;
            auto inspect = [&](const auto &entry) {
                ++inspected;
                if (pinned(s, entry.first)) return;
                const auto &frame = entry.second;
                const auto rank = std::pair{frame.lastViewed != 0, frame.lastViewed ? frame.lastViewed : frame.inserted};
                if (best < 0 || rank < age) { best = entry.first; age = rank; }
            };
            for (auto it = entries.begin(); it != entries.end() && it->first < lo && inspected <= 16; ++it)
                inspect(*it);
            for (auto it = entries.rbegin(); it != entries.rend() && it->first > hi && inspected <= 16; ++it)
                inspect(*it);
            if (inspected <= 16 && best >= 0) return best;
            for (auto list : {&s.store.unseen, &s.store.watched})
                for (int f : *list)
                    if (cold(f) && !pinned(s, f)) return f;
        }
        // Actual frame sizes and shared-file contention can shrink the window.
        // Replace only a strictly more distant frame; equal-distance neighbors
        // must not continuously evict and decode one another at a full budget.
        int farthest = entries.begin()->first;
        if (distance(s, entries.rbegin()->first) > distance(s, farthest))
            farthest = entries.rbegin()->first;
        return !pinned(s, farthest) && distance(s, farthest) > distance(s, incoming) ? farthest : -1;
    }

    struct Victim { Source *source = nullptr; int frame = -1; };

    Victim victim(Scope scope, Source &requester, int incoming, bool demanded, bool maintenance = false) {
        Victim best;
        std::tuple<bool, quint64, bool, bool, quint64> score;
        const auto &project = projects.at(requester.project);
        const qint64 fair = streamCeiling() / std::max(1, project.streams);
        for (auto &[id, s] : streams) {
            if (s.store.entries.empty()) continue;
            if (scope == Scope::File && s.file != requester.file) continue;
            if (scope == Scope::Project && s.project != requester.project) continue;
            if (!maintenance && !demanded && (requester.project != active || !preferred(requester)))
                continue;
            if (!maintenance && !demanded && s.owner != requester.owner && s.project == active &&
                (owners.at(requester.owner).bytes >= fair || owners.at(s.owner).bytes <= fair)) continue;
            const int f = !maintenance && !demanded && &s == &requester ? selfVictim(s, incoming) : oldest(s);
            if (f < 0) continue;
            const auto &entry = s.store.entries.at(f);
            // Both ordinal and provisional PTS stores serve the same source. A
            // distant seek may reuse the whole lease for its new namespace.
            const bool currentNamespace = s.project != active || preferred(s);
            const auto rank = std::make_tuple(s.project == active, projects.at(s.project).activated,
                                              currentNamespace, entry.lastViewed != 0,
                                              entry.lastViewed ? entry.lastViewed : entry.inserted);
            if (!best.source || rank < score) {
                best = {&s, f};
                score = rank;
            }
        }
        return best;
    }

    bool admissible(Source &s, int frame, qint64 bytes) {
        if (s.store.entries.count(frame)) return false;
        auto scope = pressure(s, bytes);
        if (!scope) return true;
        const bool demanded = frame == s.target && preferred(s) && (s.requested || s.project == active);
        if (demanded) return true;
        if (bytes > streamCeiling()) return false;
        return victim(*scope, s, frame, false).source != nullptr;
    }

    void maintain() {
        std::unique_lock lock(mutex);
        while (!stopping) {
            wake.wait_for(lock, std::chrono::milliseconds(300),
                          [&]{ return stopping || trimRequested || !detached.empty(); });
            if (stopping) break;
            trimRequested = false;
            std::deque<StoredFrames> garbage;
            garbage.swap(detached);
            lock.unlock();
            garbage.clear(); // Destroy AVFrames outside the UI thread and cache lock.
            lock.lock();
            if (trackProcess) {
                footprint = processFootprint();
                if (footprint > 0) overhead = std::max<qint64>(0, footprint - used);
            }
            std::vector<Image> retired;
            for (auto &[id,s] : streams) {
                while (auto scope = pressure(s, 0)) {
                    auto candidate = victim(*scope, s, 0, false, true);
                    if (!candidate.source) break;
                    retired.push_back(remove(*candidate.source, candidate.frame));
                    if (retired.size() == 32) break;
                }
                if (retired.size() == 32) break;
            }
            // Bound lock holds even when a user reduces a multi-gigabyte budget.
            trimRequested = retired.size() == 32;
            lock.unlock();
            retired.clear();
            lock.lock();
        }
    }
};

FrameCachePool::FrameCachePool(FrameCacheLimits limits) : state(std::make_shared<FrameCacheState>(limits)) {}

void FrameCachePool::setLimits(FrameCacheLimits limits) {
    std::lock_guard lock(state->mutex);
    state->limits = normalized(limits);
    state->trimRequested = true;
    state->wake.notify_one();
}

FrameCacheLimits FrameCachePool::limits() const {
    std::lock_guard lock(state->mutex);
    return state->limits;
}

void FrameCachePool::setActiveProject(quint64 project) {
    std::lock_guard lock(state->mutex);
    if (state->active == project) return;
    auto prev = state->projects.find(state->active);
    if (prev != state->projects.end() && prev->second.streams == 0) state->projects.erase(prev);
    state->active = project;
    state->projects[project].activated = ++state->serial;
    state->trimRequested = true;
    state->wake.notify_one();
}

std::shared_ptr<FrameCacheStream> FrameCachePool::open(quint64 project, const QString &path) {
    return std::shared_ptr<FrameCacheStream>(new FrameCacheStream(state, state->add(project, fileKey(path))));
}

qint64 FrameCachePool::cachedBytes() const {
    std::lock_guard lock(state->mutex);
    return state->used;
}

qint64 FrameCachePool::processBytes() const {
    std::lock_guard lock(state->mutex);
    return state->footprint;
}

qint64 FrameCachePool::projectBytes(quint64 project) const {
    std::lock_guard lock(state->mutex);
    auto p = state->projects.find(project);
    return p == state->projects.end() ? 0 : p->second.bytes;
}

FrameCacheStream::FrameCacheStream(std::shared_ptr<FrameCacheState> state, quint64 id)
    : state(std::move(state)), id(id) {}

std::shared_ptr<FrameCacheStream> FrameCacheStream::standalone(const QString &path, qint64 bytes) {
    FrameCacheLimits limits{bytes, bytes, bytes, 33};
    auto state = std::make_shared<FrameCacheState>(limits, false);
    const auto id = state->add(0, fileKey(path));
    return std::shared_ptr<FrameCacheStream>(new FrameCacheStream(std::move(state), id));
}

std::shared_ptr<FrameCacheStream> FrameCacheStream::sibling() const {
    quint64 project, owner;
    QString key;
    {
        std::lock_guard lock(state->mutex);
        const auto &s = state->streams.at(id);
        project = s.project;
        owner = s.owner;
        key = s.file;
    }
    return std::shared_ptr<FrameCacheStream>(new FrameCacheStream(state, state->add(project, key, owner)));
}

void FrameCacheStream::setStandaloneBudget(qint64 bytes) {
    std::lock_guard lock(state->mutex);
    if (state->trackProcess) return;
    state->limits = normalized({bytes, bytes, bytes, state->limits.beforePercent});
    state->trimRequested = true;
    state->wake.notify_one();
}

FrameCacheStream::~FrameCacheStream() {
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    state->detach(s);
    auto &lease = state->owners.at(s.owner);
    if (--lease.namespaces == 0) {
        state->owners.erase(s.owner);
        if (--state->projects.at(s.project).streams == 0 && state->active != s.project)
            state->projects.erase(s.project);
    } else if (lease.preferred == s.id) {
        auto other = std::find_if(state->streams.begin(), state->streams.end(), [&](const auto &entry) {
            return entry.second.owner == s.owner && entry.first != id;
        });
        lease.preferred = other->first;
    }
    const auto file = s.file;
    state->streams.erase(id);
    if (state->files.at(file) == 0 && std::none_of(state->streams.begin(), state->streams.end(),
            [&](const auto &entry) { return entry.second.file == file; }))
        state->files.erase(file);
}

void FrameCacheStream::prefer() {
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    state->owners.at(s.owner).preferred = id;
}

void FrameCacheStream::setTarget(int frame) {
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    s.target = std::max(0, frame);
    s.requested = !s.store.entries.count(s.target);
}

bool FrameCacheStream::contains(int frame) const {
    std::lock_guard lock(state->mutex);
    return state->streams.at(id).store.entries.count(frame) != 0;
}

Image FrameCacheStream::image(int frame) const {
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    auto &store = s.store;
    auto it = store.entries.find(frame);
    if (it == store.entries.end()) return {};
    auto &e = it->second;
    store.watched.splice(store.watched.end(), e.lastViewed ? store.watched : store.unseen, e.order);
    e.lastViewed = ++state->serial;
    if (frame == s.target) s.protectUntil = {};
    return e.image;
}

Image FrameCacheStream::peek(int frame) const {
    std::lock_guard lock(state->mutex);
    const auto &entries = state->streams.at(id).store.entries;
    auto it = entries.find(frame);
    return it == entries.end() ? Image{} : it->second.image;
}

Image FrameCacheStream::take(int frame) {
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    if (!s.store.entries.count(frame)) return {};
    return state->remove(s, frame);
}

bool FrameCacheStream::put(int frame, Image image) {
    if (frame < 0 || !image || image->bytes <= 0) return false;
    std::vector<Image> retired;
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    auto &store = s.store;
    if (store.entries.count(frame)) return true;
    const qint64 size = image->bytes;
    const bool demanded = frame == s.target && state->preferred(s) && (s.requested || s.project == state->active);
    // Never trade useful frames for speculative data that cannot itself fit.
    if (!demanded && size > state->streamCeiling()) return false;
    while (auto scope = state->pressure(s, size)) {
        auto candidate = state->victim(*scope, s, frame, demanded);
        if (!candidate.source) {
            // A visible picture must still be deliverable with a sub-frame budget.
            if (!demanded) return false;
            break;
        }
        retired.push_back(state->remove(*candidate.source, candidate.frame));
    }
    store.unseen.push_back(frame);
    store.entries.emplace(frame, Entry{std::move(image), ++state->serial, 0, std::prev(store.unseen.end())});
    store.extend(frame);
    store.adjustBytes(frame, size);
    state->used += size;
    state->owners.at(s.owner).bytes += size;
    state->projects.at(s.project).bytes += size;
    state->files.at(s.file) += size;
    if (demanded) {
        s.requested = false;
        s.protectUntil = Clock::now() + std::chrono::milliseconds(250);
    }
    ++s.revision;
    return true;
}

bool FrameCacheStream::wants(int frame, int target, int count, qint64 estimate) const {
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    const auto [lo, hi] = state->bounds(s, target, count, estimate);
    return frame >= lo && frame <= hi && state->admissible(s, frame, std::max<qint64>(1, estimate));
}

Range FrameCacheStream::window(int target, int count, qint64 estimate) const {
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    s.frameCount = count;
    s.estimate = std::max<qint64>(1, estimate);
    return state->bounds(s, target, count, estimate);
}

int FrameCacheStream::nextMissing(int target, int count, qint64 estimate) const {
    if (count <= 0) return -1;
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    s.frameCount = count;
    s.estimate = std::max<qint64>(1, estimate);
    target = std::clamp(target, 0, count - 1);
    auto &spans = s.store.spans;
    auto right = spans.upper_bound(target);
    if (right == spans.begin() || std::prev(right)->second < target)
        return state->admissible(s, target, s.estimate) ? target : -1;
    const auto [first, last] = *std::prev(right);
    const auto [lo, hi] = state->bounds(s, target, count, s.estimate);
    // Grow two contiguous sides in proportion, even while paused or reversing.
    const bool preferBack = (qint64(target) - first) * (hi - target)
                          < (qint64(last) - target + 1) * (target - lo);
    for (bool back : {preferBack, !preferBack}) {
        if ((back && first <= lo) || (!back && last >= hi)) continue;
        int candidate = back ? first - 1 : last + 1;
        if (!state->admissible(s, candidate, s.estimate)) continue;
        if (back) {
            // Codecs decode forward. Fill a small run before the head per seek.
            int start = std::max(lo, first - 12);
            auto span = std::prev(right);
            if (span != spans.begin()) start = std::max(start, std::prev(span)->second + 1);
            if (state->admissible(s, start, s.estimate)) candidate = start;
        }
        return candidate;
    }
    return -1;
}

void FrameCacheStream::clear() {
    std::lock_guard lock(state->mutex);
    auto &s = state->streams.at(id);
    state->detach(s);
    s.requested = true;
    s.protectUntil = {};
}

qint64 FrameCacheStream::bytes() const {
    std::lock_guard lock(state->mutex);
    return state->streams.at(id).store.bytes;
}

int FrameCacheStream::count() const {
    std::lock_guard lock(state->mutex);
    return int(state->streams.at(id).store.entries.size());
}

quint64 FrameCacheStream::revision() const {
    std::lock_guard lock(state->mutex);
    return state->streams.at(id).revision;
}

QVector<Range> FrameCacheStream::ranges() const {
    std::lock_guard lock(state->mutex);
    const auto &spans = state->streams.at(id).store.spans;
    QVector<Range> result;
    result.reserve(qsizetype(spans.size()));
    for (auto [a,b] : spans) result.emplaceBack(a,b);
    return result;
}
} // namespace fv
