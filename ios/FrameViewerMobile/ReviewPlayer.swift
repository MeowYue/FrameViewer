import AVFoundation
import SwiftUI


private final class VideoLayerView: UIView {
    override class var layerClass: AnyClass { AVPlayerLayer.self }
    var video: AVPlayerLayer { layer as! AVPlayerLayer }
}

private struct VideoSurface: UIViewRepresentable {
    let player: AVPlayer
    func makeUIView(context: Context) -> VideoLayerView {
        let v = VideoLayerView()
        v.isUserInteractionEnabled = false
        v.video.videoGravity = .resize
        v.video.player = player
        return v
    }
    func updateUIView(_ view: VideoLayerView, context: Context) {
        if view.video.player !== player { view.video.player = player }
    }
    static func dismantleUIView(_ view: VideoLayerView, coordinator: ()) { view.video.player = nil }
}

private struct MoviePlane: View {
    let movie: ReviewMovie
    let cell: CGRect
    let canvas: CGSize
    var body: some View {
        let native = movie.size
        let crop = movie.clip.crop ?? [0, 0, 0, 0]
        let l = min(CGFloat(crop[0]), max(0, native.width - 1))
        let t = min(CGFloat(crop[1]), max(0, native.height - 1))
        let w = max(1, native.width - l - CGFloat(crop[2])), h = max(1, native.height - t - CGFloat(crop[3]))
        let ratio = min(cell.width / w, cell.height / h)
        let transform = movie.clip.transform
        ZStack(alignment: .topLeading) {
            VideoSurface(player: movie.player)
                .frame(width: max(1, native.width * ratio), height: max(1, native.height * ratio))
                .offset(x: -l * ratio, y: -t * ratio)
        }
        .frame(width: w * ratio, height: h * ratio, alignment: .topLeading)
        .clipped()
        .scaleEffect(transform?.scale ?? 1)
        .rotationEffect(.degrees(transform?.rotation ?? 0))
        .position(x: cell.midX + canvas.width * (transform?.x ?? 0),
                  y: cell.midY + canvas.height * (transform?.y ?? 0))
        .accessibilityHidden(true)
    }
}

private struct ReviewPictures: View {
    let timeline: ReviewTimeline
    let scene: ReviewScene
    let canvas: CGSize
    var body: some View {
        let movies = timeline.visibleMovies(scene: scene)
        let mode = movies.count <= 1 ? 0 : (scene.mode ?? 1)
        let mix = min(1, max(0, scene.mix ?? 0.5))
        let area = CGRect(origin: .zero, size: canvas)
        ZStack(alignment: .topLeading) {
            Color(red: 0.076, green: 0.071, blue: 0.070)
            ForEach(Array(movies.enumerated()), id: \.element.id) { index, m in
                let box = cell(index, count: movies.count, tiles: mode == 1)
                if let issue = m.issue {
                    Text(issue).font(.caption).foregroundStyle(.white).padding(5)
                        .frame(width: box.width, height: box.height).position(x: box.midX, y: box.midY)
                } else {
                    let split = canvas.width * mix
                    let maskRect = mode != 2 ? area : index == 0
                        ? CGRect(x: 0, y: 0, width: split, height: canvas.height)
                        : CGRect(x: split, y: 0, width: canvas.width - split, height: canvas.height)
                    MoviePlane(movie: m, cell: box, canvas: canvas)
                        .frame(width: canvas.width, height: canvas.height, alignment: .topLeading)
                        .mask(alignment: .topLeading) { Rectangle().frame(width: maskRect.width, height: maskRect.height)
                                .offset(x: maskRect.minX, y: maskRect.minY) }
                        .opacity(timeline.frame > m.lastFrame(fps: timeline.fps) ? 0 : (mode == 3 && index == 1 ? mix : 1))
                }
            }
            if mode == 2 { Rectangle().fill(.white.opacity(0.7)).frame(width: 1, height: canvas.height).offset(x: canvas.width * mix) }
        }.clipped()
    }
    private func cell(_ index: Int, count: Int, tiles: Bool) -> CGRect {
        if !tiles { return CGRect(origin: .zero, size: canvas) }
        let columns = max(1, Int(ceil(sqrt(Double(count)))))
        let rows = (count + columns - 1) / columns, row = index / columns
        let w = (canvas.width - CGFloat(columns - 1)) / CGFloat(columns)
        let h = (canvas.height - CGFloat(rows - 1)) / CGFloat(rows)
        let pad = CGFloat(columns - min(columns, count - row * columns)) * (w + 1) * 0.5
        return CGRect(x: pad + CGFloat(index % columns) * (w + 1), y: CGFloat(row) * (h + 1), width: max(1,w), height: max(1,h))
    }
}

struct ReviewPlayer: View {
    private enum MarkupUndo {
        case added(index: Int)
        case erased(index: Int, mark: PencilMark)
    }

    @State private var review: ReviewProject
    @State private var markupHistory: [Int: [MarkupUndo]] = [:]
    @State private var markedFrameNumbers: [Int]
    @StateObject private var timeline = ReviewTimeline()
    @State private var tool: MarkupTool = .view
    @State private var brush = "#ffffc445"
    @State private var lineWidth = 4.0
    @State private var fontSize = 28.0
    @State private var ghosts = true
    @State private var styleSheet = false
    @State private var infoSheet = false
    @State private var speedEdit: ReviewSpeedEdit?
    @State private var error: String?
    @State private var scrubStart: Int?
    @AppStorage("review.inspectorExpanded") private var inspectorExpanded = true
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.dynamicTypeSize) private var typeSize
    @Environment(\.dismiss) private var dismiss
    let onSend: (ReviewProject) -> Void

    init(project: ReviewProject, onSend: @escaping (ReviewProject) -> Void) {
        _review = State(initialValue: project)
        _markedFrameNumbers = State(initialValue: project.scene.annotations?.markedFrames ?? [])
        if let marks = project.scene.annotations {
            _brush = State(initialValue: marks.color)
            _lineWidth = State(initialValue: marks.width)
            _fontSize = State(initialValue: marks.font_size ?? 28)
        }
        self.onSend = onSend
    }

    var body: some View {
        GeometryReader { geometry in
            let wide = geometry.size.width >= 570 && !typeSize.isAccessibilitySize
            let sideways = wide && geometry.size.width > geometry.size.height
            VStack(spacing: 0) {
                header(wide: wide, sideways: sideways)
                Divider()
                if sideways || !inspectorExpanded {
                    HStack(alignment: .top, spacing: 0) {
                        VStack(spacing: 0) {
                            stage
                            frameRuler.padding(.horizontal, 18).padding(.vertical, 10)
                        }
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                        if inspectorExpanded {
                            Divider()
                            VStack(spacing: 0) {
                                ScrollView {
                                    VStack(alignment: .leading, spacing: 14) {
                                        transport
                                        Divider()
                                        markupControls
                                        markedFrames
                                    }.padding(16)
                                }
                                sendButton.padding([.horizontal, .bottom], 14)
                            }
                            .frame(width: min(234, max(196, geometry.size.width * 0.25)))
                            .background(Palette.card)
                        }
                    }
                } else {
                    ScrollView {
                        VStack(spacing: 0) {
                            stage.frame(height: min(geometry.size.height * 0.56, geometry.size.width / referenceAspect))
                            frameRuler.padding(.horizontal, wide ? 22 : 16).padding(.vertical, 9)
                            Divider()
                            if wide {
                                HStack(alignment: .top, spacing: 20) {
                                    VStack(alignment: .leading, spacing: 16) {
                                        transport
                                        markedFrames
                                    }.frame(maxWidth: .infinity, alignment: .leading)
                                    Divider()
                                    VStack(alignment: .leading, spacing: 14) {
                                        markupControls
                                        sendButton
                                    }.frame(maxWidth: .infinity, alignment: .leading)
                                }.padding(22)
                            } else {
                                VStack(alignment: .leading, spacing: 12) {
                                    transport
                                    markupControls
                                    markedFrames
                                    sendButton
                                }.padding(16)
                            }
                        }
                    }.scrollBounceBehavior(.basedOnSize)
                }
            }
        }
        .background(Palette.paper).foregroundStyle(Palette.ink).tint(Palette.accent)
        .toolbar(.hidden, for: .navigationBar)
        .sheet(isPresented: $infoSheet) {
            NavigationStack {
                ScrollView { Text(review.note.isEmpty ? "这个工程没有填写备注。" : review.note)
                    .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading).padding() }
                    .background(Palette.paper).navigationTitle("工程备注").navigationBarTitleDisplayMode(.inline)
                    .toolbar { Button("完成") { infoSheet = false } }
            }.presentationDetents([.medium, .large]).preferredColorScheme(.light)
        }
        .sheet(item: $speedEdit) { edit in
            ReviewSpeedEditor(edit: edit, speed: review.scene.playbackSpeed,
                              extent: timeline.first...timeline.last, save: saveSpeed)
        }
        .sheet(isPresented: $styleSheet) {
            NavigationStack {
                Form {
                    HStack {
                        ForEach(["#ffffc445", "#ffec5438", "#ff39b4ce", "#ffffffff", "#ff181818"], id: \.self) { hex in
                            Button { brush = hex } label: {
                                Circle().fill(Color(uiColor: UIColor(reviewHex: hex)))
                                    .overlay(Circle().stroke(.secondary.opacity(0.6)))
                                    .overlay { if brush == hex { Image(systemName: "checkmark").foregroundStyle(hex == "#ff181818" ? .white : .black) } }
                                    .frame(width: 34, height: 34)
                            }.buttonStyle(.plain).accessibilityLabel(hex)
                        }
                    }
                    LabeledContent("线宽") { Slider(value: $lineWidth, in: 1...32, step: 1); Text("\(Int(lineWidth))").monospacedDigit() }
                    LabeledContent("字号") { Slider(value: $fontSize, in: 10...120, step: 1); Text("\(Int(fontSize))").monospacedDigit() }
                    if review.scene.annotations?.ghosting == true { Toggle("显示工程洋葱皮", isOn: $ghosts) }
                }
                .scrollContentBackground(.hidden).background(Palette.paper)
                .navigationTitle("批注样式").navigationBarTitleDisplayMode(.inline)
                .toolbar { Button("完成") { styleSheet = false } }
            }.presentationDetents([.medium, .large]).tint(Palette.accent).preferredColorScheme(.light)
        }
        .alert("审阅提示", isPresented: Binding(get: { error != nil || timeline.playbackError != nil }, set: { if !$0 { error = nil; timeline.playbackError = nil } })) {
            Button("好") { error = nil; timeline.playbackError = nil }
        } message: { Text(error ?? timeline.playbackError ?? "") }
        .task { await timeline.prepare(review) }
        .onDisappear { timeline.stop() }
        .onChange(of: scenePhase) { _, phase in if phase != .active { timeline.stop() } }
    }
    private func header(wide: Bool, sideways: Bool) -> some View {
        HStack(spacing: 12) {
            Button { dismiss() } label: {
                Image(systemName: "chevron.backward").font(.headline).frame(width: 44, height: 44)
            }.accessibilityLabel("返回审阅列表").accessibilityIdentifier("review.backToList")
            VStack(alignment: .leading, spacing: 2) {
                Text(review.title).font(.headline).lineLimit(2)
                Text(compareDescription).font(.caption).foregroundStyle(Palette.muted)
            }
            Spacer(minLength: 2)
            Button { infoSheet = true } label: {
                HStack(spacing: 6) {
                    Image(systemName: "text.alignleft")
                    if wide { Text("工程备注") }
                }
                .font(.subheadline.weight(.medium)).frame(minWidth: 44, minHeight: 44)
            }.buttonStyle(.plain).accessibilityLabel("工程备注")
            Button { inspectorExpanded.toggle() } label: {
                HStack(spacing: 6) {
                    Image(systemName: sideways ? "sidebar.right" : "rectangle.bottomthird.inset.filled")
                    if wide { Text("检查器") }
                }
                .font(.subheadline.weight(.semibold))
                .padding(.horizontal, wide ? 9 : 0)
                .frame(minWidth: 44, minHeight: 44)
                .foregroundStyle(inspectorExpanded ? Palette.accent : Palette.ink)
                .background(inspectorExpanded ? Palette.wash : .clear, in: RoundedRectangle(cornerRadius: 9))
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .accessibilityLabel(inspectorExpanded ? "收起检查器" : "展开检查器")
            .accessibilityIdentifier("review.inspectorToggle")
        }
        .padding(.leading, 4).padding(.trailing, 16).padding(.vertical, 4)
        .background(Palette.card)
    }

    private var compareDescription: String {
        let count = review.scene.clips.count
        if count <= 1 { return "单路审阅" }
        let mode = switch review.scene.mode ?? 1 {
        case 0: "单路"
        case 2: "划像对比"
        case 3: "叠加对比"
        default: "平铺对比"
        }
        return "\(mode) · \(count) 个素材"
    }

    private var referenceAspect: CGFloat {
        guard let size = review.scene.annotations?.referenceSize, size.count == 2,
              size[0] > 0, size[1] > 0 else { return 16.0 / 9 }
        return size[0] / size[1]
    }

    private var stage: some View {
        GeometryReader { proxy in
            let width = min(proxy.size.width, proxy.size.height * referenceAspect)
            let size = CGSize(width: width, height: width / referenceAspect)
            ZStack {
                Color(red: 0.076, green: 0.071, blue: 0.070)
                ZStack {
                    ReviewPictures(timeline: timeline, scene: review.scene, canvas: size)
                    ReviewMarkup(review: review, frame: timeline.frame, tool: tool, color: brush, width: lineWidth,
                                 fontSize: fontSize, showGhosts: ghosts, onBegin: { timeline.seek(timeline.frame) },
                                 onAdd: addMarkup, onErase: eraseMarkup)
                    if tool == .view {
                        Color.clear.contentShape(Rectangle()).gesture(DragGesture(minimumDistance: 4)
                            .onChanged { value in
                                let start = scrubStart ?? timeline.frame
                                scrubStart = start
                                let target = min(timeline.last, max(timeline.first, start + Int(value.translation.width / 8)))
                                if timeline.playing || target != timeline.frame { timeline.seek(target) }
                            }
                            .onEnded { _ in scrubStart = nil })
                    }
                    if timeline.loading { ProgressView().tint(.white).allowsHitTesting(false) }
                }.frame(width: size.width, height: size.height).clipped()
            }
        }
    }

    private var frameRuler: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(spacing: 7) {
                Text("帧 \(timeline.frame)").font(.system(.title3, design: .monospaced).weight(.semibold))
                    .accessibilityIdentifier("review.frame")
                ReviewSpeedMenu(global: review.scene.playbackSpeed.global, select: { value in
                    var speed = review.scene.playbackSpeed
                    speed.global = value
                    do { try saveSpeed(speed) } catch { self.error = error.localizedDescription }
                }, customize: { speedEdit = ReviewSpeedEdit(selection: nil, original: nil) },
                   editLocal: { editSpeed(timeline.frame...timeline.frame) })
                .disabled(timeline.loading)
                Spacer()
                if !inspectorExpanded && !typeSize.isAccessibilitySize {
                    transportControls.frame(width: 146)
                    Spacer()
                }
                Text("\(timeline.fps.formatted(.number.precision(.fractionLength(0...3)))) fps")
                    .font(.subheadline.monospacedDigit()).foregroundStyle(Palette.muted)
            }
            if !inspectorExpanded && typeSize.isAccessibilitySize {
                transportControls
            }
            Slider(value: Binding(get: { Double(timeline.frame) }, set: { timeline.seek(Int($0.rounded())) }),
                   in: Double(timeline.first)...Double(max(timeline.first + 1, timeline.last)), step: 1)
                .accessibilityLabel("工程时间线").disabled(timeline.loading || timeline.last <= timeline.first)
            MarkupFrameBand(first: timeline.first, last: timeline.last, frames: markedFrameNumbers).equatable()
            ReviewSpeedBand(first: timeline.first, last: timeline.last,
                            ranges: review.scene.playbackSpeed.ranges, edit: editSpeed,
                            editCurrent: { editSpeed(timeline.frame...timeline.frame) })
                .equatable().disabled(timeline.loading)
            HStack {
                Text(String(timeline.first))
                Spacer()
                Text(String(timeline.last))
            }.font(.caption.monospacedDigit()).foregroundStyle(Palette.muted)
        }
    }

    private var transport: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("播放").font(.headline)
            transportControls
        }
    }

    private var transportControls: some View {
        HStack(spacing: 4) {
            transportButton("上一帧", icon: "backward.frame") { timeline.seek(timeline.frame - 1) }
            transportButton(timeline.playing ? "暂停" : "播放", icon: timeline.playing ? "pause.fill" : "play.fill") {
                tool = .view
                timeline.toggle()
            }
            transportButton("下一帧", icon: "forward.frame") { timeline.seek(timeline.frame + 1) }
        }
        .padding(3).background(Palette.wash.opacity(0.65), in: RoundedRectangle(cornerRadius: 12))
        .disabled(timeline.loading)
    }

    private func transportButton(_ label: String, icon: String, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: icon).frame(maxWidth: .infinity, minHeight: 44).contentShape(Rectangle())
        }.buttonStyle(.plain).accessibilityLabel(label)
    }

    private var markupControls: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("批注").font(.headline).accessibilityIdentifier("review.tools")
            ViewThatFits(in: .horizontal) {
                HStack(spacing: 2) {
                    toolButton(.view, "查看", "hand.point.up.left")
                    toolButton(.pen, "画笔", "pencil.tip")
                    toolButton(.text, "文字", "text.bubble")
                    toolButton(.eraser, "橡皮擦", "eraser")
                }
                VStack(spacing: 2) {
                    HStack(spacing: 2) {
                        toolButton(.view, "查看", "hand.point.up.left")
                        toolButton(.pen, "画笔", "pencil.tip")
                    }
                    HStack(spacing: 2) {
                        toolButton(.text, "文字", "text.bubble")
                        toolButton(.eraser, "橡皮擦", "eraser")
                    }
                }
            }
            Button { styleSheet = true } label: {
                HStack(spacing: 8) {
                    Circle().fill(Color(uiColor: UIColor(reviewHex: brush)))
                        .overlay(Circle().stroke(Palette.muted.opacity(0.55))).frame(width: 15, height: 15)
                    Text("批注样式")
                    Spacer()
                    Image(systemName: "chevron.forward").font(.caption)
                }.frame(minHeight: 44).contentShape(Rectangle())
            }.buttonStyle(.plain).font(.subheadline)
            Button(action: undoMarkup) {
                Label("撤销本帧批注", systemImage: "arrow.uturn.backward").frame(minHeight: 44)
            }
                .font(.subheadline).accessibilityIdentifier("review.undoMarkup")
                .accessibilityHint("撤销在此帧添加或擦除的批注")
                .disabled(markupHistory[timeline.frame]?.last == nil && !markedFrameNumbers.contains(timeline.frame))
        }
    }

    @ViewBuilder private var markedFrames: some View {
        if !markedFrameNumbers.isEmpty {
            VStack(alignment: .leading, spacing: 8) {
                Text("已批注帧").font(.subheadline.weight(.semibold))
                ScrollView(.horizontal) {
                    LazyHStack(spacing: 4) {
                        ForEach(markedFrameNumbers, id: \.self) { frame in
                            Button { timeline.seek(frame) } label: {
                                Text(String(frame)).font(.subheadline.monospacedDigit())
                                    .padding(.horizontal, 10).frame(minWidth: 44, minHeight: 44)
                                    .background(timeline.frame == frame ? Palette.wash : Palette.paper, in: RoundedRectangle(cornerRadius: 9))
                            }.buttonStyle(.plain).accessibilityLabel("转到批注帧 \(frame)")
                        }
                    }
                }.scrollIndicators(.hidden)
            }
        }
    }

    private var sendButton: some View {
        Button {
            timeline.stop()
            onSend(review)
        } label: {
            Label("发回制作端", systemImage: "paperplane.fill")
                .font(.subheadline.weight(.semibold)).foregroundStyle(.white)
                .frame(maxWidth: .infinity, minHeight: 46)
                .background(Palette.accent, in: RoundedRectangle(cornerRadius: 12))
        }.buttonStyle(.plain).accessibilityIdentifier("review.send")
    }

    private func editSpeed(_ selection: ClosedRange<Int>) {
        speedEdit = .local(selection, in: review.scene.playbackSpeed)
    }
    private func saveSpeed(_ speed: ReviewPlaybackSpeed) throws {
        guard review.scene.playbackSpeed != speed else { return }
        review = try review.saving(speed: speed)
        timeline.apply(speed: speed)
    }

    private func persistMarkup(_ document: PencilDocument) -> Bool {
        do {
            review = try review.saving(document)
            markedFrameNumbers = document.markedFrames
            return true
        } catch {
            self.error = error.localizedDescription
            return false
        }
    }

    private func addMarkup(frame: Int, reference: CGSize, mark: PencilMark) {
        var document = review.scene.annotations ?? .blank
        if document.referenceSize == nil { document.referenceSize = [reference.width, reference.height] }
        switch mark {
        case .stroke(let stroke):
            document.color = stroke.color
            document.width = stroke.width
        case .text(let text):
            document.color = text.color
            document.font_size = text.font_size
        }
        var index = 0
        document.edit(frame: frame) { layer in
            index = layer.markCount
            layer.insertMark(mark, at: index)
        }
        if persistMarkup(document) { markupHistory[frame, default: []].append(.added(index: index)) }
    }

    private func eraseMarkup(frame: Int, index: Int) {
        guard var document = review.scene.annotations else { return }
        var removed: PencilMark?
        document.edit(frame: frame) { removed = $0.removeMark(at: index) }
        if let removed, persistMarkup(document) {
            markupHistory[frame, default: []].append(.erased(index: index, mark: removed))
        }
    }

    private func undoMarkup() {
        guard var document = review.scene.annotations else { return }
        let frame = timeline.frame
        timeline.stop()
        let edit = markupHistory[frame]?.last
        document.edit(frame: frame) { layer in
            switch edit {
            case .added(let index): _ = layer.removeMark(at: index)
            case .erased(let index, let mark): layer.insertMark(mark, at: index)
            case nil: _ = layer.removeMark(at: layer.markCount - 1)
            }
        }
        if persistMarkup(document), edit != nil {
            markupHistory[frame]?.removeLast()
            if markupHistory[frame]?.isEmpty == true { markupHistory[frame] = nil }
        }
    }

    private func toolButton(_ choice: MarkupTool, _ title: String, _ icon: String) -> some View {
        Button {
            timeline.seek(timeline.frame)
            tool = choice
        } label: {
            VStack(spacing: 3) {
                Image(systemName: icon)
                Text(title).font(.caption.weight(.medium))
            }
            .frame(minWidth: 44, maxWidth: .infinity, minHeight: 48)
            .foregroundStyle(tool == choice ? Palette.accent : Palette.ink)
            .background(tool == choice ? Palette.wash : .clear, in: RoundedRectangle(cornerRadius: 9))
            .contentShape(Rectangle())
        }.buttonStyle(.plain).accessibilityLabel(title)
            .accessibilityAddTraits(tool == choice ? .isSelected : [])
            .accessibilityIdentifier("review.tool." + title)
    }

}

private struct MarkupFrameBand: View, Equatable {
    let first, last: Int
    let frames: [Int]

    var body: some View {
        Group {
            if frames.isEmpty {
                Color.clear.accessibilityHidden(true)
            } else {
                band
                    .accessibilityElement(children: .ignore)
                    .accessibilityLabel("批注时间线")
                    .accessibilityValue("\(frames.count) 个批注帧")
                    .accessibilityIdentifier("review.annotationBand")
            }
        }
        .frame(height: 7)
        .allowsHitTesting(false)
    }

    private var band: some View {
        Canvas { context, size in
            let inset = min(14, size.width / 4)
            let width = size.width - inset * 2
            let duration = Double(max(1, last - first))
            var path = Path()
            for frame in frames where frame >= first && frame <= last {
                let x = inset + width * Double(frame - first) / duration
                path.addRoundedRect(in: CGRect(x: x - 1.5, y: 1, width: 3, height: 5),
                                    cornerSize: CGSize(width: 1, height: 1))
            }
            context.fill(path, with: .color(Color(red: 0.45, green: 0.31, blue: 0.63)))
        }
    }
}

extension UIColor {
    convenience init(reviewHex value: String) {
        let hex = String(value.drop(while: { $0 == "#" }))
        let v = UInt64(hex, radix: 16) ?? 0xffffffff
        self.init(red: CGFloat((v >> 16) & 255) / 255, green: CGFloat((v >> 8) & 255) / 255,
                  blue: CGFloat(v & 255) / 255, alpha: hex.count == 8 ? CGFloat((v >> 24) & 255) / 255 : 1)
    }
}
