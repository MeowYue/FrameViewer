import CryptoKit
import Foundation
import zlib

struct ReviewAsset: Decodable {
    let name: String
    let bytes: Int64
}

struct ReviewClip: Decodable {
    let path: String
    let `in`: Int?
    let out: Int?
    let offset: Int?
    let phaseSeconds: Double?
    let crop: [Int]?
    let transform: Placement?
    struct Placement: Decodable {
        let x, y, rotation, scale: Double?
    }
}

struct PencilStroke: Codable {
    var color: String
    var width: Double
    var points: [Double]
}

struct PencilText: Codable {
    var index: Int
    var x, y: Double
    var color: String
    var font_size: Double
    var text: String
}

enum PencilMark {
    case stroke(PencilStroke)
    case text(PencilText)
}

struct PencilFrame: Codable {
    var frame: Int
    var strokes: [PencilStroke]
    var texts: [PencilText]?

    var markCount: Int { strokes.count + (texts?.count ?? 0) }

    mutating func removeMark(at index: Int) -> PencilMark? {
        guard (0..<markCount).contains(index) else { return nil }
        var orderedText = texts ?? []
        let textIndex = orderedText.firstIndex { $0.index >= index } ?? orderedText.count
        let removed: PencilMark
        if textIndex < orderedText.count && orderedText[textIndex].index == index {
            removed = .text(orderedText.remove(at: textIndex))
        } else {
            removed = .stroke(strokes.remove(at: index - textIndex))
        }
        for i in textIndex..<orderedText.count { orderedText[i].index -= 1 }
        texts = orderedText.isEmpty ? nil : orderedText
        return removed
    }

    mutating func insertMark(_ mark: PencilMark, at index: Int) {
        var orderedText = texts ?? []
        let textIndex = orderedText.firstIndex { $0.index >= index } ?? orderedText.count
        for i in textIndex..<orderedText.count { orderedText[i].index += 1 }
        switch mark {
        case .stroke(let stroke):
            strokes.insert(stroke, at: index - textIndex)
        case .text(var text):
            text.index = index
            orderedText.insert(text, at: textIndex)
        }
        texts = orderedText.isEmpty ? nil : orderedText
    }
}

struct PencilDocument: Codable {
    var color: String
    var width: Double
    var font_size: Double?
    var ghosting: Bool
    var before, after: Int
    var fade: Bool
    var referenceSize: [Double]?
    var frames: [PencilFrame]

    static let blank = PencilDocument(color: "#ffffcf4a", width: 3, font_size: 24, ghosting: false,
                                      before: 2, after: 2, fade: true, referenceSize: nil, frames: [])

    var markedFrames: [Int] { frames.filter { $0.markCount > 0 }.map(\.frame).sorted() }

    mutating func edit(frame: Int, change: (inout PencilFrame) -> Void) {
        if let i = frames.firstIndex(where: { $0.frame == frame }) {
            change(&frames[i])
            if frames[i].markCount == 0 { frames.remove(at: i) }
        } else {
            var marks = PencilFrame(frame: frame, strokes: [], texts: nil)
            change(&marks)
            if marks.markCount > 0 { frames.append(marks) }
        }
    }
}

struct ReviewSpeedRange: Codable, Equatable, Identifiable {
    let first, last: Int
    var rate: Double
    var id: Int { first }
}

struct ReviewPlaybackSpeed: Codable, Equatable {
    var global = 1.0
    var ranges: [ReviewSpeedRange] = []
    static let factors = 0.1...8.0
    static let maxRanges = 4096

    func validate() throws {
        guard Self.factors.contains(global), ranges.count <= Self.maxRanges else { throw PackageError.invalid("播放倍速") }
        var previous: Int?
        for r in ranges {
            guard Int32(exactly: r.first) != nil, Int32(exactly: r.last) != nil, r.first <= r.last,
                  previous.map({ $0 < r.first }) ?? true, Self.factors.contains(r.rate) else {
                throw PackageError.invalid("局部倍速区间")
            }
            previous = r.last
        }
    }

    // Bounds are inclusive; the rate changes at the first tick after the last marked frame.
    func section(at frame: Int) -> (rate: Double, next: Int?) {
        var lo = 0, hi = ranges.count
        while lo < hi {
            let mid = (lo + hi) / 2
            if ranges[mid].last < frame { lo = mid + 1 } else { hi = mid }
        }
        guard lo < ranges.count else { return (global, nil) }
        let r = ranges[lo]
        return frame < r.first ? (global, r.first) : (global * r.rate, r.last + 1)
    }
}

struct ReviewScene: Decodable {
    struct Metadata: Decodable { let note: String? }
    let format: String
    let version: Int
    let title: String?
    let metadata: Metadata?
    let playback_speed: ReviewPlaybackSpeed?
    var playbackSpeed: ReviewPlaybackSpeed { playback_speed ?? ReviewPlaybackSpeed() }
    let fps: Double?
    let frame, timelineStart, primary, reference, mode: Int?
    let mix: Double?
    let loop, sound, overlapOnly: Bool?
    let clips: [ReviewClip]
    let annotations: PencilDocument?
}

struct ReviewProject: Identifiable {
    let directory: URL
    let scene: ReviewScene
    let assets: [ReviewAsset]
    fileprivate let document: Data
    var id: URL { directory }
    var title: String { scene.title.flatMap { $0.isEmpty ? nil : $0 } ?? "审阅工程" }
    var note: String { scene.metadata?.note ?? "" }

    private func version(speed: ReviewPlaybackSpeed, marks: PencilDocument?) -> Int {
        if speed != ReviewPlaybackSpeed() { return 4 }
        guard let marks else { return 1 }
        let needsVersion3 = marks.frames.contains { frame in
            !(frame.texts ?? []).isEmpty || frame.strokes.contains { !(0.25...256).contains($0.width) }
        }
        return needsVersion3 ? 3 : 2
    }

    func saving(_ marks: PencilDocument) throws -> Self {
        try updatingScene { raw in
            raw["annotations"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(marks))
            raw["version"] = version(speed: scene.playbackSpeed, marks: marks)
        }
    }

    func saving(speed: ReviewPlaybackSpeed) throws -> Self {
        try speed.validate()
        return try updatingScene { raw in
            var object = raw["playback_speed"] as? [String: Any] ?? [:]
            // Keep future fields on the speed object and on retained ranges.
            let old = object["ranges"] as? [[String: Any]] ?? []
            var existing: [Int: [String: Any]] = [:]
            for range in old {
                if let first = range["first"] as? Int { existing[first] = range }
            }
            // The editor can move either endpoint of one range in one operation.
            let starts = Set(speed.ranges.map(\.first))
            let movedFrom = existing.keys.filter { !starts.contains($0) }
            let movedTo = starts.filter { existing[$0] == nil }
            if movedFrom.count == 1, movedTo.count == 1, let from = movedFrom.first, let to = movedTo.first {
                existing[to] = existing[from]
            }
            object["global"] = speed.global
            object["ranges"] = speed.ranges.map { range in
                var item = existing[range.first] ?? [:]
                item["first"] = range.first
                item["last"] = range.last
                item["rate"] = range.rate
                return item
            }
            raw["playback_speed"] = object
            raw["version"] = version(speed: speed, marks: scene.annotations)
        }
    }

    private func editedBytes(_ edit: (inout [String: Any]) throws -> Void) throws -> Data {
        guard var root = try JSONSerialization.jsonObject(with: document) as? [String: Any],
              var raw = root["scene"] as? [String: Any] else { throw PackageError.invalid("工程清单") }
        try edit(&raw)
        root["scene"] = raw
        return try JSONSerialization.data(withJSONObject: root)
    }

    fileprivate func exportBytes() throws -> Data {
        guard scene.version == 4 || scene.playbackSpeed != ReviewPlaybackSpeed() else { return document }
        let target = version(speed: scene.playbackSpeed, marks: scene.annotations)
        return target == scene.version ? document : try editedBytes { $0["version"] = target }
    }

    private func updatingScene(_ edit: (inout [String: Any]) throws -> Void) throws -> Self {
        let bytes = try editedBytes(edit)
        let updated = try ReviewPackage.parse(bytes, at: directory)
        try bytes.write(to: directory.appendingPathComponent("manifest.json"), options: .atomic)
        return updated
    }
}

enum PackageError: LocalizedError {
    case invalid(String)
    case space
    case existing
    var errorDescription: String? {
        switch self {
        case .invalid(let field): return "审阅包中的" + field + "无效或不完整。"
        case .space: return "设备空间不足，无法展开审阅素材。"
        case .existing: return "审阅目录已存在。"
        }
    }
}

enum ReviewPackage {
    private static let magic = Data([0x46, 0x56, 0x50, 0x4b, 13, 10, 26, 10])
    private static let blockSize = 1 << 20
    private static let maxManifest = 32 << 20
    private static let maxSize: Int64 = 1 << 40
    private struct Manifest: Decodable {
        let scene: ReviewScene
        let assets: [ReviewAsset]

        private enum Keys: String, CodingKey { case scene, assets }
        private enum SceneKey: String, CodingKey { case playback_speed, annotations }

        init(from decoder: Decoder) throws {
            let root = try decoder.container(keyedBy: Keys.self)
            scene = try root.decode(ReviewScene.self, forKey: .scene)
            assets = try root.decode([ReviewAsset].self, forKey: .assets)
            let fields = try root.nestedContainer(keyedBy: SceneKey.self, forKey: .scene)
            if scene.playback_speed == nil && fields.contains(.playback_speed) {
                throw PackageError.invalid("播放倍速")
            }
            if scene.annotations == nil && fields.contains(.annotations) { throw PackageError.invalid("标注设置") }
        }
    }
    private static func member(_ index: Int, _ asset: ReviewAsset) -> String { "media/\(index)/\(asset.name)" }
    private static let windowsDeviceName = #"^(CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[1-9¹²³]|LPT[1-9¹²³])(?:[ .]|$)"#

    private static func isPortableMemberName(_ name: String) -> Bool {
        let scalars = name.unicodeScalars
        // Swift String equality folds canonically equivalent spellings; the wire format requires NFC bytes.
        return !name.isEmpty && name.utf8.count <= 160 && !name.hasSuffix(".") &&
            scalars.first?.properties.isWhitespace == false && scalars.last?.properties.isWhitespace == false &&
            name.utf8.elementsEqual(name.precomposedStringWithCanonicalMapping.utf8) &&
            !scalars.contains { $0.value < 32 || $0.value == 127 } &&
            name.rangeOfCharacter(from: CharacterSet(charactersIn: "/\\:<>|\"?*")) == nil &&
            name.range(of: windowsDeviceName, options: [.regularExpression, .caseInsensitive]) == nil
    }

    fileprivate static func parse(_ data: Data, at directory: URL) throws -> ReviewProject {
        guard (1...maxManifest).contains(data.count) else { throw PackageError.invalid("清单长度") }
        let manifest = try JSONDecoder().decode(Manifest.self, from: data)
        let s = manifest.scene
        try s.playback_speed?.validate()
        guard s.format == "FrameViewer", (1...4).contains(s.version),
              s.version != 4 || s.playback_speed != nil, (0.001...1000).contains(s.fps ?? 24),
              manifest.assets.count <= 4096, s.clips.count <= 4096,
              (s.metadata?.note?.utf16.count ?? 0) <= 4096 else { throw PackageError.invalid("工程属性") }
        var size: Int64 = 0
        var members = Set<Data>()
        for (i, a) in manifest.assets.enumerated() {
            let name = a.name
            guard isPortableMemberName(name), a.bytes >= 0, a.bytes <= maxSize - size else {
                throw PackageError.invalid("素材清单")
            }
            size += a.bytes
            members.insert(Data(member(i, a).utf8))
        }
        guard Set(s.clips.map { Data($0.path.utf8) }) == members else { throw PackageError.invalid("素材引用") }
        for clip in s.clips {
            guard abs(Double(clip.offset ?? 0)) <= 100_000_000,
                  (clip.in ?? 0) >= 0, (clip.out ?? -1) >= -1,
                  clip.crop.map({ $0.count == 4 && $0.allSatisfy { $0 >= 0 } }) ?? true,
                  (0.01...100).contains(clip.transform?.scale ?? 1),
                  abs(clip.transform?.x ?? 0) <= 10000, abs(clip.transform?.y ?? 0) <= 10000
            else { throw PackageError.invalid("剪辑设置") }
        }
        if (2...3).contains(s.version) && s.annotations == nil { throw PackageError.invalid("标注设置") }
        if let p = s.annotations {
            guard (0...1000).contains(p.before), (0...1000).contains(p.after),
                  (0.25...256).contains(p.width), (1...1024).contains(p.font_size ?? 24) else {
                throw PackageError.invalid("画笔或洋葱皮设置")
            }
            if let r = p.referenceSize {
                guard r.count == 2, r.allSatisfy({ (1...1e8).contains($0) }) else {
                    throw PackageError.invalid("标注参考画布")
                }
            } else if !p.frames.isEmpty {
                throw PackageError.invalid("标注参考画布")
            }
            var indices = Set<Int>()
            for frame in p.frames {
                guard Int32(exactly: frame.frame) != nil, indices.insert(frame.frame).inserted,
                      frame.strokes.allSatisfy({ !$0.points.isEmpty && $0.points.count.isMultiple(of: 2) && $0.width > 0 })
                else { throw PackageError.invalid("逐帧笔迹") }
                var previous = -1
                for text in frame.texts ?? [] {
                    guard text.index > previous, text.index < frame.strokes.count + (frame.texts?.count ?? 0),
                          text.font_size > 0, text.text.utf16.count <= 4096 else { throw PackageError.invalid("文字批注") }
                    previous = text.index
                }
            }
        }
        return ReviewProject(directory: directory, scene: s, assets: manifest.assets, document: data)
    }

    private static func exact(_ file: FileHandle, _ count: Int) throws -> Data {
        var data = try file.read(upToCount: count) ?? Data()
        while data.count < count {
            guard let more = try file.read(upToCount: count - data.count), !more.isEmpty else { throw PackageError.invalid("文件长度") }
            data.append(more)
        }
        return data
    }

    private static func word(_ file: FileHandle) throws -> UInt32 {
        try exact(file, 4).withUnsafeBytes { UInt32(littleEndian: $0.loadUnaligned(as: UInt32.self)) }
    }

    private static func inflateBlock(_ source: Data, count: Int) throws -> Data {
        var result = Data(count: count)
        var outBytes = uLong(count), inBytes = uLong(source.count)
        let code = result.withUnsafeMutableBytes { dst in
            source.withUnsafeBytes { src in
                uncompress2(dst.bindMemory(to: Bytef.self).baseAddress, &outBytes,
                            src.bindMemory(to: Bytef.self).baseAddress, &inBytes)
            }
        }
        guard code == Z_OK, outBytes == count, inBytes == source.count else { throw PackageError.invalid("压缩块") }
        return result
    }

    // The caller provides a new directory. Failed or cancelled extractions remove only files created here.
    static func open(archive: URL, into directory: URL) throws -> ReviewProject {
        let fm = FileManager.default
        let file = try FileHandle(forReadingFrom: archive)
        defer { try? file.close() }
        guard try exact(file, 8) == magic, try word(file) == 1 else { throw PackageError.invalid("格式或版本") }
        let length = Int(try word(file))
        guard (1...maxManifest).contains(length) else { throw PackageError.invalid("清单长度") }
        let bytes = try exact(file, length)
        guard try exact(file, 32) == Data(SHA256.hash(data: bytes)) else { throw PackageError.invalid("清单校验值") }
        let project = try parse(bytes, at: directory)
        guard !fm.fileExists(atPath: directory.path) else { throw PackageError.existing }
        try fm.createDirectory(at: directory, withIntermediateDirectories: false)
        do {
            let free = try directory.resourceValues(forKeys: [.volumeAvailableCapacityKey]).volumeAvailableCapacity
            if let free, Int64(free) < project.assets.reduce(0, { $0 + $1.bytes }) { throw PackageError.space }
            for (index, asset) in project.assets.enumerated() {
                let path = directory.appendingPathComponent(member(index, asset))
                try fm.createDirectory(at: path.deletingLastPathComponent(), withIntermediateDirectories: true)
                guard fm.createFile(atPath: path.path, contents: nil) else { throw CocoaError(.fileWriteUnknown) }
                let output = try FileHandle(forWritingTo: path)
                defer { try? output.close() }
                var remaining = asset.bytes
                var hash = SHA256()
                while remaining > 0 {
                    try Task.checkCancellation()
                    let count = Int(min(Int64(blockSize), remaining)), w = try word(file)
                    let raw = (w & 0x80000000) != 0, n = Int(w & 0x7fffffff)
                    guard raw ? n == count : (n > 0 && n < count) else { throw PackageError.invalid("数据块长度") }
                    let compressed = try exact(file, n)
                    let data = raw ? compressed : try inflateBlock(compressed, count: count)
                    hash.update(data: data)
                    try output.write(contentsOf: data)
                    remaining -= Int64(count)
                }
                guard try exact(file, 32) == Data(hash.finalize()) else { throw PackageError.invalid("素材校验值") }
            }
            guard (try file.read(upToCount: 1) ?? Data()).isEmpty else { throw PackageError.invalid("文件末尾") }
            try bytes.write(to: directory.appendingPathComponent("manifest.json"), options: .atomic)
            return project
        } catch {
            try? fm.removeItem(at: directory)
            throw error
        }
    }

    static func load(from directory: URL) throws -> ReviewProject {
        let file = try FileHandle(forReadingFrom: directory.appendingPathComponent("manifest.json"))
        defer { try? file.close() }
        let bytes = try file.read(upToCount: maxManifest + 1) ?? Data()
        let project = try parse(bytes, at: directory)
        for (index, asset) in project.assets.enumerated() {
            let url = directory.appendingPathComponent(member(index, asset))
            let values = try url.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey])
            guard values.isRegularFile == true, Int64(values.fileSize ?? -1) == asset.bytes else { throw PackageError.invalid("本地素材") }
        }
        return project
    }

    // Assemble the exact project snapshot supplied by the editor, streaming pre-compressed originals in raw blocks.
    static func write(project: ReviewProject, to archive: URL) throws {
        let fm = FileManager.default
        let temp = archive.deletingLastPathComponent().appendingPathComponent(UUID().uuidString)
        guard fm.createFile(atPath: temp.path, contents: nil) else { throw CocoaError(.fileWriteUnknown) }
        defer { try? fm.removeItem(at: temp) }
        let output = try FileHandle(forWritingTo: temp)
        defer { try? output.close() }
        func writeWord(_ number: UInt32) throws {
            let value = withUnsafeBytes(of: number.littleEndian) { Data($0) }
            try output.write(contentsOf: value)
        }
        try output.write(contentsOf: magic)
        try writeWord(1)
        let bytes = try project.exportBytes()
        guard bytes.count <= maxManifest else { throw PackageError.invalid("清单长度") }
        try writeWord(UInt32(bytes.count))
        try output.write(contentsOf: bytes)
        try output.write(contentsOf: Data(SHA256.hash(data: bytes)))
        for (index, asset) in project.assets.enumerated() {
            try Task.checkCancellation()
            let file = try FileHandle(forReadingFrom: project.directory.appendingPathComponent(member(index, asset)))
            defer { try? file.close() }
            var hash = SHA256(), remaining = asset.bytes
            while remaining > 0 {
                try Task.checkCancellation()
                let data = try exact(file, Int(min(Int64(blockSize), remaining)))
                try writeWord(0x80000000 | UInt32(data.count))
                try output.write(contentsOf: data)
                hash.update(data: data)
                remaining -= Int64(data.count)
            }
            guard (try file.read(upToCount: 1) ?? Data()).isEmpty else { throw PackageError.invalid("素材长度") }
            try output.write(contentsOf: Data(hash.finalize()))
        }
        try output.synchronize()
        try output.close()
        try fm.moveItem(at: temp, to: archive)
    }
}
