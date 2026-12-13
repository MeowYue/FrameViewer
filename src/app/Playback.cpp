#include "Icons.h"
#include "ProjectTabs.h"
#include "ReviewWindow.h"
#include "Timeline.h"
#include <QAudioOutput>
#include <QFileInfo>
#include <QLabel>
#include <QLoggingCategory>
#include <QMediaPlayer>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSpinBox>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <climits>

namespace fv {
Q_LOGGING_CATEGORY(audioLog, "frameviewer.audio")

void ReviewWindow::setPlaybackSpeed(const PlaybackSpeed &speed) {
    const auto &previous = m_scene.playbackSpeed;
    if (speed == previous || !speed.isValid())
        return;
    const double oldRate = previous.effectiveAt(m_scene.frame);
    const double newRate = speed.effectiveAt(m_scene.frame);
    if (m_direction && oldRate != newRate) {
        // Preserve the fraction of this frame still to be shown.
        const double now = m_clock.nsecsElapsed() / 1.e6;
        const double remaining = std::clamp((m_next - now) * m_scene.fps * oldRate / 1000., 0., 1.);
        m_next = now + remaining * 1000. / (m_scene.fps * newRate);
    }
    m_scene.playbackSpeed = speed;
    markDirty();
    syncPlaybackSpeedControls();
    if (m_direction == 1 && oldRate != newRate)
        syncAudio(true);
}

bool ReviewWindow::updateMetadata() {
    bool changed = false;
    const auto now = m_clock.elapsed();
    for (int i = 0; i < int(m_sources.size()); i++) {
        auto &s = m_sources[i];
        if (!s.info.error.isEmpty())
            continue;
        auto next = s.media->info();
        const auto &clip = m_scene.clips[i];
        const auto crossed = [&](int ordinal) {
            return s.info.indexedFrames <= ordinal && ordinal < next.indexedFrames;
        };
        const bool trimBecameKnown = crossed(clip.in) ||
            (clip.out >= 0 && clip.out < INT_MAX && crossed(clip.out + 1));
        const bool structural = trimBecameKnown || next.ready != s.info.ready ||
            next.indexComplete != s.info.indexComplete || next.indexRevision != s.info.indexRevision ||
            next.error != s.info.error;
        const bool boundsChanged = next.frameCount != s.info.frameCount || next.durationSeconds != s.info.durationSeconds;
        // Containers without a duration grow their provisional extent with every
        // decoded frame. Rebuilding the editor at decoder speed stalls scrubbing.
        if (!structural && (!boundsChanged || now - m_indexUiTime < 180)) {
            s.info.indexedFrames = next.indexedFrames;
            continue;
        }
        s.info = next;
        changed = true;
        if (!next.ready || next.frameCount < 1)
            continue;
        auto &c = m_scene.clips[i];
        if (next.indexComplete) {
            c.in = std::clamp(c.in, 0, next.frameCount - 1);
            if (c.out >= 0)
                c.out = std::clamp(c.out, c.in, next.frameCount - 1);
        }
        const int l = qBound(0, c.crop.left(), next.width - 1), t = qBound(0, c.crop.top(), next.height - 1);
        c.crop = {l, t, qBound(0, c.crop.right(), next.width - l - 1),
                  qBound(0, c.crop.bottom(), next.height - t - 1)};
    }
    if (m_followRate) {
        // Preserve import order even when a later source opens first.
        for (const auto &s : m_sources) {
            if (!s.info.error.isEmpty() || s.info.stillImage) continue;
            if (s.info.ready && isValidProjectRate(s.info.fps)) {
                m_scene.fps = s.info.fps;
                m_followRate = false;
                changed = true;
            }
            break;
        }
    }
    if (changed) {
        m_indexUiTime = now;
        rebuildList();
        updateRange();
        updateEditor();
        m_renderDirty = true;
    }
    return changed;
}
QVector<int> ReviewWindow::visibleIndices() const {
    return m_isolatedSource >= 0 ? QVector<int>{m_isolatedSource} : layoutIndices();
}
QVector<int> ReviewWindow::layoutIndices() const {
    QVector<int> ids;
    if (m_sources.empty())
        return ids;
    if (m_scene.mode == int(CompareMode::Tiles)) {
        for (int i = 0; i < int(m_sources.size()); i++)
            ids.append(i);
    } else {
        ids.append(m_scene.primary);
        if (m_scene.mode >= 2 && m_sources.size() > 1)
            ids.append(m_scene.reference);
    }
    if (m_isolatedSource >= 0 && !ids.contains(m_isolatedSource))
        return {m_isolatedSource};
    return ids;
}
bool ReviewWindow::present() {
    if (m_sources.empty()) {
        m_canvas->setSources({});
        m_annotationFrame.reset();
        m_canvas->setAnnotationFrame(std::nullopt);
        updatePencilUndo();
        m_renderDirty = false;
        m_presented = 0;
        m_status->setText("就绪");
        return true;
    }
    std::vector<CanvasSource> frames;
    bool ready = true, loading = false;
    const auto visible = layoutIndices();
    frames.reserve(visible.size());
    for (int i : visible) {
        auto &s = m_sources[i];
        const auto &c = m_scene.clips[i];
        CanvasSource entry;
        if (m_isolatedSource >= 0 && m_isolatedSource != i) {
            // Keep the tile geometry stable without waiting for hidden sources to decode.
            entry.projectIndex = i;
            frames.push_back(std::move(entry));
            continue;
        }
        int frame = displayFrame(i, m_scene.frame);
        entry.label = sourceTag(i) + "   " + QFileInfo(c.path).completeBaseName();
        entry.projectIndex = i;
        entry.sourceFrame = frame;
        entry.transform = c.transform;
        const bool waitingForIndex = !s.info.indexComplete && s.info.ready &&
            m_scene.frame >= c.offset && (m_scene.frame <= endFrame(i) || m_scene.frame > m_last) && frame < 0;
        if ((frame >= 0 || waitingForIndex) && s.info.error.isEmpty()) {
            const int direction = m_direction ? m_direction : m_hint;
            if (frame >= 0) {
                s.media->request(frame, direction);
                entry.frame = s.media->image(frame);
            } else {
                const double seconds = sourceSeconds(i, m_scene.frame);
                // Unknown ordinal on a VFR seek: ask for the actual picture
                // covering the source timestamp. Never infer its ordinal from fps.
                if (m_scene.frame <= endFrame(i) && std::isfinite(seconds) && (c.out < 0 || c.out < s.info.indexedFrames))
                    entry.frame = s.media->imageAtTime(seconds, direction);
                if (entry.frame)
                    entry.sourceFrame = entry.frame->ordinal;
            }
            if (!m_direction && entry.sourceFrame >= 0)
                entry.label += QString("   ·   帧 %1").arg(entry.sourceFrame);
            if (!entry.frame)
                ready = false;
            const auto &m = c.crop;
            entry.crop = QRectF(double(m.left()) / s.info.width, double(m.top()) / s.info.height,
                                double(s.info.width - m.left() - m.right()) / s.info.width,
                                double(s.info.height - m.top() - m.bottom()) / s.info.height);
        } else if (!s.info.ready && s.info.error.isEmpty()) {
            ready = false;
            loading = true;
        }
        // A worker can replace a container index with decoded timestamps during
        // the separate time lookup and cache read above. Keep the last complete
        // picture until all ordinals belong to the same index we mapped against.
        if (s.info.ready && !s.media->hasIndex(s.info.indexRevision))
            ready = false;
        frames.push_back(std::move(entry));
    }
    if (!ready) {
        m_status->setText(loading ? "正在建立帧索引…" : QString("正在定位工程帧 %1…").arg(m_scene.frame));
        return false;
    }
    m_canvas->setSources(std::move(frames), m_scene.frame, m_direction);
    if (m_fitPending) {
        m_fitPending = false;
        m_canvas->fitSelectedSource();
    }
    m_presented = m_scene.frame;
    if (m_annotationFrame != m_presented) {
        m_annotationFrame = m_presented;
        m_canvas->setAnnotationFrame(m_annotationFrame);
        updatePencilUndo();
    }
    m_renderDirty = false;
    const int edited = editorIndex();
    if (m_sources[edited].info.ready)
        updateSourceFrameLabel(edited);
    const auto [first, last] = playbackRange();
    m_status->setText(first > last      ? "当前素材没有公共播放区间"
                      : m_direction > 0 ? "正向播放"
                      : m_direction < 0 ? "反向播放"
                                        : "已暂停");
    return true;
}
void ReviewWindow::invalidate() {
    m_renderDirty = true;
    m_presented = -1;
    pump();
}
void ReviewWindow::schedule() {
    const bool active = !m_tabs || m_tabs->activeProject() == this;
    if (m_sources.empty() && !active) {
        m_timer.stop();
        return;
    }
    const int interval = m_sources.empty() ? 500 : m_direction ? 4 : m_renderDirty ? 8 : 180;
    if (!m_timer.isActive() || m_timer.interval() != interval)
        m_timer.start(interval);
}
void ReviewWindow::pump() {
    updateMetadata();
    const double now = double(m_clock.nsecsElapsed()) / 1.e6;
    if (m_direction && !m_renderDirty && now >= m_next && !m_canvas->awaitingVideoPresentation()) {
        int next = m_scene.frame + m_direction;
        auto [first, last] = playbackRange();
        if (first > last) {
            setPlayback(0);
            return;
        }
        if (next < first || next > last) {
            if (!m_scene.loop) {
                setPlayback(0);
                return;
            }
            next = m_direction > 0 ? first : last;
            m_audioNeedsSeek = true;
            m_next = now;
        } else {
            const auto &speed = m_scene.playbackSpeed;
            const double factor = speed.effectiveAt(m_scene.frame);
            if (factor > 1.) {
                // A fast review can run faster than the monitor. Skip only within
                // the current speed interval and always land on a crossed boundary.
                const double interval = 1000. / (m_scene.fps * factor);
                const int boundary = speed.nextBoundary(m_scene.frame, m_direction, m_direction > 0 ? last : first);
                const int extra = int(std::min(std::floor((now - m_next) / interval),
                                               double(std::abs(boundary - next))));
                next += extra * m_direction;
                m_next += extra * interval;
            }
        }
        setPosition(next);
        m_next += 1000. / (m_scene.fps * m_scene.playbackSpeed.effectiveAt(next));
    }
    if (m_renderDirty) {
        if (present()) {
            const double committedAt = double(m_clock.nsecsElapsed()) / 1.e6;
            // Give slow and normal-speed frames time on screen after a late commit.
            // Fast playback can follow the clock again as soon as decoding catches up.
            if (m_direction) {
                const double factor = m_scene.playbackSpeed.effectiveAt(m_scene.frame);
                const double interval = 1000. / (m_scene.fps * factor);
                if ((factor <= 1. || m_waitingForPlaybackFrame) && m_next - committedAt < interval / 2)
                    m_next = committedAt + interval;
            }
            m_waitingForPlaybackFrame = false;
        } else {
            m_waitingForPlaybackFrame = m_direction != 0;
            if (m_player && m_player->playbackState() == QMediaPlayer::PlayingState)
                m_player->pause();
        }
    }
    if (m_direction && !m_renderDirty)
        syncAudio(false);
    if (now - m_statTime >= 300 || (m_sources.empty() && m_statTime < 0)) {
        if (!m_tabs || m_tabs->activeProject() == this)
            updateCacheDisplay();
        m_statTime = qint64(now);
    }
    schedule();
}
void ReviewWindow::updateCacheDisplay() {
    const auto resident = m_cachePool->processBytes();
    const auto mib = [](qint64 bytes) { return (bytes + (1 << 19)) >> 20; };
    const auto process = resident > 0 ? QString("%1 MiB").arg(mib(resident)) : QStringLiteral("—");
    m_cache->setText(QString("内存 %1  ·  帧缓存 %2 MiB").arg(process).arg(mib(m_cachePool->cachedBytes())));
    m_cache->setToolTip(QString("当前工程的帧缓存：%1 MiB").arg(mib(m_cachePool->projectBytes(cacheProjectId()))));
    QVector<quint64> versions;
    for (const auto &s : m_sources)
        versions.append(s.media->cacheRevision());
    if (!versions.isEmpty() && versions == m_cacheVersions)
        return;
    m_cacheVersions = std::move(versions);
    QVector<QVector<Lane>> lanes(m_sources.size());
    for (int i = 0; i < lanes.size(); ++i) {
        const auto &s = m_sources[i];
        if (!s.info.ready)
            continue;
        if (s.info.stillImage) {
            if (s.media->cachedFrames()) lanes[i].append({m_first, m_last});
            continue;
        }
        const auto &c = m_scene.clips[i];
        const auto origin = clipStartSeconds(i);
        if (!std::isfinite(origin))
            continue;
        const int last = endFrame(i);
        for (auto [begin, end] : s.media->cachedTimeRanges()) {
            // Seconds cover [begin,end); the timeline displays inclusive project ticks.
            const auto tick = [&](double seconds) {
                const double time = (seconds - origin - c.phaseSeconds) * m_scene.fps;
                return std::ceil(snapTick(time, seconds * m_scene.fps)) + c.offset;
            };
            const double firstTick = std::max(double(c.offset), tick(begin));
            const double lastTick = std::min(double(last), tick(end) - 1.);
            if (firstTick <= lastTick)
                lanes[i].append({int(firstTick), int(lastTick)});
        }
    }
    m_timeline->setReadyRanges(std::move(lanes));
}
void ReviewWindow::setPosition(int frame) {
    int before = m_scene.frame;
    m_scene.frame = std::clamp(frame, m_first, m_last);
    m_canvas->tracePosition(m_scene.frame, m_direction);
    if (m_scene.frame > before)
        m_hint = 1;
    else if (m_scene.frame < before)
        m_hint = -1;
    m_renderDirty = true;
    m_timeline->setFrame(m_scene.frame);
    QScopedValueRollback guard(m_updating, true);
    m_frame->setValue(m_scene.frame);
}
void ReviewWindow::seek(int frame) {
    updatePlayback(0);
    setPosition(frame);
    pump();
}
void ReviewWindow::setPlayback(int direction) {
    if (updatePlayback(direction))
        pump();
}
bool ReviewWindow::updatePlayback(int direction) {
    direction = std::clamp(direction, -1, 1);
    if (direction && (m_sources.empty() ||
                      std::none_of(m_sources.begin(), m_sources.end(), [](auto &s) { return s.info.ready; })))
        return false;
    if (direction == m_direction)
        return false;
    if (m_playbackBeforePan) {
        m_playbackBeforePan.reset();
        syncFocusControls();
    }
    m_direction = direction;
    m_hint = direction;
    if (direction) {
        auto [first, last] = playbackRange();
        if (first > last) {
            m_direction = 0;
            m_status->setText("当前素材没有公共播放区间");
            return false;
        }
        if (direction > 0 && (m_scene.frame >= last || m_scene.frame < first))
            setPosition(first);
        if (direction < 0 && (m_scene.frame <= first || m_scene.frame > last))
            setPosition(last);
    }
    m_waitingForPlaybackFrame = false;
    m_next = m_clock.nsecsElapsed() / 1.e6 + 1000. / (m_scene.fps * m_scene.playbackSpeed.effectiveAt(m_scene.frame));
    m_play->setIcon(icon(direction ? Glyph::Pause : Glyph::Play, theme::white));
    m_reverse->setIcon(icon(Glyph::Reverse, direction < 0 ? theme::accent : theme::ink));
    m_renderDirty = true;
    if (direction <= 0)
        stopAudio();
    return true;
}
void ReviewWindow::stopAudio() {
    if (m_player)
        m_player->pause();
}
void ReviewWindow::syncAudio(bool force) {
    int i = m_isolatedSource >= 0 ? m_isolatedSource : m_scene.primary;
    if (m_direction != 1 || !m_scene.sound || !source(i) || !m_sources[i].info.hasAudio || m_renderDirty ||
        m_scene.frame < m_scene.clips[i].offset || m_scene.frame > endFrame(i) ||
        !std::isfinite(clipStartSeconds(i))) {
        stopAudio();
        return;
    }
    if (!m_player) {
        m_player = new QMediaPlayer(this);
        connect(m_player, &QMediaPlayer::errorOccurred, this,
                [this](QMediaPlayer::Error code, const QString &message) {
            qCCritical(audioLog) << "Audio playback failed:" << m_player->source().toLocalFile() << code << message;
        });
        m_audio = new QAudioOutput(this);
        m_player->setAudioOutput(m_audio);
    }
    const auto &clip = m_scene.clips[i];
    if (m_audioPath != clip.path) {
        m_player->setSource(QUrl::fromLocalFile(clip.path));
        m_audioPath = clip.path;
        m_requestedAudioRate = 0.;
        force = true;
    }
    const double rate = m_scene.playbackSpeed.effectiveAt(m_scene.frame);
    if (rate != m_requestedAudioRate) {
        m_requestedAudioRate = rate;
        m_player->setPlaybackRate(rate);
        force = true;
    }
    auto state = m_player->mediaStatus();
    if (state == QMediaPlayer::InvalidMedia)
        return;
    qint64 pos =
        qRound64(1000 * (m_sources[i].info.mediaStartSeconds + m_sources[i].media->timeAtFrame(clip.in) +
                         clip.phaseSeconds + (double(m_scene.frame) - clip.offset) / m_scene.fps));
    auto now = m_clock.elapsed();
    auto paused = m_player->playbackState() != QMediaPlayer::PlayingState;
    if (force || paused || m_audioNeedsSeek || (now - m_audioCheck >= 350 && std::abs(m_player->position() - pos) > 110)) {
        m_player->setPosition(qMax<qint64>(0, pos));
        m_audioCheck = now;
        m_audioNeedsSeek = false;
    }
    if (paused)
        m_player->play();
}
} // namespace fv
