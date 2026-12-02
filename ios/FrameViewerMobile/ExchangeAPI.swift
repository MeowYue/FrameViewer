import Foundation
import Network
import Security

struct MirrorError: LocalizedError {
    let errorDescription: String?
    init(_ message: String) { errorDescription = message }
}

func routeIP(_ input: String) throws -> String {
    let value = input.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !value.contains("%") else { throw MirrorError("请输入完整的 IPv4 或 IPv6 地址。") }
    if let ip = IPv4Address(value), !ip.isMulticast, ip != .any, ip != .broadcast { return ip.debugDescription }
    if let ip = IPv6Address(value), !ip.isMulticast, ip != .any {
        if let ipv4 = ip.asIPv4 { return try routeIP(ipv4.debugDescription) }
        return ip.debugDescription
    }
    throw MirrorError("请输入可路由的 IPv4 或 IPv6 地址。")
}

struct MirrorScope: Codable, Hashable {
    let server: URL
    let target: String

    static func origin(_ raw: String) throws -> URL {
        let value = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        let bare = !value.contains("://")
        var address = value
        if bare && IPv6Address(value) != nil { address = "[\(value)]" }
        let components = URLComponents(string: bare ? "http://\(address)" : value)
        guard let c = components, let scheme = c.scheme?.lowercased(), ["http", "https"].contains(scheme),
              c.user == nil, c.password == nil, c.query == nil, c.fragment == nil,
              ["", "/"].contains(c.path), let host = c.host else { throw MirrorError("请输入服务器 IP，也可指定端口或 HTTPS 地址。") }
        let ip = try routeIP(host.trimmingCharacters(in: CharacterSet(charactersIn: "[]")))
        guard !address.hasSuffix(":"), (1...65535).contains(c.port ?? 1) else { throw MirrorError("服务器端口须在 1–65535 之间。") }
        let port = c.port ?? (bare ? 45782 : scheme == "https" ? 443 : 80)
        let authority = ip.contains(":") ? "[\(ip)]" : ip
        guard let url = URL(string: "\(scheme)://\(authority):\(port)") else { throw MirrorError("服务器地址无效。") }
        return url
    }
}

enum ExchangeKeychain {
    private static func query(_ origin: URL) -> [String: Any] {
        [kSecClass as String: kSecClassGenericPassword,
         kSecAttrService as String: "local.frameviewer.mobile.exchange",
         kSecAttrAccount as String: origin.absoluteString]
    }

    static func read(_ origin: URL) throws -> String? {
        var match = query(origin)
        match[kSecReturnData as String] = true
        var result: CFTypeRef?
        let code = SecItemCopyMatching(match as CFDictionary, &result)
        if code == errSecItemNotFound { return nil }
        guard code == errSecSuccess, let data = result as? Data, let token = String(data: data, encoding: .utf8) else {
            throw MirrorError("无法读取钥匙串中的服务器令牌。")
        }
        return token
    }

    static func save(_ token: String, for origin: URL) throws {
        let match = query(origin)
        let attributes: [String: Any] = [kSecValueData as String: Data(token.utf8),
                                         kSecAttrAccessible as String: kSecAttrAccessibleWhenUnlockedThisDeviceOnly]
        var status = SecItemUpdate(match as CFDictionary, attributes as CFDictionary)
        if status == errSecItemNotFound {
            status = SecItemAdd(match.merging(attributes, uniquingKeysWith: { _, new in new }) as CFDictionary, nil)
        }
        guard status == errSecSuccess else { throw MirrorError("无法保存钥匙串令牌。") }
    }
}

struct MirrorItem: Codable, Hashable, Identifiable {
    let id: UUID
    let title: String
    let size: Int64
    let submittedAt: Int64
    let checksum: String
    let sourceIP: String?

    enum CodingKeys: String, CodingKey {
        case id = "review_id", title, size = "size_bytes", submittedAt = "submitted_at", checksum = "sha256", sourceIP = "source_ip"
    }
    var date: Date { Date(timeIntervalSince1970: TimeInterval(submittedAt)) }
}

struct MirrorPage: Decodable {
    let reviews: [MirrorItem]
    let nextCursor: String?
    enum CodingKeys: String, CodingKey { case reviews, nextCursor = "next_cursor" }
}

private final class TransferDelegate: NSObject, URLSessionDownloadDelegate, @unchecked Sendable {
    let progress: @Sendable (Double) -> Void
    let expected: Int64?
    private var lastTime: TimeInterval = 0
    init(expected: Int64? = nil, progress: @escaping @Sendable (Double) -> Void = { _ in }) {
        self.expected = expected
        self.progress = progress
    }
    func urlSession(_ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }
    private func update(_ sent: Int64, _ total: Int64) {
        guard total > 0 else { return }
        let now = ProcessInfo.processInfo.systemUptime
        if now - lastTime >= 0.15 || sent >= total {
            lastTime = now
            progress(min(1, Double(sent) / Double(total)))
        }
    }
    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {}
    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didWriteData bytesWritten: Int64,
                    totalBytesWritten: Int64, totalBytesExpectedToWrite: Int64) {
        if let expected, totalBytesWritten > expected { downloadTask.cancel(); return }
        update(totalBytesWritten, expected ?? totalBytesExpectedToWrite)
    }
    func urlSession(_ session: URLSession, task: URLSessionTask, didSendBodyData bytesSent: Int64,
                    totalBytesSent: Int64, totalBytesExpectedToSend: Int64) {
        update(totalBytesSent, totalBytesExpectedToSend)
    }
}

struct ExchangeAPI {
    let origin: URL
    let token: String

    init(origin: URL, token: String) throws {
        guard (1...1024).contains(token.utf8.count), token.utf8.allSatisfy({ (33...126).contains($0) }) else {
            throw MirrorError("服务器令牌须为 1–1024 个可打印 ASCII 字符，且不含空格。")
        }
        self.origin = origin
        self.token = token
    }

    private func request(_ path: String, query: [URLQueryItem] = []) -> URLRequest {
        var c = URLComponents(url: origin, resolvingAgainstBaseURL: false)!
        c.path = path
        c.queryItems = query.isEmpty ? nil : query
        var request = URLRequest(url: c.url!)
        request.setValue("Bearer " + token, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        return request
    }
    private func session(_ delegate: TransferDelegate) -> URLSession {
        let cfg = URLSessionConfiguration.ephemeral
        cfg.urlCache = nil
        cfg.httpCookieStorage = nil
        cfg.urlCredentialStorage = nil
        cfg.timeoutIntervalForRequest = 35
        cfg.timeoutIntervalForResource = 24 * 3600
        return URLSession(configuration: cfg, delegate: delegate, delegateQueue: nil)
    }
    private func check(_ response: URLResponse, codes: [Int] = [200]) throws {
        guard let http = response as? HTTPURLResponse else { throw MirrorError("未收到有效的 HTTP 响应。") }
        guard codes.contains(http.statusCode) else {
            switch http.statusCode {
            case 401, 403: throw MirrorError("服务器拒绝访问，请检查交换服务器令牌。")
            case 404: throw MirrorError("服务器未提供这项审阅。镜像功能需要支持镜像 API 的交换服务器。")
            case 300..<400: throw MirrorError("服务器返回了重定向，请使用最终的服务器地址。")
            default: throw MirrorError("服务器返回 HTTP \(http.statusCode)。")
            }
        }
    }
    private func json(_ req: URLRequest, codes: [Int] = [200]) async throws -> Data {
        let client = session(TransferDelegate())
        defer { client.finishTasksAndInvalidate() }
        let (data, response) = try await client.data(for: req)
        try check(response, codes: codes)
        guard data.count <= 2 * 1024 * 1024 else { throw MirrorError("服务器响应过大。") }
        return data
    }
    func whoAmI() async throws -> String {
        struct Identity: Decodable { let ip: String }
        let bytes = try await json(request("/v1/whoami"))
        return try routeIP(JSONDecoder().decode(Identity.self, from: bytes).ip)
    }
    func list(_ scope: MirrorScope, before: String? = nil) async throws -> MirrorPage {
        var fields = [URLQueryItem(name: "target_ip", value: scope.target)]
        if let before { fields.append(URLQueryItem(name: "before", value: before)) }
        let data = try await json(request("/v1/mirror/reviews", query: fields))
        let page = try JSONDecoder().decode(MirrorPage.self, from: data)
        guard page.reviews.allSatisfy({ $0.size > 0 && $0.size <= 1 << 40 && $0.checksum.utf8.count == 64 &&
            $0.checksum.utf8.allSatisfy { (48...57).contains($0) || (65...70).contains($0) || (97...102).contains($0) } }) else {
            throw MirrorError("服务器返回了无效的审阅大小或校验值。")
        }
        return page
    }
    func download(_ row: MirrorItem, scope: MirrorScope, to archive: URL,
                  progress: @escaping @Sendable (Double) -> Void) async throws {
        let path = "/v1/mirror/\(row.id.uuidString.lowercased())/package"
        var req = request(path, query: [.init(name: "target_ip", value: scope.target)])
        req.setValue("application/octet-stream", forHTTPHeaderField: "Accept")
        let client = session(TransferDelegate(expected: row.size, progress: progress))
        defer { client.finishTasksAndInvalidate() }
        let (tmp, response) = try await client.download(for: req)
        defer { try? FileManager.default.removeItem(at: tmp) }
        try check(response)
        try Task.checkCancellation()
        try FileManager.default.moveItem(at: tmp, to: archive)
    }
    private func rpc(_ message: [String: Any], negotiated: Bool, codes: [Int] = [200]) async throws -> [String: Any] {
        var req = request("/mcp")
        req.httpMethod = "POST"
        req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        req.setValue("application/json, text/event-stream", forHTTPHeaderField: "Accept")
        if negotiated { req.setValue("2025-11-25", forHTTPHeaderField: "MCP-Protocol-Version") }
        req.httpBody = try JSONSerialization.data(withJSONObject: message)
        let bytes = try await json(req, codes: codes)
        if bytes.isEmpty && codes.contains(202) { return [:] }
        guard let obj = try JSONSerialization.jsonObject(with: bytes) as? [String: Any], obj["error"] == nil,
              let result = obj["result"] as? [String: Any] else { throw MirrorError("交换服务器无法完成 MCP 请求。") }
        return result
    }
    func submit(archive: URL, target: String, title: String, requestID: UUID,
                progress: @escaping @Sendable (Double) -> Void) async throws -> UUID {
        let targetIP = try routeIP(target)
        let version = "2025-11-25"
        let initResult = try await rpc(["jsonrpc": "2.0", "id": 1, "method": "initialize",
            "params": ["protocolVersion": version, "clientInfo": ["name": "FrameViewer iOS", "version": "1"], "capabilities": [:]]], negotiated: false)
        guard initResult["protocolVersion"] as? String == version else { throw MirrorError("服务器不支持此 MCP 协议版本。") }
        _ = try await rpc(["jsonrpc": "2.0", "method": "notifications/initialized"], negotiated: true, codes: [202])
        let size = try FileManager.default.attributesOfItem(atPath: archive.path)[.size] as? NSNumber
        guard let size, size.int64Value > 0 else { throw MirrorError("待发送的审阅包为空。") }
        let result = try await rpc(["jsonrpc": "2.0", "id": 2, "method": "tools/call",
            "params": ["name": "submit_review", "arguments": ["target_ip": targetIP, "size_bytes": size,
                "title": title, "request_id": requestID.uuidString.lowercased()]]], negotiated: true)
        guard result["isError"] as? Bool != true, let blocks = result["content"] as? [[String: Any]],
              let text = blocks.first?["text"] as? String,
              let details = try JSONSerialization.jsonObject(with: Data(text.utf8)) as? [String: Any],
              let rawID = details["review_id"] as? String, let id = UUID(uuidString: rawID),
              let path = details["upload_path"] as? String, path == "/v1/uploads/\(id.uuidString.lowercased())",
              details["method"] as? String == "PUT" else { throw MirrorError("服务器未接受审阅预约，请核对目标 IP、配额和标题。") }
        var req = request(path)
        req.httpMethod = "PUT"
        req.setValue("application/octet-stream", forHTTPHeaderField: "Content-Type")
        req.setValue(size.stringValue, forHTTPHeaderField: "Content-Length")
        let client = session(TransferDelegate(progress: progress))
        defer { client.finishTasksAndInvalidate() }
        let (bytes, response) = try await client.upload(for: req, fromFile: archive)
        try check(response, codes: [200, 201])
        guard let receipt = try JSONSerialization.jsonObject(with: bytes) as? [String: Any],
              (receipt["review_id"] as? String)?.lowercased() == id.uuidString.lowercased(),
              ["queued", "delivered"].contains(receipt["status"] as? String ?? "") else {
            throw MirrorError("服务器未确认本次审阅包已入队，请重试。")
        }
        return id
    }
}
