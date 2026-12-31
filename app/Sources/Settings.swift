import Foundation

enum Settings {
    static let popSiliconDomain = "local.peggle.compat"

    static var store: URL {
        let home = ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory()
        return URL(fileURLWithPath: home).appendingPathComponent("Library/Application Support/32Silicon/Preferences")
    }

    /// How full screen games are shown, and whether Doom 3 and Prey are held at 60 frames per second. The runtime reads the
    /// file when a game starts.
    struct Games: Equatable {
        var enlarges = true
        var stretches = false
        var sharp = false
        var besideCamera = false
        var squareCorners = false
        var steady = false
    }

    /// A game with settings of its own, which count instead of those for all games
    struct Game: Identifiable, Equatable {
        let id: String
        let name: String
    }

    private static let steadyKey = "SteadyFramesDoom3Prey", gamesKey = "Games", nameKey = "Name"
    private static let pictureKeys: [(String, WritableKeyPath<Games, Bool>)] = [
        ("EnlargeFullScreen", \.enlarges), ("StretchFullScreen", \.stretches), ("SharpPixels", \.sharp),
        ("UseCameraStrip", \.besideCamera), ("SquareCorners", \.squareCorners),
    ]
    private static var file: URL { store.deletingLastPathComponent().appendingPathComponent("Settings.plist") }

    private static func saved() -> [String: Any] {
        guard let data = try? Data(contentsOf: file) else { return [:] }
        return (try? PropertyListSerialization.propertyList(from: data, options: [], format: nil)) as? [String: Any] ?? [:]
    }

    private static func own(_ values: [String: Any]) -> [String: [String: Any]] {
        (values[gamesKey] as? [String: Any] ?? [:]).compactMapValues { $0 as? [String: Any] }
    }

    /// The settings for all games, or those that count for one
    static func games(for id: String? = nil) -> Games {
        let values = saved()
        var games = Games()
        for layer in [values, id.flatMap { own(values)[$0] } ?? [:]] {
            for (key, path) in pictureKeys {
                if let value = layer[key] as? Bool { games[keyPath: path] = value }
            }
        }
        games.steady = values[steadyKey] as? Bool ?? false
        return games
    }

    static func save(_ games: Games, for game: Game? = nil) throws {
        var values = saved(), picture: [String: Any] = [:]
        for (key, path) in pictureKeys { picture[key] = games[keyPath: path] }
        if let game = game {
            var all = values[gamesKey] as? [String: Any] ?? [:]
            picture[nameKey] = game.name
            all[game.id] = picture
            values[gamesKey] = all
        } else {
            values.merge(picture) { $1 }
            values[steadyKey] = games.steady
        }
        try write(values)
    }

    static func gamesWithOwn() -> [Game] {
        own(saved()).map { Game(id: $0.key, name: $0.value[nameKey] as? String ?? $0.key) }
            .sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    static func followAll(_ game: Game) throws {
        var values = saved(), all = values[gamesKey] as? [String: Any] ?? [:]
        all[game.id] = nil
        values[gamesKey] = all.isEmpty ? nil : all
        try write(values)
    }

    /// An exported copy has its app's identifier behind a prefix; both have the same settings.
    static func game(at app: URL) -> Game? {
        let info = app.appendingPathComponent("Contents/Info.plist")
        guard let data = try? Data(contentsOf: info),
              let values = try? PropertyListSerialization.propertyList(from: data, options: [], format: nil) as? [String: Any],
              var id = values["CFBundleIdentifier"] as? String else { return nil }
        if id.hasPrefix("32silicon.") { id.removeFirst("32silicon.".count) }
        return id.isEmpty ? nil : Game(id: id, name: app.deletingPathExtension().lastPathComponent)
    }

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
