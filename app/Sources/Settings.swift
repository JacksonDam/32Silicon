import Foundation

enum Settings {
    static let popSiliconDomain = "local.peggle.compat"

    static var store: URL {
        let home = ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory()
        return URL(fileURLWithPath: home).appendingPathComponent("Library/Application Support/32Silicon/Preferences")
    }

    /// How games that switch the display to a low resolution are shown, and whether Doom 3 and Prey are held at 60 frames
    /// per second. The runtime reads the file when a game starts.
    struct Games: Equatable {
        var enlarges = true
        var sharp = false
        var steady = false
    }

    private static let enlargesKey = "EnlargeFullScreen", sharpKey = "SharpPixels", steadyKey = "SteadyFramesDoom3Prey"
    private static var file: URL { store.deletingLastPathComponent().appendingPathComponent("Settings.plist") }

    private static func saved() -> [String: Any] {
        guard let data = try? Data(contentsOf: file) else { return [:] }
        return (try? PropertyListSerialization.propertyList(from: data, options: [], format: nil)) as? [String: Any] ?? [:]
    }

    static func games() -> Games {
        let values = saved()
        return Games(enlarges: values[enlargesKey] as? Bool ?? true, sharp: values[sharpKey] as? Bool ?? false,
                     steady: values[steadyKey] as? Bool ?? false)
    }

    static func save(_ games: Games) throws {
        var values = saved()
        values[enlargesKey] = games.enlarges
        values[sharpKey] = games.sharp
        values[steadyKey] = games.steady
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
