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
    let shelf: Shelf
    let updateAll: (() -> Void)?
    let showSettings: (Settings.Game) -> Void
    @LocalState private var showAll = false

    private var games: [SteamGame] { model.visible(all: showAll) }
    private var game: SteamGame? { model.games.first { $0.id == shelf.middle } }

    var body: some View {
        let games = self.games
        return VStack(spacing: 0) {
            if games.isEmpty {
                empty
            } else {
                ZStack {
                    StageView(shelf: shelf, items: games.map(\.shelfItem), working: model.busy, fillMenu: fill)
                    TurningBack(shelf: shelf) {
                        if let game = game { GameBack(model: model, shelf: shelf, game: game) }
                    }
                }
                CaptionArea(shelf: shelf) { caption }
                    .frame(height: CaptionArea.height)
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

    private var caption: Caption {
        guard let game = game else { return Caption() }
        let idle = model.busy == nil && !Activity.shared.has(game.app)
        var caption = Caption(game.title, status: model.failures[game.id] ?? model.notes[game.id] ?? game.status,
                              isWarning: model.failures[game.id] != nil, isWorking: model.busy == game.id)
        caption.add("Info") { shelf.turn() }
        if let settings = game.settings { caption.add("Settings…") { showSettings(settings) } }
        if game.canRestore { caption.add("Restore", if: idle) { model.restore(game) } }
        if game.canUpdate { caption.add("Update", if: idle, isMain: true) { model.update(game) } }
        if game.canPatch { caption.add("Patch", if: idle, isMain: true) { model.patch(game) } }
        return caption
    }

    private func fill(_ menu: NSMenu) {
        guard let game = game else { return }
        if let settings = game.settings { menu.add("Settings…") { showSettings(settings) } }
        menu.add("Show in Finder") { model.reveal(game) }
    }
}

struct GameBack: View {
    let model: SteamModel
    let shelf: Shelf
    let game: SteamGame

    var body: some View {
        ShelfBack(title: game.title, app: game.app, architecture: game.architecture, close: shelf.turnBack) {
            Text(game.status + ".").fixedSize(horizontal: false, vertical: true)
            if let failure = model.failures[game.id] {
                CompatLabel(failure, systemImage: "exclamationmark.triangle.fill")
                    .foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Button("Show in Finder") { model.reveal(game) }
        }
    }
}

/// The place for a new app, and beside it those that 32Silicon made before
struct AppShelf: View {
    @ObservedObject var model: AppsModel
    @ObservedObject var made: SteamModel
    let shelf: Shelf
    let updateAll: (() -> Void)?
    let showSettings: (Settings.Game) -> Void

    private var others: [SteamGame] {
        let shown = [model.package?.main, model.exported].compactMap { $0 }.map(Shell.realPath)
        return shown.isEmpty ? made.byTitle : made.byTitle.filter { !shown.contains($0.realPath) }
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
                TurningBack(shelf: shelf) {
                    if let game = game {
                        GameBack(model: made, shelf: shelf, game: game)
                    } else if let package = model.package {
                        ShelfBack(title: model.mainName, app: package.main, architecture: model.architecture, close: shelf.turnBack) {
                            ScrollView {
                                VStack(alignment: .leading, spacing: 10) {
                                    Text(model.verdictText).fixedSize(horizontal: false, vertical: true)
                                    if let report = model.imports { ImportSummary(report: report).id(report.programs.joined(separator: "\n")) }
                                }
                                .frame(maxWidth: .infinity, alignment: .leading)
                            }
                        }
                    }
                }
            }
            CaptionArea(shelf: shelf) { game.map(caption) ?? newCaption }
                .frame(height: CaptionArea.height)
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

    private func caption(of game: SteamGame) -> Caption {
        let idle = made.busy == nil && !Activity.shared.has(game.app)
        var caption = Caption(game.title, status: made.failures[game.id] ?? made.notes[game.id] ?? game.status,
                              isWarning: made.failures[game.id] != nil, isWorking: made.busy == game.id)
        caption.add("Info") { shelf.turn() }
        if let settings = game.settings { caption.add("Settings…") { showSettings(settings) } }
        caption.add("Show in Finder") { made.reveal(game) }
        if game.canUpdate { caption.add("Update", if: idle, isMain: true) { made.update(game) } }
        return caption
    }

    private var newCaption: Caption {
        guard model.package != nil else {
            return Caption("Run an older Mac app", status: model.error ?? model.progress ?? "Drop a 32-bit Intel app, or a .zip or .dmg with one inside, to make a copy that runs on this Mac.",
                           isWarning: model.error != nil, isWorking: model.progress != nil)
        }
        if let exported = model.exported {
            var caption = Caption(model.mainName, status: model.error ?? "\(model.updated ? "Updated" : "Saved") \(exported.lastPathComponent)",
                                  isWarning: model.error != nil)
            caption.add("Start Over") { model.clear() }
            if let game = Settings.game(at: exported) { caption.add("Settings…") { showSettings(game) } }
            caption.add("Show in Finder") { model.revealExport() }
            caption.add("Open") { model.openExport() }
            return caption
        }
        var caption = Caption(model.mainName, status: status, isWarning: isWarning, isWorking: model.working || model.checkingImports)
        caption.add("Start Over", if: !model.working) { model.clear() }
        caption.add("Info") { shelf.turn() }
        if let game = model.settings { caption.add("Settings…") { showSettings(game) } }
        if let made = model.made {
            if made.canUpdate { caption.add("Update", if: model.canUpdate, isMain: true) { model.update() } }
        } else {
            caption.add("Export…", if: model.canExport, isMain: true) { model.export() }
        }
        return caption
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
}
