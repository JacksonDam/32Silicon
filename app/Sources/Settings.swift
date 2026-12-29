import Foundation

enum Settings {
    static let popSiliconDomain = "local.peggle.compat"

    static var store: URL {
        let home = ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory()
        return URL(fileURLWithPath: home).appendingPathComponent("Library/Application Support/32Silicon/Preferences")
    }

    /// How games that switch the display to a low resolution are shown. The runtime reads the file when a game starts.
    struct FullScreen: Equatable {
        var enlarges = true
        var sharp = false
    }

    private static let enlargesKey = "EnlargeFullScreen", sharpKey = "SharpPixels"
    private static var file: URL { store.deletingLastPathComponent().appendingPathComponent("Settings.plist") }

    private static func saved() -> [String: Any] {
        guard let data = try? Data(contentsOf: file) else { return [:] }
        return (try? PropertyListSerialization.propertyList(from: data, options: [], format: nil)) as? [String: Any] ?? [:]
    }

    static func fullScreen() -> FullScreen {
        let values = saved()
        return FullScreen(enlarges: values[enlargesKey] as? Bool ?? true, sharp: values[sharpKey] as? Bool ?? false)
    }

    static func save(_ fullScreen: FullScreen) throws {
        var values = saved()
        values[enlargesKey] = fullScreen.enlarges
        values[sharpKey] = fullScreen.sharp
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
