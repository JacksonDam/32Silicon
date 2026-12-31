import AppKit
import SwiftUI

/// What the pages and the stage tell each other
final class Shelf: ObservableObject {
    static let emptyID = "empty", droppedID = "dropped"

    @Published var middle: String?
    @Published var isTurned = false
    fileprivate weak var stage: FlowStage?

    func turn() { withAnimation(.linear(duration: 0.45)) { isTurned.toggle() } }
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
    @ObservedObject var shelf: Shelf
    let items: [ShelfItem]
    var working: String?
    var isTargeted = false
    var fillMenu: (NSMenu) -> Void = { _ in }

    func makeNSView(context: Context) -> FlowStage {
        let stage = FlowStage(frame: .zero)
        stage.first = shelf.middle
        stage.chosen = { [weak shelf] id in if shelf?.middle != id { shelf?.middle = id } }
        stage.turnedOver = { [weak shelf] in shelf?.turn() }
        shelf.stage = stage
        return stage
    }

    func updateNSView(_ stage: FlowStage, context: Context) {
        stage.fillMenu = fillMenu
        stage.show(items)
        stage.turn(over: shelf.isTurned)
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
struct ShelfCaption<Buttons: View>: View {
    let title: String
    let status: String
    var isWarning = false
    var isWorking = false
    @ViewBuilder let buttons: () -> Buttons

    var body: some View {
        VStack(spacing: 5) {
            Text(title)
                .font(.system(size: 21, weight: .bold))
                .lineLimit(1)
            HStack(spacing: 7) {
                if isWorking { CompatSpinner() }
                Text(status)
                    .foregroundColor(isWarning ? .orange : .secondary)
                    .lineLimit(2)
                    .multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: 600, minHeight: 32, alignment: .top)
            HStack(spacing: 10, content: buttons)
                .frame(height: 30)
        }
        .padding(.horizontal, 20)
        .frame(maxWidth: .infinity)
    }
}

/// The back of a box
struct ShelfBack<Content: View>: View {
    let title: String
    let app: URL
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

/// Shows the back of the box in the middle once the stage has turned it halfway.
struct TurnedOver: AnimatableModifier {
    var turned: Double

    var animatableData: Double {
        get { turned }
        set { turned = newValue }
    }

    func body(content: Content) -> some View {
        let ease = turned * turned * (3 - 2 * turned)
        return content
            .rotation3DEffect(.degrees(-180 * (1 - ease)), axis: (x: 0, y: 1, z: 0), perspective: 0.35)
            .opacity(ease > 0.5 ? 1 : 0)
    }
}
