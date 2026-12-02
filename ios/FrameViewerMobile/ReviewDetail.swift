import AVFoundation
import SwiftUI

struct ReviewDetail: View {
    @EnvironmentObject private var library: ReviewLibrary
    @Environment(\.dismiss) private var dismiss
    let review: LocalReview
    @State private var note = ""
    @State private var preview: CGImage?
    @State private var localError: String?

    private var isLocal: Bool { library.isLocal(review) }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 21) {
                    VStack(alignment: .leading, spacing: 10) {
                        Label(isLocal ? "已下载 · 可离线审阅" : "待下载",
                              systemImage: isLocal ? "checkmark.circle.fill" : "icloud.and.arrow.down")
                            .font(.subheadline.weight(.semibold)).foregroundStyle(Palette.accent)
                        Text(review.item.title).font(.title.weight(.bold)).foregroundStyle(Palette.ink)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    if let preview {
                        Image(preview, scale: 1, label: Text("主素材首帧预览")).resizable().scaledToFit()
                            .frame(maxWidth: .infinity, maxHeight: 155)
                            .background(Color.black.opacity(0.89), in: RoundedRectangle(cornerRadius: 11))
                            .clipShape(RoundedRectangle(cornerRadius: 11))
                            .accessibilityIdentifier("primaryPreview")
                    }
                    VStack(spacing: 12) {
                        information("提交时间", value: review.item.date.formatted(date: .abbreviated, time: .shortened), id: "detailSubmittedAt")
                        information("审阅包大小", value: ByteCountFormatter.string(fromByteCount: review.item.size, countStyle: .file))
                        Divider()
                        information("交换服务器", value: review.scope.server.absoluteString, numeric: true)
                        information("审阅机", value: review.scope.target, numeric: true)
                        if let source = review.item.sourceIP {
                            information("发送端", value: source, numeric: true)
                        }
                    }
                    if !note.isEmpty {
                        Divider()
                        VStack(alignment: .leading, spacing: 8) {
                            Label("工程备注", systemImage: "text.alignleft").font(.subheadline.weight(.semibold))
                                .foregroundStyle(Palette.muted)
                            Text(note).textSelection(.enabled)
                        }
                    }
                    if let localError { Text(localError).font(.footnote).foregroundStyle(Palette.accent) }
                }
                .padding(.horizontal, 22).padding(.vertical, 22)
                .frame(maxWidth: .infinity, alignment: .topLeading)
            }
            .background(Palette.card).foregroundStyle(Palette.ink)
            .navigationTitle("项目信息").navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("完成") { dismiss() }.accessibilityIdentifier("reviewInfoDone")
                }
            }
        }
        .presentationDragIndicator(.visible)
        .task(id: isLocal) {
            guard isLocal else { return }
            do {
                let project = try await library.files.open(review)
                try Task.checkCancellation()
                note = project.note
                let clips = project.scene.clips
                guard !clips.isEmpty else { return }
                let index = min(max(0, project.scene.primary ?? 0), clips.count - 1)
                let asset = AVURLAsset(url: project.directory.appendingPathComponent(clips[index].path))
                let generator = AVAssetImageGenerator(asset: asset)
                generator.appliesPreferredTrackTransform = true
                generator.maximumSize = CGSize(width: 620, height: 350)
                if let image = try? await generator.image(at: .zero).image, !Task.isCancelled { preview = image }
            } catch {
                if !Task.isCancelled { localError = error.localizedDescription }
            }
        }
    }

    private func information(_ label: String, value: String, numeric: Bool = false, id: String = "") -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(label).font(.subheadline).foregroundStyle(Palette.muted).fixedSize()
            Spacer(minLength: 1)
            Text(value).font(numeric ? .subheadline.monospaced() : .subheadline.weight(.medium))
                .multilineTextAlignment(.trailing).textSelection(.enabled).accessibilityIdentifier(id)
        }
    }
}

struct TransferStatus: View {
    let stage: String
    let progress: Double?
    let cancel: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Text(stage)
                if let progress { Text(progress, format: .percent.precision(.fractionLength(0))).monospacedDigit() }
                Spacer(minLength: 3)
                Button("取消", action: cancel).font(.subheadline)
            }.font(.footnote)
            if let progress { ProgressView(value: progress) } else { ProgressView() }
        }.frame(maxWidth: .infinity, alignment: .leading)
    }
}
