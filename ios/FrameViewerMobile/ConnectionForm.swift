import SwiftUI

struct ConnectionForm: View {
    var isInitial = false
    @EnvironmentObject private var library: ReviewLibrary
    @Environment(\.dismiss) private var dismiss
    @State private var server = ""
    @State private var target = ""
    @State private var token = ""
    @State private var tokenOrigin: URL?
    @State private var ownIP: String?
    @State private var checking = false
    @State private var initialized = false
    @State private var connectionTask: Task<Void, Never>?
    @State private var error: String?
    @FocusState private var field: Field?

    private enum Field { case server, token, target }

    private var incomplete: Bool {
        server.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ||
        target.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || token.isEmpty
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField("服务器 IP 或 HTTPS 地址", text: $server)
                        .keyboardType(.URL).focused($field, equals: .server)
                        .submitLabel(.next).onSubmit { field = .token }
                        .accessibilityIdentifier("serverAddress")
                    SecureField("服务器令牌", text: $token).privacySensitive().textContentType(.oneTimeCode)
                        .focused($field, equals: .token)
                        .submitLabel(.next).onSubmit { field = .target }
                        .accessibilityIdentifier("serverToken")
                } header: { Text("交换服务器") } footer: {
                    Text("只填服务器 IP 时使用 45782 端口。")
                }
                .listRowBackground(Palette.card)
                Section {
                    TextField("镜像目标 IP", text: $target)
                        .focused($field, equals: .target).submitLabel(.go).onSubmit { connect() }
                        .accessibilityIdentifier("mirrorTarget")
                    if !isInitial {
                        HStack {
                            Text("本机路由 IP")
                            Spacer()
                            if checking { ProgressView() }
                            else if let ownIP { Text(ownIP).foregroundStyle(Palette.muted) }
                            Button("检测") { probe() }.disabled(checking || token.isEmpty || server.isEmpty)
                                .buttonStyle(.borderless)
                        }
                        if let ownIP, target != ownIP {
                            Button("使用本机 IP 作为镜像目标") { target = ownIP }
                        }
                    }
                } header: { Text("收件机器") } footer: {
                    Text("填写桌面审阅机的收件 IP，手机会显示发给它的稿件。")
                }
                .listRowBackground(Palette.card)
                if let error {
                    Text(error).foregroundStyle(Palette.accent).listRowBackground(Palette.card)
                        .accessibilityIdentifier("connectionError")
                }
            }
            .disabled(connectionTask != nil)
            .textInputAutocapitalization(.never).autocorrectionDisabled()
            .scrollContentBackground(.hidden).background(Palette.paper)
            .safeAreaInset(edge: .bottom, spacing: 0) {
                Button(action: connect) {
                    HStack {
                        if connectionTask != nil { ProgressView().tint(.white) }
                        Text(connectionTask == nil ? "连接服务器" : "正在连接…")
                            .font(.headline)
                    }
                    .foregroundStyle(.white).frame(maxWidth: .infinity, minHeight: 46)
                    .background(Palette.accent, in: RoundedRectangle(cornerRadius: 12))
                }
                .buttonStyle(.plain).disabled(incomplete || connectionTask != nil)
                .opacity(incomplete || connectionTask != nil ? 0.6 : 1)
                .accessibilityIdentifier("saveConnection")
                .frame(maxWidth: 490).padding(.horizontal, 20).padding(.vertical, 10)
                .frame(maxWidth: .infinity).background(Palette.paper)
            }
            .navigationTitle(isInitial ? "连接服务器" : "连接设置").navigationBarTitleDisplayMode(.inline)
            .toolbar {
                if !isInitial {
                    ToolbarItem(placement: .cancellationAction) {
                        Button("取消") { connectionTask?.cancel(); dismiss() }
                    }
                }
            }
            .interactiveDismissDisabled(connectionTask != nil)
            .onAppear {
                guard !initialized else { return }
                initialized = true
                if let scope = library.suggestedScope {
                    server = scope.server.absoluteString
                    target = scope.target
                    tokenOrigin = scope.server
                    token = (try? ExchangeKeychain.read(scope.server)) ?? ""
                }
            }
            .onChange(of: server) { _, text in
                let origin = try? MirrorScope.origin(text)
                if origin != tokenOrigin {
                    token = (try? origin.flatMap { try ExchangeKeychain.read($0) }) ?? ""
                    ownIP = nil
                    tokenOrigin = origin
                }
            }
            .onDisappear { connectionTask?.cancel() }
        }.tint(Palette.accent).preferredColorScheme(.light)
    }

    private func connect() {
        guard connectionTask == nil, !incomplete else { return }
        field = nil
        error = nil
        connectionTask = Task {
            defer { connectionTask = nil }
            do {
                try await library.configure(server: server, target: target, token: token)
                if !isInitial { dismiss() }
            } catch {
                if !Task.isCancelled { self.error = error.localizedDescription }
            }
        }
    }

    private func probe() {
        do {
            let origin = try MirrorScope.origin(server)
            let key = token
            checking = true; error = nil
            Task {
                defer { checking = false }
                do {
                    let ip = try await ExchangeAPI(origin: origin, token: key).whoAmI()
                    if origin == (try? MirrorScope.origin(server)) && key == token { ownIP = ip }
                } catch {
                    if origin == (try? MirrorScope.origin(server)) && key == token { self.error = error.localizedDescription }
                }
            }
        } catch { self.error = error.localizedDescription }
    }
}

private struct SendAttempt {
    let target: String
    let title: String
    let key: UUID
}

struct ReturnReviewForm: View {
    @Environment(\.dismiss) private var dismiss
    @EnvironmentObject private var library: ReviewLibrary
    let review: LocalReview
    let project: ReviewProject
    @State private var target = ""
    @State private var title = ""
    @State private var stage: String?
    @State private var percent: Double?
    @State private var receipt: UUID?
    @State private var error: String?
    @State private var attempt: SendAttempt?
    @State private var task: Task<Void, Never>?

    var body: some View {
        NavigationStack {
            Form {
                Section("发回制作端") {
                    TextField("制作端 IP", text: $target).accessibilityIdentifier("returnTarget")
                    TextField("审阅标题（可选）", text: $title).accessibilityIdentifier("returnTitle")
                    LabeledContent("交换服务器", value: review.scope.server.absoluteString)
                        .font(.footnote).foregroundStyle(Palette.muted)
                }.listRowBackground(Palette.card).disabled(stage != nil || receipt != nil)
                if let stage {
                    HStack {
                        Text(stage)
                        Spacer()
                        if let percent { Text(percent, format: .percent.precision(.fractionLength(0))) }
                    }.listRowBackground(Palette.card)
                    if let percent { ProgressView(value: percent).listRowBackground(Palette.card) }
                    else { ProgressView().listRowBackground(Palette.card) }
                    Text("请保持应用在前台，直到服务器确认接收。")
                        .font(.footnote).foregroundStyle(Palette.muted).listRowBackground(Palette.card)
                    Button("取消传输") { task?.cancel() }.listRowBackground(Palette.card)
                } else if let receipt {
                    Section("已提交") {
                        Label("交换服务器已接收审阅包", systemImage: "checkmark.circle.fill").foregroundStyle(Palette.accent)
                        Text(receipt.uuidString.lowercased()).font(.caption.monospaced()).textSelection(.enabled)
                    }.listRowBackground(Palette.card)
                } else {
                    if let error { Text(error).foregroundStyle(Palette.accent).listRowBackground(Palette.card) }
                    Button("发送带批注的审阅包") { send() }.accessibilityIdentifier("submitReturn")
                        .listRowBackground(Palette.card)
                }
            }
            .textInputAutocapitalization(.never).autocorrectionDisabled()
            .scrollContentBackground(.hidden).background(Palette.paper)
            .navigationTitle("发回审阅").navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .cancellationAction) {
                Button(receipt == nil ? "关闭" : "完成") { dismiss() }.disabled(stage != nil)
            } }
            .interactiveDismissDisabled(stage != nil)
            .onAppear {
                target = library.returnIP(for: review)
            }
            .onDisappear { task?.cancel() }
        }.tint(Palette.accent).preferredColorScheme(.light)
    }

    private func send() {
        do {
            let ip = try routeIP(target)
            let name = title.trimmingCharacters(in: .whitespacesAndNewlines)
            let deliveryTitle = name.isEmpty ? project.title : name
            guard deliveryTitle.utf16.count <= 256 else { throw MirrorError("审阅标题最长为 256 个 UTF‑16 代码单元。") }
            let api = try library.connection(review.scope.server)
            if attempt?.target != ip || attempt?.title != deliveryTitle {
                attempt = SendAttempt(target: ip, title: deliveryTitle, key: UUID())
            }
            guard let attempt else { return }
            stage = "正在打包"; percent = nil; error = nil
            task = Task {
                do {
                    let id = try await library.files.send(project, api: api, target: ip, title: deliveryTitle, key: attempt.key) { label, value in
                        Task { @MainActor in if stage != nil && receipt == nil { stage = label; percent = value } }
                    }
                    receipt = id
                    library.remember(ip, for: review)
                } catch { self.error = error.localizedDescription }
                stage = nil; percent = nil
            }
        } catch { self.error = error.localizedDescription }
    }
}
