import AppKit
import SwiftUI

struct RootView: View {
    @ObservedObject var apps: AppsModel
    @ObservedObject var steam: SteamModel
    @ObservedObject var installers: InstallersModel
    @ObservedObject var settings: SettingsModel
    @ObservedObject var made: SteamModel
    @ObservedObject var releases: ReleaseModel
    @ObservedObject private var style = ShelfStyle.shared
    @LocalState var page = Page.apps

    enum Page { case apps, steam, installers, settings }

    var body: some View {
        VStack(spacing: 0) {
            ZStack {
                Picker("Page", selection: $page) {
                    Text("Apps").tag(Page.apps)
                    Text("Steam Games").tag(Page.steam)
                    Text("Installers").tag(Page.installers)
                    Text("Settings").tag(Page.settings)
                }
                .pickerStyle(SegmentedPickerStyle())
                .labelsHidden()
                .fixedSize()
                if search != nil {
                    HStack {
                        Spacer()
                        SearchBar(search: search!).id(page).frame(width: 160)
                    }
                    .padding(.trailing, 20)
                }
            }
            .frame(height: 52)
            .zIndex(1) // over the boxes that fly out of the carousel
            NoticeBar(steam: steam, made: made, settings: settings, releases: releases, updateAll: updateAll)
                .padding(.horizontal, 20)
                .zIndex(1)
            shown
        }
        .frame(minWidth: 820, maxWidth: .infinity, minHeight: 600, maxHeight: .infinity)
        .background(Color.black)
        .edgesIgnoringSafeArea(.top)
        .sheet(isPresented: $releases.isShown) {
            ReleaseSheet(model: releases, isBusy: !Activity.shared.apps.isEmpty || apps.working || installers.working)
        }
    }

    private var search: ShelfSearch? { page == .apps ? apps.shelf.search : page == .steam ? steam.shelf.search : nil }

    @ViewBuilder private var shown: some View {
        switch page {
        case .apps:
            if style.isList {
                AppsView(model: apps, made: made, search: apps.shelf.search, updateAll: updateAll, showSettings: showSettings).padding(20)
            } else {
                AppShelf(model: apps, made: made, shelf: apps.shelf, updateAll: updateAll, showSettings: showSettings)
            }
        case .steam:
            if style.isList {
                SteamView(model: steam, search: steam.shelf.search, updateAll: updateAll, showSettings: showSettings).padding(20)
            } else {
                GameShelf(model: steam, shelf: steam.shelf, updateAll: updateAll, showSettings: showSettings)
            }
        case .installers: InstallersView(model: installers, apps: apps, showApps: { page = .apps }).padding(20)
        case .settings: SettingsView(model: settings, releases: releases, names: names).padding(20)
        }
    }

    /// All games and apps, whichever page the button is on. Nothing while there is nothing to do or something is being done.
    private var updateAll: (() -> Void)? {
        guard !(steam.outdated + made.outdated).isEmpty, Activity.shared.apps.isEmpty, steam.busy == nil, made.busy == nil else { return nil }
        return {
            guard NoticeBar.question(games: steam.outdated.count, apps: made.outdated.count).runModal() == .alertFirstButtonReturn else { return }
            steam.updateAll()
            made.updateAll()
        }
    }

    /// The saved ones are the same in every language.
    private var names: [String: String] {
        Dictionary((steam.games + made.games).filter { $0.title != $0.name }.compactMap { game in game.settings.map { ($0.id, game.title) } }) { first, _ in first }
    }

    private func showSettings(_ game: Settings.Game) {
        settings.show(game)
        page = .settings
    }
}

/// What a new version of 32Silicon asks for: getting it, and giving it to the games and apps that an older one made.
struct NoticeBar: View {
    @ObservedObject var steam: SteamModel
    @ObservedObject var made: SteamModel
    @ObservedObject var settings: SettingsModel
    @ObservedObject var releases: ReleaseModel
    let updateAll: (() -> Void)?

    private var release: Version? { settings.looksForReleases ? releases.newer : nil }
    private var rounds: [SteamModel.Round] { [steam.round, made.round].compactMap { $0 } }
    private var failed: (game: SteamGame, reason: String)? {
        for model in [steam, made] {
            for game in model.outdated { if let reason = model.failures[game.id] { return (game, reason) } }
        }
        return nil
    }

    var body: some View {
        VStack(spacing: 8) {
            if release != nil {
                line("arrow.down.circle", "32Silicon \(release!.description) is out. This is version \(Version.current?.description ?? "").") {
                    Button("Release Notes") { releases.show() }
                    Button("Update") { releases.update() }
                        .disabled(!Activity.shared.apps.isEmpty)
                }
            }
            if !rounds.isEmpty {
                line(nil, updating) { EmptyView() }
            } else if !steam.outdated.isEmpty || !made.outdated.isEmpty {
                line("arrow.triangle.2.circlepath", NoticeBar.count(games: steam.outdated.count, apps: made.outdated.count)) {
                    UpdateAllButton(run: updateAll)
                }
                if failed != nil {
                    line("exclamationmark.triangle.fill", "\(failed!.game.title) was not updated: \(failed!.reason)") { EmptyView() }
                        .foregroundColor(.orange)
                }
            } else if steam.updated + made.updated > 0 {
                line("checkmark.circle.fill", NoticeBar.done(games: steam.updated, apps: made.updated)) { EmptyView() }
            }
        }
    }

    private var updating: String {
        let done = rounds.map { $0.done }.reduce(0, +), total = rounds.map { $0.total }.reduce(0, +)
        return "Updating \(rounds[0].title)" + (total > 1 ? " (\(min(done + 1, total)) of \(total))…" : "…")
    }

    static func count(games: Int, apps: Int) -> String {
        both(games, apps) + (games + apps == 1 ? " uses" : " use") + " an older version of 32Silicon."
    }

    static func question(games: Int, apps: Int) -> NSAlert {
        let alert = NSAlert()
        alert.messageText = "Update \(both(games, apps)) to this version of 32Silicon?"
        alert.informativeText = "Saves and settings inside them stay, and the replaced copies go to the Trash. Games and apps that are open are left out."
        alert.addButton(withTitle: "Update All")
        alert.addButton(withTitle: "Cancel")
        return alert
    }

    static func done(games: Int, apps: Int) -> String {
        both(games, apps) + " now" + (games + apps == 1 ? " uses" : " use") + " this version of 32Silicon."
    }

    private static func both(_ games: Int, _ apps: Int) -> String {
        [(games, "game"), (apps, "app")].filter { $0.0 > 0 }.map { "\($0.0) \($0.1)\($0.0 == 1 ? "" : "s")" }.joined(separator: " and ")
    }

    private func line<Content: View>(_ icon: String?, _ text: String, @ViewBuilder button: () -> Content) -> some View {
        HStack(spacing: 8) {
            if icon != nil { CompatLabel(text, systemImage: icon!) } else {
                CompatSpinner()
                Text(text)
            }
            Spacer()
            button()
        }
        .fixedSize(horizontal: false, vertical: true)
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(RoundedRectangle(cornerRadius: 10).fill(Color.accentColor.opacity(0.1)))
    }
}

struct UpdateAllButton: View {
    let run: (() -> Void)?

    var body: some View {
        Button("Update All") { run?() }.disabled(run == nil)
    }
}

/// While something is searched for, they only mean what it shows. Updating asks first and is for apps too, so it stays as it is.
struct LibraryButtons: View {
    @ObservedObject var model: SteamModel
    @ObservedObject var search: ShelfSearch
    let updateAll: (() -> Void)?

    private var which: String { search.query.isEmpty ? "All" : "Shown" }
    private var isBusy: Bool { model.scanning || model.busy != nil }

    var body: some View {
        HStack {
            Button("Restore \(which)") { model.restoreAll(search.query) }
                .disabled(isBusy || model.toRestore(search.query).isEmpty)
            UpdateAllButton(run: updateAll)
            Button("Patch \(which)") { model.patchAll(search.query) }
                .disabled(isBusy || model.toPatch(search.query).isEmpty)
        }
    }
}

// In newer SDKs @State is a macro that needs Xcode; through this name it stays the property wrapper.
typealias LocalState = SwiftUI.State

struct AppIcon: View {
    private static let known = NSCache<NSString, NSImage>()
    let url: URL
    let size: CGFloat

    private var image: NSImage {
        if let image = Self.known.object(forKey: url.path as NSString) { return image }
        let image = AppPicture.drawn(for: url) ?? NSWorkspace.shared.icon(forFile: url.path)
        Self.known.setObject(image, forKey: url.path as NSString)
        return image
    }

    var body: some View {
        Image(nsImage: image)
            .resizable()
            .frame(width: size, height: size)
    }
}

struct AppsView: View {
    @ObservedObject var model: AppsModel
    @ObservedObject var made: SteamModel
    @ObservedObject var search: ShelfSearch
    let updateAll: (() -> Void)?
    let showSettings: (Settings.Game) -> Void

    private var others: [SteamGame] { model.others(of: made) }
    private var heading: some View { Text("Made with 32Silicon").font(.headline) }
    private var rows: some View {
        let found = search.filter(others) { $0.search }
        return VStack(spacing: 0) {
            if found.isEmpty { Text(search.nothing).foregroundColor(.secondary).frame(maxWidth: .infinity).padding(16) }
            GameRows(model: made, games: found, patches: false, showSettings: showSettings)
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Run an older Mac app")
                .font(.compatTitle2)
            Text("Drop a 32-bit \(Engine.hasX86_64 ? "or 64-bit " : "")Intel app to make a copy that runs on this Mac.")
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            if model.package != nil {
                ScrollView {
                    VStack(alignment: .leading, spacing: 14) {
                        PackageCard(model: model, showSettings: showSettings)
                        if !others.isEmpty { heading; rows.listFrame() }
                    }
                    .padding(1)
                }
            } else {
                AppDropZone(model: model, height: others.isEmpty ? 190 : 100)
                if !others.isEmpty {
                    heading
                    ScrollView { rows }.listFrame().frame(minHeight: 60)
                }
            }

            Spacer(minLength: 0)

            if let progress = model.progress {
                HStack(spacing: 8) {
                    CompatSpinner()
                    Text(progress).foregroundColor(.secondary)
                }
            }
            if let error = model.error {
                CompatLabel(error, systemImage: "exclamationmark.triangle.fill")
                    .foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if let exported = model.exported {
                HStack(spacing: 10) {
                    CompatLabel("\(model.updated ? "Updated" : "Saved") \(exported.lastPathComponent)", systemImage: "checkmark.circle.fill")
                        .foregroundColor(.green)
                    Spacer()
                    if let game = Settings.game(at: exported) {
                        Button("Settings…") { showSettings(game) }
                    }
                    Button("Show in Finder") { model.revealExport() }
                    Button("Open") { model.openExport() }
                }
            }

            HStack {
                ShelfStylePicker()
                if model.package != nil {
                    Button("Start Over") { model.clear() }
                        .disabled(model.working)
                }
                Spacer()
                UpdateAllButton(run: updateAll)
                Button("Choose…") { model.choose() }
                    .disabled(model.working)
                if model.made != nil {
                    Button("Update") { model.update() }
                        .disabled(!model.canUpdate)
                        .compatLargeControlSize()
                } else {
                    Button("Export…") { model.export() }
                        .disabled(!model.canExport)
                        .compatLargeControlSize()
                }
            }
        }
        .compatFileDrop(isTargeted: $model.isTargeted, perform: model.acceptDrop(providers:))
    }
}

struct GameRows: View {
    let model: SteamModel
    let games: [SteamGame]
    var patches = true
    let showSettings: (Settings.Game) -> Void

    var body: some View {
        CompatLazyVStack {
            ForEach(games) { game in
                GameRow(model: model, game: game, patches: patches, showSettings: showSettings)
                Divider()
            }
        }
    }
}

struct AppDropZone: View {
    @ObservedObject var model: AppsModel
    let height: CGFloat

    var body: some View {
        VStack(spacing: 10) {
            SymbolImage("arrow.down.app", size: 36)
                .font(.system(size: 36))
                .foregroundColor(.accentColor)
            Text("Drop an app, .zip or .dmg here")
                .font(.headline)
            Text("Or click Choose… to pick one.")
                .font(.caption)
                .foregroundColor(.secondary)
        }
        .frame(maxWidth: .infinity, minHeight: height)
        .background(
            RoundedRectangle(cornerRadius: 14)
                .fill(model.isTargeted ? Color.accentColor.opacity(0.12) : Color.gray.opacity(0.08))
        )
        .overlay(
            RoundedRectangle(cornerRadius: 14)
                .strokeBorder(model.isTargeted ? Color.accentColor : Color.gray.opacity(0.35),
                              style: StrokeStyle(lineWidth: 2, dash: [8]))
        )
        .contentShape(Rectangle())
        .compatAccessibilityLabel("App drop area")
    }
}

struct PackageCard: View {
    @ObservedObject var model: AppsModel
    let showSettings: (Settings.Game) -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            if let package = model.package {
                HStack(alignment: .top, spacing: 14) {
                    AppIcon(url: package.main, size: 56)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(model.shownName).font(.headline)
                        if let version = package.mainInfo?.version {
                            Text(version).font(.caption).foregroundColor(.secondary).lineLimit(1)
                        }
                        Text(model.verdictText)
                            .font(.callout)
                            .foregroundColor(readyColor)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    Spacer()
                    if let game = model.settings {
                        Button("Settings…") { showSettings(game) }
                    }
                }
                if model.checkingImports {
                    HStack(spacing: 8) {
                        CompatSpinner()
                        Text("Checking what it needs from macOS…").font(.callout).foregroundColor(.secondary)
                    }
                } else if let report = model.imports {
                    ImportSummary(report: report)
                        .id(report.programs.joined(separator: "\n"))
                }
            }
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(RoundedRectangle(cornerRadius: 14).fill(Color.gray.opacity(0.08)))
    }

    private var readyColor: Color {
        if case .ready? = model.verdict { return .secondary }
        return model.made == nil ? .orange : .secondary
    }
}

struct ImportSummary: View {
    let report: ImportReport
    @LocalState private var expanded = false

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            CompatLabel(report.headline, systemImage: icon)
                .font(.callout)
                .foregroundColor(color)
                .fixedSize(horizontal: false, vertical: true)
            if report.checked && !report.missing.isEmpty {
                Text(note)
                    .font(.caption)
                    .foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                CompatDisclosureGroup(expanded ? "Hide names" : "Show names", isExpanded: $expanded) {
                    ScrollView {
                        VStack(alignment: .leading, spacing: 2) {
                            ForEach(report.missing) { item in
                                HStack(spacing: 8) {
                                    Text(item.name + (item.kind == "class" ? " (class)" : ""))
                                        .font(.system(size: 11, design: .monospaced))
                                        .lineLimit(1)
                                    Spacer(minLength: 8)
                                    Text(item.weak ? "optional · " + item.libraryName : item.libraryName)
                                        .font(.caption)
                                        .foregroundColor(.secondary)
                                        .lineLimit(1)
                                }
                            }
                        }
                        .padding(.trailing, 6)
                    }
                    .frame(maxHeight: 110)
                }
                .font(.caption)
            }
            ForEach(report.remarks, id: \.self) { remark in
                Text(remark)
                    .font(.caption)
                    .foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private var icon: String {
        if !report.checked || !report.strong.isEmpty { return "exclamationmark.triangle.fill" }
        return "checkmark.circle.fill"
    }

    private var color: Color {
        if !report.checked { return .secondary }
        return report.strong.isEmpty ? .green : .orange
    }

    private var note: String {
        let strong = report.strong.count, weak = report.weak.count
        if strong == 0 {
            return "\(ImportReport.count(weak, "optional function")) \(weak == 1 ? "isn't" : "aren't") available. Apps check for these before using them."
        }
        var text = "32Silicon doesn't provide \(strong == 1 ? "this one" : "these") yet. The app may still run if it never calls \(strong == 1 ? "it" : "them")."
        if weak > 0 { text += " \(ImportReport.count(weak, "optional function")) \(weak == 1 ? "is" : "are") also missing." }
        return text
    }
}

struct SteamView: View {
    @ObservedObject var model: SteamModel
    @ObservedObject var search: ShelfSearch
    let updateAll: (() -> Void)?
    let showSettings: (Settings.Game) -> Void
    @LocalState private var showAll = false

    private var visible: [SteamGame] {
        let games = search.filter(model.visible(all: showAll)) { $0.search }
        return (0...4).flatMap { rank in games.filter { self.rank($0) == rank } }
    }

    var body: some View {
        let visible = self.visible
        return VStack(alignment: .leading, spacing: 12) {
            Text("Patch Steam games")
                .font(.compatTitle2)
            Text("Choose the 32-bit games to patch. They keep starting from Steam's Play button, and each original is saved beside it.")
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            if !model.steamInstalled {
                emptyState("Steam isn't installed on this Mac, or hasn't downloaded any games yet.")
            } else if model.games.isEmpty {
                if model.scanning {
                    HStack(spacing: 8) {
                        CompatSpinner()
                        Text("Looking through your Steam library…").foregroundColor(.secondary)
                    }
                    .frame(maxWidth: .infinity, minHeight: 200, maxHeight: .infinity)
                } else {
                    emptyState("No Mac games were found in your Steam library.")
                }
            } else if visible.isEmpty {
                emptyState(search.isInVain ? search.nothing : "None of your installed Steam games need 32Silicon.")
            } else {
                ScrollView { GameRows(model: model, games: visible, showSettings: showSettings) }.listFrame()
            }

            HStack {
                ShelfStylePicker()
                Toggle("Show all games", isOn: $showAll)
                    .toggleStyle(CheckboxToggleStyle())
                Button("Rescan") { model.rescan() }
                    .disabled(model.scanning || model.busy != nil)
                Spacer()
                LibraryButtons(model: model, search: search, updateAll: updateAll)
                Button(model.selectedCount == 1 ? "Patch 1 Game" : "Patch \(model.selectedCount) Games") {
                    model.patchSelected()
                }
                .disabled(model.selectedCount == 0 || model.busy != nil)
                .compatLargeControlSize()
            }
        }
        .onAppear { if model.games.isEmpty { model.rescan() } }
    }

    private func emptyState(_ text: String) -> some View {
        Text(text)
            .foregroundColor(.secondary)
            .multilineTextAlignment(.center)
            .frame(maxWidth: .infinity, minHeight: 200, maxHeight: .infinity)
    }

    private func rank(_ game: SteamGame) -> Int {
        switch game.state {
        case .ready, .popSilicon: return 0
        case .patched, .exported: return 1
        case .otherVersion: return 2
        case .powerPC: return 3
        default: return 4
        }
    }
}

struct GameRow: View {
    @ObservedObject var model: SteamModel
    let game: SteamGame
    var patches = true
    let showSettings: (Settings.Game) -> Void

    var body: some View {
        HStack(spacing: 12) {
            if patches {
                Group {
                    if game.canPatch {
                        Toggle("", isOn: model.binding(for: game))
                            .toggleStyle(CheckboxToggleStyle())
                            .labelsHidden()
                            .disabled(model.busy != nil)
                    } else {
                        Color.clear
                    }
                }
                .frame(width: 18)
            }
            AppIcon(url: game.app, size: 32)
            VStack(alignment: .leading, spacing: 3) {
                Text(game.title).font(.headline).lineLimit(1)
                if let failure = model.failures[game.id] {
                    Text(failure)
                        .font(.caption)
                        .foregroundColor(.orange)
                        .fixedSize(horizontal: false, vertical: true)
                } else {
                    Text(model.notes[game.id] ?? game.status)
                        .font(.caption)
                        .foregroundColor(.secondary)
                        .lineLimit(3)
                }
            }
            Spacer()
            if model.busy == game.id {
                CompatSpinner()
            } else {
                if game.settings != nil { Button("Settings…", action: openSettings) }
                if !patches { Button("Show in Finder") { model.reveal(game) } }
                if game.canUpdate {
                    Button("Update") { model.update(game) }
                        .disabled(model.busy != nil || Activity.shared.has(game.app))
                }
                if patches && game.canRestore {
                    Button("Restore") { model.restore(game) }
                        .disabled(model.busy != nil || Activity.shared.has(game.app))
                }
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .contentShape(Rectangle())
        .contextMenu {
            if game.settings != nil { Button("Settings…", action: openSettings) }
            Button("Show in Finder") { model.reveal(game) }
        }
    }

    private func openSettings() {
        if let settings = game.settings { showSettings(settings) }
    }
}

struct SettingsView: View {
    @ObservedObject var model: SettingsModel
    @ObservedObject var releases: ReleaseModel
    let names: [String: String]

    private var list: [(id: String, name: String)] {
        model.list.map { ($0.id, names[$0.id] ?? $0.name) }.sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Settings")
                .font(.compatTitle2)
            HStack(spacing: 10) {
                Picker("Settings for:", selection: model.choice) {
                    Text("All apps/games").tag("")
                    ForEach(list, id: \.id) { game in Text(game.name).tag(game.id) }
                }
                .fixedSize()
                Button("Add App or Game…") { model.addGame() }
                Spacer()
                Button(model.chosen == nil ? "Restore Defaults" : "Use All Apps/Games Settings") { model.reset() }
                    .disabled(!model.canReset)
            }
            if model.chosen != nil {
                Text(model.canReset ? "These settings apply only to this \(kind)."
                                    : "This \(kind) follows the settings for all apps/games until you change something here.")
                    .foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            ScrollView {
                VStack(alignment: .leading, spacing: 14) { groups }
            }
            if let error = model.error {
                CompatLabel(error, systemImage: "exclamationmark.triangle.fill")
                    .foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private var kind: String { model.chosen?.kind ?? "game" }

    private func label(_ text: String) -> some View { Text(text).frame(width: 72, alignment: .leading) }

    private var frames: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Frames").font(.headline)
            HStack(spacing: 8) {
                label("Frame limit:")
                Picker("Frame limit:", selection: model.limitChoice) {
                    Text("None").tag(0)
                    ForEach(SettingsModel.limits, id: \.self) { Text("\($0) FPS").tag($0) }
                    Text("Other…").tag(-1)
                }
                .labelsHidden()
                .fixedSize()
                if model.typesLimit {
                    // SwiftUI hands over the text once more after it says that the field was left.
                    TextField("", text: model.limitText, onEditingChanged: { if !$0 { DispatchQueue.main.async(execute: model.endTyping) } })
                        .textFieldStyle(RoundedBorderTextFieldStyle())
                        .frame(width: 56)
                        .compatAccessibilityLabel("Frames per second")
                    Text("FPS")
                }
            }
            if let hint = model.limitHint { Text(hint).foregroundColor(.secondary) }
            HStack(spacing: 8) {
                label("V-Sync:")
                Picker("V-Sync:", selection: model.binding(\.sync)) {
                    Text("Let the \(kind) decide").tag(Settings.asGameAsks)
                    Text("Always on").tag(1)
                    Text("Always off").tag(0)
                }
                .labelsHidden()
                .fixedSize()
            }
            Text("With a frame limit you can slow the \(kind) down to reduce power and resource consumption. V-Sync matches the \(kind) FPS to your display refresh rate to stop screen tearing.")
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
        .settingsGroup()
    }

    private var groups: some View {
        Group {
            frames
            VStack(alignment: .leading, spacing: 12) {
                Text("Full screen with a low resolution").font(.headline)
                Toggle("Enlarge the picture to fill the display", isOn: model.binding(\.enlarges))
                    .toggleStyle(CheckboxToggleStyle())
                Toggle("Stretch to fill display width", isOn: model.binding(\.stretches))
                    .toggleStyle(CheckboxToggleStyle())
                    .disabled(!model.games.enlarges)
                Picker("Scaling:", selection: model.binding(\.sharp)) {
                    Text("Smooth").tag(false)
                    Text("Sharp").tag(true)
                }
                .pickerStyle(RadioGroupPickerStyle())
                .disabled(!model.games.enlarges)
                Toggle("Force square corners on the \(kind) window", isOn: model.binding(\.squareCorners))
                    .toggleStyle(CheckboxToggleStyle())
            }
            .settingsGroup()
            VStack(alignment: .leading, spacing: 12) {
                Text("Retina Mode").font(.headline)
                Toggle("Offer the full resolution of the display", isOn: model.binding(\.retina))
                    .toggleStyle(CheckboxToggleStyle())
                Text("Choose the highest resolution in the \(kind) for the sharpest picture. It may run slower.")
                    .foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .settingsGroup()
            VStack(alignment: .leading, spacing: 12) {
                Text("Macs with a notch").font(.headline)
                Toggle("Fill the top area of the screen behind the notch", isOn: model.binding(\.besideCamera))
                    .toggleStyle(CheckboxToggleStyle())
                Text("The picture gets larger, but the notch hides a small part of it.")
                    .foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .settingsGroup()
            if model.chosen?.offersVPN == true {
                VStack(alignment: .leading, spacing: 12) {
                    Text("Multiplayer").font(.headline)
                    Toggle("Play over a VPN", isOn: model.binding(\.overVPN))
                        .toggleStyle(CheckboxToggleStyle())
                    Text("The game uses the address of your VPN, so you can join players on that VPN with Direct IP. Connect the VPN before you start the game. While it is connected, games on your local network are not found.")
                        .foregroundColor(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .settingsGroup()
            }
            if model.chosen == nil {
                VStack(alignment: .leading, spacing: 12) {
                    Text("Doom 3 and Prey").font(.headline)
                    Toggle("Keep the motion even, at 60 FPS", isOn: model.binding(\.steady))
                        .toggleStyle(CheckboxToggleStyle())
                    Text("Both games move in steps that don't match a display, which shows as a small stutter when you turn. With this they take one step per frame. Below 60 FPS they run slower.")
                        .foregroundColor(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .settingsGroup()
            }
            if model.chosen == nil {
                VStack(alignment: .leading, spacing: 12) {
                    Text("Updates for 32Silicon").font(.headline)
                    HStack {
                        Toggle("Check for updates daily", isOn: model.releases)
                            .toggleStyle(CheckboxToggleStyle())
                        Spacer()
                        Button("Check Now") { releases.show(askingAgain: true) }
                            .disabled(releases.isWorking)
                    }
                    Text("Each time you open the app, 32Silicon can check GitHub for the newest version. No info is sent to GitHub and you can choose whether to install the update or not.")
                        .foregroundColor(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .settingsGroup()
            }
            Text("Apps and games follow these settings from their next start. If an older version of 32Silicon patched or exported one, update it first.")
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}

private extension View {
    func listFrame() -> some View {
        background(RoundedRectangle(cornerRadius: 10).fill(Color.gray.opacity(0.06)))
            .overlay(RoundedRectangle(cornerRadius: 10).stroke(Color.gray.opacity(0.25)))
    }

    func settingsGroup() -> some View {
        padding(16)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(RoundedRectangle(cornerRadius: 14).fill(Color.gray.opacity(0.14)))
    }
}

struct InstallersView: View {
    @ObservedObject var model: InstallersModel
    @ObservedObject var apps: AppsModel
    let showApps: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Install an older package")
                .font(.compatTitle2)
            Text("Drop an installer package or a disk image. 32Silicon puts its files in place without the installer's version checks or scripts, for packages that refuse to install on this Mac.")
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            if let package = model.package {
                VStack(alignment: .leading, spacing: 4) {
                    Text(package.title + (package.version.map { " " + $0 } ?? "")).font(.headline)
                    Text(model.items.count == 1 ? "It adds 1 item. Untick anything you don't want."
                                                : "It adds \(model.items.count) items. Untick anything you don't want.")
                        .font(.caption)
                        .foregroundColor(.secondary)
                }
                ScrollView {
                    VStack(spacing: 0) {
                        ForEach(model.items) { item in
                            InstallerItemRow(model: model, item: item)
                            Divider()
                        }
                    }
                }
                .listFrame()
            } else {
                InstallerDropZone(model: model)
            }

            Spacer(minLength: 0)

            if let progress = model.progress {
                HStack(spacing: 8) {
                    CompatSpinner()
                    Text(progress).foregroundColor(.secondary)
                }
            }
            if let error = model.error {
                CompatLabel(error, systemImage: "exclamationmark.triangle.fill")
                    .foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if !model.installed.isEmpty {
                HStack(spacing: 10) {
                    CompatLabel("Installed", systemImage: "checkmark.circle.fill")
                        .foregroundColor(.green)
                    Spacer()
                    Button("Show in Finder") { model.reveal() }
                    if let app = model.installedApps.first {
                        Button("Run with 32Silicon…") {
                            apps.load(app)
                            showApps()
                        }
                    }
                }
            }

            HStack {
                if model.package != nil {
                    Button("Start Over") { model.clear() }
                        .disabled(model.working)
                }
                Spacer()
                Button("Choose…") { model.choose() }
                    .disabled(model.working)
                Button(model.needsPassword ? "Install…" : "Install") { model.install() }
                    .disabled(model.package == nil || model.working || model.chosen.isEmpty || !model.installed.isEmpty)
                    .compatLargeControlSize()
            }
        }
        .compatFileDrop(isTargeted: $model.isTargeted, perform: model.acceptDrop(providers:))
    }
}

struct InstallerDropZone: View {
    @ObservedObject var model: InstallersModel

    var body: some View {
        VStack(spacing: 10) {
            SymbolImage("arrow.down.circle", size: 36)
                .font(.system(size: 36))
                .foregroundColor(.accentColor)
            Text("Drop a .pkg, .mpkg or .dmg here")
                .font(.headline)
            Text("Or click Choose… to pick one.")
                .font(.caption)
                .foregroundColor(.secondary)
        }
        .frame(maxWidth: .infinity, minHeight: 190)
        .background(
            RoundedRectangle(cornerRadius: 14)
                .fill(model.isTargeted ? Color.accentColor.opacity(0.12) : Color.gray.opacity(0.08))
        )
        .overlay(
            RoundedRectangle(cornerRadius: 14)
                .strokeBorder(model.isTargeted ? Color.accentColor : Color.gray.opacity(0.35),
                              style: StrokeStyle(lineWidth: 2, dash: [8]))
        )
        .contentShape(Rectangle())
        .compatAccessibilityLabel("Installer drop area")
    }
}

struct InstallerItemRow: View {
    @ObservedObject var model: InstallersModel
    let item: InstalledItem

    var body: some View {
        HStack(spacing: 12) {
            Toggle("", isOn: model.binding(for: item))
                .toggleStyle(CheckboxToggleStyle())
                .labelsHidden()
                .disabled(model.working || !model.installed.isEmpty)
                .frame(width: 18)
            VStack(alignment: .leading, spacing: 3) {
                Text(item.name).font(.headline).lineLimit(1)
                Text(item.replaces ? "Replaces " + item.destination : item.destination)
                    .font(.caption)
                    .foregroundColor(item.replaces ? .orange : .secondary)
                    .lineLimit(2)
            }
            Spacer()
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
    }
}
