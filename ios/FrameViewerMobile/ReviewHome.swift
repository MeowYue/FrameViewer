import SwiftUI

struct ReviewHome: View {
    @EnvironmentObject private var library: ReviewLibrary
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.dynamicTypeSize) private var typeSize
    @State private var settings = false
    @State private var information: LocalReview?
    @State private var started = false
    @State private var alertMessage: String?

    var body: some View {
        Group {
            if let scope = library.scope {
                NavigationStack {
                    inbox(scope)
                        .toolbar(.hidden, for: .navigationBar)
                        .navigationDestination(item: $library.opened) { ReviewDestination(review: $0) }
                }
            } else {
                ConnectionForm(isInitial: true)
            }
        }
        .tint(Palette.accent)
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

    private func inbox(_ scope: MirrorScope) -> some View {
        let monitor = started && scenePhase == .active && library.opened == nil && !settings && information == nil
        return GeometryReader { geometry in
            let wide = geometry.size.width >= 570 && !typeSize.isAccessibilitySize
            let inset: CGFloat = wide ? 28 : 16
            let records = library.visibleReviews
            VStack(alignment: .leading, spacing: 0) {
                HStack(spacing: 4) {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("审阅列表").font(.title.bold()).accessibilityIdentifier("serverReviewListTitle")
                        Text("收件 IP　\(scope.target)")
                            .font(.footnote.monospacedDigit()).foregroundStyle(Palette.muted)
                    }
                    Spacer(minLength: 2)
                    Button { Task { await library.refresh() } } label: {
                        Image(systemName: "arrow.clockwise").frame(width: 44, height: 44)
                    }.accessibilityLabel("刷新审阅列表").disabled(library.busy)
                    Button {
                        library.keepOpenRequest(for: nil)
                        settings = true
                    } label: {
                        Image(systemName: "slider.horizontal.3").frame(width: 44, height: 44)
                    }.accessibilityLabel("交换连接设置").accessibilityIdentifier("connectionSettings")
                }
                .padding(.horizontal, inset).padding(.vertical, 12)
                Divider()

                if let message = library.status {
                    Label(message, systemImage: "exclamationmark.circle")
                        .font(.footnote).foregroundStyle(Palette.accent)
                        .padding(.horizontal, inset).padding(.vertical, 8)
                }
                if library.hasNewReviews {
                    Button { Task { await library.refresh() } } label: {
                        Label("有新审阅，轻点查看", systemImage: "arrow.up.circle.fill")
                            .font(.subheadline.weight(.semibold)).frame(minHeight: 44)
                    }.padding(.horizontal, inset).disabled(library.busy)
                }
                if records.isEmpty {
                    Group {
                        if library.busy || !started { ProgressView("正在读取审阅") }
                        else if library.status == nil {
                            ContentUnavailableView("暂无审阅项目", systemImage: "tray",
                                description: Text("发往该收件 IP 的审阅会出现在这里。"))
                        } else {
                            ContentUnavailableView("暂无已下载项目", systemImage: "tray",
                                description: Text("连接恢复后可刷新列表。"))
                        }
                    }.frame(maxWidth: .infinity, maxHeight: .infinity)
                } else {
                    if wide {
                        HStack(spacing: 12) {
                            Text("项目").frame(maxWidth: .infinity, alignment: .leading)
                            Text("提交时间").frame(width: 151, alignment: .leading)
                            Text("状态").frame(width: 84, alignment: .leading)
                            Color.clear.frame(width: 44, height: 1)
                        }
                        .font(.caption.weight(.semibold)).foregroundStyle(Palette.muted)
                        .padding(.horizontal, inset).padding(.vertical, 10)
                        .accessibilityHidden(true)
                    }
                    ScrollView {
                        LazyVStack(spacing: 0) {
                            ForEach(records) { review in
                                recordRow(review, wide: wide)
                                Divider().accessibilityHidden(true)
                            }
                            if library.cursor != nil {
                                Button("载入更多") { Task { await library.refresh(more: true) } }
                                    .frame(maxWidth: .infinity, minHeight: 48)
                                    .disabled(library.busy).accessibilityIdentifier("moreReviews")
                            }
                        }
                        .padding(.horizontal, inset)
                        .background(Palette.card)
                    }
                    .refreshable { await library.refresh() }
                }
                if let transfer = library.transfer {
                    Divider()
                    VStack(alignment: .leading, spacing: 2) {
                        Text(transfer.review.item.title).font(.subheadline.weight(.semibold)).lineLimit(1)
                        TransferStatus(stage: transfer.stage, progress: transfer.progress, cancel: library.cancelDownload)
                    }
                    .padding(.horizontal, inset).padding(.vertical, 8).background(Palette.card)
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            .background(Palette.paper).foregroundStyle(Palette.ink)
        }
        .sheet(isPresented: $settings) { ConnectionForm() }
        .sheet(item: $information) { review in ReviewDetail(review: review) }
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

    private func recordRow(_ review: LocalReview, wide: Bool) -> some View {
        let local = library.isLocal(review)
        let downloading = library.transfer?.review.id == review.id
        let state = downloading ? "下载中" : local ? "已下载" : "待下载"
        let symbol = downloading ? "arrow.down.circle" : local ? "checkmark.circle.fill" : "icloud.and.arrow.down"
        let status = Label(state, systemImage: symbol)
            .font(.footnote.weight(.medium)).foregroundStyle(local || downloading ? Palette.accent : Palette.muted)
        let id = review.item.id.uuidString.lowercased()
        let submitted = review.item.date.formatted(date: .abbreviated, time: .shortened)
        let title = Text(review.item.title).font(.headline).foregroundStyle(Palette.ink).lineLimit(2)
        return HStack(spacing: 12) {
            Button { library.open(review) } label: {
                if wide {
                    HStack(spacing: 12) {
                        title.frame(maxWidth: .infinity, alignment: .leading)
                        Text(submitted).font(.subheadline.monospacedDigit()).foregroundStyle(Palette.muted)
                            .frame(width: 151, alignment: .leading)
                        status.frame(width: 84, alignment: .leading)
                    }.frame(minHeight: 58).contentShape(Rectangle())
                } else {
                    VStack(alignment: .leading, spacing: 6) {
                        title
                        ViewThatFits(in: .horizontal) {
                            HStack(spacing: 10) { Text(submitted); status }
                            VStack(alignment: .leading, spacing: 3) { Text(submitted); status }
                        }.font(.footnote.monospacedDigit()).foregroundStyle(Palette.muted)
                    }
                    .padding(.vertical, 10)
                    .frame(maxWidth: .infinity, minHeight: 58, alignment: .leading).contentShape(Rectangle())
                }
            }
            .buttonStyle(.plain).disabled(!local && library.transfer != nil)
            .accessibilityLabel(review.item.title)
            .accessibilityValue("提交时间 \(submitted)，\(state)")
            .accessibilityHint(local ? "打开审阅项目" : "下载并打开审阅项目")
            .accessibilityIdentifier("review-" + id)

            Button {
                library.keepOpenRequest(for: nil)
                information = review
            } label: {
                Image(systemName: "info.circle").font(.body)
                    .foregroundStyle(Palette.muted).frame(width: 44, height: 44)
            }
            .buttonStyle(.plain).accessibilityLabel("查看\(review.item.title)的信息")
            .accessibilityIdentifier("reviewInfo-" + id)
        }
    }
}
