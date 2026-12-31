import AppKit
import SwiftUI

private extension NSMenu {
    func add(_ title: String, _ action: @escaping () -> Void) { addItem(ActionItem(title, action)) }
}

private final class ActionItem: NSMenuItem {
    private let run: () -> Void

    init(_ title: String, _ run: @escaping () -> Void) {
        self.run = run
        super.init(title: title, action: #selector(choose), keyEquivalent: "")
        target = self
    }

    required init(coder: NSCoder) { fatalError() }

    @objc private func choose() { run() }
}

/// The Steam library as a row of boxes
struct GameShelf: View {
    @ObservedObject var model: SteamModel
    @ObservedObject var shelf: Shelf
    let updateAll: (() -> Void)?
    let showSettings: (Settings.Game) -> Void
    @LocalState private var showAll = false

    private var games: [SteamGame] {
        model.visible(all: showAll).sorted { $0.title.localizedStandardCompare($1.title) == .orderedAscending }
    }
    private var game: SteamGame? { model.games.first { $0.id == shelf.middle } }

    var body: some View {
        let games = self.games
        return VStack(spacing: 0) {
            if games.isEmpty {
                empty
            } else {
                ZStack {
                    StageView(shelf: shelf, items: games.map(\.shelfItem), working: model.busy, fillMenu: fill)
                    if let game = game { GameBack(model: model, shelf: shelf, game: game) }
                }
                caption
            }
            HStack {
                ShelfStylePicker()
                Toggle("Show all games", isOn: $showAll)
                    .toggleStyle(CheckboxToggleStyle())
                Button("Rescan") { model.rescan() }
                    .disabled(model.scanning || model.busy != nil)
                Spacer()
                Button("Restore All") { model.restoreAll() }
                    .disabled(model.restorable.isEmpty || model.scanning || model.busy != nil)
                UpdateAllButton(run: updateAll)
                Button("Patch All") { model.patchAll() }
                    .disabled(model.patchable.isEmpty || model.scanning || model.busy != nil)
            }
            .padding(20)
        }
        .onAppear { if model.games.isEmpty { model.rescan() } }
    }

    private var empty: some View {
        HStack(spacing: 8) {
            if model.steamInstalled && model.scanning && model.games.isEmpty { CompatSpinner() }
            Text(!model.steamInstalled ? "Steam isn't installed on this Mac, or hasn't downloaded any games yet."
                 : model.scanning && model.games.isEmpty ? "Looking through your Steam library…"
                 : model.games.isEmpty ? "No Mac games were found in your Steam library." : "None of your installed Steam games need 32Silicon.")
                .foregroundColor(.secondary)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    @ViewBuilder private var caption: some View {
        if let game = game {
            let idle = model.busy == nil && !Activity.shared.has(game.app)
            ShelfCaption(title: game.title, status: model.failures[game.id] ?? model.notes[game.id] ?? game.status,
                         isWarning: model.failures[game.id] != nil, isWorking: model.busy == game.id) {
                Button("Info") { shelf.turn() }
                if game.settings != nil { Button("Settings…") { showSettings(game.settings!) } }
                if game.canRestore { Button("Restore") { model.restore(game) }.disabled(!idle) }
                if game.canUpdate { Button("Update") { model.update(game) }.disabled(!idle).compatProminent() }
                if game.canPatch { Button("Patch") { model.patch(game) }.disabled(!idle).compatProminent() }
            }
        } else {
            ShelfCaption(title: " ", status: "") { EmptyView() }
        }
    }

    private func fill(_ menu: NSMenu) {
        guard let game = game else { return }
        if let settings = game.settings { menu.add("Settings…") { showSettings(settings) } }
        menu.add("Show in Finder") { model.reveal(game) }
    }
}

struct GameBack: View {
    let model: SteamModel
    @ObservedObject var shelf: Shelf
    let game: SteamGame

    var body: some View {
        ShelfBack(title: game.title, app: game.app, close: shelf.turnBack) {
            Text(game.status + ".").fixedSize(horizontal: false, vertical: true)
            if let failure = model.failures[game.id] {
                CompatLabel(failure, systemImage: "exclamationmark.triangle.fill")
                    .foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Button("Show in Finder") { model.reveal(game) }
        }
        .modifier(TurnedOver(turned: shelf.isTurned ? 1 : 0))
        .allowsHitTesting(shelf.isTurned)
    }
}

/// The place for a new app, and beside it those that 32Silicon made before
struct AppShelf: View {
    @ObservedObject var model: AppsModel
    @ObservedObject var made: SteamModel
    @ObservedObject var shelf: Shelf
    let updateAll: (() -> Void)?
    let showSettings: (Settings.Game) -> Void

    private var others: [SteamGame] {
        let shown = [model.package?.main, model.exported].compactMap { $0 }.map(Shell.realPath)
        return made.games.filter { !shown.contains(Shell.realPath($0.app)) }
            .sorted { $0.title.localizedStandardCompare($1.title) == .orderedAscending }
    }
    private var items: [ShelfItem] {
        let new = model.package.map {
            ShelfItem(id: Shelf.droppedID, title: model.mainName, status: model.verdictText, app: $0.main,
                      onChip: model.made != nil || model.exported != nil)
        }
        return [new ?? ShelfItem(id: Shelf.emptyID, title: "Run an older Mac app", status: "", app: nil, onChip: false)] + others.map(\.shelfItem)
    }
    private var game: SteamGame? { others.first { $0.id == shelf.middle } }

    var body: some View {
        VStack(spacing: 0) {
            ZStack {
                StageView(shelf: shelf, items: items, working: model.working ? Shelf.droppedID : made.busy, isTargeted: model.isTargeted, fillMenu: fill)
                if let game = game {
                    GameBack(model: made, shelf: shelf, game: game)
                } else if let package = model.package {
                    ShelfBack(title: model.mainName, app: package.main, close: shelf.turnBack) {
                        ScrollView {
                            VStack(alignment: .leading, spacing: 10) {
                                Text(model.verdictText).fixedSize(horizontal: false, vertical: true)
                                if let report = model.imports { ImportSummary(report: report).id(report.programs.joined(separator: "\n")) }
                            }
                            .frame(maxWidth: .infinity, alignment: .leading)
                        }
                    }
                    .modifier(TurnedOver(turned: shelf.isTurned ? 1 : 0))
                    .allowsHitTesting(shelf.isTurned)
                }
            }
            if let game = game { caption(of: game) } else { newCaption }
            HStack {
                ShelfStylePicker()
                Spacer()
                UpdateAllButton(run: updateAll)
                Button("Choose…") { choose() }
                    .disabled(model.working)
            }
            .padding(20)
        }
        .compatFileDrop(isTargeted: $model.isTargeted) { providers in
            shelf.dropped()
            return model.acceptDrop(providers: providers)
        }
    }

    private func choose() {
        shelf.go(to: model.package == nil ? Shelf.emptyID : Shelf.droppedID)
        model.choose()
    }

    private func caption(of game: SteamGame) -> some View {
        let idle = made.busy == nil && !Activity.shared.has(game.app)
        return ShelfCaption(title: game.title, status: made.failures[game.id] ?? made.notes[game.id] ?? game.status,
                            isWarning: made.failures[game.id] != nil, isWorking: made.busy == game.id) {
            Button("Info") { shelf.turn() }
            if game.settings != nil { Button("Settings…") { showSettings(game.settings!) } }
            Button("Show in Finder") { made.reveal(game) }
            if game.canUpdate { Button("Update") { made.update(game) }.disabled(!idle).compatProminent() }
        }
    }

    @ViewBuilder private var newCaption: some View {
        if model.package == nil {
            ShelfCaption(title: "Run an older Mac app", status: model.error ?? model.progress ?? "Drop a 32-bit Intel app, or a .zip or .dmg with one inside, to make a copy that runs on this Mac.",
                         isWarning: model.error != nil, isWorking: model.progress != nil) { EmptyView() }
        } else if let exported = model.exported {
            ShelfCaption(title: model.mainName, status: model.error ?? "\(model.updated ? "Updated" : "Saved") \(exported.lastPathComponent)",
                         isWarning: model.error != nil) {
                Button("Start Over") { model.clear() }
                if let game = Settings.game(at: exported) { Button("Settings…") { showSettings(game) } }
                Button("Show in Finder") { model.revealExport() }
                Button("Open") { model.openExport() }
            }
        } else {
            ShelfCaption(title: model.mainName, status: status, isWarning: isWarning, isWorking: model.working || model.checkingImports) {
                Button("Start Over") { model.clear() }
                    .disabled(model.working)
                Button("Info") { shelf.turn() }
                if let game = model.settings { Button("Settings…") { showSettings(game) } }
                if let made = model.made {
                    if made.canUpdate { Button("Update") { model.update() }.disabled(!model.canUpdate).compatProminent() }
                } else {
                    Button("Export…") { model.export() }.disabled(!model.canExport).compatProminent()
                }
            }
        }
    }

    private var status: String {
        if let text = model.error ?? model.progress { return text }
        if model.checkingImports { return "Checking what it needs from macOS…" }
        if case .ready? = model.verdict, let report = model.imports { return report.headline }
        return model.verdictText
    }

    private var isWarning: Bool {
        if model.error != nil { return true }
        guard model.progress == nil, !model.checkingImports, model.made == nil else { return false }
        if case .ready? = model.verdict { return model.imports.map { $0.checked && !$0.strong.isEmpty } ?? false }
        return true
    }

    private func fill(_ menu: NSMenu) {
        guard let game = game else { return }
        if let settings = game.settings { menu.add("Settings…") { showSettings(settings) } }
        menu.add("Show in Finder") { made.reveal(game) }
    }
}

extension SteamGame {
    var shelfItem: ShelfItem { ShelfItem(id: id, title: title, status: status, app: app, onChip: state == .patched || state == .exported) }
    /// Those that it can have instead of the ones for all games
    var settings: Settings.Game? { state == .patched || state == .exported ? Settings.game(at: app, named: title) : nil }
}
