import Foundation

enum Settings {
    static let popSiliconDomain = "local.peggle.compat"

    static var store: URL {
        let home = ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory()
        return URL(fileURLWithPath: home).appendingPathComponent("Library/Application Support/32Silicon/Preferences")
    }

    /// How many frames games show, how full screen games are shown, and whether Doom 3 and Prey are held at 60 frames per second.
    /// The runtime reads the file when a game starts.
    struct Games: Equatable {
        var limit = 0
        var sync = asGameAsks
        var enlarges = true
        var stretches = false
        var sharp = false
        var besideCamera = false
        var squareCorners = false
        var retina = false
        var steady = false
        var overVPN = false // for one game only
    }

    static let limits = 10...1000
    static let asGameAsks = -1

    /// A game that can have settings which count instead of those for all games. They are kept under its app's identifier, or
    /// its folder in Steam's library when it has none, as many of Valve's games are no apps.
    struct Game: Identifiable, Equatable {
        let id: String
        let name: String
        var isGame = true // or another app

        var kind: String { isGame ? "game" : "app" }

        /// Age of Empires III, its trial and its expansions
        var offersVPN: Bool { id.lowercased().hasPrefix("com.macsoft.age3") || name.hasPrefix("Age of Empires III") }
    }

    private static let steadyKey = "SteadyFramesDoom3Prey", vpnKey = "PlayOverVPN", gamesKey = "Games", nameKey = "Name", kindKey = "IsGame"
    private static let numberKeys: [(String, WritableKeyPath<Games, Int>)] = [("FrameLimit", \.limit), ("VSync", \.sync)]
    private static let pictureKeys: [(String, WritableKeyPath<Games, Bool>)] = [
        ("EnlargeFullScreen", \.enlarges), ("StretchFullScreen", \.stretches), ("SharpPixels", \.sharp),
        ("UseCameraStrip", \.besideCamera), ("SquareCorners", \.squareCorners),
        ("RetinaMode", \.retina),
    ]
    private static var file: URL { store.deletingLastPathComponent().appendingPathComponent("Settings.plist") }

    private static func saved() -> [String: Any] {
        guard let data = try? Data(contentsOf: file) else { return [:] }
        return (try? PropertyListSerialization.propertyList(from: data, options: [], format: nil)) as? [String: Any] ?? [:]
    }

    private static func games(in values: [String: Any]) -> [String: [String: Any]] {
        (values[gamesKey] as? [String: Any] ?? [:]).compactMapValues { $0 as? [String: Any] }
    }

    /// The settings for all games, or those that count for one
    static func games(for id: String? = nil) -> Games {
        let values = saved()
        var games = Games()
        for layer in [values, id.flatMap { self.games(in: values)[$0] } ?? [:]] {
            for (key, path) in numberKeys {
                if let value = layer[key] as? Int { games[keyPath: path] = value }
            }
            for (key, path) in pictureKeys {
                if let value = layer[key] as? Bool { games[keyPath: path] = value }
            }
        }
        games.steady = values[steadyKey] as? Bool ?? false
        games.overVPN = id.flatMap { self.games(in: values)[$0]?[vpnKey] as? Bool } ?? false
        return games
    }

    static func save(_ games: Games, for game: Game? = nil) throws {
        var values = saved(), picture: [String: Any] = [:]
        for (key, path) in numberKeys { picture[key] = games[keyPath: path] }
        for (key, path) in pictureKeys { picture[key] = games[keyPath: path] }
        if let game = game {
            var all = values[gamesKey] as? [String: Any] ?? [:]
            picture[nameKey] = game.name
            picture[kindKey] = game.isGame
            if game.offersVPN { picture[vpnKey] = games.overVPN }
            all[game.id] = picture
            values[gamesKey] = all
        } else {
            values.merge(picture) { $1 }
            values[steadyKey] = games.steady
        }
        try write(values)
    }

    static func savedGames() -> [Game] {
        games(in: saved()).map { Game(id: $0.key, name: $0.value[nameKey] as? String ?? $0.key, isGame: $0.value[kindKey] as? Bool ?? true) }
            .sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    static func followAll(_ game: Game) throws {
        var values = saved(), all = values[gamesKey] as? [String: Any] ?? [:]
        all[game.id] = nil
        values[gamesKey] = all.isEmpty ? nil : all
        try write(values)
    }

    /// An exported copy has its app's identifier behind a prefix; both have the same settings.
    static func game(identifier: String?, name: String, isGame: Bool) -> Game? {
        var id = identifier ?? ""
        if id.hasPrefix("32silicon.") { id.removeFirst("32silicon.".count) }
        return id.isEmpty ? nil : Game(id: id, name: name, isGame: isGame)
    }

    /// The game whose settings count for a program or an app: the outermost app it is in or, without an identifier, its folder
    /// in Steam's library. The runtime finds the name in the same way, in src/bridge/saved_settings.m.
    /// None for 64-bit ones, which have no settings.
    static func game(at url: URL, named title: String? = nil) -> Game? {
        if BundleInfo(url)?.engine == .x86_64 || Guest.image(behind: url).flatMap(MachOFile.inspect).map(Engine.x86_64.runs) == true { return nil }
        let inSteam = SteamLibrary.installation(of: url)
        var found: Game?, folder = url.resolvingSymlinksInPath()
        while folder.pathComponents.count > 1 {
            if folder.pathExtension == "app" {
                let info = BundleInfo(folder), name = title ?? folder.deletingPathExtension().lastPathComponent
                found = game(identifier: info?.identifier, name: name, isGame: inSteam != nil || info?.isGame == true) ?? found
            }
            folder.deleteLastPathComponent()
        }
        return found ?? inSteam.map {
            let name = $0.directory.lastPathComponent
            return Game(id: "steamapps/common/" + name, name: title ?? name)
        }
    }

    private static let wantedKey = "LookForReleases", lastKey = "LastLookForReleases", newestKey = "NewestRelease"

    static func releases() -> (wanted: Bool, last: Date?, newest: String?) {
        let values = saved()
        return (values[wantedKey] as? Bool ?? true, values[lastKey] as? Date, values[newestKey] as? String)
    }

    static func save(looksForReleases wanted: Bool) throws { try write(saved().merging([wantedKey: wanted]) { $1 }) }
    static func save(looked date: Date) throws { try write(saved().merging([lastKey: date]) { $1 }) }
    static func save(newest: String) throws { try write(saved().merging([newestKey: newest]) { $1 }) }

    private static func write(_ values: [String: Any]) throws {
        try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
        try PropertyListSerialization.data(fromPropertyList: values, format: .xml, options: 0).write(to: file, options: .atomic)
    }

    @discardableResult
    static func carryOverFromPopSilicon(to identifier: String) throws -> Int {
        let domain = popSiliconDomain as CFString
        guard let keys = CFPreferencesCopyKeyList(domain, kCFPreferencesCurrentUser, kCFPreferencesAnyHost) as? [String],
              !keys.isEmpty,
              let values = CFPreferencesCopyMultiple(keys as CFArray, domain, kCFPreferencesCurrentUser,
                                                     kCFPreferencesAnyHost) as? [String: Any]
        else { return 0 }
        let file = store.appendingPathComponent("\(identifier).plist")
        var current: [String: Any] = [:]
        if let data = try? Data(contentsOf: file),
           let existing = try? PropertyListSerialization.propertyList(from: data, options: [], format: nil) as? [String: Any] {
            current = existing
        }
        var added = 0
        for (key, value) in values where current[key] == nil {
            current[key] = value
            added += 1
        }
        guard added > 0 else { return 0 }
        try FileManager.default.createDirectory(at: store, withIntermediateDirectories: true)
        let data = try PropertyListSerialization.data(fromPropertyList: current, format: .xml, options: 0)
        try data.write(to: file, options: .atomic)
        return added
    }
}
