import CryptoKit
import Foundation
import SwiftUI

struct LocalReview: Hashable, Codable, Identifiable {
    let scope: MirrorScope
    let item: MirrorItem
    var id: String { "\(scope.server.absoluteString)|\(scope.target)|\(item.id.uuidString)" }
}

actor ReviewFiles {
    private let fm = FileManager.default
    private let root: URL

    init(root: URL? = nil) {
        self.root = root ?? FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("FrameViewer/Reviews", isDirectory: true)
    }
    private func directory(_ review: LocalReview) -> URL {
        let prefix = SHA256.hash(data: Data("\(review.scope.server.absoluteString)|\(review.scope.target)".utf8))
            .map { String(format: "%02x", $0) }.joined()
        return root.appendingPathComponent(prefix, isDirectory: true).appendingPathComponent(review.item.id.uuidString.lowercased(), isDirectory: true)
    }
    func inventory() throws -> [LocalReview] {
        try fm.createDirectory(at: root, withIntermediateDirectories: true)
        var url = root
        var values = URLResourceValues()
        values.isExcludedFromBackup = true
        try url.setResourceValues(values)
        var saved: [LocalReview] = []
        for scope in try fm.contentsOfDirectory(at: root, includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles]) {
            guard (try? scope.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true else { continue }
            for dir in try fm.contentsOfDirectory(at: scope, includingPropertiesForKeys: nil) {
                if dir.lastPathComponent.hasPrefix(".staging-") { try? fm.removeItem(at: dir); continue }
                let index = dir.appendingPathComponent("review.json")
                guard let bytes = try? Data(contentsOf: index),
                      let review = try? JSONDecoder().decode(LocalReview.self, from: bytes),
                      directory(review).standardizedFileURL.path == dir.standardizedFileURL.path,
                      fm.fileExists(atPath: dir.appendingPathComponent("payload/manifest.json").path) else { continue }
                saved.append(review)
            }
        }
        return saved.sorted { $0.item.submittedAt > $1.item.submittedAt }
    }

    func download(_ review: LocalReview, api: ExchangeAPI,
                  progress: @escaping @Sendable (String, Double?) -> Void) async throws {
        let destination = directory(review)
        if fm.fileExists(atPath: destination.appendingPathComponent("review.json").path) { return }
        let stage = destination.deletingLastPathComponent().appendingPathComponent(".staging-" + UUID().uuidString, isDirectory: true)
        try fm.createDirectory(at: stage, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: stage) }
        let archive = stage.appendingPathComponent("download.frameviewpkg")
        try await api.download(review.item, scope: review.scope, to: archive) { progress("正在下载", $0) }
        try Task.checkCancellation()
        progress("校验并展开", nil)
        let handle = try FileHandle(forReadingFrom: archive)
        var sha = SHA256()
        var count: Int64 = 0
        do {
            defer { try? handle.close() }
            while let bytes = try handle.read(upToCount: 1024 * 1024), !bytes.isEmpty {
                try Task.checkCancellation()
                count += Int64(bytes.count)
                sha.update(data: bytes)
            }
        }
        let checksum = sha.finalize().map { String(format: "%02x", $0) }.joined()
        guard count == review.item.size, checksum == review.item.checksum.lowercased() else {
            throw MirrorError("下载文件的大小或 SHA‑256 不符，请重新下载。")
        }
        _ = try ReviewPackage.open(archive: archive, into: stage.appendingPathComponent("payload", isDirectory: true))
        try fm.removeItem(at: archive)
        try Task.checkCancellation()
        try JSONEncoder().encode(review).write(to: stage.appendingPathComponent("review.json"), options: .atomic)
        try fm.moveItem(at: stage, to: destination)
    }
    func open(_ review: LocalReview) throws -> ReviewProject {
        try ReviewPackage.load(from: directory(review).appendingPathComponent("payload", isDirectory: true))
    }
    func send(_ project: ReviewProject, api: ExchangeAPI, target: String, title: String, key: UUID,
              progress: @escaping @Sendable (String, Double?) -> Void) async throws -> UUID {
        let file = fm.temporaryDirectory.appendingPathComponent("fv-" + UUID().uuidString + ".frameviewpkg")
        defer { try? fm.removeItem(at: file) }
        try Task.checkCancellation()
        try ReviewPackage.write(project: project, to: file)
        try Task.checkCancellation()
        progress("上传审阅包", 0)
        return try await api.submit(archive: file, target: target, title: title, requestID: key) {
            progress("上传审阅包", $0)
        }
    }
}

@MainActor
final class ReviewLibrary: ObservableObject {
    @Published private(set) var scope: MirrorScope?
    @Published private var entries: [MirrorItem]?
    @Published private var saved: [LocalReview] = []
    @Published private(set) var busy = false
    @Published private var nextCursor: String?
    @Published private var offline = false
    @Published private(set) var hasNewReviews = false
    @Published private(set) var status: String?
    @Published private(set) var transfer: (review: LocalReview, stage: String, progress: Double?)?
    @Published var opened: LocalReview?
    @Published var transferError: String?

    let files = ReviewFiles()
    private let defaults = UserDefaults.standard
    private static let scopeKey = "verifiedExchangeScope"
    private var legacyScope: MirrorScope?
    private var configurationID = UUID()
    private var listID = UUID()
    private var pollID: UUID?
    private var requestedReview: String?
    private var transferID: UUID?
    private var downloadTask: Task<Void, Never>?
    private var started = false

    init() {
        if let bytes = defaults.data(forKey: Self.scopeKey) {
            scope = try? JSONDecoder().decode(MirrorScope.self, from: bytes)
        } else if let bytes = defaults.data(forKey: "exchangeScope") {
            // Older versions saved this draft before contacting the mirror.
            legacyScope = try? JSONDecoder().decode(MirrorScope.self, from: bytes)
        }
    }

    var suggestedScope: MirrorScope? { scope ?? legacyScope }
    var cursor: String? { offline ? nil : nextCursor }

    var visibleReviews: [LocalReview] {
        guard let scope else { return [] }
        guard let entries, !offline else { return saved.filter { $0.scope == scope } }
        return entries.map { LocalReview(scope: scope, item: $0) }
    }

    func start() async {
        guard !started else { return }
        started = true
        let version = configurationID
        do { saved = try await files.inventory() } catch { transferError = error.localizedDescription }
        guard version == configurationID else { return }
        if scope != nil {
            await refresh()
        } else if let legacy = legacyScope {
            if saved.contains(where: { $0.scope == legacy }) {
                // A successfully downloaded review proves the old mirror worked, even offline.
                guard let bytes = try? JSONEncoder().encode(legacy) else { return }
                persistScope(legacy, encoded: bytes)
                await refresh()
            } else if let token = try? ExchangeKeychain.read(legacy.server) {
                // If verification fails, keep the old values available for correction in the form.
                try? await configure(server: legacy.server.absoluteString, target: legacy.target, token: token)
            }
        }
    }

    func connection(_ origin: URL) throws -> ExchangeAPI {
        guard let secret = try ExchangeKeychain.read(origin) else { throw MirrorError("请先在连接设置中填写这个服务器的令牌。") }
        return try ExchangeAPI(origin: origin, token: secret)
    }

    func configure(server: String, target: String, token: String) async throws {
        let id = UUID()
        configurationID = id
        let origin = try MirrorScope.origin(server)
        let next = MirrorScope(server: origin, target: try routeIP(target))
        let api = try ExchangeAPI(origin: origin, token: token)
        let page = try await api.list(next)
        try Task.checkCancellation()
        guard configurationID == id else { throw CancellationError() }

        let bytes = try JSONEncoder().encode(next)
        try ExchangeKeychain.save(token, for: origin)
        listID = UUID()
        pollID = nil
        cancelDownload()
        opened = nil
        transferError = nil
        busy = false
        offline = false
        apply(page, appending: false)
        persistScope(next, encoded: bytes)
    }

    private func persistScope(_ next: MirrorScope, encoded: Data) {
        defaults.set(encoded, forKey: Self.scopeKey)
        defaults.removeObject(forKey: "exchangeScope")
        legacyScope = nil
        scope = next
    }

    private func apply(_ page: MirrorPage, appending: Bool) {
        var rows = page.reviews
        var next = page.nextCursor
        if appending {
            rows = (entries ?? []) + rows
        } else if offline, page.nextCursor != nil, let previous = entries, let boundary = rows.last?.id,
                  let index = previous.firstIndex(where: { $0.id == boundary }), index + 1 < previous.count {
            // The recovered first page overlaps our old pages. Keep the already loaded tail
            // and its cursor, otherwise begin paging again from the new server response.
            rows.append(contentsOf: previous.dropFirst(index + 1))
            next = nextCursor
        }
        var seen = Set<UUID>()
        entries = rows.filter { seen.insert($0.id).inserted }
        nextCursor = next
        offline = false
        if !appending { hasNewReviews = false }
        status = nil
    }

    private func reportListFailure(_ error: Error) {
        if let transport = error as? URLError {
            guard transport.code != .cancelled else { return }
            offline = true
            hasNewReviews = false
        }
        status = error.localizedDescription
    }

    func refresh(more: Bool = false) async {
        guard let scope, !more || (!busy && cursor != nil) else { return }
        let id = UUID()
        listID = id
        busy = true
        defer { if listID == id { busy = false } }
        do {
            let page = try await connection(scope.server).list(scope, before: more ? cursor : nil)
            try Task.checkCancellation()
            guard listID == id else { return }
            apply(page, appending: more)
        } catch {
            if listID == id && !Task.isCancelled { reportListFailure(error) }
        }
    }
    func checkForUpdates() async {
        guard let scope, !busy, pollID == nil else { return }
        let poll = UUID(), version = listID
        pollID = poll
        defer { if pollID == poll { pollID = nil } }
        do {
            let page = try await connection(scope.server).list(scope)
            try Task.checkCancellation()
            guard listID == version else { return }
            if let entries, !entries.isEmpty, !offline {
                if let newest = page.reviews.first, !entries.contains(where: { $0.id == newest.id }) {
                    // Keep paged rows and scroll position until the user opens the new arrivals.
                    hasNewReviews = true
                }
                status = nil
            } else {
                apply(page, appending: false)
            }
        } catch {
            if listID == version && !Task.isCancelled { reportListFailure(error) }
        }
    }
    func isLocal(_ review: LocalReview) -> Bool { saved.contains { $0.id == review.id } }
    func keepOpenRequest(for visibleID: String?) {
        if requestedReview != visibleID { requestedReview = nil }
    }
    func open(_ review: LocalReview) {
        guard review.scope == scope else { return }
        requestedReview = review.id
        if isLocal(review) { opened = review; return }
        guard transfer == nil else { return }
        let id = UUID()
        transferID = id
        transfer = (review, "正在下载", 0)
        transferError = nil
        downloadTask = Task { [self] in
            do {
                let api = try connection(review.scope.server)
                try await files.download(review, api: api) { [weak self] stage, progress in
                    Task { @MainActor in
                        guard let self, self.transferID == id else { return }
                        self.transfer = (review, stage, progress)
                    }
                }
                // Keep a completed transfer in the offline catalog even if navigation just changed.
                if !isLocal(review) {
                    saved.append(review)
                    saved.sort { $0.item.submittedAt > $1.item.submittedAt }
                }
                if transferID == id && requestedReview == review.id && !Task.isCancelled { opened = review }
            } catch {
                if transferID == id && !Task.isCancelled { transferError = error.localizedDescription }
            }
            if transferID == id { transfer = nil; transferID = nil; downloadTask = nil }
        }
    }
    func cancelDownload() { requestedReview = nil; downloadTask?.cancel(); downloadTask = nil; transferID = nil; transfer = nil }
    func returnIP(for review: LocalReview) -> String {
        let sender = review.item.sourceIP.flatMap { try? routeIP($0) }
        return defaults.string(forKey: returnKey(review.scope, sender)) ?? sender ?? ""
    }
    func remember(_ target: String, for review: LocalReview) {
        let sender = review.item.sourceIP.flatMap { try? routeIP($0) }
        defaults.set(target, forKey: returnKey(review.scope, sender))
    }
    private func returnKey(_ scope: MirrorScope, _ sender: String?) -> String {
        "returnIP.\(scope.server.absoluteString).\(scope.target).\(sender ?? "")"
    }
}
