import SwiftUI

struct ConnectionForm: View {
    @EnvironmentObject private var library: ReviewLibrary
    @Environment(\.dismiss) private var dismiss
    @State private var server = ""
    @State private var target = ""
    @State private var token = ""
    @State private var tokenOrigin: URL?
    @State private var ownIP: String?
    @State private var checking = false
    @State private var error: String?

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField("服务器 IP 或 HTTPS 地址", text: $server)
                        .keyboardType(.URL).accessibilityIdentifier("serverAddress")
                    SecureField("服务器令牌", text: $token).privacySensitive().textContentType(.oneTimeCode)
                        .accessibilityIdentifier("serverToken")
                } header: { Text("交换服务器") } footer: {
                    Text("裸 IP 默认使用 45782 端口。HTTP 连接适用于可信局域网或加密 VPN。")
                }
                .listRowBackground(Palette.card)
                Section {
                    TextField("镜像目标 IP", text: $target)
                        .accessibilityIdentifier("mirrorTarget")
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
                } header: { Text("镜像设置") } footer: {
                    Text("镜像目标是你要查看的收件机器。服务器看到的本机 IP 单独显示。")
                }
                .listRowBackground(Palette.card)
                if let error { Text(error).foregroundStyle(Palette.accent).listRowBackground(Palette.card) }
            }
            .textInputAutocapitalization(.never).autocorrectionDisabled()
            .scrollContentBackground(.hidden).background(Palette.paper)
            .navigationTitle("交换连接").navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("取消") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("保存") {
                        do {
                            try library.configure(server: server, target: target, token: token)
                            dismiss()
                            Task { await library.refresh() }
                        } catch { self.error = error.localizedDescription }
                    }.accessibilityIdentifier("saveConnection")
                }
            }
            .onAppear {
                if let scope = library.scope {
                    server = scope.server.absoluteString; target = scope.target
                    tokenOrigin = scope.server; token = (try? ExchangeKeychain.read(scope.server)) ?? ""
                    ownIP = library.route
                }
            }
            .onChange(of: server) { _, text in
                let origin = try? MirrorScope.origin(text)
                if origin != tokenOrigin {
                    token = (try? origin.flatMap { try ExchangeKeychain.read($0) }) ?? ""
                    ownIP = nil; tokenOrigin = origin
                }
            }
        }.tint(Palette.accent).preferredColorScheme(.light)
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
                } catch { self.error = error.localizedDescription }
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
