import SwiftUI
import UIKit

enum MarkupTool: String, CaseIterable, Identifiable {
    case view, pen, text
    var id: Self { self }
}

extension PencilDocument {
    mutating func undoLast(at frame: Int) {
        edit(frame: frame) { marks in
            let lastIndex = marks.strokes.count + (marks.texts?.count ?? 0) - 1
            if marks.texts?.last?.index == lastIndex {
                marks.texts?.removeLast()
            } else if !marks.strokes.isEmpty {
                marks.strokes.removeLast()
            }
        }
    }
}

private struct MarkupGeometry: Equatable {
    let reference: CGSize
    let scale: CGFloat
    let origin: CGPoint

    init(viewport: CGSize, reference: [Double]?) {
        let size = CGSize(width: max(1, viewport.width), height: max(1, viewport.height))
        if let r = reference, r.count == 2, r.allSatisfy({ $0.isFinite && $0 >= 1 }) {
            self.reference = CGSize(width: r[0], height: r[1])
        } else {
            self.reference = size
        }
        scale = min(size.width / self.reference.width, size.height / self.reference.height)
        origin = CGPoint(x: (size.width - self.reference.width * scale) / 2,
                         y: (size.height - self.reference.height * scale) / 2)
    }

    func referencePoint(_ p: CGPoint) -> CGPoint {
        CGPoint(x: (p.x - origin.x) / scale, y: (p.y - origin.y) / scale)
    }

    func viewportPoint(_ p: CGPoint) -> CGPoint {
        CGPoint(x: p.x * scale + origin.x, y: p.y * scale + origin.y)
    }
}

private struct TextPlacement: Identifiable {
    let id = UUID()
    let project: URL
    let frame: Int
    let reference: CGSize
    let point: CGPoint
    let color: String
    let fontSize: Double
}

struct ReviewMarkup: View {
    let review: ReviewProject
    let frame: Int
    let tool: MarkupTool
    let color: String
    let width: Double
    let fontSize: Double
    let showGhosts: Bool
    let onBegin: () -> Void
    let onChange: (PencilDocument) -> Void
    @State private var placement: TextPlacement?

    private func commit(reference: CGSize, edit: (inout PencilDocument) -> Void) {
        var document = review.scene.annotations ?? .blank
        if document.referenceSize == nil || document.frames.isEmpty {
            document.referenceSize = [reference.width, reference.height]
        }
        edit(&document)
        onChange(document)
    }

    var body: some View {
        GeometryReader { proxy in
            let document = review.scene.annotations ?? .blank
            let reference = placement.map { [$0.reference.width, $0.reference.height] } ?? document.referenceSize
            let geometry = MarkupGeometry(viewport: proxy.size, reference: reference)
            let anchor = geometry.viewportPoint(placement?.point ?? .zero)
            ZStack(alignment: .topLeading) {
                MarkupSurface(document: document, project: review.id, frame: frame, tool: tool, geometry: geometry,
                              color: color, width: width, showGhosts: showGhosts, onBegin: onBegin,
                              onStroke: { stroke in
                    commit(reference: geometry.reference) { marks in
                        marks.color = stroke.color
                        marks.width = stroke.width
                        marks.edit(frame: frame) { $0.strokes.append(stroke) }
                    }
                }, onText: { point in
                    placement = TextPlacement(project: review.id, frame: frame, reference: geometry.reference,
                                              point: point, color: color, fontSize: fontSize)
                })
                .allowsHitTesting(tool != .view)
                Color.clear.frame(width: 1, height: 1)
                    .accessibilityHidden(true)
                    .popover(item: $placement) { draft in
                        MarkupTextEditor(onCancel: { placement = nil }, onSave: { text in
                            guard placement?.id == draft.id, draft.project == review.id,
                                  draft.frame == frame, tool == .text else { return }
                            commit(reference: draft.reference) { marks in
                                marks.color = draft.color
                                marks.font_size = draft.fontSize
                                marks.edit(frame: draft.frame) { layer in
                                    let index = layer.strokes.count + (layer.texts?.count ?? 0)
                                    let mark = PencilText(index: index, x: draft.point.x, y: draft.point.y,
                                                          color: draft.color, font_size: draft.fontSize, text: text)
                                    if layer.texts == nil { layer.texts = [] }
                                    layer.texts?.append(mark)
                                }
                            }
                            placement = nil
                        })
                        .presentationCompactAdaptation(.popover)
                    }
                    .position(anchor)
            }
        }
        .allowsHitTesting(tool != .view)
        .onChange(of: review.id) { placement = nil }
        .onChange(of: frame) { placement = nil }
        .onChange(of: tool) { placement = nil }
        .onDisappear { placement = nil }
    }
}

private struct MarkupTextEditor: View {
    let onCancel: () -> Void
    let onSave: (String) -> Void
    @State private var text = ""
    @FocusState private var focused: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("文字批注").font(.headline)
            TextEditor(text: $text)
                .scrollContentBackground(.hidden)
                .padding(3)
                .background(Palette.card, in: RoundedRectangle(cornerRadius: 7))
                .focused($focused)
                .frame(height: 80)
                .accessibilityLabel("批注文字")
                .accessibilityIdentifier("markupTextEditor")
            HStack {
                Text("\(text.utf16.count) / 4096").font(.caption.monospacedDigit())
                Spacer()
                Button("取消", action: onCancel).accessibilityIdentifier("markupTextCancel")
                Button("添加") { onSave(text) }
                    .buttonStyle(.borderedProminent).foregroundStyle(.white)
                    .disabled(text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || text.utf16.count > 4096)
                    .accessibilityIdentifier("markupTextSave")
            }
        }
        .padding(14).frame(width: 280)
        .foregroundStyle(Palette.ink).tint(Palette.accent).background(Palette.paper)
        .presentationBackground(Palette.paper).preferredColorScheme(.light)
        .onAppear { focused = true }
    }
}

private struct MarkupSurface: UIViewRepresentable {
    let document: PencilDocument
    let project: URL
    let frame: Int
    let tool: MarkupTool
    let geometry: MarkupGeometry
    let color: String
    let width: Double
    let showGhosts: Bool
    let onBegin: () -> Void
    let onStroke: (PencilStroke) -> Void
    let onText: (CGPoint) -> Void

    func makeUIView(context: Context) -> InkView { InkView() }
    func updateUIView(_ view: InkView, context: Context) { view.surface = self }

    final class InkView: UIView, UIGestureRecognizerDelegate {
        var surface: MarkupSurface? {
            didSet {
                if oldValue?.project != surface?.project || oldValue?.frame != surface?.frame ||
                   oldValue?.tool != surface?.tool || oldValue?.geometry != surface?.geometry { cancel() }
                penContact.isEnabled = surface?.tool == .pen
                setNeedsDisplay()
            }
        }
        private let preview = CAShapeLayer()
        private let penContact = UILongPressGestureRecognizer()
        private var touch: UITouch?
        private var path = CGMutablePath()
        private var points: [Double] = []
        private var brush = PencilStroke(color: "", width: 1, points: [])
        private var firstPoint = CGPoint.zero
        private var lastPoint = CGPoint.zero

        override init(frame: CGRect) {
            super.init(frame: frame)
            isOpaque = false
            backgroundColor = .clear
            clipsToBounds = true
            isMultipleTouchEnabled = false
            // Claim a drawing contact at touch-down. Otherwise the navigation controller's
            // full-screen back swipe can cancel a horizontal stroke partway through.
            penContact.minimumPressDuration = 0
            penContact.cancelsTouchesInView = false
            penContact.delaysTouchesEnded = false
            penContact.delegate = self
            penContact.isEnabled = false
            addGestureRecognizer(penContact)
            accessibilityIdentifier = "reviewMarkupCanvas"
            accessibilityLabel = "逐帧标注画布"
            isAccessibilityElement = true
            preview.lineCap = .round
            preview.lineJoin = .round
            preview.actions = ["path": NSNull(), "fillColor": NSNull(), "strokeColor": NSNull(), "lineWidth": NSNull()]
            layer.addSublayer(preview)
        }
        required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

        func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                               shouldBeRequiredToFailBy other: UIGestureRecognizer) -> Bool {
            guard gestureRecognizer === penContact, other is UIPanGestureRecognizer,
                  let ancestor = other.view, ancestor !== self else { return false }
            return isDescendant(of: ancestor)
        }

        override func layoutSubviews() {
            super.layoutSubviews()
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            preview.frame = bounds
            CATransaction.commit()
        }

        override func draw(_ rect: CGRect) {
            guard let surface, let ctx = UIGraphicsGetCurrentContext() else { return }
            let document = surface.document
            let ghosts = surface.showGhosts && document.ghosting
            let before = ghosts ? min(1000, max(0, document.before)) : 0
            let after = ghosts ? min(1000, max(0, document.after)) : 0
            let frame = Double(surface.frame)
            let visible = document.frames.filter {
                let delta = Double($0.frame) - frame
                return delta >= -Double(before) && delta <= Double(after)
            }.sorted {
                let a = abs(Double($0.frame) - frame), b = abs(Double($1.frame) - frame)
                return a == b ? $0.frame < $1.frame : a > b
            }
            ctx.translateBy(x: surface.geometry.origin.x, y: surface.geometry.origin.y)
            ctx.scaleBy(x: surface.geometry.scale, y: surface.geometry.scale)
            ctx.setLineCap(.round)
            ctx.setLineJoin(.round)
            for layer in visible {
                let distance = Double(layer.frame) - frame
                ctx.setAlpha(document.fade ? 1 - abs(distance) / Double(1 + (distance < 0 ? before : after)) : 1)
                let texts = layer.texts ?? []
                var ti = 0, si = 0
                for index in 0..<(layer.strokes.count + texts.count) {
                    if ti < texts.count, texts[ti].index == index {
                        draw(texts[ti], in: ctx)
                        ti += 1
                    } else if si < layer.strokes.count {
                        draw(layer.strokes[si], in: ctx)
                        si += 1
                    }
                }
            }
        }

        private func draw(_ stroke: PencilStroke, in ctx: CGContext) {
            let points = stroke.points
            guard points.count >= 2 else { return }
            let color = UIColor(reviewHex: stroke.color).cgColor
            let first = CGPoint(x: points[0], y: points[1])
            if points.count == 2 {
                ctx.setFillColor(color)
                ctx.fillEllipse(in: CGRect(origin: first, size: .zero).insetBy(dx: -stroke.width / 2, dy: -stroke.width / 2))
                return
            }
            ctx.setStrokeColor(color)
            ctx.setLineWidth(stroke.width)
            ctx.beginPath()
            ctx.move(to: first)
            for i in stride(from: 2, to: points.count - 1, by: 2) {
                ctx.addLine(to: CGPoint(x: points[i], y: points[i + 1]))
            }
            ctx.strokePath()
        }

        private func draw(_ text: PencilText, in ctx: CGContext) {
            ctx.saveGState()
            ctx.translateBy(x: text.x, y: text.y)
            ctx.scaleBy(x: text.font_size / 64, y: text.font_size / 64)
            let font = UIFont.systemFont(ofSize: 64)
            let style: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: UIColor(reviewHex: text.color)]
            for (i, line) in text.text.components(separatedBy: "\n").enumerated() {
                (line as NSString).draw(at: CGPoint(x: 0, y: CGFloat(i) * font.lineHeight), withAttributes: style)
            }
            ctx.restoreGState()
        }

        override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
            guard touch == nil, let first = touches.first, let surface, surface.tool != .view else { return }
            touch = first
            firstPoint = first.location(in: self)
            lastPoint = firstPoint
            surface.onBegin()
            if surface.tool == .pen {
                brush = PencilStroke(color: surface.color, width: surface.width, points: [])
                let reference = surface.geometry.referencePoint(firstPoint)
                points = [reference.x, reference.y]
                path = CGMutablePath()
                path.move(to: firstPoint)
                let width = brush.width * surface.geometry.scale
                preview.lineWidth = width
                preview.fillColor = UIColor(reviewHex: brush.color).cgColor
                preview.strokeColor = nil
                preview.path = CGPath(ellipseIn: CGRect(origin: firstPoint, size: .zero).insetBy(dx: -width/2, dy: -width/2),
                                      transform: nil)
            }
        }

        override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
            guard let touch, touches.contains(touch), let surface else { return }
            for sample in event?.coalescedTouches(for: touch) ?? [touch] {
                let p = sample.location(in: self)
                if p == lastPoint { continue }
                lastPoint = p
                if surface.tool == .text {
                    if hypot(p.x - firstPoint.x, p.y - firstPoint.y) > 12 { cancel(); return }
                } else {
                    let reference = surface.geometry.referencePoint(p)
                    points.append(reference.x)
                    points.append(reference.y)
                    path.addLine(to: p)
                }
            }
            if surface.tool == .pen && points.count > 2 {
                preview.strokeColor = UIColor(reviewHex: brush.color).cgColor
                preview.fillColor = nil
                preview.path = path
            }
        }

        override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
            touchesMoved(touches, with: event)
            guard let touch, touches.contains(touch), let surface else { return }
            if surface.tool == .pen && !points.isEmpty {
                brush.points = points
                let result = brush
                cancel()
                surface.onStroke(result)
            } else {
                let anchor = surface.geometry.referencePoint(firstPoint)
                cancel()
                if surface.tool == .text { surface.onText(anchor) }
            }
        }

        override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { cancel() }
        private func cancel() {
            touch = nil
            preview.path = nil
            path = CGMutablePath()
            points = []
            brush.points = []
        }
    }
}
