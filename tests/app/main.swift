// Stands in for the app's start in tests/app_checks.py.
import AppKit
import SwiftUI

let arguments = Array(CommandLine.arguments.dropFirst())

func wait(for seconds: TimeInterval, until done: () -> Bool = { false }) {
    let end = Date().addingTimeInterval(seconds)
    while Date() < end, !done() { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
}

func first<T: NSView>(_ kind: T.Type, in view: NSView) -> T? { view as? T ?? view.subviews.lazy.compactMap { first(kind, in: $0) }.first }

/// The window is never shown: its views are drawn into a picture.
func draw<Content: View>(_ view: Content, tab: String, dark: Bool, size inside: NSSize = NSSize(width: 700, height: 580), to path: String) {
    let window = NSWindow(contentRect: NSRect(origin: .zero, size: inside), styleMask: [.titled, .resizable], backing: .buffered, defer: true)
    window.isReleasedWhenClosed = false
    window.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
    let host = NSHostingView(rootView: view)
    window.contentView = host
    window.setContentSize(inside)
    wait(for: 0.5)
    // newer systems have the tabs in the title bar
    let frame = host.superview!
    if let bar = first(NSTabView.self, in: frame), let item = bar.tabViewItems.first(where: { $0.label == tab }) {
        bar.selectTabViewItem(item)
    } else if let bar = first(NSSegmentedControl.self, in: frame), let index = (0..<bar.segmentCount).first(where: { bar.label(forSegment: $0) == tab }) {
        bar.selectedSegment = index
        bar.sendAction(bar.action, to: bar.target)
    } else {
        fatalError("there is no tab \(tab)")
    }
    wait(for: 1)
    let size = frame.bounds.size
    let picture = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(size.width) * 2, pixelsHigh: Int(size.height) * 2, bitsPerSample: 8,
                                   samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    picture.size = size
    window.appearance!.performAsCurrentDrawingAppearance {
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
    let model = ReleaseModel()
    var finished = false
    model.look(at: URL(string: arguments[1])!, for: Version(arguments[2]), now: Date(timeIntervalSince1970: Double(arguments[3])!)) { finished = true }
    wait(for: 40) { finished }
    print(finished ? model.newer?.description ?? "none" : "no end")
case "want":
    let settings = SettingsModel()
    settings.releases.wrappedValue = arguments[1] == "on"
    settings.binding(\.sharp).wrappedValue = true
    print(SettingsModel().looksForReleases, SettingsModel().games.sharp)
case "update all":
    let steam = SteamModel(), made = SteamModel(scan: MadeApps.scan)
    steam.lookForOutdated { SteamLibrary.scan() }
    made.rescan()
    wait(for: 20) { !steam.outdated.isEmpty && !made.outdated.isEmpty }
    print(NoticeBar.count(games: steam.outdated.count, apps: made.outdated.count))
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
    let apps = AppsModel(), made = SteamModel(scan: MadeApps.scan)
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
    let apps = AppsModel(), steam = SteamModel(), made = SteamModel(scan: MadeApps.scan), settings = SettingsModel(), releases = ReleaseModel()
    let root = RootView(apps: apps, steam: steam, installers: InstallersModel(), settings: settings, made: made, releases: releases)
    steam.rescan()
    made.rescan()
    wait(for: 20) { !steam.outdated.isEmpty && !made.outdated.isEmpty }
    var looked = false
    releases.look(at: URL(string: arguments[2])!) { looked = true }
    wait(for: 20) { looked }
    let titles = ["Apps", "Steam Games", "Installers", "Settings"]
    for dark in [false, true] {
        let name = { (part: String) in "\(folder)/\(part) \(dark ? "dark" : "light").png" }
        for title in titles { draw(root, tab: title, dark: dark, to: name(title)) }
        apps.load(made.outdated[0].app)
        draw(root, tab: "Apps", dark: dark, to: name("Apps, one dropped"))
        apps.clear()
        if arguments.count > 3 {
            apps.load(URL(fileURLWithPath: arguments[3]))
            wait(for: 30) { !apps.checkingImports }
            draw(root, tab: "Apps", dark: dark, to: name("Apps, a 64-bit one"))
            apps.clear()
        }
        let first = steam.outdated[0]
        steam.round = SteamModel.Round(done: 1, total: 4, title: first.title)
        steam.busy = first.id
        steam.notes[first.id] = "Adding the 32Silicon runtime…"
        draw(root, tab: "Steam Games", dark: dark, to: name("Updating"))
        steam.round = nil
        steam.busy = nil
        steam.notes = [:]
        steam.failures[first.id] = "Quit \(first.title) first."
        draw(root, tab: "Steam Games", dark: dark, to: name("Not updated"))
        for title in titles where !dark { draw(root, tab: title, dark: dark, size: NSSize(width: 640, height: 520), to: name("Smallest, \(title)")) }
        steam.failures = [:]
        let (games, others) = (steam.outdated, made.outdated)
        (steam.outdated, made.outdated, steam.updated) = ([], [], 4)
        draw(root, tab: "Steam Games", dark: dark, to: name("Updated"))
        (steam.outdated, made.outdated, steam.updated) = (games, others, 0)
    }
default: exit(64)
}
