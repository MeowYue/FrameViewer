// Real AVFoundation tracks with known sample timestamps; no iPhone, simulator or ffmpeg dependency.
import AVFoundation
import Foundation

private struct Failure: Error, CustomStringConvertible { let description: String; init(_ text: String) { description = text } }

private func stamp(_ i: Int, variable: Bool) -> CMTime {
    if !variable { return CMTime(value: Int64(i), timescale: 60) }
    return CMTime(value: Int64(i + max(i - 18, 0)) * 1001, timescale: 24000)
}

private func writeMovie(_ url: URL, variable: Bool) async throws {
    let writer = try AVAssetWriter(outputURL: url, fileType: .mov)
    let input = AVAssetWriterInput(mediaType: .video, outputSettings: [
        AVVideoCodecKey: AVVideoCodecType.h264, AVVideoWidthKey: 64, AVVideoHeightKey: 64])
    input.mediaTimeScale = 24000
    let attributes: [String: Any] = [kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
                                      kCVPixelBufferWidthKey as String: 64, kCVPixelBufferHeightKey as String: 64]
    let adaptor = AVAssetWriterInputPixelBufferAdaptor(assetWriterInput: input, sourcePixelBufferAttributes: attributes)
    writer.add(input)
    guard writer.startWriting() else { throw writer.error ?? Failure("Cannot start encoding") }
    writer.startSession(atSourceTime: .zero)
    for i in 0..<120 {
        while !input.isReadyForMoreMediaData {
            guard writer.status == .writing else { throw writer.error ?? Failure("Encoding interrupted") }
            try await Task.sleep(nanoseconds: 1_000_000)
        }
        var image: CVPixelBuffer?
        guard let pool = adaptor.pixelBufferPool, CVPixelBufferPoolCreatePixelBuffer(nil, pool, &image) == kCVReturnSuccess,
              let image else { throw Failure("Pixel buffer unavailable") }
        CVPixelBufferLockBaseAddress(image, [])
        memset(CVPixelBufferGetBaseAddress(image), Int32(i * 2), CVPixelBufferGetBytesPerRow(image) * 64)
        CVPixelBufferUnlockBaseAddress(image, [])
        guard adaptor.append(image, withPresentationTime: stamp(i, variable: variable)) else {
            throw writer.error ?? Failure("Cannot encode sample")
        }
    }
    writer.endSession(atSourceTime: stamp(120, variable: variable))
    input.markAsFinished()
    await writer.finishWriting()
    guard writer.status == .completed else { throw writer.error ?? Failure("Cannot finish movie") }
}

@main
private struct TimelineHarness {
    @MainActor static func main() async {
        do { try await run() } catch {
            FileHandle.standardError.write(Data("Timeline test failed: \(error)\n".utf8))
            exit(1)
        }
    }

    @MainActor static func until(_ message: String, _ check: () -> Bool) async throws {
        let deadline = Date().addingTimeInterval(8)
        while !check() {
            if Date() >= deadline { throw Failure(message) }
            try await Task.sleep(nanoseconds: 5_000_000)
        }
    }

    @MainActor static func run() async throws {
        let root = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
        var assets: [[String: Any]] = [], clips: [[String: Any]] = []
        for i in 0..<2 {
            let name = "source\(i).mov", path = "media/\(i)/" + name, url = root.appendingPathComponent(path)
            try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
            try await writeMovie(url, variable: i == 1)
            assets.append(["name": name, "bytes": try url.resourceValues(forKeys: [.fileSizeKey]).fileSize!])
            clips.append(["path": path, "in": i == 0 ? 12 : 5, "out": i == 0 ? 110 : 38,
                          "offset": i == 0 ? 0 : 24, "phaseSeconds": i == 0 ? 0.0 : 0.0125])
        }
        var scene: [String: Any] = ["format": "FrameViewer", "version": 1, "fps": 24, "clips": clips,
                                    "timelineStart": -2, "frame": -2, "loop": false, "sound": false,
                                    "playback_speed": ["global": 1.25, "ranges": [
                                        ["first": 2, "last": 9, "rate": 0.4],
                                        ["first": 10, "last": 15, "rate": 2]]]]
        let manifest: [String: Any] = ["scene": scene, "assets": assets]
        try JSONSerialization.data(withJSONObject: manifest).write(to: root.appendingPathComponent("manifest.json"))
        let timeline = ReviewTimeline()
        await timeline.prepare(try ReviewPackage.load(from: root))
        defer { timeline.stop() }
        let a = timeline.movies[0], b = timeline.movies[1]
        let outputs = [a, b].map { movie in
            let output = AVPlayerItemVideoOutput(pixelBufferAttributes: [
                kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA])
            movie.player.currentItem?.add(output)
            return output
        }
        let aStart = stamp(12, variable: false).seconds, bStart = stamp(5, variable: true).seconds
        let aEnd = stamp(111, variable: false).seconds, bEnd = stamp(39, variable: true).seconds
        func near(_ actual: Double, _ expected: Double) -> Bool { abs(actual - expected) < 0.002 }
        guard near(a.start, aStart), near(b.start, bStart), near(a.end, aEnd), near(b.end, bEnd),
              timeline.first == -2, a.lastFrame(fps: 24) == 39,
              timeline.last == 24 + Int(ceil((bEnd - bStart - 0.0125) * 24)) - 1 else {
            throw Failure("Incorrect inclusive trim or project frame range: \(a.start)..\(a.end), \(b.start)..\(b.end)")
        }
        try await until("Initial trim hold") {
            near(a.player.currentTime().seconds, aStart) && near(b.player.currentTime().seconds, bStart)
        }
        for i in 0..<150 { timeline.seek((i * 7) % 40) }
        timeline.seek(26)
        try await until("Latest precise mixed-rate seek") {
            near(a.player.currentTime().seconds, aStart + 26.0 / 24) &&
                near(b.player.currentTime().seconds, bStart + 0.0125 + 2.0 / 24)
        }
        // A correct player clock can still display the adjacent sample when
        // rounded just below its PTS. Inspect the sample AVFoundation decoded.
        for (index, movie) in [a, b].enumerated() {
            var pts = CMTime.invalid
            let expectedPTS = stamp(index == 0 ? 77 : 7, variable: index == 1).seconds
            try await until("Clip \(index) did not present PTS \(expectedPTS)") {
                _ = outputs[index].copyPixelBuffer(forItemTime: movie.player.currentTime(), itemTimeForDisplay: &pts)
                return near(pts.seconds, expectedPTS)
            }
        }
        timeline.seek(0)
        timeline.toggle()
        try await until("Active player did not start") { a.player.rate != 0 }
        guard b.player.rate == 0 && near(b.player.currentTime().seconds, bStart) else {
            throw Failure("Delayed clip played before offset")
        }
        // A command-line Catalyst process has no foreground scene dispatching
        // vsync. Drive the same display callback against the real host clock.
        func advance() { _ = timeline.perform(NSSelectorFromString("updateFrame")) }
        try await until("Did not enter slow section") {
            advance()
            return (2...9).contains(timeline.frame) && abs(a.player.rate - 0.5) < 0.001
        }
        var changed = timeline.speed
        changed.global = 2
        timeline.apply(speed: changed)
        try await until("Live global rate change did not multiply with local rate") {
            advance()
            return timeline.playing && (2...9).contains(timeline.frame) && abs(a.player.rate - 0.8) < 0.001
        }
        try await until("Did not enter adjacent fast section") {
            advance()
            return (10...15).contains(timeline.frame) && a.player.rate == 4
        }
        try await until("Did not restore global rate after inclusive end") {
            advance()
            return timeline.frame >= 16 && a.player.rate == 2
        }
        try await until("Common clock did not release delayed clip") {
            advance()
            return timeline.frame >= 27 && b.player.rate == 2
        }
        let elapsedA = a.player.currentTime().seconds - aStart
        let elapsedB = b.player.currentTime().seconds - bStart - 0.0125 + 1
        guard abs(elapsedA - elapsedB) < 1.0 / 24 else { throw Failure("Players differ by over one project tick") }
        timeline.seek(17)
        try await until("Playback to paused seek, including trim hold") {
            near(a.player.currentTime().seconds, aStart + 17.0 / 24) && near(b.player.currentTime().seconds, bStart)
        }
        guard !timeline.playing, timeline.frame == 17, timeline.playbackError == nil else {
            throw Failure(timeline.playbackError ?? "Unexpected playback state")
        }
        timeline.seek(timeline.last)
        try await until("Last project tick did not display the inclusive VFR out-point") {
            var pts = CMTime.invalid
            _ = outputs[1].copyPixelBuffer(forItemTime: b.player.currentTime(), itemTimeForDisplay: &pts)
            return near(pts.seconds, stamp(38, variable: true).seconds)
        }
        scene["loop"] = true
        scene["frame"] = timeline.last - 1
        scene["playback_speed"] = ["global": 2, "ranges": [["first": -2, "last": 0, "rate": 0.25]]]
        try JSONSerialization.data(withJSONObject: ["scene": scene, "assets": assets])
            .write(to: root.appendingPathComponent("manifest.json"))
        await timeline.prepare(try ReviewPackage.load(from: root))
        timeline.toggle()
        try await until("Loop did not return to the negative project start") {
            advance()
            return timeline.frame == -2 && timeline.playing
        }
        try await until("Loop did not restore the first section's rate and delayed clip hold") {
            advance()
            return timeline.frame == 0 && timeline.movies[0].player.rate == 0.5 && timeline.movies[1].player.rate == 0
        }
        print("Passed mixed-rate AVPlayer trim, seek, offsets, adjacent speed sections, live global change and looping.")
    }
}
