#include "TimedFrameCache.h"
#include "VideoSource.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace fv {
namespace {
double adjusted(double t) { return t + 4 * std::numeric_limits<double>::epsilon() * std::abs(t); }
}
TimedFrameCache::TimedFrameCache(std::shared_ptr<FrameCacheStream> value) : stream(std::move(value)) {}

void TimedFrameCache::focus(double seconds, double fps, int count)
{
    stream->prefer();
    stream->setTarget(slotAt(seconds, fps, count));
    targetTime = seconds;
}

int TimedFrameCache::slotAt(double t, double fps, int count) const
{
    auto existing = samples.upper_bound(adjusted(t));
    if (existing != samples.begin()) {
        --existing;
        if (adjusted(t) < existing->second.end) return existing->second.slot;
    }
    return int(std::clamp(std::round(t * fps), 0., double(count - 1)));
}

int TimedFrameCache::availableSlot(double seconds, double fps, int count) const
{
    const int slot = int(std::clamp(std::round(seconds * fps), 0., double(count - 1)));
    if (!stream->contains(slot)) return slot;
    // A burst of VFR pictures may share a nominal scheduling slot. Pick the
    // nearest free neighbor, including behind the burst near the end of the movie.
    const auto occupied = stream->ranges();
    auto run = std::lower_bound(occupied.begin(), occupied.end(), slot,
                                [](const auto &r, int value) { return r.second < value; });
    if (run == occupied.end() || slot < run->first) return slot;
    const int left = run->first - 1;
    const int right = run->second + 1;
    if (left >= 0 && (right >= count || slot - left < right - slot)) return left;
    return right < count ? right : -1;
}

std::shared_ptr<const VideoFrame> TimedFrameCache::image(double t, bool viewed) const
{
    auto it = samples.upper_bound(adjusted(t));
    if (it == samples.begin()) return {};
    --it;
    if (adjusted(t) >= it->second.end) return {};
    return viewed ? stream->image(it->second.slot) : stream->peek(it->second.slot);
}

void TimedFrameCache::extend(double first, double end)
{
    auto next = spans.upper_bound(first);
    if (next != spans.begin()) {
        auto prev = std::prev(next);
        if (prev->second >= first) {
            first = prev->first;
            end = std::max(end, prev->second);
            spans.erase(prev);
        }
    }
    while (next != spans.end() && next->first <= end) {
        end = std::max(end, next->second);
        next = spans.erase(next);
    }
    spans.emplace_hint(next, first, end);
}

void TimedFrameCache::refresh()
{
    const auto revision = stream->revision();
    if (revision == spanRevision) return;
    spans.clear();
    const auto resident = stream->ranges();
    for (auto it = samples.begin(); it != samples.end(); ) {
        const int slot = it->second.slot;
        auto span = std::lower_bound(resident.begin(), resident.end(), slot,
                                     [](const auto &r, int k) { return r.second < k; });
        if (span == resident.end() || span->first > slot) {
            slotStarts.erase(slot);
            it = samples.erase(it);
        } else {
            extend(it->first, it->second.end);
            ++it;
        }
    }
    spanRevision = revision;
}

void TimedFrameCache::store(double first, double end, std::shared_ptr<const VideoFrame> image,
                           double interest, double fps, int count)
{
    if (!(end > first) || !image || count < 1) return;
    // Neighbouring VFR samples can map to the same nominal slot. Keep separate
    // exact intervals and resolve collisions locally rather than aliasing pictures.
    auto known = samples.find(first);
    int slot;
    if (known != samples.end()) {
        slot = known->second.slot;
        if (stream->contains(slot)) return;
    } else {
        slot = availableSlot(first, fps, count);
        if (slot < 0) return;
        if (auto stale = slotStarts.find(slot); stale != slotStarts.end()) {
            samples.erase(stale->second);
            slotStarts.erase(stale);
        }
    }
    const bool demanded = first <= adjusted(interest) && adjusted(interest) < end;
    if (demanded || targetTime != interest) {
        stream->setTarget(demanded ? slot : slotAt(interest, fps, count));
        targetTime = interest;
    }
    if (!demanded && !stream->wants(slot, slotAt(interest, fps, count), count, image->bytes)) return;
    const auto before = stream->revision();
    if (!stream->put(slot, std::move(image))) return;
    samples[first] = {end,slot};
    slotStarts[slot] = first;
    const auto after = stream->revision();
    if (before == spanRevision && after == before + 1) {
        extend(first,end);
        spanRevision = after;
    }
}

std::pair<double,double> TimedFrameCache::timeWindow(double interest, double fps, int count, qint64 frameBytes) const
{
    const int target = slotAt(interest, fps, count);
    const auto [lo,hi] = stream->window(target, count, frameBytes);
    return {std::max(0., interest - std::max(0, target - lo) / fps),
            interest + std::max(0, hi - target) / fps};
}

std::optional<TimedFrameCache::Batch> TimedFrameCache::nextBatch(double interest, double fps, double duration,
                                                               int count, qint64 frameBytes)
{
    refresh();
    auto covering = spans.upper_bound(adjusted(interest));
    if (covering == spans.begin() || adjusted(interest) >= std::prev(covering)->second)
        return Batch{interest, interest};
    const auto [first,end] = *std::prev(covering);
    const int target = slotAt(interest, fps, count);
    if (targetTime != interest) {
        stream->setTarget(target);
        targetTime = interest;
    }
    const auto [lo,hi] = stream->window(target, count, frameBytes);
    // Decode short contiguous batches from each boundary, alternating according
    // to the user's byte-share ratio. A keyframe seek supplies the preceding GOP.
    const double before = std::max(0, target - lo) / fps, after = std::max(0, hi - target) / fps;
    const double left = std::max(0., interest - before), right = std::min(duration, interest + after);
    const bool chooseLeft = before > 0 && (interest - first) * after < (end - interest) * before;
    for (bool previous : {chooseLeft, !chooseLeft}) {
        if (previous && first <= left) continue;
        if (!previous && end >= right) continue;
        const double wanted = previous ? std::max(left, first - .25) : std::min(right, end + .25);
        const int probe = availableSlot(previous ? std::max(left, first - 1. / fps) : end, fps, count);
        // Stopping at the backward seek point leaves a gap before first.
        // The unchanged boundary would then schedule the same seek forever.
        if (probe >= 0 && stream->wants(probe, target, count, frameBytes))
            return Batch{wanted, previous ? first : wanted};
    }
    return {};
}

QVector<std::pair<double,double>> TimedFrameCache::ranges()
{
    refresh();
    return {spans.begin(), spans.end()};
}

void TimedFrameCache::promote(FrameCacheStream &destination, const std::function<int(const VideoFrame &)> &identify)
{
    for (const auto &[slot,time] : slotStarts) {
        auto image = stream->take(slot);
        if (!image) continue;
        const int ordinal = identify(*image);
        if (ordinal < 0 || destination.contains(ordinal)) continue;
        auto copy = std::make_shared<VideoFrame>(*image);
        copy->ordinal = ordinal;
        destination.put(ordinal, std::move(copy));
    }
}
} // namespace fv
