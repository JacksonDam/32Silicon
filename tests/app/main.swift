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

func item(_ name: String, onChip: Bool) -> ShelfItem {
    ShelfItem(id: name, title: name, status: "", app: URL(fileURLWithPath: "/nowhere/\(name).app"), onChip: onChip, names: SearchText([name]))
}

/// The carousel without a window, one step after the other. A box's place is measured in places away from the middle.
final class Flight {
    struct Box { var away: CGFloat, out: CGFloat, x: CGFloat, y: CGFloat, z: CGFloat, opacity: Float, turn: CATransform3D }
    private typealias Pace = (away: CGFloat, out: CGFloat)
    let stage = FlowStage(frame: NSRect(x: 0, y: 0, width: 900, height: 480))
    private(set) var middle: String?, last: [ObjectIdentifier: Box] = [:]
    private var pace: [ObjectIdentifier: Pace] = [:]
    private(set) var step: CGFloat = 0, push: CGFloat = 0, lift: CGFloat = 0, blink: Float = 0, popped = 0, layers = 0

    init(_ items: [ShelfItem], query: String = "", first: String? = nil) {
        stage.chosen = { [unowned self] in self.middle = $0 }
        stage.first = first
        stage.search.look(for: query)
        stage.search.stage = stage
        stage.show(items)
        stage.layout()
    }

    private func part<Part>(_ name: String) -> Part { Mirror(reflecting: stage).children.first { $0.label == name }!.value as! Part }
    var names: [String] { stage.items.map { $0.id } }
    /// From left to right
    var boxes: [Box] { last.values.sorted { ($0.x, $0.z) < ($1.x, $1.z) } }

    private func isSeen(_ box: Box) -> Bool {
        let x = 450 + (box.x - 450) / (1 - box.z / 1250)
        return box.opacity > 0.06 && x > -90 && x < 990
    }

    func run(_ steps: Int) {
        for _ in 0..<steps {
            stage.advance(by: 1 / 144)
            let position: CGFloat = part("position"), all = Array((part("boxes") as [String: GameBox]).values) + (part("leaving") as [GameBox])
            layers = (part("space") as CALayer).sublayers?.count ?? 0
            var now: [ObjectIdentifier: Box] = [:], paces: [ObjectIdentifier: Pace] = [:]
            for box in all {
                let id = ObjectIdentifier(box), layer = box.layer
                let new = Box(away: box.place - position + box.offset, out: box.out, x: layer.position.x, y: layer.position.y, z: layer.zPosition,
                              opacity: layer.isHidden ? 0 : layer.opacity, turn: layer.transform)
                now[id] = new
                guard let old = last[id] else {
                    if !last.isEmpty, isSeen(new) { popped += 1 }
                    continue
                }
                guard isSeen(old) || isSeen(new) else { continue }
                let way = (away: new.away - old.away, out: new.out - old.out)
                step = max(step, abs(way.away), abs(way.out))
                if let pace = pace[id] { (push, lift) = (max(push, abs(way.away - pace.away)), max(lift, abs(way.out - pace.out))) }
                blink = max(blink, abs(new.opacity - old.opacity))
                paces[id] = way
            }
            popped += last.filter { now[$0.key] == nil && isSeen($0.value) }.count
            (last, pace) = (now, paces)
        }
    }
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
            let others = Set(game.names).subtracting([game.title, game.name]).sorted().joined(separator: ", ")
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
case "search":
    for part in stride(from: 1, to: arguments.count - 1, by: 2) {
        print(SearchQuery(arguments[part]).finds(SearchText(arguments[part + 1].components(separatedBy: "|"))) ? "yes" : "no")
    }
case "found":
    setenv("S32_STEAM_ROOT", arguments[1], 1)
    let steam = SteamModel()
    steam.games = SteamLibrary.scan()
    for query in arguments[2...] {
        let search = ShelfSearch("games")
        search.look(for: query)
        print(search.filter(steam.byTitle) { $0.search }.map { $0.title }.joined(separator: " | "), "| to patch:", steam.toPatch(search.query).count)
    }
case "field":
    FlowStage.wantsCalm = { arguments[1] == "calm" }
    var said: [String] = []
    ShelfSearch.announce = { said.append($0) }
    let flight = Flight(arguments[2...].map { item($0, onChip: false) })
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 900, height: 600), styleMask: [.titled], backing: .buffered, defer: true)
    let search = flight.stage.search, field = SearchField(search), view = NSView(), editor = NSTextView()
    window.isReleasedWhenClosed = false
    window.contentView = view
    for part in [flight.stage, field] { view.addSubview(part) }
    field.frame = NSRect(x: 700, y: 560, width: 160, height: 24)
    let report = { (what: String) in
        flight.run(400)
        let first = window.firstResponder
        let place = first === flight.stage ? "carousel" : (first as? NSTextView)?.delegate === field ? "field" : "nowhere"
        print("\(what): \(flight.names.count) left, \(flight.middle ?? "nothing") in the middle, “\(field.stringValue)” in the field, keys go to the \(place)")
    }
    let type = { (text: String) in
        field.stringValue = text
        field.typed()
        report("typed \(text)")
    }
    let strike = { (code: UInt16) in
        flight.stage.keyDown(with: NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [], timestamp: 0, windowNumber: 0, context: nil,
                                                    characters: "", charactersIgnoringModifiers: "", isARepeat: false, keyCode: code)!)
    }
    let press = { (key: Selector) in _ = field.control(field, textView: editor, doCommandBy: key) }
    print(field.accessibilityLabel() ?? "-", field.placeholderString ?? "-", SearchField.shown === field)
    flight.stage.go(to: "Half-Light")
    report("at first")
    field.begin()
    for text in ["h", "ha", "harbor", "harbor x", "", "half", "light"] { type(text) }
    wait(for: 1)
    press(#selector(NSResponder.insertNewline(_:)))
    report("Return")
    for _ in 0..<2 { strike(124) }
    report("Right, twice")
    field.begin()
    press(#selector(NSResponder.cancelOperation(_:)))
    report("Esc")
    press(#selector(NSResponder.cancelOperation(_:)))
    report("Esc again")
    field.begin()
    for text in ["k", "か"] { // as an input method puts them in before the word is done
        (field.currentEditor() as! NSTextView).setMarkedText(text, selectedRange: NSRange(location: 1, length: 0), replacementRange: NSRange(location: NSNotFound, length: 0))
        field.typed()
        report("composing \(text)")
    }
    (field.currentEditor() as! NSTextView).unmarkText()
    press(#selector(NSResponder.cancelOperation(_:)))
    press(#selector(NSResponder.cancelOperation(_:)))
    for text in ["copper", "nothing like this"] {
        type(text)
        wait(for: 1)
    }
    strike(53)
    report("Esc in the carousel")
    wait(for: 1)
    said.forEach { print("said:", $0) }
case "flights":
    let words = ["amber", "brick", "castle", "dragon", "echo", "frost", "garden", "harbor"]
    let items = (0..<64).map { number -> ShelfItem in
        let name = "\(words[number / 8]) \(words[number % 8])"
        return item(name, onChip: number % 3 == 0)
    }
    let queries = ["a", "am", "amber", "br", "brick", "brick c", "castle", "cas", "", "", "e", "ec", "echo", "zz", "harbor harbor", "harbor", "r", "g d", "dragon"]
    FlowStage.wantsCalm = { arguments[1] == "calm" }
    var seed: UInt64 = 7
    func any(_ count: Int) -> Int {
        seed = seed &* 6364136223846793005 &+ 1442695040888963407
        return Int(seed >> 33) % count
    }
    let flight = Flight(items, first: items[30].id)
    flight.run(300)
    var wrong = 0
    for round in 1...200 {
        let query = queries[any(queries.count)]
        flight.stage.search.look(for: query)
        flight.run(1 + any(60))
        if arguments[1] != "calm", any(4) == 0, let middle = flight.middle, let place = flight.names.firstIndex(of: middle) {
            flight.stage.go(to: flight.names[max(0, min(flight.names.count - 1, place + any(17) - 8))])
            flight.run(any(40))
        }
        guard round % 10 == 0 else { continue }
        flight.run(500)
        let still = Flight(items, query: query, first: flight.middle)
        still.run(500)
        let isSame = flight.boxes.count == still.boxes.count && flight.layers == still.layers && flight.middle == still.middle
            && zip(flight.boxes, still.boxes).allSatisfy { a, b in
                max(abs(a.x - b.x), abs(a.y - b.y), abs(a.z - b.z)) < 0.6 && a.opacity == b.opacity && abs(a.turn.m11 - b.turn.m11) < 0.01
            }
        if !isSame { wrong += 1 }
    }
    print("step \(flight.step) push \(flight.push) lift \(flight.lift) blink \(flight.blink) popped \(flight.popped) wrong \(wrong)")
case "show":
    let apps = AppsModel()
    for app in arguments.dropFirst() {
        apps.load(URL(fileURLWithPath: app))
        wait(for: 30) { !apps.checkingImports }
        print(apps.canExport, apps.settings?.name ?? "no settings", apps.verdictText, apps.imports?.lines.first ?? "not checked", "for", apps.architecture ?? "-")
    }
case "games":
    let steam = SteamModel()
    steam.rescan()
    wait(for: 20) { !steam.games.isEmpty && !steam.scanning }
    for game in steam.games.sorted(by: { $0.title < $1.title }) { print(game.title, game.canPatch, game.status) }
    steam.patchAll(SearchQuery(arguments.dropFirst().first ?? ""))
    wait(for: 60) { steam.busy == nil && !steam.scanning }
    for game in steam.games.sorted(by: { $0.title < $1.title }) { print(game.title, game.status, "for", game.architecture ?? "-") }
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
    for (name, text) in [("found", steam.byTitle[0].title), ("nothing found", "no such game")] {
        for search in [steam.shelf.search, apps.shelf.search] { search.look(for: text) }
        show(.steam, "Smallest, Steam Games, \(name)", smallest)
        show(.apps, "Smallest, Apps, \(name)", smallest)
    }
    for search in [steam.shelf.search, apps.shelf.search] { search.clear() }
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
