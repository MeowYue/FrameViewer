import AVFoundation
import Combine
import UIKit

struct ReviewMovie: Identifiable {
    let id: Int
    let clip: ReviewClip
    let player: AVPlayer
    let size: CGSize
    let start, end: Double
    let issue: String?

    func phase(fps: Double) -> Double {
        min(max(0, clip.phaseSeconds ?? 0), (1 / fps).nextDown)
    }

    func lastFrame(fps: Double) -> Int {
        let ticks = (end - start - phase(fps: fps)) * fps
        let nearest = ticks.rounded()
        let tolerance = 4 * Double.ulpOfOne * max(1, abs(ticks), abs(end * fps))
        let count = max(0, ceil(abs(ticks - nearest) <= tolerance ? nearest : ticks))
        return min(1_000_000_000, (clip.offset ?? 0) + Int(count) - 1)
    }
}

@MainActor
final class ReviewTimeline: NSObject, ObservableObject {
    @Published private(set) var movies: [ReviewMovie] = []
    @Published private(set) var frame = 0
    @Published private(set) var playing = false
    @Published private(set) var loading = true
    private(set) var fps = 24.0
    private(set) var first = 0, last = 0
    private var playFirst = 0, playLast = 0
    private var loop = true
    private(set) var speed = ReviewPlaybackSpeed()
    private var sectionRate = 1.0
    private var nextBoundary: Int?
    private var nextClipStart: Int?
    private var anchorFrame = 0
    private var anchorHost: Double = 0
    private var display: CADisplayLink?
    private var observers: [NSKeyValueObservation] = []
    private var targets: [Int: CMTime] = [:]
    private var seeking = Set<Int>()
    private var waitingToStart = false
    @Published var playbackError: String?

    private static func trimmedRange(_ track: AVAssetTrack, asset: AVAsset, clip: ReviewClip) async throws -> (Double, Double) {
        let timeRange = try await track.load(.timeRange)
        let start = timeRange.start.seconds, end = CMTimeRangeGetEnd(timeRange).seconds
        guard start.isFinite, end.isFinite, end > start, end - start < 1e9 else { throw PackageError.invalid("视频时长") }
        let inFrame = min(Int(Int32.max), max(0, clip.in ?? 0)), out = min(Int(Int32.max), clip.out ?? -1)
        if inFrame == 0 && out < 0 { return (start, end) }
        if let first = track.makeSampleCursor(presentationTimeStamp: timeRange.start) {
            func sample(_ index: Int, beyondLast: Bool) -> Double {
                guard let c = first.copy() as? AVSampleCursor else { return beyondLast ? end : start }
                let advanced = c.stepInPresentationOrder(byCount: Int64(index))
                return advanced < index && beyondLast ? end : c.presentationTimeStamp.seconds
            }
            return (sample(inFrame, beyondLast: false), out < 0 ? end : sample(max(inFrame, out) + 1, beyondLast: true))
        }
        // Some demuxers do not vend a sample cursor. Read compressed sample timestamps without decoding pixels.
        let indexing = Task.detached {
            let reader = try AVAssetReader(asset: asset)
            let output = AVAssetReaderTrackOutput(track: track, outputSettings: nil)
            output.alwaysCopiesSampleData = false
            guard reader.canAdd(output) else { throw PackageError.invalid("视频索引") }
            reader.add(output)
            guard reader.startReading() else { throw reader.error ?? PackageError.invalid("视频索引") }
            var pts: [Double] = []
            while let time = autoreleasepool(invoking: { output.copyNextSampleBuffer().map { CMSampleBufferGetPresentationTimeStamp($0).seconds } }) {
                try Task.checkCancellation()
                if time.isFinite { pts.append(time) }
            }
            guard reader.status == .completed, !pts.isEmpty else { throw reader.error ?? PackageError.invalid("视频索引") }
            pts.sort()
            return (pts[min(inFrame, pts.count - 1)], out < 0 || max(inFrame, out) >= pts.count - 1 ? end : pts[max(inFrame, out) + 1])
        }
        return try await withTaskCancellationHandler { try await indexing.value } onCancel: { indexing.cancel() }
    }

    func prepare(_ project: ReviewProject) async {
        stop()
        loading = true
        observers.removeAll()
        targets.removeAll()
        seeking.removeAll()
        movies.removeAll()
        let s = project.scene
        speed = s.playbackSpeed
        fps = s.fps ?? 24
        loop = s.loop ?? true
        var loaded: [ReviewMovie] = []
        for (i, clip) in s.clips.enumerated() {
            if Task.isCancelled { return }
            let asset = AVURLAsset(url: project.directory.appendingPathComponent(clip.path),
                                   options: [AVURLAssetPreferPreciseDurationAndTimingKey: true])
            do {
                guard let track = try await asset.loadTracks(withMediaType: .video).first else { throw PackageError.invalid("视频轨道") }
                let size = try await track.load(.naturalSize)
                let rotation = try await track.load(.preferredTransform)
                let oriented = CGRect(origin: .zero, size: size).applying(rotation).standardized.size
                let (start, end) = try await Self.trimmedRange(track, asset: asset, clip: clip)
                guard start.isFinite, end.isFinite, end > start, end - start < 1e9 else {
                    throw PackageError.invalid("剪辑时间范围")
                }
                let item = AVPlayerItem(asset: asset)
                item.forwardPlaybackEndTime = CMTime(seconds: end, preferredTimescale: 1_000_000_000)
                let player = AVPlayer(playerItem: item)
                player.automaticallyWaitsToMinimizeStalling = false
                player.isMuted = !(s.sound ?? true) || i != (s.primary ?? 0)
                loaded.append(ReviewMovie(id: i, clip: clip, player: player, size: oriented, start: start, end: end, issue: nil))
            } catch {
                loaded.append(ReviewMovie(id: i, clip: clip, player: AVPlayer(), size: CGSize(width: 16, height: 9),
                                          start: 0, end: 0, issue: "无法播放 " + URL(fileURLWithPath: clip.path).lastPathComponent))
            }
        }
        if Task.isCancelled { return }
        let playable = loaded.filter { $0.issue == nil }
        first = min(max(-100_000_000, min(0, s.timelineStart ?? 0)), playable.compactMap { $0.clip.offset }.min() ?? 0)
        last = max(0, playable.map { $0.lastFrame(fps: fps) }.max() ?? 0)
        movies = loaded
        let visible = visibleMovies(scene: s)
        playFirst = first
        playLast = last
        if s.overlapOnly == true {
            playFirst = max(first, visible.map { $0.clip.offset ?? 0 }.max() ?? first)
            playLast = min(last, visible.map { $0.lastFrame(fps: fps) }.min() ?? last)
        }
        observers = loaded.compactMap { movie in
            movie.player.currentItem?.observe(\.status, options: [.initial, .new]) { [weak self] item, _ in
                Task { @MainActor in
                    guard let self, self.movies.indices.contains(movie.id),
                          self.movies[movie.id].player.currentItem === item else { return }
                    if item.status == .failed {
                        self.targets[movie.id] = nil
                        self.playbackError = item.error?.localizedDescription ?? "系统无法解码此视频"
                    } else { self.advanceSeek(movie) }
                    self.beginIfPositioned()
                }
            }
        }
        seek(s.frame ?? first)
        loading = false
    }

    func visibleMovies(scene: ReviewScene) -> [ReviewMovie] {
        guard !movies.isEmpty else { return [] }
        let mode = scene.mode ?? 1
        if mode == 1 { return movies }
        let a = min(max(0, scene.primary ?? 0), movies.count - 1)
        if mode < 2 || movies.count == 1 { return [movies[a]] }
        var b = min(max(0, scene.reference ?? 1), movies.count - 1)
        if a == b { b = a == 0 ? 1 : 0 }
        return [movies[a], movies[b]]
    }

    private func sourceTime(_ movie: ReviewMovie, at frame: Int) -> CMTime {
        let offset = movie.clip.offset ?? 0
        let elapsed = frame < offset ? 0 : movie.phase(fps: fps) + Double(frame - offset) / fps
        let seconds = min(movie.end, movie.start + elapsed)
        let time = CMTime(seconds: seconds, preferredTimescale: 1_000_000_000)
        // AVPlayer displays the sample containing this instant. Rounding a
        // fractional frame boundary down by even one nanosecond picks the previous sample.
        if time.seconds < seconds { return CMTime(value: time.value + 1, timescale: time.timescale) }
        return time
    }
    func seek(_ requested: Int) {
        stop()
        frame = min(last, max(first, requested))
        positionPlayers()
    }
    private func positionPlayers() {
        for movie in movies where movie.issue == nil && movie.player.currentItem?.status != .failed {
            if frame > movie.lastFrame(fps: fps) && frame >= (movie.clip.offset ?? 0) {
                targets[movie.id] = nil
                continue
            }
            targets[movie.id] = sourceTime(movie, at: frame)
            advanceSeek(movie)
        }
    }
    private func advanceSeek(_ movie: ReviewMovie) {
        let id = movie.id
        // Keep one exact seek in flight per player. A scrub replaces its destination
        // without repeatedly cancelling the decoder before it can display a frame.
        guard let time = targets[id], movie.player.currentItem?.status == .readyToPlay,
              seeking.insert(id).inserted else { return }
        movie.player.seek(to: time, toleranceBefore: .zero, toleranceAfter: .zero) { [weak self] finished in
            Task { @MainActor in
                guard let self, self.movies.indices.contains(id), self.movies[id].player === movie.player else { return }
                self.seeking.remove(id)
                if self.targets[id] == time {
                    self.targets[id] = nil
                    if !finished && movie.player.currentItem?.status != .failed {
                        self.stop()
                        self.playbackError = "未能定位视频帧，请重试。"
                    }
                }
                self.advanceSeek(movie)
                self.beginIfPositioned()
            }
        }
    }
    func toggle() {
        if playing { seek(frame); return }
        guard playLast >= playFirst, !loading, movies.contains(where: { $0.issue == nil }) else { return }
        start(at: frame >= playLast || frame < playFirst ? playFirst : frame)
    }
    private func start(at value: Int) {
        stop()
        frame = value
        playing = true
        waitingToStart = true
        positionPlayers()
        beginIfPositioned()
    }
    private func beginIfPositioned() {
        guard waitingToStart, targets.isEmpty else { return }
        waitingToStart = false
        guard movies.contains(where: { $0.player.currentItem?.status == .readyToPlay }) else { stop(); return }
        anchor(at: frame, host: CMClockGetTime(CMClockGetHostTimeClock()).seconds)
        synchronizePlayers(at: frame, previous: nil)
        let link = CADisplayLink(target: self, selector: #selector(updateFrame))
        link.add(to: .main, forMode: .common)
        display = link
    }

    private func anchor(at tick: Int, host: Double) {
        anchorFrame = tick
        anchorHost = host
        (sectionRate, nextBoundary) = speed.section(at: tick)
    }

    private func hostTime(at tick: Int) -> Double {
        anchorHost + Double(tick - anchorFrame) / (fps * sectionRate)
    }

    func apply(speed newSpeed: ReviewPlaybackSpeed) {
        guard speed != newSpeed else { return }
        if display != nil { updateFrame() }
        guard playing, display != nil else { speed = newSpeed; return }
        let now = CMClockGetTime(CMClockGetHostTimeClock()).seconds
        let fraction = min(1, max(0, (now - hostTime(at: frame)) * fps * sectionRate))
        speed = newSpeed
        anchor(at: frame, host: now)
        anchorHost -= fraction / (fps * sectionRate)
        synchronizePlayers(at: frame, previous: nil)
    }

    // An AVPlayer runs freely within a constant-rate section. Only a new section
    // or a clip's first active frame needs a new source-time / host-time pair.
    private func synchronizePlayers(at tick: Int, previous: Int?) {
        if previous != nil, nextClipStart.map({ tick < $0 }) ?? true { return }
        nextClipStart = nil
        let when = CMTime(seconds: hostTime(at: tick), preferredTimescale: 1_000_000_000)
        for movie in movies where movie.issue == nil {
            let offset = movie.clip.offset ?? 0
            if offset > tick {
                nextClipStart = min(nextClipStart ?? offset, offset)
                continue
            }
            guard previous.map({ $0 < offset }) ?? true, tick <= movie.lastFrame(fps: fps),
                  movie.player.currentItem?.status == .readyToPlay else { continue }
            movie.player.setRate(Float(sectionRate), time: sourceTime(movie, at: tick), atHostTime: when)
        }
    }

    @objc private func updateFrame() {
        guard playing, !waitingToStart else { return }
        let now = CMClockGetTime(CMClockGetHostTimeClock()).seconds
        var crossedBoundary = false
        while let boundary = nextBoundary, boundary <= playLast {
            let boundaryHost = hostTime(at: boundary)
            guard now >= boundaryHost else { break }
            // Use the exact boundary time even when a display callback arrives late.
            anchor(at: boundary, host: boundaryHost)
            crossedBoundary = true
        }
        let elapsed = max(0, now - anchorHost)
        let next = anchorFrame + Int(min(Double(playLast + 1 - anchorFrame), floor(elapsed * fps * sectionRate)))
        if next > playLast {
            if loop { start(at: playFirst) } else { seek(playLast) }
        } else if frame != next || crossedBoundary {
            let previous = frame
            frame = next
            synchronizePlayers(at: next, previous: crossedBoundary ? nil : previous)
        }
    }
    func stop() {
        display?.invalidate()
        display = nil
        waitingToStart = false
        if playing { for movie in movies { movie.player.pause() } }
        playing = false
    }
}
