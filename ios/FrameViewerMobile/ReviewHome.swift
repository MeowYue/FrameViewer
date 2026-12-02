import SwiftUI

struct ReviewHome: View {
    @EnvironmentObject private var library: ReviewLibrary
    @Environment(\.scenePhase) private var scenePhase
    @State private var tab = 0
    @State private var settings = false
    @State private var displayed = false

    private var shouldMonitor: Bool {
        displayed && scenePhase == .active && tab == 0 && !settings && library.opened == nil && library.scope != nil
    }

    var body: some View {
        NavigationStack {
            TabView(selection: $tab) {
                mirror.tabItem { Label("审阅", systemImage: "rectangle.stack") }.tag(0)
                downloads.tabItem { Label("已下载", systemImage: "arrow.down.circle") }.tag(1)
            }
            .navigationTitle(tab == 0 ? "镜像审阅" : "已下载")
            .toolbar {
                if tab == 0 && library.scope != nil {
                    ToolbarItem(placement: .topBarLeading) {
                        Button { Task { await library.refresh() } } label: { Image(systemName: "arrow.clockwise") }
                            .accessibilityLabel("刷新审阅列表").disabled(library.busy)
                    }
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Button { settings = true } label: { Image(systemName: "slider.horizontal.3") }
                        .accessibilityLabel("交换连接设置").accessibilityIdentifier("connectionSettings")
                }
            }
            .toolbarBackground(Palette.paper, for: .navigationBar, .tabBar)
            .toolbarBackground(.visible, for: .tabBar)
            .navigationDestination(item: $library.opened) { ReviewDestination(review: $0) }
        }
        .foregroundStyle(Palette.ink)
        .sheet(isPresented: $settings) { ConnectionForm() }
        .alert("审阅操作失败", isPresented: Binding(get: { library.transferError != nil },
              set: { if !$0 { library.transferError = nil } })) {
            Button("知道了") { library.transferError = nil }
        } message: { Text(library.transferError ?? "") }
        .task { await library.start(); displayed = true }
        .task(id: shouldMonitor) {
            guard shouldMonitor else { return }
            while !Task.isCancelled {
                do { try await Task.sleep(for: .seconds(20)) } catch { return }
                await library.checkForUpdates()
            }
        }
        .onChange(of: scenePhase) { _, phase in
            if phase == .active && shouldMonitor { Task { await library.checkForUpdates() } }
        }
    }

    private var mirror: some View {
        List {
            if let scope = library.scope {
                Section {
                    HStack {
                        Label("镜像目标", systemImage: "desktopcomputer").foregroundStyle(Palette.muted)
                        Spacer()
                        Text(scope.target).font(.system(.body, design: .monospaced)).textSelection(.enabled)
                    }.listRowBackground(Palette.card)
                }
                if let message = library.status {
                    Section { Text(message).font(.callout).foregroundStyle(Palette.accent).listRowBackground(Palette.card) }
                }
                if library.hasNewReviews {
                    Button { Task { await library.refresh() } } label: {
                        Label("有新审阅，轻点查看", systemImage: "arrow.up.circle.fill")
                    }.listRowBackground(Palette.card)
                }
                if library.entries.isEmpty {
                    if library.busy {
                        ProgressView("正在读取审阅").listRowBackground(Palette.paper)
                    } else if library.status == nil {
                        ContentUnavailableView("暂无审阅", systemImage: "tray",
                            description: Text("发往 \(scope.target) 的审阅包会显示在这里。"))
                            .listRowBackground(Palette.paper)
                    }
                } else {
                    Section("最近提交") {
                        ForEach(library.entries) { item in row(LocalReview(scope: scope, item: item), offline: false) }
                    }
                    if library.cursor != nil {
                        Button("载入更多") { Task { await library.refresh(more: true) } }
                            .disabled(library.busy).accessibilityIdentifier("moreReviews")
                            .listRowBackground(Palette.card)
                    }
                }
            } else {
                ContentUnavailableView {
                    Label("连接交换服务器", systemImage: "rectangle.connected.to.line.below")
                } description: {
                    Text("填写服务器地址和要镜像的审阅机 IP，查看它收到的审阅。")
                } actions: {
                    Button("设置连接") { settings = true }.buttonStyle(.borderedProminent)
                }.listRowBackground(Palette.paper)
            }
        }
        .listStyle(.insetGrouped).scrollContentBackground(.hidden).background(Palette.paper)
        .refreshable { await library.refresh() }
    }
    private var downloads: some View {
        List {
            if library.saved.isEmpty {
                ContentUnavailableView("尚无已下载的审阅", systemImage: "arrow.down.circle",
                    description: Text("在审阅列表中点选工程，下载后即可离线查看。"))
                    .listRowBackground(Palette.paper)
            } else {
                ForEach(library.saved) { review in row(review, offline: true) }
            }
        }
        .listStyle(.insetGrouped).scrollContentBackground(.hidden).background(Palette.paper)
    }
    private func row(_ review: LocalReview, offline: Bool) -> some View {
        let saved = library.isLocal(review)
        let downloading = library.transfer?.review.id == review.id
        return VStack(alignment: .leading, spacing: 9) {
            Button { library.open(review) } label: {
                HStack(spacing: 14) {
                    Image(systemName: "film.stack").font(.title3).foregroundStyle(Palette.accent)
                        .frame(width: 44, height: 48).background(Palette.wash, in: RoundedRectangle(cornerRadius: 10))
                    VStack(alignment: .leading, spacing: 5) {
                        Text(review.item.title).font(.headline).foregroundStyle(Palette.ink).lineLimit(2)
                        Text(review.item.date.formatted(date: .abbreviated, time: .shortened))
                            .font(.subheadline).foregroundStyle(Palette.muted)
                        Text(offline ? "\(review.scope.target)  ·  \(sizeText(review.item.size))" : sizeText(review.item.size))
                            .font(.caption).foregroundStyle(Palette.muted)
                    }
                    Spacer(minLength: 0)
                    Image(systemName: saved ? "play.circle.fill" : "arrow.down.circle")
                        .font(.title3).foregroundStyle(Palette.accent)
                }.contentShape(Rectangle())
            }
            .accessibilityIdentifier("review-\(review.item.id.uuidString.lowercased())")
            .accessibilityHint(saved ? "打开工程" : "下载并打开工程")
            .buttonStyle(.plain).disabled(!saved && library.transfer != nil)
            if downloading, let transfer = library.transfer {
                HStack {
                    if let percent = transfer.progress { ProgressView(value: percent) }
                    else { ProgressView() }
                    Text(transfer.stage).font(.caption).foregroundStyle(Palette.muted)
                    Button("取消") { library.cancelDownload() }.buttonStyle(.borderless)
                }
            }
        }
        .padding(.vertical, 5).listRowBackground(Palette.card)
    }

    private func sizeText(_ bytes: Int64) -> String {
        ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file)
    }
}

private struct ReviewDestination: View {
    @EnvironmentObject private var library: ReviewLibrary
    let review: LocalReview
    @State private var project: ReviewProject?
    @State private var sendProject: ReviewProject?
    @State private var error: String?

    var body: some View {
        Group {
            if let project {
                ReviewPlayer(project: project) { updated in sendProject = updated }
            } else if let error {
                ContentUnavailableView("工程打开失败", systemImage: "exclamationmark.triangle", description: Text(error))
            } else { ProgressView("正在打开工程") }
        }
        .task(id: review.id) {
            do { project = try await library.files.open(review) }
            catch { self.error = error.localizedDescription }
        }
        .sheet(item: $sendProject) { updated in ReturnReviewForm(review: review, project: updated) }
    }
}
