import Foundation

enum CommandLineTool {
    static func run(_ arguments: [String]) -> Int32? {
        guard let command = arguments.first, command.hasPrefix("--"), command != "-NSDocumentRevisionsDebugMode" else {
            return nil
        }
        let rest = Array(arguments.dropFirst())
        do {
            switch command {
            case "--scan", "--scan-apps":
                for game in command == "--scan" ? SteamLibrary.scan() : MadeApps.scan() {
                    print("\(game.title)\t\(describe(game))\t\(game.app.path)")
                }
            case "--inspect":
                guard let path = rest.first else { return usage() }
                let url = URL(fileURLWithPath: path)
                print(describe(SteamGame(app: url, title: url.lastPathComponent, state: SteamLibrary.classify(url))))
            case "--patch":
                guard let path = rest.first else { return usage() }
                let app = URL(fileURLWithPath: path)
                let game = SteamGame(app: app, title: app.deletingPathExtension().lastPathComponent,
                                     state: SteamLibrary.classify(app))
                if let remark = try SteamPatcher.patch(game, progress: { print($0) }) { print(remark) }
                print("patched \(app.path)")
            case "--update":
                guard let path = rest.first else { return usage() }
                let app = URL(fileURLWithPath: path)
                let game = SteamGame(app: app, title: app.deletingPathExtension().lastPathComponent, state: SteamLibrary.classify(app))
                guard game.state == .patched || game.state == .exported else {
                    throw ToolError("\(app.lastPathComponent) was not patched or exported with 32Silicon.")
                }
                if game.origin == .thisVersion {
                    print("up to date \(app.path)")
                    return 0
                }
                let outcome = try Updater.update(game) { print($0) }
                if let remark = outcome.remark { print(remark) }
                if let old = outcome.trashed { print("in the Trash: \(old.path)") }
                print("updated \(app.path)")
            case "--restore":
                guard let path = rest.first else { return usage() }
                let app = URL(fileURLWithPath: path)
                let game = SteamGame(app: app, title: app.lastPathComponent, state: .patched)
                if let patched = try SteamPatcher.restore(game, progress: { print($0) }) { print("in the Trash: \(patched.path)") }
                print("restored \(app.path)")
            case "--inspect-package", "--install-package":
                guard let path = rest.first, command == "--inspect-package" || rest.count >= 2 else { return usage() }
                let package = try InstallerReader.open(URL(fileURLWithPath: path))
                defer { package.close() }
                for component in package.components {
                    print("component \(component.name) \(component.version ?? "") -> \(component.location)")
                }
                try PackageInstaller.stage(package) { print($0) }
                for item in package.items {
                    print("\(item.replaces ? "replaces" : "adds") \(item.destination)")
                }
                for path in package.leftOut { print("leaves out \(path)") }
                if command == "--install-package" {
                    let skip = Set(rest.dropFirst(2))
                    try PackageInstaller.install(package, items: package.items.filter { !skip.contains($0.destination) },
                                                 into: rest[1]) { print($0) }
                    print("installed into \(rest[1])")
                }
            case "--export":
                guard rest.count >= 2 else { return usage() }
                let source = try AppSource.open(URL(fileURLWithPath: rest[0]))
                defer { source.close() }
                let index = rest.count > 2 ? Int(rest[2]) ?? 0 : 0
                guard source.apps.indices.contains(index) else { throw ToolError("There is no app number \(index).") }
                let package = try PackageScanner.scan(source.apps[index])
                try Exporter.export(package, to: URL(fileURLWithPath: rest[1])) { print($0) }
                print("exported \(rest[1])")
            case "--check-app":
                guard let path = rest.first else { return usage() }
                let url = URL(fileURLWithPath: path)
                var directory: ObjCBool = false
                if FileManager.default.fileExists(atPath: url.path, isDirectory: &directory), !directory.boolValue,
                   !AppSource.isArchive(url) {
                    let machO = MachOFile.inspect(url), engine = machO.flatMap { !$0.isLegacyIntel && Engine.x86_64.runs($0) ? .x86_64 : nil } ?? Engine.i386
                    if let machO = machO, !machO.isLegacyIntel, engine == .i386 {
                        print("\(url.lastPathComponent): not checked (\(machO.isPowerPCOnly ? "powerpc" : "unreadable: \(Guest.otherCode(machO))"))")
                        return 0
                    }
                    print("\(url.lastPathComponent): program")
                    ImportChecker.report(forProgram: url, with: engine).lines.forEach { print($0) }
                    return 0
                }
                let source = try AppSource.open(url)
                defer { source.close() }
                for app in source.apps {
                    let verdict = Guest.verdict(for: app)
                    let name = source.isTemporary ? source.name(of: app) : app.lastPathComponent
                    guard case .ready(let treatment) = verdict else {
                        print("\(name): not checked (\(describe(verdict)))")
                        continue
                    }
                    print("\(name): \(treatment.summary)")
                    ImportChecker.report(for: app, treatment: treatment).lines.forEach { print($0) }
                }
            case "--open-archive":
                guard let path = rest.first else { return usage() }
                let source = try AppSource.open(URL(fileURLWithPath: path))
                print("opened \(source.source.path)\(source.isTemporary ? " at \(source.root.path)" : "")")
                for (index, app) in source.apps.enumerated() {
                    print("app \(index)\t\(source.name(of: app))\t\(describe(Guest.verdict(for: app)))")
                }
                let root = source.root
                source.close()
                if source.isTemporary || !FileManager.default.fileExists(atPath: root.path) {
                    print(FileManager.default.fileExists(atPath: root.path) ? "still present: \(root.path)" : "cleaned up")
                }
            case "--diagnostics":
                let items = Diagnostics.collect()
                print(Diagnostics.listing(items))
                if let path = rest.first {
                    try Diagnostics.write(items, to: URL(fileURLWithPath: path))
                    print("saved \(path)")
                }
            case "--settings":
                var game: Settings.Game?, changes = rest[...]
                if let first = changes.first, first.hasPrefix("game=") {
                    let app = URL(fileURLWithPath: String(first.dropFirst(5)))
                    guard let found = Settings.game(at: app) else { return usage() }
                    game = found
                    changes = changes.dropFirst()
                }
                let resets = changes.first == "reset"
                if resets { changes = changes.dropFirst() }
                var games = resets ? game == nil ? Settings.Games() : Settings.games() : Settings.games(for: game?.id)
                for change in changes {
                    switch change {
                    case "stretch=on": games.stretches = true
                    case "stretch=off": games.stretches = false
                    case "camera=on": games.besideCamera = true
                    case "camera=off": games.besideCamera = false
                    case "corners=square": games.squareCorners = true
                    case "corners=round": games.squareCorners = false
                    case "retina=on": games.retina = true
                    case "retina=off": games.retina = false
                    case "enlarge=on": games.enlarges = true
                    case "enlarge=off": games.enlarges = false
                    case "scaling=smooth": games.sharp = false
                    case "scaling=sharp": games.sharp = true
                    case "steady=on" where game == nil: games.steady = true
                    case "steady=off" where game == nil: games.steady = false
                    case "vpn=on" where game?.offersVPN == true: games.overVPN = true
                    case "vpn=off" where game?.offersVPN == true: games.overVPN = false
                    case "limit=off": games.limit = 0
                    case "vsync=game": games.sync = Settings.asGameAsks
                    case "vsync=on": games.sync = 1
                    case "vsync=off": games.sync = 0
                    default:
                        guard change.hasPrefix("limit="), let limit = Int(change.dropFirst(6)), Settings.limits.contains(limit) else { return usage() }
                        games.limit = limit
                    }
                }
                if let game = game, resets { try Settings.followAll(game) }
                if !changes.isEmpty || (resets && game == nil) { try Settings.save(games, for: game) }
                print("enlarge=\(games.enlarges ? "on" : "off")\nscaling=\(games.sharp ? "sharp" : "smooth")\nsteady=\(games.steady ? "on" : "off")")
                print("stretch=\(games.stretches ? "on" : "off")\ncamera=\(games.besideCamera ? "on" : "off")\ncorners=\(games.squareCorners ? "square" : "round")\nretina=\(games.retina ? "on" : "off")")
                print("limit=\(games.limit == 0 ? "off" : String(games.limit))\nvsync=\(games.sync == Settings.asGameAsks ? "game" : games.sync == 0 ? "off" : "on")")
                if game?.offersVPN == true { print("vpn=\(games.overVPN ? "on" : "off")") }
            default:
                return usage()
            }
        } catch {
            FileHandle.standardError.write((error.localizedDescription + "\n").data(using: .utf8)!)
            return 1
        }
        return 0
    }

    private static func usage() -> Int32 {
        FileHandle.standardError.write("""
        usage: 32Silicon --scan | --scan-apps | --inspect APP | --patch APP | --update APP | --restore APP
               32Silicon --export APP|ZIP|DMG OUTPUT.app [APP-INDEX]
               32Silicon --check-app APP|ZIP|DMG|PROGRAM | --open-archive ZIP|DMG|APP
               32Silicon --diagnostics [OUTPUT.zip]
               32Silicon --settings [game=APP] [reset] [limit=off|10...1000] [vsync=game|on|off]
                                 [enlarge=on|off] [scaling=smooth|sharp] [stretch=on|off]
                                 [camera=on|off] [corners=round|square] [retina=on|off]
                                 [steady=on|off] [vpn=on|off]
               32Silicon --inspect-package PKG | --install-package PKG ROOT [SKIPPED-DESTINATION...]

        """.data(using: .utf8)!)
        return 64
    }

    private static func describe(_ verdict: Verdict) -> String {
        switch verdict {
        case .ready(let treatment): return "ready (\(treatment.key))"
        case .native: return "native"
        case .powerPC: return "powerpc"
        case .unreadable(let reason): return "unreadable: \(reason)"
        }
    }

    private static func describe(_ game: SteamGame) -> String {
        switch game.origin {
        case .thisVersion: return describe(game.state)
        case .older(let version): return describe(game.state) + " with \(version?.description ?? "an older version"), out of date"
        case .newer(let version): return describe(game.state) + " with \(version), newer"
        }
    }

    private static func describe(_ state: SteamGame.State) -> String {
        switch state {
        case .ready(let treatment): return "ready (\(treatment.key))"
        case .popSilicon(let treatment): return "popsilicon (\(treatment.key))"
        case .patched: return "patched"
        case .exported: return "exported"
        case .native: return "native"
        case .powerPC: return "powerpc"
        case .otherVersion(let advice): return "other version: \(advice)"
        case .unsupported(let reason): return "unsupported: \(reason)"
        }
    }
}
