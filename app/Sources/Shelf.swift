import AppKit
import SwiftUI

/// What the pages, the stage, the caption below it and the back of a box tell each other. SwiftUI doesn't watch it: laying out a
/// window takes longer than the display shows a frame.
final class Shelf {
    static let emptyID = "empty", droppedID = "dropped"
    let search: ShelfSearch

    init(_ kind: String = "games") { search = ShelfSearch(kind) }

    var middle: String? { didSet { if middle != oldValue { caption?.refresh() } } }
    fileprivate(set) var isTurned = false {
        didSet {
            stage?.turn(over: isTurned)
            back?.refresh()
        }
    }
    fileprivate weak var stage: FlowStage?
    fileprivate weak var caption: CaptionView?
    fileprivate weak var back: BackView?

    func turn() { isTurned.toggle() }
    func turnBack() { if isTurned { turn() } }
    func finish(_ id: String, worked: Bool) { stage?.finish(id, worked: worked) }
    func go(to id: String) { stage?.go(to: id) }
    /// Something was let go over the window, where the pointer is now.
    func dropped() { stage?.dropped(at: NSEvent.mouseLocation) }
}

/// Boxes or a plain list, which can also be ticked
final class ShelfStyle: ObservableObject {
    static let shared = ShelfStyle()
    private static let key = "ShowsList"

    @Published var isList = UserDefaults.standard.object(forKey: key) as? Bool ?? NSWorkspace.shared.isVoiceOverEnabled {
        didSet { UserDefaults.standard.set(isList, forKey: Self.key) }
    }
}

struct StageView: NSViewRepresentable {
    let shelf: Shelf
    let items: [ShelfItem]
    var working: String?
    var isTargeted = false
    var fillMenu: (NSMenu) -> Void = { _ in }

    func makeNSView(context: Context) -> FlowStage {
        let stage = FlowStage(frame: .zero)
        stage.search = shelf.search
        stage.first = (shelf.search.query.isEmpty ? shelf.search.before : nil) ?? shelf.middle ?? shelf.search.before
        shelf.search.stage = stage
        stage.chosen = { [weak shelf] id in
            shelf?.caption?.passing = nil
            shelf?.middle = id
        }
        stage.passed = { [weak shelf] in shelf?.caption?.passing = $0 }
        stage.turnedOver = { [weak shelf] in shelf?.turn() }
        shelf.stage = stage
        stage.turn(over: shelf.isTurned)
        return stage
    }

    func updateNSView(_ stage: FlowStage, context: Context) {
        stage.fillMenu = fillMenu
        stage.show(items)
        stage.work(on: working)
        stage.call(isTargeted)
    }
}

struct ShelfStylePicker: View {
    @ObservedObject var style = ShelfStyle.shared

    var body: some View {
        Picker("View", selection: $style.isList) {
            Text("Carousel").tag(false)
            Text("List").tag(true)
        }
        .pickerStyle(SegmentedPickerStyle())
        .labelsHidden()
        .fixedSize()
    }
}

/// What stands under the box in the middle: its name, how it is doing, and what can be done with it
struct Caption {
    struct Action {
        let title: String
        let isEnabled: Bool
        let isMain: Bool
        let run: () -> Void
    }

    var title = ""
    var status = ""
    var isWarning = false
    var isWorking = false
    private(set) var actions: [Action] = []

    init(_ title: String = "", status: String = "", isWarning: Bool = false, isWorking: Bool = false) {
        self.title = title
        self.status = status
        self.isWarning = isWarning
        self.isWorking = isWorking
    }

    mutating func add(_ title: String, if isEnabled: Bool = true, isMain: Bool = false, _ run: @escaping () -> Void) {
        actions.append(Action(title: title, isEnabled: isEnabled, isMain: isMain, run: run))
    }
}

struct CaptionArea: NSViewRepresentable {
    static let height: CGFloat = 98
    let shelf: Shelf
    let caption: () -> Caption

    func makeNSView(context: Context) -> CaptionView {
        let view = CaptionView(frame: .zero)
        shelf.caption = view
        return view
    }

    func updateNSView(_ view: CaptionView, context: Context) {
        view.caption = caption
        view.refresh()
    }
}

final class CaptionView: NSView {
    private final class PushButton: NSButton {
        var run: () -> Void = {}
        @objc func pressed() { run() }
    }

    var caption: () -> Caption = { Caption() }
    /// The name of a box that rushes by on the way to another
    var passing: String? {
        didSet {
            guard passing != oldValue else { return }
            if let passing = passing { title.stringValue = passing } else { refresh() }
            for part in [status, spinner] + buttons { part.alphaValue = passing == nil ? 1 : 0 }
        }
    }
    private let title = NSTextField(labelWithString: ""), status = NSTextField(wrappingLabelWithString: "")
    private let spinner = NSProgressIndicator()
    private var buttons: [PushButton] = []

    override init(frame: NSRect) {
        super.init(frame: frame)
        title.font = .systemFont(ofSize: 21, weight: .bold)
        title.lineBreakMode = .byTruncatingTail
        status.maximumNumberOfLines = 2
        status.isSelectable = false
        spinner.style = .spinning
        spinner.controlSize = .small
        spinner.isDisplayedWhenStopped = false
        for label in [title, status] { label.alignment = .center }
        for part in [title, status, spinner] { addSubview(part) }
    }

    required init?(coder: NSCoder) { nil }

    override func hitTest(_ point: NSPoint) -> NSView? { passing == nil ? super.hitTest(point) : nil }

    func refresh() {
        let caption = self.caption()
        title.stringValue = passing ?? caption.title
        status.stringValue = caption.status
        status.textColor = caption.isWarning ? .systemOrange : .secondaryLabelColor
        if caption.isWorking { spinner.startAnimation(nil) } else { spinner.stopAnimation(nil) }
        while buttons.count < caption.actions.count {
            let button = PushButton(title: "", target: nil, action: #selector(PushButton.pressed))
            button.target = button
            button.bezelStyle = .rounded
            addSubview(button)
            buttons.append(button)
        }
        for (index, button) in buttons.enumerated() {
            button.isHidden = index >= caption.actions.count
            guard !button.isHidden else { continue }
            let action = caption.actions[index]
            if button.title != action.title { button.title = action.title }
            if button.isEnabled != action.isEnabled { button.isEnabled = action.isEnabled }
            let color: NSColor? = action.isMain ? .controlAccentColor : nil
            if button.bezelColor != color { button.bezelColor = color }
            button.run = action.run
        }
        needsLayout = true
    }

    override func layout() {
        super.layout()
        let width = bounds.width - 40, high = title.intrinsicContentSize.height
        title.frame = NSRect(x: 20, y: bounds.maxY - high, width: width, height: high)
        let room = CGSize(width: min(600, width), height: 40), text = status.cell?.cellSize(forBounds: NSRect(origin: .zero, size: room)) ?? room
        let top = title.frame.minY - 5
        status.frame = NSRect(x: bounds.midX - ceil(text.width) / 2, y: top - text.height, width: ceil(text.width), height: text.height)
        spinner.sizeToFit()
        spinner.setFrameOrigin(NSPoint(x: status.frame.minX - spinner.frame.width - 7, y: top - spinner.frame.height))
        let shown = buttons.filter { !$0.isHidden }, sizes = shown.map { $0.intrinsicContentSize }
        var x = (bounds.midX - (sizes.map { $0.width }.reduce(0, +) + 10 * CGFloat(max(0, shown.count - 1))) / 2).rounded()
        for (button, size) in zip(shown, sizes) {
            button.frame = NSRect(x: x, y: (30 - size.height) / 2, width: size.width, height: size.height)
            x += size.width + 10
        }
    }
}

/// The back of a box
struct ShelfBack<Content: View>: View {
    let title: String
    let app: URL
    let architecture: String?
    let close: () -> Void
    @ViewBuilder let content: () -> Content

    private var version: String? {
        BundleInfo(app)?.version.map { $0.lowercased().contains("version") ? $0 : "Version \($0)" }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline) {
                VStack(alignment: .leading, spacing: 3) {
                    Text(title).font(.system(size: 17, weight: .bold)).lineLimit(2)
                    if version != nil { Text(version!).foregroundColor(.secondary).lineLimit(1) }
                    if architecture != nil { Text(architecture!).foregroundColor(.secondary) }
                }
                Spacer()
                Button("Done", action: close)
            }
            content()
            Spacer(minLength: 0)
            Text((app.path as NSString).abbreviatingWithTildeInPath)
                .font(.caption)
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(18)
        .frame(width: 430, height: 290, alignment: .topLeading)
        .background(RoundedRectangle(cornerRadius: 6).fill(Color(red: 0.11, green: 0.105, blue: 0.17)))
        .overlay(RoundedRectangle(cornerRadius: 6).stroke(Color.white.opacity(0.16)))
    }
}

/// Shows the back of the box in the middle while the stage turns it. Core Animation does that, so that no frame waits for SwiftUI.
struct TurningBack<Content: View>: NSViewRepresentable {
    let shelf: Shelf
    @ViewBuilder let content: () -> Content

    func makeNSView(context: Context) -> BackView {
        let view = BackView(frame: .zero)
        shelf.back = view
        return view
    }

    func updateNSView(_ view: BackView, context: Context) {
        view.refresh = { [weak view, weak shelf] in
            guard let shelf = shelf else { return }
            if shelf.isTurned { view?.show(AnyView(content())) }
            view?.turn(over: shelf.isTurned)
        }
        view.refresh()
    }
}

final class BackView: NSView {
    static let seconds = 0.45
    var refresh: () -> Void = {}
    private var card: NSHostingView<AnyView>?
    private var isTurned = false, start = 0.0, before: CGFloat = 0

    override init(frame: NSRect) {
        super.init(frame: frame)
        wantsLayer = true
        alphaValue = 0
    }

    required init?(coder: NSCoder) { nil }

    override func hitTest(_ point: NSPoint) -> NSView? {
        guard isTurned, let found = super.hitTest(point), found !== self else { return nil }
        return found
    }

    override func layout() {
        super.layout()
        guard let card = card else { return }
        let size = card.fittingSize
        card.frame = backingAlignedRect(NSRect(x: bounds.midX - size.width / 2, y: bounds.midY - size.height / 2, width: size.width, height: size.height),
                                        options: .alignAllEdgesNearest)
    }

    func show(_ content: AnyView) {
        if let card = card {
            card.rootView = content
            card.isHidden = false
        } else {
            let card = NSHostingView(rootView: content)
            addSubview(card)
            self.card = card
        }
        needsLayout = true
    }

    func turn(over: Bool) {
        guard over != isTurned else { return }
        let passed = CGFloat((CACurrentMediaTime() - start) / Self.seconds)
        before = isTurned ? min(1, before + passed) : max(0, before - passed)
        isTurned = over
        start = CACurrentMediaTime()
        layoutSubtreeIfNeeded()
        alphaValue = over ? 1 : 0
        let after: CGFloat = over ? 1 : 0, left = abs(after - before) * CGFloat(Self.seconds)
        guard !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion, let layer = layer, left > 0 else {
            before = after
            return putAway()
        }
        let steps = (0...36).map { before + (after - before) * CGFloat($0) / 36 }
        let turning = CAKeyframeAnimation(keyPath: "sublayerTransform"), showing = CAKeyframeAnimation(keyPath: "opacity")
        turning.values = steps.map { pose($0, on: layer) }
        showing.values = steps.map { $0 > 0.5 ? 1 : 0 }
        for animation in [turning, showing] {
            animation.duration = CFTimeInterval(left)
            layer.add(animation, forKey: animation.keyPath)
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + Double(left)) { [weak self] in self?.putAway() }
    }

    private func pose(_ turned: CGFloat, on layer: CALayer) -> CATransform3D {
        let ease = turned * turned * (3 - 2 * turned), size = layer.bounds.size
        let x = (0.5 - layer.anchorPoint.x) * size.width, y = (0.5 - layer.anchorPoint.y) * size.height
        var seen = CATransform3DIdentity
        seen.m34 = -1 / 1250
        let turn = CATransform3DConcat(CATransform3DMakeRotation(-.pi * (1 - ease), 0, 1, 0), seen)
        return CATransform3DConcat(CATransform3DConcat(CATransform3DMakeTranslation(-x, -y, 0), turn), CATransform3DMakeTranslation(x, y, 0))
    }

    private func putAway() {
        guard !isTurned, before == 0 || CACurrentMediaTime() - start >= Double(before) * Self.seconds - 0.001 else { return }
        card?.isHidden = true // building it anew takes longer than a frame
    }
}
