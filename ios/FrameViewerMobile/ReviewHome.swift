import SwiftUI

private enum ReviewShelf { case mirror, saved }

struct ReviewHome: View {
    @EnvironmentObject private var library: ReviewLibrary
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.dynamicTypeSize) private var typeSize
    @State private var shelf = ReviewShelf.mirror
    @State private var selection: LocalReview?
    @State private var compactDetails = false
    @State private var settings = false
    @State private var started = false
    @State private var alertMessage: String?

    private var items: [LocalReview] {
        if shelf == .saved { return library.saved }
        guard let scope = library.scope else { return [] }
        return library.entries.map { LocalReview(scope: scope, item: $0) }
    }

    var body: some View {
        NavigationStack {
            GeometryReader { geometry in
                let wide = geometry.size.width >= 570 && !typeSize.isAccessibilitySize
                let records = items
                let active = selection.flatMap { selected in records.first { $0.id == selected.id } } ?? records.first
                let showDetails = wide || (compactDetails && active != nil)
                let monitor = started && scenePhase == .active && shelf == .mirror && !settings &&
                    library.scope != nil && library.opened == nil && (wide || !showDetails)
                HStack(spacing: 0) {
                    if wide || !showDetails {
                        sidebar(records: records, current: wide ? active : nil, wide: wide)
                            .frame(width: wide ? min(306, max(211, geometry.size.width * 0.36)) : nil)
                        if wide { Divider() }
                    }
                    if showDetails {
                        VStack(alignment: .leading, spacing: 0) {
                            if !wide {
                                Button { compactDetails = false } label: { Label("审阅库", systemImage: "chevron.left") }
                                    .accessibilityIdentifier("libraryBack")
                                    .padding(.horizontal, 20).frame(minHeight: 44)
                            }
                            if let active {
                                ReviewDetail(review: active)
                                    .id(active.id)
                            } else { empty }
                        }
                        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
                        .background(Palette.card)
                    }
                }
                .onChange(of: showDetails ? active?.id : nil) { _, visibleID in
                    library.keepOpenRequest(for: visibleID)
                }
                .task(id: monitor) {
                    guard monitor else { return }
                    while !Task.isCancelled {
                        do { try await Task.sleep(for: .seconds(20)) } catch { return }
                        await library.checkForUpdates()
                    }
                }
                .onChange(of: scenePhase) { _, phase in
                    if phase == .active && monitor { Task { await library.checkForUpdates() } }
                }
            }
            .toolbar(.hidden, for: .navigationBar)
            .navigationDestination(item: $library.opened) { ReviewDestination(review: $0) }
        }
        .foregroundStyle(Palette.ink)
        .tint(Palette.accent)
        .sheet(isPresented: $settings) { ConnectionForm() }
        .onChange(of: library.transferError) { _, message in
            if let message {
                alertMessage = message
                library.transferError = nil
            }
        }
        .alert("审阅操作失败", isPresented: Binding(get: { alertMessage != nil },
              set: { if !$0 { alertMessage = nil } })) {
            Button("知道了", role: .cancel) {}
        } message: { Text(alertMessage ?? "") }
        .task { await library.start(); started = true }
    }

    private func sidebar(records: [LocalReview], current: LocalReview?, wide: Bool) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack {
                Text("审阅库").font(.title.bold()).accessibilityIdentifier(wide ? "duoLibrarySidebar" : "libraryTitle")
                Spacer()
                Button { settings = true } label: {
                    Image(systemName: "slider.horizontal.3").frame(width: 40, height: 40)
                }
                .accessibilityLabel("交换连接设置").accessibilityIdentifier("connectionSettings")
            }.padding(.horizontal, 18).padding(.top, 8)
            HStack(spacing: 3) {
                shelfButton(.mirror, "镜像", "rectangle.on.rectangle", id: "mirrorShelf")
                shelfButton(.saved, "已下载", "arrow.down.circle", id: "savedShelf")
            }
            .padding(3).background(Palette.wash.opacity(0.68), in: RoundedRectangle(cornerRadius: 12))
            .padding(.horizontal, 16).padding(.top, 9)
            if shelf == .mirror, let scope = library.scope {
                HStack(spacing: 7) {
                    Image(systemName: "desktopcomputer")
                    Text(scope.target).font(.footnote.monospaced()).lineLimit(1).truncationMode(.middle)
                        .accessibilityLabel("镜像目标 " + scope.target)
                    Spacer(minLength: 1)
                    Button { Task { await library.refresh() } } label: {
                        Image(systemName: "arrow.clockwise").frame(width: 36, height: 36)
                    }.accessibilityLabel("刷新审阅列表").disabled(library.busy)
                }.font(.footnote).foregroundStyle(Palette.muted).padding(.horizontal, 20)
            }
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 5) {
                    if shelf == .mirror {
                        if let message = library.status { Text(message).font(.footnote).foregroundStyle(Palette.accent) }
                        if library.hasNewReviews {
                            Button { Task { await library.refresh() } } label: {
                                Label("有新审阅，轻点查看", systemImage: "arrow.up.circle.fill").font(.subheadline)
                            }.frame(minHeight: 40)
                        }
                    }
                    ForEach(records) { review in
                        recordRow(review, selected: review.id == current?.id)
                    }
                    if shelf == .mirror && library.cursor != nil {
                        Button("载入更多") { Task { await library.refresh(more: true) } }
                            .frame(maxWidth: .infinity, minHeight: 44)
                            .disabled(library.busy).accessibilityIdentifier("moreReviews")
                    }
                    if shelf == .mirror && library.busy && records.isEmpty {
                        ProgressView("正在读取审阅").font(.footnote).frame(maxWidth: .infinity).padding(.vertical)
                    } else if records.isEmpty && !wide { empty.padding(.top, 40) }
                }.padding(.horizontal, 10).padding(.vertical, 9)
            }
            .refreshable { if shelf == .mirror { await library.refresh() } }
            if let transfer = library.transfer, transfer.review.id != current?.id {
                TransferStatus(stage: transfer.stage, progress: transfer.progress, cancel: library.cancelDownload)
                    .padding(.horizontal, 16).padding(.bottom, 8)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(Palette.paper)
    }

    private func shelfButton(_ value: ReviewShelf, _ label: String, _ symbol: String, id: String) -> some View {
        let selected = shelf == value
        return Button {
            if shelf != value { shelf = value; selection = nil; compactDetails = false }
        } label: {
            Label(label, systemImage: symbol).font(.subheadline.weight(.semibold)).lineLimit(1)
                .frame(maxWidth: .infinity, minHeight: 37)
                .foregroundStyle(selected ? Color.white : Palette.muted)
                .background(selected ? Palette.accent : .clear, in: RoundedRectangle(cornerRadius: 9))
        }.buttonStyle(.plain).accessibilityAddTraits(selected ? .isSelected : [])
            .accessibilityIdentifier(id)
    }

    private func recordRow(_ review: LocalReview, selected: Bool) -> some View {
        Button {
            selection = review
            compactDetails = true
        } label: {
            HStack(spacing: 10) {
                VStack(alignment: .leading, spacing: 6) {
                    Text(review.item.title).font(.headline).foregroundStyle(Palette.ink).lineLimit(2)
                    Text(review.item.date.formatted(date: .abbreviated, time: .shortened))
                        .font(.caption.monospacedDigit()).foregroundStyle(Palette.muted)
                }
                Spacer(minLength: 1)
                if library.isLocal(review) {
                    Image(systemName: "checkmark.circle.fill").foregroundStyle(Palette.accent)
                        .accessibilityLabel("已下载")
                } else if selected {
                    Image(systemName: "chevron.right").font(.caption.weight(.bold)).foregroundStyle(Palette.accent)
                }
            }
            .padding(.horizontal, 13).padding(.vertical, 13)
            .frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
            .background(selected ? Palette.wash : .clear, in: RoundedRectangle(cornerRadius: 12))
        }
        .buttonStyle(.plain).accessibilityIdentifier("review-\(review.item.id.uuidString.lowercased())")
        .accessibilityAddTraits(selected ? .isSelected : []).accessibilityHint("查看稿件详情")
    }

    @ViewBuilder private var empty: some View {
        if shelf == .mirror && library.scope == nil {
            ContentUnavailableView {
                Label("连接交换服务器", systemImage: "rectangle.connected.to.line.below")
            } description: {
                Text("填写服务器地址和要镜像的审阅机 IP，查看它收到的稿件。")
            } actions: {
                Button("设置连接") { settings = true }.buttonStyle(.borderedProminent).foregroundStyle(.white)
            }
        } else if shelf == .saved {
            ContentUnavailableView("暂无离线稿件", systemImage: "arrow.down.circle",
                description: Text("选择镜像稿件并下载，之后可在这里离线打开。"))
        } else if !library.busy {
            ContentUnavailableView("暂无审阅", systemImage: "tray",
                description: Text("发往该审阅机的稿件会显示在这里。"))
        }
    }
}
