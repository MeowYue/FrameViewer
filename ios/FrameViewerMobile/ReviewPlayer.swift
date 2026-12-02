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
    @State private var review: ReviewProject
    @StateObject private var timeline = ReviewTimeline()
    @State private var tool: MarkupTool = .view
    @State private var brush = "#ffffc445"
    @State private var lineWidth = 4.0
    @State private var fontSize = 28.0
    @State private var ghosts = true
    @State private var styleSheet = false
    @State private var infoSheet = false
    @State private var error: String?
    @State private var scrubStart: Int?
    @Environment(\.scenePhase) private var scenePhase
    let onSend: (ReviewProject) -> Void

    init(project: ReviewProject, onSend: @escaping (ReviewProject) -> Void) {
        _review = State(initialValue: project)
        self.onSend = onSend
    }

    var body: some View {
        GeometryReader { container in
            let landscape = container.size.width > container.size.height * 1.3
            let reference = review.scene.annotations?.referenceSize
            let aspect = reference.flatMap { $0.count == 2 ? $0[0] / $0[1] : nil } ?? 16.0 / 9
            VStack(spacing: landscape ? 4 : 14) {
                GeometryReader { geo in
                    let w = min(geo.size.width, geo.size.height * aspect)
                    let size = CGSize(width: w, height: w / aspect)
                    ZStack {
                        Color(red: 0.076, green: 0.071, blue: 0.070)
                        ZStack {
                            ReviewPictures(timeline: timeline, scene: review.scene, canvas: size)
                            ReviewMarkup(review: review, frame: timeline.frame, tool: tool, color: brush, width: lineWidth,
                                         fontSize: fontSize, showGhosts: ghosts, onBegin: { timeline.seek(timeline.frame) },
                                         onChange: save)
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
                .frame(maxHeight: landscape ? .infinity : min(container.size.height * 0.60, container.size.width / aspect))
                VStack(spacing: landscape ? 2 : 10) {
                    HStack {
                        Text("帧 \(timeline.frame)").font(.system(.body, design: .monospaced).weight(.semibold))
                            .accessibilityIdentifier("review.frame")
                        Spacer()
                        Text("\(timeline.fps.formatted(.number.precision(.fractionLength(0...3)))) fps")
                            .font(.footnote.monospacedDigit()).foregroundStyle(.secondary)
                    }
                    HStack(spacing: 12) {
                        control("上一帧", icon: "backward.frame") { timeline.seek(timeline.frame - 1) }
                        control(timeline.playing ? "暂停" : "播放", icon: timeline.playing ? "pause.fill" : "play.fill") {
                            tool = .view
                            timeline.toggle()
                        }
                        control("下一帧", icon: "forward.frame") { timeline.seek(timeline.frame + 1) }
                        Slider(value: Binding(get: { Double(timeline.frame) }, set: { timeline.seek(Int($0.rounded())) }),
                               in: Double(timeline.first)...Double(max(timeline.first + 1, timeline.last)), step: 1)
                            .accessibilityLabel("工程时间线")
                            .disabled(timeline.last <= timeline.first)
                    }.disabled(timeline.loading)
                    HStack(spacing: 8) {
                        toolButton(.view, "查看", "hand.point.up.left")
                        toolButton(.pen, "画笔", "pencil.tip")
                        toolButton(.text, "文字", "textformat")
                        Spacer()
                        control("批注样式", icon: "slider.horizontal.3") { styleSheet = true }
                        control("撤销本帧最后一条批注", icon: "arrow.uturn.backward") {
                            guard var doc = review.scene.annotations else { return }
                            doc.undoLast(at: timeline.frame)
                            save(doc)
                        }.disabled(!(review.scene.annotations?.frames.contains { $0.frame == timeline.frame } ?? false))
                    }
                }
                .padding(.horizontal, landscape ? 12 : 18).padding(.bottom, landscape ? 0 : 10)
                if !landscape {
                    let marked = (review.scene.annotations?.frames ?? []).map(\.frame).sorted()
                    if !marked.isEmpty {
                        VStack(alignment: .leading, spacing: 8) {
                            Text("已批注帧").font(.subheadline.weight(.semibold))
                            ScrollView(.horizontal) {
                                LazyHStack {
                                    ForEach(marked, id: \.self) { f in
                                        Button { timeline.seek(f) } label: {
                                            Text("\(f)").font(.body.monospacedDigit())
                                                .padding(.horizontal, 12).frame(minHeight: 36)
                                                .background(timeline.frame == f ? Palette.wash : Palette.card, in: Capsule())
                                        }.accessibilityLabel("转到批注帧 \(f)")
                                    }
                                }
                            }.scrollIndicators(.hidden)
                        }.padding(.horizontal, 18)
                    }
                    Spacer(minLength: 0)
                }
            }
        }
        .background(Palette.paper).foregroundStyle(Palette.ink).tint(Palette.accent)
        .navigationTitle(review.title).navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItemGroup(placement: .topBarTrailing) {
                Button { infoSheet = true } label: { Image(systemName: "info.circle") }.accessibilityLabel("工程备注")
                Button("发回", systemImage: "paperplane") {
                    timeline.stop()
                    onSend(review)
                }.accessibilityIdentifier("review.send")
            }
        }
        .sheet(isPresented: $infoSheet) {
            NavigationStack {
                ScrollView { Text(review.note.isEmpty ? "这个工程没有填写备注。" : review.note)
                    .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading).padding() }
                    .background(Palette.paper).navigationTitle("工程备注").navigationBarTitleDisplayMode(.inline)
                    .toolbar { Button("完成") { infoSheet = false } }
            }.presentationDetents([.medium, .large]).preferredColorScheme(.light)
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
    private func save(_ document: PencilDocument) {
        do { review = try review.saving(document) } catch { self.error = error.localizedDescription }
    }
    private func control(_ label: String, icon: String, action: @escaping () -> Void) -> some View {
        Button(action: action) { Image(systemName: icon).frame(minWidth: 34, minHeight: 40) }
            .accessibilityLabel(label)
    }
    private func toolButton(_ choice: MarkupTool, _ title: String, _ icon: String) -> some View {
        Button {
            timeline.seek(timeline.frame)
            tool = choice
        } label: { Label(title, systemImage: icon).font(.subheadline.weight(.medium))
                .padding(.horizontal, 9).frame(minHeight: 38)
                .background(tool == choice ? Palette.accent.opacity(0.13) : .clear, in: Capsule()) }
            .accessibilityIdentifier("review.tool." + title)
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
