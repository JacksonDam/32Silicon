import Foundation

/// Steam starts a game inside the folder named in its launch settings. When that folder is missing, Steam shows
/// "OS Error 0" and doesn't start the game.
enum SteamLaunchSettings {
    static func addMissingFolders(for app: URL) throws {
        let app = app.standardizedFileURL
        var directory = app.deletingLastPathComponent()
        while directory.deletingLastPathComponent().lastPathComponent != "common" {
            guard directory.pathComponents.count > 2 else { return }
            directory = directory.deletingLastPathComponent()
        }
        let steamapps = directory.deletingLastPathComponent().deletingLastPathComponent()
        guard steamapps.lastPathComponent == "steamapps" else { return }
        let ids = SteamLibrary.appIDs(installedIn: directory.lastPathComponent, of: steamapps)
        let place = app.pathComponents.dropFirst(directory.pathComponents.count)
        for launch in ids.flatMap(launches) {
            guard parts(launch.program).starts(with: place), let folder = launch.folder else { continue }
            let names = parts(folder)
            guard !names.isEmpty, !names.contains(".."), !names.contains(where: { $0.hasSuffix(".app") }) else { continue }
            let url = names.reduce(directory) { $0.appendingPathComponent($1) }
            guard !FileManager.default.fileExists(atPath: url.path) else { continue }
            try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        }
    }

    private static func parts(_ path: String) -> [String] {
        path.split(whereSeparator: { $0 == "/" || $0 == "\\" }).map(String.init).filter { $0 != "." }
    }

    private static func launches(of id: UInt32) -> [(program: String, folder: String?)] {
        let store = SteamLibrary.root.appendingPathComponent("appcache/appinfo")
        for name in (try? FileManager.default.contentsOfDirectory(atPath: store.path)) ?? [] where name.hasSuffix(".vdf") {
            guard let data = try? Data(contentsOf: store.appendingPathComponent(name)),
                  let info = SteamAppInfo([UInt8](data))?.app(id) else { continue }
            let launch = info["appinfo"]?["config"]?["launch"]?.children ?? [:]
            return launch.sorted { $0.key < $1.key }.compactMap { _, entry in
                guard entry["config"]?["oslist"]?.text?.contains("macos") == true,
                      let program = entry["executable"]?.text else { return nil }
                return (program, entry["workingdir"]?.text)
            }
        }
        return []
    }
}

/// One file of Steam's `appcache/appinfo`: a header, an index of apps, the names of the keys and the apps' settings.
private struct SteamAppInfo {
    indirect enum Value {
        case group([String: Value])
        case text(String)
        case other

        var children: [String: Value]? { if case .group(let values) = self { return values }; return nil }
        var text: String? { if case .text(let text) = self { return text }; return nil }
        subscript(key: String) -> Value? { children?[key] }
    }

    private static let magic: UInt32 = 0x0756442a
    private static let headerSize = 44, entrySize = 80, checksumSize = 20

    private let bytes: [UInt8]
    private let count: Int
    private let names: [String]
    private let settings: Int

    init?(_ bytes: [UInt8]) {
        self.bytes = bytes
        guard SteamAppInfo.word(bytes, 0) == SteamAppInfo.magic,
              let count = SteamAppInfo.word(bytes, 16), let index = SteamAppInfo.word(bytes, 20),
              let names = SteamAppInfo.word(bytes, 28), let settings = SteamAppInfo.word(bytes, 32),
              SteamAppInfo.headerSize + Int(index) + Int(names) + Int(settings) == bytes.count,
              Int(count) * SteamAppInfo.entrySize <= Int(index) else { return nil }
        let start = SteamAppInfo.headerSize + Int(index)
        self.count = Int(count)
        self.settings = start + Int(names)
        self.names = bytes[start..<start + Int(names)].split(separator: 0, omittingEmptySubsequences: false)
            .map { String(decoding: $0, as: UTF8.self) }
    }

    func app(_ id: UInt32) -> Value? {
        for number in 0..<count {
            let entry = SteamAppInfo.headerSize + number * SteamAppInfo.entrySize
            guard word(entry) == id, let offset = word(entry + 4) else { continue }
            var position = settings + Int(offset) + SteamAppInfo.checksumSize
            return group(at: &position, depth: 0)
        }
        return nil
    }

    private func group(at position: inout Int, depth: Int) -> Value? {
        guard depth < 32 else { return nil }
        var values: [String: Value] = [:]
        while bytes.indices.contains(position) {
            let kind = bytes[position]
            position += 1
            if kind == 8 { return .group(values) }
            guard let key = word(position), names.indices.contains(Int(key)) else { return nil }
            position += 4
            switch kind {
            case 0:
                guard let value = group(at: &position, depth: depth + 1) else { return nil }
                values[names[Int(key)]] = value
            case 1:
                guard position < bytes.count, let end = bytes[position...].firstIndex(of: 0) else { return nil }
                values[names[Int(key)]] = .text(String(decoding: bytes[position..<end], as: UTF8.self))
                position = end + 1
            case 2, 3, 4, 6:
                position += 4
            case 7, 10:
                position += 8
            default:
                return nil
            }
        }
        return nil
    }

    private func word(_ position: Int) -> UInt32? { SteamAppInfo.word(bytes, position) }

    private static func word(_ bytes: [UInt8], _ position: Int) -> UInt32? {
        guard position >= 0, position + 4 <= bytes.count else { return nil }
        return (0..<4).reduce(0) { $0 | UInt32(bytes[position + $1]) << UInt32(8 * $1) }
    }
}
