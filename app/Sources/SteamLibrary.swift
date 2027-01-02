import Foundation

struct SteamGame: Identifiable {
    enum State: Equatable {
        case ready(Treatment)
        case popSilicon(Treatment)
        case patched
        case exported
        case native
        case powerPC
        case otherVersion(String)
        case unsupported(String)

        var isApp: Bool {
            if case .unsupported = self { return false }
            return true
        }
    }

    let app: URL
    let title: String // as Steam or Finder shows it
    let name: String // the same in every language
    let names: [String] // that it can be found by
    let search: SearchText
    let state: State
    let startsFromSteam: Bool
    let origin: Origin
    /// What the disk said when it was found. The window asks for these at every step.
    private(set) var settings: Settings.Game? // those that it can have instead of the ones for all
    private(set) var realPath = ""
    private var savedOriginal = false, savedPopSilicon = false

    init(app: URL, title: String, name: String? = nil, names: [String] = [], state: State, startsFromSteam: Bool = true) {
        self.app = app
        self.title = title
        self.name = name ?? title
        self.names = names.isEmpty ? [title] : names
        search = SearchText(self.names)
        self.state = state
        self.startsFromSteam = startsFromSteam || state == .patched && !SteamStartFile.all(in: app.deletingLastPathComponent()).isEmpty
        let folder = app.pathExtension == "app" ? app.appendingPathComponent("Contents/SharedSupport") : app.deletingLastPathComponent()
        origin = state == .patched || state == .exported ? .of(folder.appendingPathComponent("32Silicon")) : .thisVersion
        realPath = Shell.realPath(app)
        if state == .patched { (savedOriginal, savedPopSilicon) = (hasBackup, hasPopSiliconCopy) }
        if state == .patched || state == .exported { settings = Settings.game(at: app, named: self.name) }
    }

    /// The app itself where the library has a link to it, which would be changed in its place.
    var place: URL {
        (try? FileManager.default.destinationOfSymbolicLink(atPath: app.path)) == nil ? app : app.resolvingSymlinksInPath()
    }

    /// What it is by now.
    func now() -> SteamGame { now(at: place) }

    func now(at app: URL) -> SteamGame {
        SteamGame(app: app, title: title, name: name, names: names, state: SteamLibrary.classify(app), startsFromSteam: startsFromSteam)
    }

    var id: String { app.path }
    var isExecutable: Bool { app.pathExtension != "app" }
    var backup: URL {
        if isExecutable { return StartScript.find(for: app, patched: true)?.original ?? SteamLibrary.guestImage(for: app) }
        return app.appendingPathExtension("bak")
    }
    var hasBackup: Bool { FileManager.default.fileExists(atPath: backup.path) }
    var popSiliconCopy: URL { app.appendingPathExtension("popsilicon") }
    var hasPopSiliconCopy: Bool { FileManager.default.fileExists(atPath: popSiliconCopy.path) }

    var canRestore: Bool { savedOriginal || savedPopSilicon }
    var canUpdate: Bool { if case .older = origin { return true } else { return false } }

    var canPatch: Bool {
        switch state {
        case .ready, .popSilicon: return true
        default: return false
        }
    }

    var status: String {
        switch state {
        case .ready(let treatment): return treatment.summary
        case .popSilicon: return "Installed with PopSilicon; can switch to 32Silicon"
        case .patched:
            if !startsFromSteam { return "Patched with \(maker). Steam has no Play button for this game on a Mac" }
            if savedPopSilicon { return "Patched with \(maker); the PopSilicon copy is kept beside it" }
            return savedOriginal ? "Patched with \(maker)" : "Patched with \(maker) (no original saved)"
        case .exported: return "Exported with \(maker)"
        case .native: return "Already runs on this Mac"
        case .powerPC: return "PowerPC only; not supported"
        case .otherVersion(let advice): return advice
        case .unsupported(let reason): return reason
        }
    }

    /// The processors that it was made for. An app for several is named after the one that counts here.
    var architecture: String? {
        switch state {
        case .ready(let treatment), .popSilicon(let treatment): return treatment.engine.architecture
        case .patched, .exported:
            if !isExecutable { return BundleInfo(app)?.engine.architecture }
            return MachOFile.inspect(backup)?.isLegacyIntel == false ? Engine.x86_64.architecture : Engine.i386.architecture
        default: return MachOFile.architecture(of: isExecutable ? app : BundleInfo(app)?.executableURL)
        }
    }
}

extension SteamGame {
    private var maker: String {
        switch origin {
        case .thisVersion: return "32Silicon"
        case .older(nil): return "an older version of 32Silicon"
        case .older(let version?): return version == Version.current ? "another build of 32Silicon \(version)" : "32Silicon \(version)"
        case .newer(let version): return "32Silicon \(version), which is newer than this one"
        }
    }
}

/// Steam starts most of Valve's games through a script beside the program. Patching the script leaves the program and
/// its libraries as Valve made them. Steam starts Left 4 Dead's program itself; its script has no quotes around `$@`.
struct StartScript {
    private static let start = #""${GAMEROOT}"/${GAMEEXE} "$@""#
    private static let ours = #""${GAMEROOT}"/32Silicon/32Silicon "# + start
    private static let theirs = ["${GAME_DEBUGGER} " + start, "${DEBUGGER} " + start]

    let url: URL
    let isPatched: Bool
    private let lines: [String]

    var support: URL { url.deletingLastPathComponent().appendingPathComponent("32Silicon") }
    var original: URL { support.appendingPathComponent(url.lastPathComponent) }
    var runtime: URL { support.appendingPathComponent("32Silicon") }

    var patchedText: Data {
        let text = lines.map { line -> String in
            guard StartScript.theirs.contains(line.trimmingCharacters(in: .whitespaces)) else { return line }
            return line.prefix { $0 == " " || $0 == "\t" } + StartScript.ours
        }
        return text.joined(separator: "\n").data(using: .isoLatin1)!
    }

    private init?(_ url: URL, starting program: String) {
        guard let data = try? Data(contentsOf: url), let text = String(data: data, encoding: .isoLatin1) else { return nil }
        lines = text.components(separatedBy: "\n")
        let trimmed = lines.map { $0.trimmingCharacters(in: .whitespaces) }
        guard trimmed.contains("GAMEEXE=" + program) else { return nil }
        let starts = trimmed.filter { StartScript.theirs.contains($0) || $0 == StartScript.ours }
        guard starts.count == 1 else { return nil }
        self.url = url
        isPatched = starts[0] == StartScript.ours
    }

    static func find(for program: URL, patched: Bool) -> StartScript? {
        let folder = program.deletingLastPathComponent()
        let names = (try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []
        return names.sorted().lazy.filter { $0.hasSuffix(".sh") }
            .compactMap { StartScript(folder.appendingPathComponent($0), starting: program.lastPathComponent) }
            .first { $0.isPatched == patched }
    }
}

enum SteamLibrary {
    /// Valve's games that Steam installs on a Mac but has no Play button for. The current Mac files of all four can't open
    /// a window on any Mac; an older build, which Steam offers as a beta, is complete.
    private static let olderBuilds = ["240": "previous_build", "300": "previous_build", "320": "steam_legacy", "360": "previous_build"]

    static var root: URL {
        if let override = ProcessInfo.processInfo.environment["S32_STEAM_ROOT"] {
            return URL(fileURLWithPath: override)
        }
        return FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Application Support/Steam")
    }

    static var isInstalled: Bool { FileManager.default.fileExists(atPath: root.appendingPathComponent("steamapps").path) }

    static func libraries() -> [URL] {
        var result = [root]
        let vdf = root.appendingPathComponent("steamapps/libraryfolders.vdf")
        if let text = try? String(contentsOf: vdf, encoding: .utf8) {
            for line in text.split(separator: "\n") {
                let fields = line.split(separator: "\"").map(String.init).filter { !$0.trimmingCharacters(in: .whitespaces).isEmpty }
                guard fields.count == 2, fields[0] == "path" || Int(fields[0]) != nil, fields[1].hasPrefix("/") else { continue }
                let url = URL(fileURLWithPath: fields[1].replacingOccurrences(of: "\\\\", with: "\\"))
                if !result.contains(where: { $0.standardizedFileURL == url.standardizedFileURL }) { result.append(url) }
            }
        }
        return result.filter { FileManager.default.fileExists(atPath: $0.appendingPathComponent("steamapps").path) }
    }

    /// Without `disks`, only the libraries on the startup disk: macOS may ask whether an app may look at another one.
    static func scan(disks: Bool = true) -> [SteamGame] {
        var games: [SteamGame] = []
        for library in libraries() where disks || !library.path.hasPrefix("/Volumes/") {
            let steamapps = library.appendingPathComponent("steamapps")
            var titles: [String: [Title]] = [:]
            var builds: [String: String] = [:]
            let common = steamapps.appendingPathComponent("common")
            let manifests = ((try? FileManager.default.contentsOfDirectory(atPath: steamapps.path)) ?? [])
                .filter { $0.hasPrefix("appmanifest_") && $0.hasSuffix(".acf") }
                .compactMap { try? String(contentsOf: steamapps.appendingPathComponent($0), encoding: .utf8) }
            let number = { (text: String) in value("appid", in: text).flatMap { UInt32($0) } }
            let names = SteamNames(of: Set(manifests.compactMap(number)))
            for text in manifests {
                guard let folder = value("installdir", in: text), let name = value("name", in: text) else { continue }
                titles[folder, default: []].append(Title(name: name, shown: number(text).flatMap(names.shown) ?? name,
                                                         others: [name] + (number(text).map(names.all) ?? [])))
                if let id = value("appid", in: text), let build = olderBuilds[id] { builds[folder] = build }
            }
            for folder in ((try? FileManager.default.contentsOfDirectory(atPath: common.path)) ?? []).sorted() {
                let directory = common.appendingPathComponent(folder)
                var found = apps(in: directory, depth: 0).map { (app: $0, state: classify($0)) }
                if !found.contains(where: { $0.state.isApp && !isHelper($0.app, in: directory) }) {
                    let programs = executables(in: directory).map { (app: $0, state: classify($0)) }
                    if !programs.isEmpty { found = programs }
                }
                if found.isEmpty, let starter = missingStarter(in: directory) { found = [(app: starter, state: classify(starter))] }
                let title = Title(of: folder, holding: titles[folder] ?? [])
                if let build = builds[folder], !FileManager.default.fileExists(atPath: directory.appendingPathComponent("hl2_osx").path) {
                    games.append(SteamGame(app: directory, title: title.shown, name: title.name, names: title.others, state: .otherVersion(
                        "Needs Valve's older Mac build: in Steam, open Properties > Betas, choose \(build), then rescan")))
                    continue
                }
                for (app, state) in found {
                    let part = found.count > 1 ? " — \(app.deletingPathExtension().lastPathComponent)" : ""
                    games.append(SteamGame(app: app, title: title.shown + part, name: title.name + part,
                                           names: title.others + (part.isEmpty ? [] : [title.shown + part]), state: state, startsFromSteam: builds[folder] == nil))
                }
            }
        }
        return games
    }

    /// The folder Steam installed the game in, and the library's `steamapps`.
    static func installation(of app: URL) -> (directory: URL, steamapps: URL)? {
        var directory = app.standardizedFileURL.deletingLastPathComponent()
        while directory.deletingLastPathComponent().lastPathComponent != "common" {
            guard directory.pathComponents.count > 2 else { return nil }
            directory = directory.deletingLastPathComponent()
        }
        let steamapps = directory.deletingLastPathComponent().deletingLastPathComponent()
        return steamapps.lastPathComponent == "steamapps" ? (directory, steamapps) : nil
    }

    static func language(of id: UInt32, in steamapps: URL) -> String? {
        (try? String(contentsOf: steamapps.appendingPathComponent("appmanifest_\(id).acf"), encoding: .utf8))
            .flatMap { value("language", in: $0) }
    }

    static func appIDs(installedIn folder: String, of steamapps: URL) -> [UInt32] {
        let names = (try? FileManager.default.contentsOfDirectory(atPath: steamapps.path)) ?? []
        return names.sorted().compactMap { name in
            guard name.hasPrefix("appmanifest_"), name.hasSuffix(".acf"),
                  let text = try? String(contentsOf: steamapps.appendingPathComponent(name), encoding: .utf8),
                  value("installdir", in: text) == folder else { return nil }
            return value("appid", in: text).flatMap { UInt32($0) }
        }
    }

    /// What Steam tells a game that it starts. A copy outside the library starts without Steam, and a game that doesn't know its
    /// number has Steam start the original instead.
    static func environment(of app: URL) -> [String: String]? {
        guard let (directory, steamapps) = installation(of: app) else { return nil }
        let ids = appIDs(installedIn: directory.lastPathComponent, of: steamapps)
        return ids.count == 1 ? environment(number: ids[0]) : nil
    }

    static func environment(number: UInt32) -> [String: String] {
        ["SteamAppId": String(number), "SteamGameId": String(number)]
    }

    private struct Title {
        let name: String, shown: String, others: [String]

        init(name: String, shown: String, others: [String]) {
            (self.name, self.shown, self.others) = (name, shown, others)
        }

        /// Half-Life, Half-Life 2 and the games made from them share a folder.
        init(of folder: String, holding games: [Title]) {
            let main = games.first { $0.name == folder } ?? games.min { $0.name < $1.name }
            let more = games.count < 2 ? "" : games.count == 2 ? " and 1 other game" : " and \(games.count - 1) other games"
            self.init(name: (main?.name ?? folder) + more, shown: (main?.shown ?? folder) + more, others: games.flatMap { $0.others })
        }
    }

    static func guestImage(for executable: URL) -> URL {
        executable.deletingLastPathComponent().appendingPathComponent("32Silicon").appendingPathComponent(executable.lastPathComponent)
    }

    static func classify(_ app: URL) -> SteamGame.State {
        var isDirectory: ObjCBool = false
        if FileManager.default.fileExists(atPath: app.path, isDirectory: &isDirectory), !isDirectory.boolValue {
            return classifyExecutable(app)
        }
        if missingStarter(in: app.deletingLastPathComponent()) == app { return .ready(.noStarter) }
        guard let info = BundleInfo(app) else { return .unsupported("Not an app bundle") }
        if info.guestImage != nil || info.plist["S32GuestImages"] != nil { return .patched }
        if info.guestApp != nil { return .exported }
        let backup = app.appendingPathExtension("bak")
        if FileManager.default.fileExists(atPath: backup.path), popSiliconImage(in: app) != nil,
           case .ready(let treatment) = Guest.verdict(for: backup) {
            return .popSilicon(treatment)
        }
        switch Guest.verdict(for: app) {
        case .ready(let treatment): return .ready(treatment)
        case .native: return .native
        case .powerPC: return .powerPC
        case .unreadable(let reason): return .unsupported(reason)
        }
    }

    static func classifyExecutable(_ executable: URL) -> SteamGame.State {
        guard let machO = MachOFile.inspect(executable) else { return .unsupported("Not a Mac program") }
        let saved = FileManager.default.fileExists(atPath: guestImage(for: executable).path)
        if machO.runsNatively { return saved ? .patched : .native }
        if machO.isPowerPCOnly { return .powerPC }
        guard machO.isLegacyIntel || Engine.x86_64.runs(machO) else { return .unsupported(Guest.otherCode(machO)) }
        if let script = StartScript.find(for: executable, patched: true),
           FileManager.default.isExecutableFile(atPath: script.runtime.path) { return .patched }
        if !machO.isLegacyIntel { return .ready(.intel64) }
        if machO.hasValveDRM { return .unsupported("Uses Steam's DRM outside an app bundle, which 32Silicon can't patch yet") }
        return .ready(machO.hasSteamStub ? .steamStub : .plain)
    }

    private static func executables(in directory: URL) -> [URL] {
        guard let names = try? FileManager.default.contentsOfDirectory(atPath: directory.path) else { return [] }
        return names.sorted().filter { !$0.hasPrefix(".") }.map { directory.appendingPathComponent($0) }.filter { url in
            var isDirectory: ObjCBool = false
            guard FileManager.default.fileExists(atPath: url.path, isDirectory: &isDirectory), !isDirectory.boolValue,
                  FileManager.default.isExecutableFile(atPath: url.path), let machO = MachOFile.inspect(url) else { return false }
            if machO.isLegacyIntel { return machO.isProgram }
            if Engine.x86_64.runs(machO) { return [true, false].contains { StartScript.find(for: url, patched: $0) != nil } }
            return machO.runsNatively && MachOFile.inspect(guestImage(for: url))?.isProgram == true
        }
    }

    /// Valve's Mac files of Team Fortress 2 have the game's libraries but not hl2_osx, which Steam's Play button starts.
    private static func missingStarter(in directory: URL) -> URL? {
        let starter = directory.appendingPathComponent("hl2_osx")
        guard !FileManager.default.fileExists(atPath: starter.path),
              MachOFile.inspect(directory.appendingPathComponent("bin/launcher.dylib"))?.isLegacyIntel == true else { return nil }
        return starter
    }

    static func popSiliconImage(in app: URL) -> URL? {
        let shared = app.appendingPathComponent("Contents/SharedSupport")
        let names = (try? FileManager.default.contentsOfDirectory(atPath: shared.path)) ?? []
        guard let name = names.first(where: { $0.hasSuffix(".image") }) else { return nil }
        return shared.appendingPathComponent(name)
    }

    static func apps(in directory: URL, depth: Int) -> [URL] {
        guard depth < 2, let names = try? FileManager.default.contentsOfDirectory(atPath: directory.path) else { return [] }
        var found: [URL] = []
        for name in names.sorted() where !name.hasPrefix(".") {
            let url = directory.appendingPathComponent(name)
            if name.hasSuffix(".app") {
                found.append(url)
            } else if !name.hasSuffix(".bak") && !name.hasSuffix(".popsilicon") {
                var isDirectory: ObjCBool = false
                if FileManager.default.fileExists(atPath: url.path, isDirectory: &isDirectory), isDirectory.boolValue {
                    found += apps(in: url, depth: depth + 1)
                }
            }
        }
        return found
    }

    /// Left 4 Dead has an app for its add-ons in bin, beside the libraries.
    private static func isHelper(_ app: URL, in directory: URL) -> Bool {
        app.deletingLastPathComponent().standardizedFileURL.path == directory.appendingPathComponent("bin").standardizedFileURL.path
    }

    private static func value(_ key: String, in text: String) -> String? {
        for line in text.split(separator: "\n") {
            let fields = line.split(separator: "\"").map(String.init).filter { !$0.trimmingCharacters(in: .whitespaces).isEmpty }
            if fields.count == 2, fields[0] == key { return fields[1] }
        }
        return nil
    }
}

enum SteamPatcher {
    static func ensureNotRunning(_ game: SteamGame) throws {
        let path = Shell.realPath(game.app)
        let places = game.isExecutable ? [Shell.realPath(game.app.deletingLastPathComponent()) + "/32Silicon/"] : [path + "/"]
        if Shell.runningPrograms().contains(where: { program in program == path || places.contains(where: program.hasPrefix) }) {
            throw ToolError("Quit \(game.title) first.")
        }
    }

    /// Returns what the game has to do without.
    static func patch(_ game: SteamGame, progress: (String) -> Void) throws -> String? {
        try Runtime.check()
        let work = try WorkFolder(beside: game.place)
        defer { work.remove() }
        let game = game.now()
        try ensureNotRunning(game)
        if game.isExecutable {
            guard case .ready = game.state else { throw ToolError("\(game.title) can't be patched: \(game.status).") }
            let remark = try SteamMissingFiles.add(to: game, progress: progress)
            try patchExecutable(game, progress: progress)
            try? SteamStartFile.add(for: game.app)
            return remark
        }
        let fileManager = FileManager.default
        let app = game.app
        let source: URL
        switch game.state {
        case .ready:
            guard !game.hasBackup else {
                throw ToolError("\(game.backup.lastPathComponent) already exists. Move it away before patching.")
            }
            source = app
        case .popSilicon:
            guard !game.hasPopSiliconCopy else {
                throw ToolError("\(game.popSiliconCopy.lastPathComponent) already exists. Move it away before patching.")
            }
            source = game.backup
        default:
            throw ToolError("\(game.title) can't be patched.")
        }
        let remark = try SteamMissingFiles.add(to: game, progress: progress)

        let staging = work.item(app.lastPathComponent)
        progress("Copying the game…")
        try Shell.copy(source, to: staging)
        try Guest.mergeMacProtectInner(in: staging)
        try prepare(staging, progress: progress)

        progress("Installing…")
        if case .ready = game.state {
            try fileManager.moveItem(at: app, to: game.backup)
            do {
                try fileManager.moveItem(at: staging, to: app)
            } catch {
                try? fileManager.moveItem(at: game.backup, to: app)
                throw error
            }
        } else {
            try fileManager.moveItem(at: app, to: game.popSiliconCopy)
            do {
                try fileManager.moveItem(at: staging, to: app)
            } catch {
                try? fileManager.moveItem(at: game.popSiliconCopy, to: app)
                throw error
            }
            if let identifier = BundleInfo(source)?.identifier {
                progress("Carrying over settings…")
                do {
                    try Settings.carryOverFromPopSilicon(to: identifier)
                } catch {
                    progress("Settings were not carried over: \(error.localizedDescription)")
                }
            }
        }
        do {
            try SteamLaunchSettings.addMissingFolders(for: app)
        } catch {
            progress("Could not add the folder Steam starts the game in: \(error.localizedDescription)")
        }
        return remark
    }

    /// Turns a copy of an original app into its patched version. A MacProtect app's inner app is merged before.
    static func prepare(_ app: URL, environment: Any? = nil, progress: (String) -> Void) throws {
        let verdict = Guest.verdict(for: app)
        guard case .ready(let treatment) = verdict, let info = BundleInfo(app), let executableName = info.executableName else {
            throw ToolError("\(app.lastPathComponent) can't be patched. \(verdict.text)")
        }
        let contents = app.appendingPathComponent("Contents"), engine = treatment.engine, owner = ProgramOwner(app, identifier: info.identifier)
        try Runtime.check(engine)
        if !treatment.isScript { try Guest.keepSignedFiles(of: app, in: contents) }
        var plist = info.plist
        if plist["CFBundleExecutable"] == nil {
            plist["CFBundleExecutable"] = executableName
            try BundleInfo.write(plist, to: app)
        }
        try Guest.wrapPrograms(in: app, of: owner, with: engine, progress: progress)
        try Guest.wrapHelpers(in: app, of: owner, with: engine, progress: progress)
        plist = BundleInfo(app)?.plist ?? plist
        if !treatment.isScript {
            let image = contents.appendingPathComponent("SharedSupport/32Silicon/\(executableName)")
            try Guest.writeImage(from: app, treatment: treatment, to: image, progress: progress)

            progress("Adding the 32Silicon runtime…")
            try Runtime.install(engine, into: contents, executableName: executableName, for: image, of: owner)
            plist["S32GuestImage"] = "SharedSupport/32Silicon/\(executableName)"
        }
        plist["S32Treatment"] = treatment.key
        if let environment = environment { plist["S32Environment"] = environment }
        BundleInfo.allowOnThisMac(&plist, with: engine)
        try BundleInfo.write(plist, to: app)
        progress("Signing…")
        try Shell.sign(app)
    }

    static func patchExecutable(_ game: SteamGame, in folder: URL? = nil, progress: (String) -> Void) throws {
        let fileManager = FileManager.default
        let executable = game.app
        let addsStarter = game.state == .ready(.noStarter), engine = game.state == .ready(.intel64) ? Engine.x86_64 : .i386
        let image = game.backup
        let support = image.deletingLastPathComponent()
        try Runtime.check(engine)
        let script = addsStarter ? nil : StartScript.find(for: executable, patched: false)
        try refuseMix(in: support, with: engine, besides: [image] + (script.map { [$0.original, $0.runtime] } ?? []))
        if fileManager.fileExists(atPath: image.path) { try fileManager.removeItem(at: image) }
        try putBackLibraries(from: support)
        progress("Adding the 32Silicon runtime…")
        let libraries = support.appendingPathComponent("Runtime")
        try Runtime.installLibraries(engine, beside: support)
        let staging = executable.deletingLastPathComponent().appendingPathComponent(".\(executable.lastPathComponent).32silicon-staging")
        if fileManager.fileExists(atPath: staging.path) { try fileManager.removeItem(at: staging) }
        defer { try? fileManager.removeItem(at: staging) }
        let owner = ProgramOwner(executable.deletingLastPathComponent(), named: folder?.lastPathComponent)
        try Runtime.place(engine, at: staging, for: addsStarter ? Runtime.sourceStarter : executable, of: owner)
        progress("Signing…")
        Shell.run("/usr/bin/xattr", ["-c", staging.path])
        Shell.run("/usr/bin/xattr", ["-cr", libraries.path])
        let identifier = script == nil ? executable.lastPathComponent : "32Silicon"
        let signed = Shell.run("/usr/bin/codesign", ["--force", "--sign", "-", "--identifier", identifier, staging.path])
        guard signed.succeeded else { throw ToolError("Could not sign the runtime: \(signed.output)") }
        progress("Installing…")
        if let script = script {
            try install(staging, startedBy: script)
            return
        }
        if addsStarter {
            try fileManager.copyItem(at: Runtime.sourceStarter, to: image)
        } else {
            try fileManager.moveItem(at: executable, to: image)
        }
        do {
            try fileManager.moveItem(at: staging, to: executable)
        } catch {
            if addsStarter { try? fileManager.removeItem(at: image) } else { try? fileManager.moveItem(at: image, to: executable) }
            throw error
        }
    }

    /// Programs beside each other share the folder with the runtime's libraries.
    private static func refuseMix(in support: URL, with engine: Engine, besides replaced: [URL]) throws {
        let fileManager = FileManager.default, names = Set((try? fileManager.contentsOfDirectory(atPath: support.path)) ?? [])
        guard names.contains("Runtime"), !names.subtracting(replaced.map { $0.lastPathComponent } + ["Runtime"]).isEmpty,
              fileManager.fileExists(atPath: support.appendingPathComponent("Runtime/libx64system.dylib").path) != (engine == .x86_64) else { return }
        throw ToolError("Another program in this folder is patched and has another kind of code. 32Silicon can patch only one kind in a folder.")
    }

    private static func install(_ runtime: URL, startedBy script: StartScript) throws {
        let fileManager = FileManager.default
        let mode = try fileManager.attributesOfItem(atPath: script.url.path)[.posixPermissions]
        for old in [script.runtime, script.original] where fileManager.fileExists(atPath: old.path) {
            try fileManager.removeItem(at: old)
        }
        try fileManager.moveItem(at: runtime, to: script.runtime)
        try fileManager.copyItem(at: script.url, to: script.original)
        try script.patchedText.write(to: script.url, options: .atomic)
        if let mode = mode { try fileManager.setAttributes([.posixPermissions: mode], ofItemAtPath: script.url.path) }
    }

    /// Version 0.1.1 and older also offered a game's libraries for patching, which left the game unable to load them.
    static func putBackLibraries(from support: URL) throws {
        let fileManager = FileManager.default
        for name in (try? fileManager.contentsOfDirectory(atPath: support.path)) ?? [] where name != "Runtime" {
            let original = support.appendingPathComponent(name)
            let place = support.deletingLastPathComponent().appendingPathComponent(name)
            guard let library = MachOFile.inspect(original), !library.isProgram else { continue }
            if let now = MachOFile.inspect(place), !now.runsNatively || !now.isProgram {
                try fileManager.removeItem(at: original)
                continue
            }
            if fileManager.fileExists(atPath: place.path) { try fileManager.removeItem(at: place) }
            try fileManager.moveItem(at: original, to: place)
        }
    }

    private static func removeSupport(_ support: URL) {
        let left = ((try? FileManager.default.contentsOfDirectory(atPath: support.path)) ?? []).filter { $0 != "Runtime" && $0 != ".DS_Store" }
        if left.isEmpty { try? FileManager.default.removeItem(at: support) }
    }

    /// Returns where in the Trash the patched app is.
    @discardableResult
    static func restore(_ game: SteamGame, progress: (String) -> Void) throws -> URL? {
        let work = try WorkFolder(beside: game.place)
        defer { work.remove() }
        let game = game.now()
        try ensureNotRunning(game)
        if game.isExecutable {
            let fileManager = FileManager.default
            guard fileManager.fileExists(atPath: game.backup.path) else {
                throw ToolError("There's no saved original of \(game.title) to put back.")
            }
            let support = game.backup.deletingLastPathComponent()
            if let script = StartScript.find(for: game.app, patched: true) {
                _ = try fileManager.replaceItemAt(script.url, withItemAt: script.original)
                try? fileManager.removeItem(at: script.runtime)
                for file in SteamStartFile.all(in: game.app.deletingLastPathComponent()) { try? fileManager.removeItem(at: file) }
                removeSupport(support)
                return nil
            }
            try fileManager.removeItem(at: game.app)
            if fileManager.contentsEqual(atPath: game.backup.path, andPath: support.appendingPathComponent("Runtime/source-start").path) {
                try fileManager.removeItem(at: game.backup)
            } else {
                try fileManager.moveItem(at: game.backup, to: game.app)
            }
            try putBackLibraries(from: support)
            removeSupport(support)
            return nil
        }
        let fileManager = FileManager.default
        let original = game.hasPopSiliconCopy ? game.popSiliconCopy : game.backup
        guard fileManager.fileExists(atPath: original.path) else {
            throw ToolError("There's no saved original of \(game.title) to put back.")
        }
        progress("Keeping what the game saved…")
        try AddedFiles(in: game.app, madeFrom: game.hasBackup ? game.backup : original)
            .copy(to: original, keepingPrograms: game.hasPopSiliconCopy)
        let trashed = try Shell.trash(game.app)
        do {
            try fileManager.moveItem(at: original, to: game.app)
        } catch {
            if let patched = trashed { try? fileManager.moveItem(at: patched, to: game.app) }
            throw error
        }
        return trashed
    }
}
