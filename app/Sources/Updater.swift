import CoreServices
import Foundation

/// Gives what an older version of 32Silicon patched or exported the runtime of this one, and everything else that patching or
/// exporting it afresh would. The new one is made beside the old one, which stays as it is until they change places.
enum Updater {
    struct Outcome {
        var trashed: URL?
        var remark: String?
    }

    static func update(_ game: SteamGame, progress: (String) -> Void) throws -> Outcome {
        try Runtime.check()
        var outcome = Outcome()
        guard try isOlder(game.now()) else { return outcome }
        let work = try WorkFolder(beside: game.place)
        defer { work.remove() }
        let game = game.now()
        guard try isOlder(game) else { return outcome }
        try SteamPatcher.ensureNotRunning(game)
        if game.isExecutable {
            outcome.remark = addMissingFiles(to: game, progress: progress)
            try updateExecutable(game, in: work, progress: progress)
            try? SteamStartFile.add(for: game.app)
            return outcome
        }
        let fresh = work.item(game.app.lastPathComponent)
        let environment = BundleInfo(game.app)?.plist["S32Environment"]
        if game.state == .exported {
            try export(game, to: fresh, in: work, environment: environment, progress: progress)
        } else {
            outcome.remark = addMissingFiles(to: game, progress: progress)
            try patch(game, to: fresh, environment: environment, progress: progress)
        }
        progress("Installing…")
        try SteamPatcher.ensureNotRunning(game)
        try Shell.exchange(fresh, game.app)
        do {
            outcome.trashed = try Shell.trash(fresh)
        } catch {
            try Shell.exchange(fresh, game.app)
            throw ToolError("Nothing was changed, because the app that the new one replaces can't go to the Trash: \(error.localizedDescription)")
        }
        if game.state == .exported {
            LSRegisterURL(game.app as CFURL, true)
        } else {
            try? SteamLaunchSettings.addMissingFolders(for: game.app)
        }
        return outcome
    }

    private static func addMissingFiles(to game: SteamGame, progress: (String) -> Void) -> String? {
        do {
            return try SteamMissingFiles.add(to: game, progress: progress)
        } catch {
            return error.localizedDescription
        }
    }

    private static func isOlder(_ game: SteamGame) throws -> Bool {
        if case .newer(let version) = game.origin {
            throw ToolError("\(game.title) was made with 32Silicon \(version). Get that version to change it.")
        }
        return game.canUpdate
    }

    private static func patch(_ game: SteamGame, to fresh: URL, environment: Any?, progress: (String) -> Void) throws {
        progress("Copying the game…")
        if game.hasBackup {
            try Shell.copy(game.backup, to: fresh)
            if case .ready = Guest.verdict(for: fresh) {
                progress("Keeping what the game saved…")
                try Guest.mergeMacProtectInner(in: fresh)
                try AddedFiles(in: game.app, madeFrom: game.backup).copy(to: fresh, failing: "Nothing was changed")
                return try SteamPatcher.prepare(fresh, environment: environment, progress: progress)
            }
            try FileManager.default.removeItem(at: fresh)
        }
        try Shell.copy(game.app, to: fresh)
        try Guest.unwrap(fresh)
        try SteamPatcher.prepare(fresh, environment: environment, progress: progress)
    }

    private static func export(_ game: SteamGame, to fresh: URL, in work: WorkFolder, environment: Any?, progress: (String) -> Void) throws {
        let folder = "SharedSupport/32Silicon/Guest/"
        guard let info = BundleInfo(game.app), let launcher = info.executableName, let guest = info.guestApp,
              guest.hasPrefix(folder), case let name = String(guest.dropFirst(folder.count)), !name.contains("/") else {
            throw ToolError("\(game.title) can't be read.")
        }
        var environment = environment
        let note = game.app.appendingPathComponent("Contents/MacOS/steam_appid.txt")
        if environment == nil, let text = try? String(contentsOf: note, encoding: .utf8),
           let number = UInt32(text.trimmingCharacters(in: .whitespacesAndNewlines)) {
            environment = SteamLibrary.environment(number: number)
        }
        progress("Copying \(game.title)…")
        let original = work.item("Original")
        try Shell.copy(game.app.appendingPathComponent("Contents/" + folder), to: original)
        let main = original.appendingPathComponent(name)
        try Guest.unwrap(main)
        let beside = try FileManager.default.contentsOfDirectory(atPath: original.path).filter { $0 != name }.sorted()
        try Exporter.build(GuestPackage(main: main), at: fresh, named: launcher, companions: beside, isMerged: true,
                           environment: environment, progress: progress)
    }

    /// Restores and patches copies of the program and of what lies beside it, then lets those that differ change places.
    private static func updateExecutable(_ game: SteamGame, in work: WorkFolder, progress: (String) -> Void) throws {
        let fileManager = FileManager.default
        let folder = game.app.deletingLastPathComponent()
        let support = folder.appendingPathComponent("32Silicon")
        let names = { (directory: URL) in (try? fileManager.contentsOfDirectory(atPath: directory.path)) ?? [] }
        let exists = { (item: URL) in fileManager.fileExists(atPath: item.path) }
        let touched = Set([game.app.lastPathComponent, "32Silicon"] + names(support) + names(folder).filter { $0.hasSuffix(".sh") })
            .subtracting(["Runtime", ".DS_Store"])
        for name in touched where exists(folder.appendingPathComponent(name)) {
            try Shell.copy(folder.appendingPathComponent(name), to: work.item(name))
        }
        let copy = work.item(game.app.lastPathComponent)
        let addsStarter = fileManager.contentsEqual(atPath: SteamLibrary.guestImage(for: copy).path,
                                                    andPath: work.item("32Silicon/Runtime/source-start").path)
        try SteamPatcher.restore(SteamGame(app: copy, title: game.title, state: .patched), progress: progress)
        let state = addsStarter ? .ready(.noStarter) : SteamLibrary.classify(copy)
        let original = SteamGame(app: copy, title: game.title, state: state)
        guard case .ready = state else { throw ToolError("\(game.title) can't be patched: \(original.status).") }
        try SteamPatcher.patchExecutable(original, in: folder, progress: progress)

        try SteamPatcher.ensureNotRunning(game)
        var undo: [() throws -> Void] = []
        do {
            for name in touched.union(names(work.url)).sorted() {
                let new = work.item(name), old = folder.appendingPathComponent(name)
                switch (exists(new), exists(old)) {
                case (true, true):
                    if fileManager.contentsEqual(atPath: new.path, andPath: old.path) { continue }
                    try Shell.exchange(new, old)
                    undo.append { try Shell.exchange(new, old) }
                case (true, false):
                    try fileManager.moveItem(at: new, to: old)
                    undo.append { try fileManager.moveItem(at: old, to: new) }
                case (false, true):
                    try fileManager.moveItem(at: old, to: new)
                    undo.append { try fileManager.moveItem(at: new, to: old) }
                case (false, false): break
                }
            }
        } catch {
            for step in undo.reversed() { try? step() }
            throw error
        }
    }
}

/// Exported apps, and apps patched outside a Steam library, in the Applications folders or wherever they last ran.
enum MadeApps {
    private static let override = ProcessInfo.processInfo.environment["S32_APPLICATIONS"].map { URL(fileURLWithPath: $0) }
    private static var folders: [URL] {
        if let override = override { return [override] }
        return [URL(fileURLWithPath: "/Applications"), FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Applications")]
    }

    static func scan() -> [SteamGame] {
        var seen = Set<String>()
        return (folders.flatMap { SteamLibrary.apps(in: $0, depth: 0) } + started()).compactMap { app in
            let path = Shell.realPath(app)
            guard !path.contains("/steamapps/common/"), seen.insert(path).inserted, let info = BundleInfo(app), info.isMade else { return nil }
            let title = BundleInfo.localName(of: app) ?? info.fileName
            return SteamGame(app: app, title: title, name: info.fileName, names: [title, info.fileName], state: SteamLibrary.classify(app))
        }
    }

    /// The runtime leaves a link to each exported app that it starts. macOS would ask whether 32Silicon may look at other disks
    /// and into some folders, so apps there are only updated when they are dropped on the window.
    private static func started() -> [URL] {
        let fileManager = FileManager.default
        let home = fileManager.homeDirectoryForCurrentUser
        let asking = (override == nil ? ["/Volumes/"] : []) + [home.path, Shell.realPath(home)].flatMap { home in
            ["Desktop", "Documents", "Downloads", "Library/Mobile Documents"].map { "\(home)/\($0)/" }
        }
        return linkFolders.flatMap { folder -> [URL] in
            ((try? fileManager.contentsOfDirectory(atPath: folder.path)) ?? []).sorted().compactMap { name in
                guard let path = try? fileManager.destinationOfSymbolicLink(atPath: folder.appendingPathComponent(name).path),
                      let inside = path.range(of: "/Contents/SharedSupport/32Silicon/Guest"), !asking.contains(where: path.hasPrefix) else { return nil }
                return URL(fileURLWithPath: String(path[..<inside.lowerBound]))
            }
        }
    }

    /// The places of show_by_link in src/launch.c, and the one of older versions.
    private static var linkFolders: [URL] {
        let environment = ProcessInfo.processInfo.environment
        let home = environment["HOME"] ?? NSHomeDirectory()
        var folders = [Settings.store.deletingLastPathComponent().appendingPathComponent("Apps"), URL(fileURLWithPath: home + "/Library/32Silicon")]
        let real = getpwuid(geteuid()).map { String(cString: $0.pointee.pw_dir) }
        if let shared = environment["S32_SHARED_FOLDER"] ?? (home == real ? "/Users/Shared" : nil) {
            folders.append(URL(fileURLWithPath: "\(shared)/32Silicon-\(geteuid())"))
        }
        var place = [CChar](repeating: 0, count: Int(PATH_MAX))
        if override == nil, confstr(_CS_DARWIN_USER_DIR, &place, place.count) > 0 {
            folders.append(URL(fileURLWithPath: String(cString: place) + "32Silicon"))
        }
        return folders.filter {
            var info = stat()
            return lstat($0.path, &info) == 0 && info.st_mode & S_IFMT == S_IFDIR && info.st_uid == geteuid()
        }
    }
}
