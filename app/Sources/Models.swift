import AppKit
import Combine
import SwiftUI

/// What the parts of the window are changing, by its real path. More than one of them can have the same app.
final class Activity: ObservableObject {
    static let shared = Activity()

    @Published private(set) var apps: Set<String> = []
    let ended = PassthroughSubject<String, Never>()
    private(set) var count = 0

    func has(_ app: URL) -> Bool { !apps.isEmpty && apps.contains(Shell.realPath(app)) }

    /// Returns what to give to `end`, and nothing while another part has the app.
    func begin(_ app: URL) -> String? {
        let path = Shell.realPath(app)
        return apps.insert(path).inserted ? path : nil
    }

    func end(_ path: String) {
        apps.remove(path)
        count += 1
        ended.send(path)
    }

    static func refusal(_ name: String) -> String { "32Silicon is already working on \(name)." }
}

final class AppsModel: ObservableObject {
    @Published var package: GuestPackage?
    @Published var verdict: Verdict?
    @Published var imports: ImportReport?
    @Published var checkingImports = false
    @Published var isTargeted = false
    @Published var working = false
    @Published var progress: String?
    @Published var error: String?
    @Published var exported: URL?
    @Published var updated = false
    /// Set when the app that was dropped is one that 32Silicon patched or exported.
    @Published var made: SteamGame?
    private var archive: OpenedSource?
    private var checkToken = UUID()
    private let activity = Activity.shared
    private var watches: [AnyCancellable] = []
    let shelf = Shelf("apps")

    init() {
        watches = [
            activity.objectWillChange.sink { [weak self] in self?.objectWillChange.send() },
            activity.ended.sink { [weak self] path in
                guard let self = self, let app = self.made?.app, Shell.realPath(app) == path else { return }
                self.made = nil
                self.show(app)
            },
        ]
    }

    var mainName: String { package?.mainInfo?.name ?? "" }
    private(set) var shownName = ""

    var canExport: Bool {
        guard package != nil, !working, case .ready = verdict else { return false }
        return true
    }

    /// The game whose settings count for the copy that is exported here, or for one that was before
    var settings: Settings.Game? {
        guard let package = package, let info = package.mainInfo else { return nil }
        if case .ready(let treatment)? = verdict, treatment.engine == .x86_64 { return nil }
        if case .ready? = verdict { return exported == nil ? Settings.game(identifier: info.identifier, name: mainName, isGame: info.isGame) : nil }
        return info.guestApp != nil ? Settings.game(at: package.main, named: mainName) : nil
    }

    var architecture: String? {
        if made != nil { return made?.architecture }
        if case .ready? = verdict { return MachOInfo.Arch.i386.name }
        return MachOFile.architecture(of: package?.mainInfo?.executableURL)
    }

    var canUpdate: Bool {
        guard let made = made else { return false }
        return made.canUpdate && archive == nil && !working && !activity.has(made.app)
    }

    var verdictText: String {
        guard let made = made else { return verdict?.text ?? "" }
        if made.canUpdate, let archive = archive {
            return "\(made.status). To update it, copy it out of \(archive.source.lastPathComponent) and drop the copy here."
        }
        return made.status + (made.origin == .thisVersion ? ". There is nothing to update." : ".")
    }

    /// The apps that 32Silicon made, without the one that was dropped
    func others(of made: SteamModel) -> [SteamGame] {
        let shown = [package?.main, exported].compactMap { $0 }.map(Shell.realPath)
        return shown.isEmpty ? made.byTitle : made.byTitle.filter { !shown.contains($0.realPath) }
    }

    func load(_ url: URL) {
        guard !working else { return }
        clear()
        shelf.search.clear() // which would leave it out
        guard AppSource.isArchive(url) else { return show(url) }
        working = true
        progress = "Opening \(url.lastPathComponent)…"
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                let source = try AppSource.open(url)
                DispatchQueue.main.async {
                    self.working = false
                    self.progress = nil
                    guard let app = self.pick(from: source) else { return source.close() }
                    self.archive = source
                    self.show(app)
                }
            } catch {
                DispatchQueue.main.async {
                    self.working = false
                    self.progress = nil
                    self.error = error.localizedDescription
                }
            }
        }
    }

    private func show(_ url: URL) {
        do {
            let package = try PackageScanner.scan(url)
            shownName = BundleInfo.localName(of: package.main) ?? package.mainInfo?.name ?? ""
            self.package = package
            let state = SteamLibrary.classify(url)
            if state == .patched || state == .exported {
                made = SteamGame(app: url, title: shownName, name: package.mainInfo?.fileName, state: state)
                return
            }
            verdict = Guest.verdict(for: package.main)
            checkImports()
        } catch {
            package = nil
            verdict = nil
            closeArchive()
            self.error = error.localizedDescription
        }
    }

    private func pick(from source: OpenedSource) -> URL? {
        guard source.apps.count > 1 else { return source.apps.first }
        let alert = NSAlert()
        alert.messageText = "\(source.source.lastPathComponent) has \(source.apps.count) apps in it."
        alert.informativeText = "Choose the one to run with 32Silicon."
        let popup = NSPopUpButton(frame: NSRect(x: 0, y: 0, width: 320, height: 26), pullsDown: false)
        popup.addItems(withTitles: source.apps.map { source.name(of: $0) })
        alert.accessoryView = popup
        alert.addButton(withTitle: "Choose")
        alert.addButton(withTitle: "Cancel")
        guard alert.runModal() == .alertFirstButtonReturn else { return nil }
        return source.apps[max(0, popup.indexOfSelectedItem)]
    }

    private func checkImports() {
        guard let package = package, case .ready(let treatment)? = verdict else { return }
        let token = UUID()
        checkToken = token
        checkingImports = true
        DispatchQueue.global(qos: .userInitiated).async {
            let report = ImportChecker.report(for: package.main, treatment: treatment)
            DispatchQueue.main.async {
                guard self.checkToken == token else { return }
                self.imports = report
                self.checkingImports = false
            }
        }
    }

    private func closeArchive() {
        archive?.close()
        archive = nil
    }

    func clear() {
        package = nil
        verdict = nil
        imports = nil
        checkingImports = false
        checkToken = UUID()
        error = nil
        progress = nil
        exported = nil
        updated = false
        made = nil
        closeArchive()
    }

    func acceptDrop(providers: [NSItemProvider]) -> Bool {
        guard let provider = providers.first(where: { $0.hasItemConformingToTypeIdentifier(fileURLTypeIdentifier) }) else {
            return false
        }
        provider.loadItem(forTypeIdentifier: fileURLTypeIdentifier, options: nil) { item, _ in
            var url: URL?
            if let data = item as? Data { url = URL(dataRepresentation: data, relativeTo: nil) }
            if let item = item as? URL { url = item }
            guard let dropped = url else { return }
            DispatchQueue.main.async { self.load(dropped) }
        }
        return true
    }

    func choose() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        panel.treatsFilePackagesAsDirectories = false
        panel.message = "Choose \(Engine.hasX86_64 ? "an Intel" : "a 32-bit") app, or a .zip or .dmg with one inside."
        if panel.runModal() == .OK, let url = panel.url { load(url) }
    }

    func export() {
        guard let package = package, canExport else { return }
        let panel = NSSavePanel()
        panel.nameFieldStringValue = "\(package.mainInfo?.fileName ?? "App").app"
        panel.directoryURL = URL(fileURLWithPath: "/Applications")
        panel.message = "Choose where to save the 32Silicon version of \(shownName)."
        guard panel.runModal() == .OK, var output = panel.url else { return }
        if output.pathExtension != "app" { output.appendPathExtension("app") }
        guard let path = activity.begin(output) else { return error = Activity.refusal(output.lastPathComponent) }
        working = true
        error = nil
        exported = nil
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                try Exporter.export(package, to: output) { message in
                    DispatchQueue.main.async { self.progress = message }
                }
                DispatchQueue.main.async {
                    self.working = false
                    self.progress = nil
                    self.exported = output
                    self.activity.end(path)
                    self.shelf.finish(Shelf.droppedID, worked: true)
                }
            } catch {
                DispatchQueue.main.async {
                    self.working = false
                    self.progress = nil
                    self.error = error.localizedDescription
                    self.activity.end(path)
                    self.shelf.finish(Shelf.droppedID, worked: false)
                }
            }
        }
    }

    func update() {
        guard let game = made, canUpdate, let path = activity.begin(game.app) else { return }
        working = true
        error = nil
        DispatchQueue.global(qos: .userInitiated).async {
            let result = Result { try Updater.update(game) { message in DispatchQueue.main.async { self.progress = message } } }
            DispatchQueue.main.async {
                self.working = false
                self.progress = nil
                switch result {
                case .success:
                    self.updated = true
                    self.exported = game.app
                case .failure(let error): self.error = error.localizedDescription
                }
                self.activity.end(path)
                self.shelf.finish(Shelf.droppedID, worked: self.error == nil)
            }
        }
    }

    func revealExport() {
        if let url = exported { NSWorkspace.shared.activateFileViewerSelecting([url]) }
    }

    func openExport() {
        if let url = exported { NSWorkspace.shared.open(url) }
    }
}

final class SteamModel: ObservableObject {
    /// What `updateAll` has done and has to do.
    struct Round {
        var done = 0
        var total: Int
        var title = ""
    }

    private let scan: () -> [SteamGame]
    private let looksForNew: Bool // after each export
    private let activity = Activity.shared
    private var watches: [AnyCancellable] = []
    let shelf: Shelf
    private var failed: String?

    static func ofMadeApps(shelf: Shelf = Shelf("apps")) -> SteamModel { SteamModel(scan: MadeApps.scan, looksForNew: true, shelf: shelf) }

    init(scan: @escaping () -> [SteamGame] = { SteamLibrary.scan() }, looksForNew: Bool = false, shelf: Shelf = Shelf()) {
        self.scan = scan
        self.looksForNew = looksForNew
        self.shelf = shelf
        watches = [
            activity.objectWillChange.sink { [weak self] in self?.objectWillChange.send() },
            activity.ended.sink { [weak self] in self?.look(at: $0) },
        ]
    }

    @Published var games: [SteamGame] = [] {
        didSet { byTitle = games.sorted { $0.title.localizedStandardCompare($1.title) == .orderedAscending } }
    }
    private(set) var byTitle: [SteamGame] = []
    @Published var selected: Set<String> = []
    @Published var scanning = false
    @Published var busy: String?
    @Published var restorable: [SteamGame] = []
    @Published var outdated: [SteamGame] = []
    @Published var round: Round?
    @Published var updated = 0
    @Published var notes: [String: String] = [:]
    @Published var failures: [String: String] = [:]
    @Published var steamInstalled = SteamLibrary.isInstalled

    var patchable: [SteamGame] { games.filter { $0.canPatch } }

    /// Without those that 32Silicon has nothing to do for, unless all are asked for
    func visible(all: Bool) -> [SteamGame] {
        all ? byTitle : byTitle.filter { game in
            switch game.state {
            case .native, .unsupported: return false
            case .exported: return game.canUpdate
            case .ready: return game.needsPatch
            default: return true
            }
        }
    }

    var selectedCount: Int { patchable.filter { selected.contains($0.id) }.count }

    /// Another part of the window may have updated a game in the list.
    private func look(at path: String) {
        guard (games + outdated).contains(where: { $0.realPath == path }) else {
            if looksForNew { rescan() }
            return
        }
        let now = { (game: SteamGame) -> SteamGame in
            game.realPath == path ? game.now(at: game.app) : game
        }
        games = games.map(now)
        restorable = games.filter { $0.canRestore }
        for game in outdated where !now(game).canUpdate { failures[game.id] = nil }
        outdated = outdated.map(now).filter { $0.canUpdate }
    }

    func rescan() {
        scanning = true
        let count = activity.count
        DispatchQueue.global(qos: .userInitiated).async {
            let games = self.scan()
            let restorable = games.filter { $0.canRestore }
            DispatchQueue.main.async {
                guard count == self.activity.count else { return self.rescan() }
                self.steamInstalled = SteamLibrary.isInstalled
                self.games = games
                self.restorable = restorable
                let outdated = SteamModel.toUpdate(games)
                for game in self.outdated where !outdated.contains(where: { $0.id == game.id }) { self.failures[game.id] = nil }
                self.outdated = outdated
                self.selected = self.selected.intersection(games.filter { $0.canPatch }.map { $0.id })
                self.scanning = false
            }
        }
    }

    /// Without the list: what is out of date where macOS has nothing to ask.
    func lookForOutdated(_ scan: @escaping () -> [SteamGame]) {
        let count = activity.count
        DispatchQueue.global(qos: .utility).async {
            let found = SteamModel.toUpdate(scan())
            DispatchQueue.main.async {
                guard self.games.isEmpty, self.busy == nil else { return }
                guard count == self.activity.count else { return self.lookForOutdated(scan) }
                self.outdated = found
            }
        }
    }

    /// A game can lie in the list twice, once as a link to the other.
    private static func toUpdate(_ games: [SteamGame]) -> [SteamGame] {
        var seen = Set<String>()
        return games.filter { $0.canUpdate && seen.insert(Shell.realPath($0.app)).inserted }
    }

    func binding(for game: SteamGame) -> Binding<Bool> {
        Binding(get: { self.selected.contains(game.id) },
                set: { on in
                    if on { self.selected.insert(game.id) } else { self.selected.remove(game.id) }
                })
    }

    func patchSelected() { patch(patchable.filter { selected.contains($0.id) }) }

    /// What Patch All and Restore All mean: all games, or those that the search shows.
    func toPatch(_ query: SearchQuery) -> [SteamGame] { patchable.filter { $0.needsPatch && query.finds($0.search) } }
    func toRestore(_ query: SearchQuery) -> [SteamGame] { restorable.filter { query.finds($0.search) } }

    func patchAll(_ query: SearchQuery = SearchQuery()) { patch(toPatch(query)) }

    func patch(_ game: SteamGame) { patch([game]) }

    private func patch(_ queue: [SteamGame]) {
        guard !queue.isEmpty, busy == nil else { return }
        run(queue, result: "Patched") { try SteamPatcher.patch($0, progress: $1) }
    }

    func update(_ game: SteamGame) { update([game]) }

    func updateAll() { update(outdated) }

    private func update(_ queue: [SteamGame]) {
        guard !queue.isEmpty, busy == nil else { return }
        round = Round(total: queue.count)
        updated = 0
        run(queue, result: "Updated") { try Updater.update($0, progress: $1).remark }
    }

    func restoreAll(_ query: SearchQuery = SearchQuery()) {
        let queue = toRestore(query)
        guard !queue.isEmpty, busy == nil else { return }
        guard queue.count > 1 else { return restore(queue[0]) }
        let alert = NSAlert()
        alert.messageText = query.isEmpty ? "Put back the originals of all \(queue.count) patched games?" : "Put back the originals of the \(queue.count) patched games shown?"
        alert.informativeText = "The 32Silicon versions move to the Trash and Steam's original copies go back in place, with anything the games saved inside."
        if queue.contains(where: { $0.hasPopSiliconCopy }) {
            alert.informativeText += " Games that you switched from PopSilicon go back to PopSilicon."
        }
        alert.addButton(withTitle: query.isEmpty ? "Restore All" : "Restore Shown")
        alert.addButton(withTitle: "Cancel")
        guard alert.runModal() == .alertFirstButtonReturn else { return }
        run(queue, result: "Original restored", putBack)
    }

    private func putBack(_ game: SteamGame, progress: @escaping (String) -> Void) throws -> String? {
        try SteamPatcher.restore(game, progress: progress)
        return nil
    }

    private func run(_ queue: [SteamGame], result: String,
                     _ work: @escaping (SteamGame, @escaping (String) -> Void) throws -> String?) {
        guard let game = queue.first else {
            busy = nil
            round = nil
            rescan()
            showFailed()
            return
        }
        let rest = Array(queue.dropFirst())
        guard let path = activity.begin(game.app) else {
            failures[game.id] = Activity.refusal(game.title)
            failed = failed ?? game.id
            round?.done += 1
            return run(rest, result: result, work)
        }
        busy = game.id
        round?.title = game.title
        failures[game.id] = nil
        notes[game.id] = "Starting…"
        DispatchQueue.global(qos: .userInitiated).async {
            var failure: String?, remark: String?
            do {
                remark = try work(game) { message in
                    DispatchQueue.main.async { self.notes[game.id] = message }
                }
            } catch {
                failure = error.localizedDescription
            }
            DispatchQueue.main.async {
                self.notes[game.id] = failure == nil ? remark.map { "\(result). \($0)" } ?? result : nil
                self.failures[game.id] = failure
                if failure != nil { self.failed = self.failed ?? game.id }
                if self.round != nil {
                    self.round?.done += 1
                    if failure == nil { self.updated += 1 }
                }
                self.selected.remove(game.id)
                self.activity.end(path)
                self.shelf.finish(game.id, worked: failure == nil)
                self.run(rest, result: result, work)
            }
        }
    }

    /// After several games, back to the first one that needs a look
    private func showFailed() {
        guard let id = failed else { return }
        failed = nil
        let last = shelf.middle
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
            if self.busy == nil, self.shelf.middle == last { self.shelf.go(to: id) }
        }
    }

    func restore(_ game: SteamGame) {
        guard busy == nil else { return }
        let alert = NSAlert()
        alert.messageText = game.hasPopSiliconCopy ? "Put back the PopSilicon \(game.title)?" : "Put back the original \(game.title)?"
        alert.informativeText = game.hasPopSiliconCopy
            ? "The 32Silicon version moves to the Trash and your PopSilicon copy goes back in place, with anything the game saved inside."
            : "The 32Silicon version moves to the Trash and Steam's original copy goes back in place, with anything the game saved inside."
        alert.addButton(withTitle: "Restore")
        alert.addButton(withTitle: "Cancel")
        guard alert.runModal() == .alertFirstButtonReturn else { return }
        run([game], result: "Original restored", putBack)
    }

    func reveal(_ game: SteamGame) {
        NSWorkspace.shared.activateFileViewerSelecting([game.app])
    }
}

final class SettingsModel: ObservableObject {
    @Published private(set) var games = Settings.games()
    @Published private(set) var saved = Settings.savedGames()
    @Published private(set) var chosen: Settings.Game?
    @Published private(set) var typesLimit = false
    @Published private(set) var looksForReleases = Settings.releases().wanted
    @Published private(set) var error: String?
    @Published private var typed = ""
    private var limitBefore = 0

    static let limits = [30, 60, 120]
    private static let otherLimit = -1

    init() { show(nil) }

    /// The games to choose from: those with settings, and the one that is shown
    var list: [Settings.Game] { saved + (chosen.map { game in saved.contains { $0.id == game.id } ? [] : [game] } ?? []) }

    /// The identifier of the game or app whose settings are shown, or nothing for all
    var choice: Binding<String> {
        Binding(get: { self.chosen?.id ?? "" }, set: { id in self.show(self.list.first { $0.id == id }) })
    }

    /// Whether the settings shown can go back to those for all games, or for all games to the standard ones
    var canReset: Bool {
        guard let game = chosen else { return games != Settings.Games() }
        return saved.contains { $0.id == game.id }
    }

    func show(_ game: Settings.Game?) {
        chosen = game
        saved = Settings.savedGames()
        games = Settings.games(for: game?.id)
        typesLimit = games.limit != 0 && !Self.limits.contains(games.limit)
        endTyping()
        error = nil
    }

    func addGame() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        panel.treatsFilePackagesAsDirectories = false
        panel.allowedFileTypes = ["app"]
        panel.directoryURL = URL(fileURLWithPath: "/Applications")
        panel.message = "Choose the app or game that gets different settings."
        guard panel.runModal() == .OK, let url = panel.url else { return }
        guard let game = Settings.game(at: url) else {
            error = "\(url.lastPathComponent) has no identifier, so it can only follow the settings for all apps and games."
            return
        }
        show(saved.first { $0.id == game.id } ?? game)
        if !canReset { save(games) }
    }

    func reset() {
        do {
            if let game = chosen { try Settings.followAll(game) } else { try Settings.save(Settings.Games()) }
            show(chosen)
        } catch {
            self.error = "The setting could not be saved: \(error.localizedDescription)"
        }
    }

    private func save(_ changed: Settings.Games) {
        do {
            try Settings.save(changed, for: chosen)
            games = changed
            saved = Settings.savedGames()
            error = nil
        } catch {
            self.error = "The setting could not be saved: \(error.localizedDescription)"
        }
    }

    var releases: Binding<Bool> {
        Binding(
            get: { self.looksForReleases },
            set: { wanted in
                do {
                    try Settings.save(looksForReleases: wanted)
                    self.looksForReleases = wanted
                    self.error = nil
                } catch {
                    self.error = "The setting could not be saved: \(error.localizedDescription)"
                }
            })
    }

    func binding<Value>(_ key: WritableKeyPath<Settings.Games, Value>) -> Binding<Value> {
        Binding(
            get: { self.games[keyPath: key] },
            set: { value in
                var changed = self.games
                changed[keyPath: key] = value
                self.save(changed)
            })
    }

    /// The limit in the menu: a number, none, or one that is typed
    var limitChoice: Binding<Int> {
        Binding(get: { self.typesLimit ? Self.otherLimit : self.games.limit },
                set: { value in
                    self.typesLimit = value == Self.otherLimit
                    if !self.typesLimit { self.binding(\.limit).wrappedValue = value }
                    self.endTyping()
                })
    }

    /// While something is typed that can't be a limit, the one from before counts, not the last number on the way there.
    var limitText: Binding<String> {
        Binding(get: { self.typed },
                set: { text in
                    guard text != self.typed else { return }
                    self.typed = text
                    let value = self.typedLimit ?? self.limitBefore
                    if value != self.games.limit { self.binding(\.limit).wrappedValue = value }
                })
    }

    /// The field shows the limit that counts again.
    func endTyping() {
        limitBefore = games.limit
        typed = games.limit == 0 ? "" : String(games.limit)
    }

    /// What to type, when it can't be a limit yet, and what counts until then
    var limitHint: String? {
        guard typesLimit, typedLimit == nil else { return nil }
        return "Type a number from \(Settings.limits.lowerBound) to \(Settings.limits.upperBound). Until then "
            + (games.limit == 0 ? "there is no limit." : "the limit is \(games.limit).")
    }

    private var typedLimit: Int? { Int(typed.trimmingCharacters(in: .whitespaces)).flatMap { Settings.limits.contains($0) ? $0 : nil } }
}

final class InstallersModel: ObservableObject {
    @Published var package: InstallerPackage?
    @Published var items: [InstalledItem] = []
    @Published var chosen: Set<String> = []
    @Published var isTargeted = false
    @Published var working = false
    @Published var progress: String?
    @Published var error: String?
    @Published var installed: [String] = []

    var selectedItems: [InstalledItem] { items.filter { chosen.contains($0.id) } }
    var needsPassword: Bool { PackageInstaller.needsAdministrator(selectedItems) }
    var installedApps: [URL] {
        installed.flatMap { path -> [URL] in
            if path.hasSuffix(".app") { return [URL(fileURLWithPath: path)] }
            let names = (try? FileManager.default.contentsOfDirectory(atPath: path)) ?? []
            return names.sorted().filter { $0.hasSuffix(".app") }.map { URL(fileURLWithPath: path).appendingPathComponent($0) }
        }
    }

    func load(_ url: URL) {
        clear()
        working = true
        progress = "Opening \(url.lastPathComponent)…"
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                let package = try InstallerReader.open(url)
                try PackageInstaller.stage(package) { message in
                    DispatchQueue.main.async { self.progress = message }
                }
                DispatchQueue.main.async {
                    self.package = package
                    self.items = package.items
                    self.chosen = Set(package.items.map { $0.id })
                    self.working = false
                    self.progress = nil
                }
            } catch {
                DispatchQueue.main.async {
                    self.working = false
                    self.progress = nil
                    self.error = error.localizedDescription
                }
            }
        }
    }

    func clear() {
        package?.close()
        package = nil
        items = []
        chosen = []
        error = nil
        progress = nil
        installed = []
    }

    func binding(for item: InstalledItem) -> Binding<Bool> {
        Binding(get: { self.chosen.contains(item.id) },
                set: { on in
                    if on { self.chosen.insert(item.id) } else { self.chosen.remove(item.id) }
                })
    }

    func acceptDrop(providers: [NSItemProvider]) -> Bool {
        guard let provider = providers.first(where: { $0.hasItemConformingToTypeIdentifier(fileURLTypeIdentifier) }) else {
            return false
        }
        provider.loadItem(forTypeIdentifier: fileURLTypeIdentifier, options: nil) { item, _ in
            var url: URL?
            if let data = item as? Data { url = URL(dataRepresentation: data, relativeTo: nil) }
            if let item = item as? URL { url = item }
            guard let dropped = url else { return }
            DispatchQueue.main.async { self.load(dropped) }
        }
        return true
    }

    func choose() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        panel.treatsFilePackagesAsDirectories = false
        panel.allowedFileTypes = ["pkg", "mpkg", "dmg"]
        panel.message = "Choose an installer package or a disk image with one inside."
        if panel.runModal() == .OK, let url = panel.url { load(url) }
    }

    func install() {
        guard let package = package, !working else { return }
        let selected = selectedItems
        guard !selected.isEmpty else { return }
        working = true
        error = nil
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                try PackageInstaller.install(package, items: selected) { message in
                    DispatchQueue.main.async { self.progress = message }
                }
                DispatchQueue.main.async {
                    self.working = false
                    self.progress = nil
                    self.installed = selected.map { $0.destination }
                }
            } catch {
                DispatchQueue.main.async {
                    self.working = false
                    self.progress = nil
                    self.error = error.localizedDescription
                }
            }
        }
    }

    func reveal() {
        let urls = installed.map { URL(fileURLWithPath: $0) }.filter { FileManager.default.fileExists(atPath: $0.path) }
        if !urls.isEmpty { NSWorkspace.shared.activateFileViewerSelecting(urls) }
    }
}
