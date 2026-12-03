import SwiftUI

private let speedPresets: [Double] = [0.25, 0.5, 0.75, 1, 1.25, 1.5, 2, 4, 8]
private func speedLabel(_ rate: Double) -> String { rate.formatted(.number.precision(.significantDigits(1...12))) + "×" }

struct ReviewSpeedEdit: Identifiable {
    let id = UUID()
    let selection: ClosedRange<Int>?
    let original: ReviewSpeedRange?

    static func local(_ selection: ClosedRange<Int>, in speed: ReviewPlaybackSpeed) -> Self {
        let existing = speed.ranges.first {
            ($0.first...$0.last) == selection ||
                (selection.lowerBound == selection.upperBound && ($0.first...$0.last).contains(selection.lowerBound))
        }
        return Self(selection: existing.map { $0.first...$0.last } ?? selection, original: existing)
    }
}

struct ReviewSpeedMenu: View {
    let global: Double
    let select: (Double) -> Void
    let customize, editLocal: () -> Void

    var body: some View {
        Menu {
            ForEach(speedPresets, id: \.self) { rate in
                Button { select(rate) } label: {
                    if rate == global { Label(speedLabel(rate), systemImage: "checkmark") }
                    else { Text(speedLabel(rate)) }
                }.accessibilityIdentifier("review.globalSpeed.\(rate)")
            }
            Button("自定义倍速…", action: customize)
            Divider()
            Button("设置局部倍速…", action: editLocal).accessibilityIdentifier("review.editLocalSpeed")
        } label: {
            HStack(spacing: 3) {
                Text(speedLabel(global)).monospacedDigit()
                Image(systemName: "chevron.down").font(.caption2)
            }.font(.subheadline.weight(.semibold))
        }
        .accessibilityLabel("全局倍速").accessibilityValue(speedLabel(global)).accessibilityIdentifier("review.globalSpeed")
    }
}

struct ReviewSpeedBand: View {
    let first, last: Int
    let ranges: [ReviewSpeedRange]
    let edit: (ClosedRange<Int>) -> Void
    let editCurrent: () -> Void
    @State private var selection: ClosedRange<Int>?

    private func ink(_ rate: Double) -> Color {
        let t = min(1, abs(log2(rate)) / 3)
        if rate < 1 { return Color(red: 0.13, green: 0.59 - 0.30 * t, blue: 0.65 + 0.13 * t) }
        return Color(red: 0.79 - 0.07 * t, green: 0.55 - 0.34 * t, blue: 0.20 - 0.06 * t)
    }

    var body: some View {
        GeometryReader { proxy in
            let inset = min(14.0, proxy.size.width / 4)
            let width = max(1, proxy.size.width - 2 * inset)
            let ticks = CGFloat(max(1, last - first))
            let x = { (tick: Double) in inset + min(1, max(0, (tick - Double(first)) / ticks)) * width }
            let tick = { (pos: CGFloat) in min(last, first + Int((min(1, max(0, (pos - inset) / width)) * ticks).rounded())) }
            Canvas { context, size in
                func band(_ a: Int, _ b: Int) -> CGRect {
                    if last == first { return CGRect(x: inset, y: 4, width: width, height: size.height - 8) }
                    let left = x(Double(a) - 0.5)
                    return CGRect(x: left, y: 4, width: max(1, x(Double(b) + 0.5) - left), height: size.height - 8)
                }
                let track = CGRect(x: inset, y: 4, width: width, height: size.height - 8)
                context.fill(Path(roundedRect: track, cornerRadius: 4), with: .color(Palette.wash))
                if ranges.isEmpty && selection == nil {
                    context.draw(Text("拖选局部倍速").font(.caption2).foregroundStyle(Palette.muted),
                                 at: CGPoint(x: track.midX, y: track.midY))
                }
                for r in ranges where r.last >= first && r.first <= last {
                    let box = band(r.first, r.last)
                    context.fill(Path(roundedRect: box, cornerRadius: min(3, box.width / 2)), with: .color(ink(r.rate)))
                    if box.width > 18 {
                        let label = context.resolve(Text(speedLabel(r.rate)).font(.caption2.monospacedDigit()).foregroundStyle(.white))
                        if label.measure(in: box.size).width + 4 <= box.width {
                            context.draw(label, at: CGPoint(x: box.midX, y: box.midY))
                        }
                    }
                }
                if let selection {
                    let rect = band(selection.lowerBound, selection.upperBound)
                    context.stroke(Path(rect), with: .color(Palette.ink), lineWidth: 1.5)
                }
            }
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0).onChanged { value in
                let a = tick(value.startLocation.x), b = tick(value.location.x)
                selection = min(a, b)...max(a, b)
            }.onEnded { value in
                let a = tick(value.startLocation.x), b = tick(value.location.x)
                selection = nil
                edit(min(a, b)...max(a, b))
            })
        }
        .frame(height: 30)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("局部倍速时间线")
        .accessibilityValue("\(ranges.count) 个区间")
        .accessibilityAddTraits(.isButton).accessibilityAction { editCurrent() }
        .accessibilityIdentifier("review.speedBand")
    }
}

extension ReviewSpeedBand: Equatable {
    // Keep a dense timeline cached while the playhead and frame counter advance.
    static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.first == rhs.first && lhs.last == rhs.last && lhs.ranges == rhs.ranges
    }
}

struct ReviewSpeedEditor: View {
    let edit: ReviewSpeedEdit
    let speed: ReviewPlaybackSpeed
    let extent: ClosedRange<Int>
    let save: (ReviewPlaybackSpeed) throws -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var first: String
    @State private var last: String
    @State private var rate: String
    @State private var saveError: String?

    init(edit: ReviewSpeedEdit, speed: ReviewPlaybackSpeed, extent: ClosedRange<Int>,
         save: @escaping (ReviewPlaybackSpeed) throws -> Void) {
        self.edit = edit
        self.speed = speed
        self.extent = extent
        self.save = save
        _first = State(initialValue: edit.selection.map { String($0.lowerBound) } ?? "")
        _last = State(initialValue: edit.selection.map { String($0.upperBound) } ?? "")
        _rate = State(initialValue: String(edit.original?.rate ?? (edit.selection == nil ? speed.global : 0.5)))
    }

    private var factor: Double? { Double(rate.replacingOccurrences(of: ",", with: ".")) }
    private var error: String? {
        guard let factor, ReviewPlaybackSpeed.factors.contains(factor) else { return "请输入 0.1 到 8 之间的倍速。" }
        guard edit.selection != nil else { return nil }
        guard let a = Int(first), let b = Int(last), a <= b else { return "起始帧须小于或等于结束帧。" }
        // An existing range may extend outside a newly trimmed timeline.
        let allowed = min(extent.lowerBound, edit.original?.first ?? extent.lowerBound)...max(extent.upperBound, edit.original?.last ?? extent.upperBound)
        guard allowed.contains(a), allowed.contains(b) else { return "可选帧范围为 \(allowed.lowerBound) 至 \(allowed.upperBound)。" }
        if factor == 1 { return edit.original == nil ? "请选择不同于 1× 的局部倍速。" : nil }
        if speed.ranges.contains(where: { $0.id != edit.original?.id && a <= $0.last && $0.first <= b }) {
            return "选区与已有倍速区间重叠。"
        }
        if edit.original == nil && speed.ranges.count >= ReviewPlaybackSpeed.maxRanges { return "工程的倍速区间已满。" }
        return nil
    }

    private func commit(remove: Bool = false) {
        var updated = speed
        if edit.selection == nil {
            guard let factor else { return }
            updated.global = factor
        } else {
            updated.ranges.removeAll { $0.id == edit.original?.id }
            if !remove && factor != 1 {
                guard let a = Int(first), let b = Int(last), let factor else { return }
                updated.ranges.append(ReviewSpeedRange(first: a, last: b, rate: factor))
                updated.ranges.sort { $0.first < $1.first }
            }
        }
        do { try save(updated); dismiss() }
        catch { saveError = error.localizedDescription }
    }

    var body: some View {
        NavigationStack {
            Form {
                if edit.selection != nil {
                    LabeledContent("起始帧") {
                        TextField("起始帧", text: $first).keyboardType(.numbersAndPunctuation)
                            .accessibilityIdentifier("review.speedFirst")
                    }
                    LabeledContent("结束帧") {
                        TextField("结束帧", text: $last).keyboardType(.numbersAndPunctuation)
                            .accessibilityIdentifier("review.speedLast")
                    }
                }
                LabeledContent("倍速") {
                    TextField("0.1–8", text: $rate).keyboardType(.decimalPad).accessibilityIdentifier("review.speedFactor")
                    Menu("预设") {
                        ForEach(speedPresets, id: \.self) { value in Button(speedLabel(value)) { rate = String(value) } }
                    }
                }
                if let message = error ?? saveError { Text(message).foregroundStyle(Palette.accent) }
                if edit.original != nil {
                    Button("移除局部倍速", role: .destructive) { commit(remove: true) }
                }
            }
            .multilineTextAlignment(.trailing)
            .scrollContentBackground(.hidden).background(Palette.paper)
            .navigationTitle(edit.selection == nil ? "全局倍速" : "局部倍速").navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("取消") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("应用") { commit() }.disabled(error != nil).accessibilityIdentifier("review.saveSpeed")
                }
            }
        }
        .presentationDetents([.medium, .large]).tint(Palette.accent).preferredColorScheme(.light)
    }
}
