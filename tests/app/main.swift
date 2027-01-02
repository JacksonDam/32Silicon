// Stands in for the app's start in tests/app_checks.py.
import AppKit
import SwiftUI

let arguments = Array(CommandLine.arguments.dropFirst())

func wait(for seconds: TimeInterval, until done: () -> Bool = { false }) {
    let end = Date().addingTimeInterval(seconds)
    while Date() < end, !done() { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
}

/// The window is never shown: its views are drawn into a picture, with the plain list, since the boxes are layers.
func draw<Content: View>(_ view: Content, size inside: NSSize, to path: String) {
    let window = NSWindow(contentRect: NSRect(origin: .zero, size: inside), styleMask: [.titled, .resizable], backing: .buffered, defer: true)
    window.isReleasedWhenClosed = false
    window.appearance = NSAppearance(named: .darkAqua)
    let host = NSHostingView(rootView: view)
    window.contentView = host
    window.setContentSize(inside)
    wait(for: 1)
    picture(of: window, to: path)
}

func picture(of window: NSWindow, to path: String) {
    let frame = window.contentView!.superview!, size = frame.bounds.size
    let picture = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(size.width) * 2, pixelsHigh: Int(size.height) * 2, bitsPerSample: 8,
                                   samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    picture.size = size
    window.effectiveAppearance.performAsCurrentDrawingAppearance {
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: picture)
        NSColor.windowBackgroundColor.setFill()
        NSRect(origin: .zero, size: size).fill()
        NSGraphicsContext.restoreGraphicsState()
        frame.cacheDisplay(in: frame.bounds, to: picture)
    }
    try! picture.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: path))
}

switch arguments[0] {
case "order":
    let versions = arguments.dropFirst().map { Version($0) }
    print(versions.map { $0?.description ?? "none" }.joined(separator: " "))
    let signs = zip(versions, versions.dropFirst()).map { a, b -> String in
        guard let a = a, let b = b else { return "?" }
        if a == b { return "=" }
        return a < b ? "<" : ">"
    }
    print(signs.joined(separator: " "))
case "look":
    let model = ReleaseModel(question: URL(string: arguments[1])!)
    var finished = false
    model.look(for: Version(arguments[2]), now: Date(timeIntervalSince1970: Double(arguments[3])!)) { finished = true }
    wait(for: 40) { finished }
    print(finished ? model.newer?.description ?? "none" : "no end", model.isShown ? "shown" : "")
case "renew":
    let model = ReleaseModel(question: URL(string: arguments[1])!, site: arguments[2], app: URL(fileURLWithPath: arguments[3]))
    var reopened: URL?, most: Int64 = 0, last = ReleaseModel.Step.idle
    model.update { reopened = $0 }
    wait(for: 40) {
        if case .loading(let got) = model.step {
            most = max(most, got)
            if arguments.count > 4, got > 0 { model.cancel() }
        }
        last = model.step
        return !model.isWorking
    }
    if case .failed(let reason) = last { print(reason) } else { print(last, most > 0, reopened?.path ?? "-") }
case "notes":
    let text = Notes.text(try! String(contentsOfFile: arguments[1], encoding: .utf8))
    print(text.string)
    text.enumerateAttribute(.link, in: NSRange(location: 0, length: text.length)) { link, range, _ in
        if let link = link as? URL { print("->", (text.string as NSString).substring(with: range), link.absoluteString) }
    }
case "want":
    let settings = SettingsModel()
    settings.releases.wrappedValue = arguments[1] == "on"
    settings.binding(\.sharp).wrappedValue = true
    print(SettingsModel().looksForReleases, SettingsModel().games.sharp)
case "update all":
    let steam = SteamModel(), made = SteamModel.ofMadeApps()
    steam.lookForOutdated { SteamLibrary.scan() }
    made.rescan()
    wait(for: 20) { !steam.outdated.isEmpty && !made.outdated.isEmpty }
    print(NoticeBar.count(games: steam.outdated.count, apps: made.outdated.count))
    print(NoticeBar.question(games: steam.outdated.count, apps: made.outdated.count).messageText)
    steam.updateAll()
    made.updateAll()
    var old = 0
    wait(for: 90) {
        if steam.busy == nil, made.busy == nil { old = max(old, steam.outdated.count + made.outdated.count) }
        return steam.busy == nil && made.busy == nil && !steam.scanning && !made.scanning
    }
    print(NoticeBar.count(games: steam.outdated.count, apps: made.outdated.count), old)
    print(NoticeBar.done(games: steam.updated, apps: made.updated))
    for (id, reason) in steam.failures.merging(made.failures, uniquingKeysWith: { a, _ in a }) { print(URL(fileURLWithPath: id).lastPathComponent, reason) }
case "drop":
    let apps = AppsModel(), made = SteamModel.ofMadeApps()
    made.rescan()
    wait(for: 20) { !made.outdated.isEmpty }
    let first = made.outdated[0].app
    let state = { print(NoticeBar.count(games: 0, apps: made.outdated.count), made.updated, made.failures.count, "|", apps.updated, apps.canUpdate, apps.verdictText) }
    apps.load(first)
    apps.update()
    print(Activity.shared.has(first))
    if arguments[1] == "both" { made.updateAll() }
    wait(for: 90) { !apps.working && made.busy == nil && !made.scanning }
    state()
    if arguments[1] == "both" { break }
    apps.clear()
    made.updateAll()
    apps.load(made.outdated[0].app)
    state()
    wait(for: 90) { made.busy == nil && !made.scanning }
    state()
case "apps":
    let apps = AppsModel(), made = SteamModel.ofMadeApps()
    let list = { () -> String in
        apps.others(of: made).map { "\($0.title): \($0.status)\($0.canUpdate ? ", update" : "")\($0.settings == nil ? "" : ", settings")" }.joined(separator: "\n")
    }
    made.rescan()
    wait(for: 20) { !made.games.isEmpty && !made.scanning }
    print(list())
    apps.load(made.byTitle[0].app)
    print("-", list(), separator: "\n")
    apps.clear()
    let new = URL(fileURLWithPath: arguments[1])
    let path = Activity.shared.begin(new)!
    try! FileManager.default.copyItem(at: made.byTitle[0].app, to: new)
    Activity.shared.end(path)
    wait(for: 20) { !made.scanning }
    print("-", list(), separator: "\n")
case "names":
    for root in arguments.dropFirst() {
        setenv("S32_STEAM_ROOT", root, 1)
        let steam = SteamModel()
        steam.games = SteamLibrary.scan()
        print(steam.byTitle.map { game in
            let others = Set(game.otherNames).subtracting([game.title, game.name]).sorted().joined(separator: ", ")
            return [game.title] + (game.name == game.title ? [] : ["saved as \(game.name)"]) + (others.isEmpty ? [] : ["also \(others)"])
        }.map { $0.joined(separator: ", ") }.joined(separator: " | "))
    }
case "app names":
    for game in MadeApps.scan() { print(game.title, game.name, game.settings?.name ?? "-", separator: ", ") }
    for path in arguments.dropFirst() {
        let apps = AppsModel()
        apps.load(URL(fileURLWithPath: path))
        print(apps.shownName, apps.settings?.name ?? "-", separator: ", ")
    }
case "show":
    let apps = AppsModel()
    for app in arguments.dropFirst() {
        apps.load(URL(fileURLWithPath: app))
        wait(for: 30) { !apps.checkingImports }
        print(apps.canExport, apps.settings?.name ?? "no settings", apps.verdictText, apps.imports?.lines.first ?? "not checked")
    }
case "games":
    let steam = SteamModel()
    steam.rescan()
    wait(for: 20) { !steam.games.isEmpty && !steam.scanning }
    for game in steam.games.sorted(by: { $0.title < $1.title }) { print(game.title, game.canPatch, game.needsPatch, game.status) }
    steam.patchAll()
    wait(for: 60) { steam.busy == nil && !steam.scanning }
    for game in steam.games.sorted(by: { $0.title < $1.title }) { print(game.title, game.status) }
case "kind":
    for path in arguments.dropFirst() {
        let app = URL(fileURLWithPath: path), info = BundleInfo(app)
        print(MachOFile.architecture(of: info?.executableURL) ?? "-", Settings.game(at: app)?.kind ?? "-")
    }
case "archive":
    let apps = AppsModel()
    apps.load(URL(fileURLWithPath: arguments[1]))
    wait(for: 60) { !apps.working }
    print(apps.canUpdate, apps.canExport, apps.verdictText)
    apps.update()
    print(apps.working)
    apps.clear()
case "draw":
    NSApplication.shared.setActivationPolicy(.prohibited)
    let folder = arguments[1]
    let apps = AppsModel(), steam = SteamModel(), made = SteamModel.ofMadeApps(), settings = SettingsModel()
    let releases = ReleaseModel(question: URL(string: arguments[2])!), installers = InstallersModel()
    steam.rescan()
    made.rescan()
    wait(for: 20) { !steam.outdated.isEmpty && !made.outdated.isEmpty }
    var looked = false
    releases.look { looked = true }
    wait(for: 20) { looked }
    releases.isShown = false
    ShelfStyle.shared.isList = true
    let pages: [(String, RootView.Page)] = [("Apps", .apps), ("Steam Games", .steam), ("Installers", .installers), ("Settings", .settings)]
    let show = { (page: RootView.Page, name: String, size: NSSize) in
        draw(RootView(apps: apps, steam: steam, installers: installers, settings: settings, made: made, releases: releases, page: page),
             size: size, to: "\(folder)/\(name).png")
    }
    let usual = NSSize(width: 900, height: 680), smallest = NSSize(width: 820, height: 600)
    for (name, page) in pages {
        show(page, name, usual)
        show(page, "Smallest, \(name)", smallest)
    }
    let first = steam.outdated[0], app = made.outdated[0].app, few = made.games
    apps.load(app)
    show(.apps, "Apps, one dropped", usual)
    apps.clear()
    made.games = (1...60).map { SteamGame(app: URL(fileURLWithPath: "\(folder)/App \($0).app"), title: "App \($0)", state: .exported) }
    steam.failures[first.id] = "Quit \(first.title) first."
    apps.progress = "Opening \(app.lastPathComponent)…"
    show(.apps, "Smallest, Apps, opening one", smallest)
    apps.progress = nil
    apps.error = "Drop an app, or a .zip or .dmg with an app inside."
    show(.apps, "Smallest, Apps, an error", smallest)
    if arguments.count > 3 {
        apps.load(URL(fileURLWithPath: arguments[3]))
        wait(for: 30) { !apps.checkingImports }
        show(.apps, "Apps, a 64-bit one", usual)
        show(.apps, "Smallest, Apps, a 64-bit one", smallest)
        apps.exported = app
        apps.error = "Could not copy it: the disk is full."
        show(.apps, "Smallest, Apps, all at once", smallest)
    }
    apps.clear()
    steam.failures = [:]
    made.games = few
    steam.round = SteamModel.Round(done: 1, total: 4, title: first.title)
    steam.busy = first.id
    steam.notes[first.id] = "Adding the 32Silicon runtime…"
    show(.steam, "Updating", usual)
    steam.round = nil
    steam.busy = nil
    steam.notes = [:]
    steam.failures[first.id] = "Quit \(first.title) first."
    show(.steam, "Not updated", usual)
    steam.failures = [:]
    (steam.outdated, made.outdated, steam.updated) = ([], [], 4)
    show(.steam, "Updated", usual)
    let alert = NoticeBar.question(games: 3, apps: 2)
    alert.layout()
    alert.window.appearance = NSAppearance(named: .darkAqua)
    picture(of: alert.window, to: "\(folder)/Question.png")
default: exit(64)
}
