import Foundation

/// What Steam keeps about apps in `appcache`: in many files in a folder, or in one file in older versions of Steam.
struct SteamAppInfo {
    indirect enum Value {
        case group([String: Value])
        case text(String)
        case other

        var children: [String: Value]? { if case .group(let values) = self { return values }; return nil }
        var text: String? { if case .text(let text) = self { return text }; return nil }
        subscript(key: String) -> Value? { children?[key] }
    }

    private let bytes: [UInt8]
    private let places: [UInt32: Int] // where the settings of each app begin
    private let names: Range<Int>? // of the keys, which are in the settings themselves in the oldest files

    /// The settings of those apps that a file has something about
    static func read(_ ids: Set<UInt32>) -> [UInt32: Value] {
        let store = SteamLibrary.root.appendingPathComponent("appcache"), folder = store.appendingPathComponent("appinfo")
        let parts = ((try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []).sorted().filter { $0.hasSuffix(".vdf") }
        var found: [UInt32: Value] = [:]
        for file in parts.map(folder.appendingPathComponent) + [store.appendingPathComponent("appinfo.vdf")] where found.count < ids.count {
            guard let data = try? Data(contentsOf: file), let info = SteamAppInfo([UInt8](data)) else { continue }
            found.merge(info.settings(of: ids)) { first, _ in first }
        }
        return found
    }

    init?(_ bytes: [UInt8]) {
        self.bytes = bytes
        switch SteamAppInfo.word(bytes, 0) {
        case 0x0756_442a?:
            guard let count = SteamAppInfo.word(bytes, 16), let index = SteamAppInfo.word(bytes, 20),
                  let names = SteamAppInfo.word(bytes, 28), let settings = SteamAppInfo.word(bytes, 32),
                  44 + Int(index) + Int(names) + Int(settings) == bytes.count, Int(count) * 80 <= Int(index) else { return nil }
            let start = 44 + Int(index)
            self.names = start..<start + Int(names)
            places = Dictionary((0..<Int(count)).compactMap { number in
                let entry = 44 + number * 80
                guard let id = SteamAppInfo.word(bytes, entry), let offset = SteamAppInfo.word(bytes, entry + 4) else { return nil }
                return (id, start + Int(names) + Int(offset) + 20)
            }) { first, _ in first }
        case let version? where (0x0756_4427...0x0756_4429).contains(version):
            var position = 8, end = bytes.count, names: Range<Int>?
            if version == 0x0756_4429 {
                guard let low = SteamAppInfo.word(bytes, 8), let high = SteamAppInfo.word(bytes, 12), high == 0,
                      (16...bytes.count).contains(Int(low) + 4) else { return nil }
                names = Int(low) + 4..<bytes.count // after their number
                (position, end) = (16, Int(low))
            }
            var places: [UInt32: Int] = [:]
            while position < end, let id = SteamAppInfo.word(bytes, position), id != 0, let size = SteamAppInfo.word(bytes, position + 4) {
                places[id] = position + (version == 0x0756_4427 ? 48 : 68)
                position += 8 + Int(size)
            }
            self.names = names
            self.places = places
        default: return nil
        }
    }

    func settings(of ids: Set<UInt32>) -> [UInt32: Value] {
        let wanted = ids.filter { places[$0] != nil }
        guard !wanted.isEmpty else { return [:] }
        let keys = names.map { bytes[$0].split(separator: 0, omittingEmptySubsequences: false).map { String(decoding: $0, as: UTF8.self) } }
        var found: [UInt32: Value] = [:]
        for id in wanted {
            var position = places[id]!
            found[id] = group(at: &position, keys: keys, depth: 0)?["appinfo"]
        }
        return found
    }

    private func group(at position: inout Int, keys: [String]?, depth: Int) -> Value? {
        guard depth < 32 else { return nil }
        var values: [String: Value] = [:]
        while bytes.indices.contains(position) {
            let kind = bytes[position]
            position += 1
            if kind == 8 { return .group(values) }
            guard let key = key(at: &position, of: keys) else { return nil }
            switch kind {
            case 0:
                guard let value = group(at: &position, keys: keys, depth: depth + 1) else { return nil }
                values[key] = value
            case 1:
                guard let text = text(at: &position) else { return nil }
                values[key] = .text(text)
            case 2: // also a name such as 140
                values[key] = word(position).map { .text(String(Int32(bitPattern: $0))) }
                position += 4
            case 3, 4, 6:
                position += 4
            case 7, 10:
                position += 8
            default:
                return nil
            }
        }
        return nil
    }

    private func key(at position: inout Int, of keys: [String]?) -> String? {
        guard let keys = keys else { return text(at: &position) }
        guard let number = word(position), keys.indices.contains(Int(number)) else { return nil }
        position += 4
        return keys[Int(number)]
    }

    private func text(at position: inout Int) -> String? {
        guard position < bytes.count, let end = bytes[position...].firstIndex(of: 0) else { return nil }
        defer { position = end + 1 }
        return String(decoding: bytes[position..<end], as: UTF8.self)
    }

    private func word(_ position: Int) -> UInt32? { SteamAppInfo.word(bytes, position) }

    private static func word(_ bytes: [UInt8], _ position: Int) -> UInt32? {
        guard position >= 0, position + 4 <= bytes.count else { return nil }
        return (0..<4).reduce(0) { $0 | UInt32(bytes[position + $1]) << UInt32(8 * $1) }
    }
}

/// The names of games, as Steam shows them in the language that is chosen there
struct SteamNames {
    private let settings: [UInt32: SteamAppInfo.Value]
    private let language: String

    init(of ids: Set<UInt32>) {
        settings = SteamAppInfo.read(ids)
        let registry = try? Data(contentsOf: SteamLibrary.root.appendingPathComponent("registry.vdf"))
        language = registry.flatMap { data in
            SteamNames.value(at: ["registry", "hkcu", "software", "valve", "steam", "language"], in: String(decoding: data, as: UTF8.self))
        }?.lowercased() ?? "english"
    }

    func shown(_ id: UInt32) -> String? {
        let common = settings[id]?["common"]
        return [common?["name_localized"]?[language], common?["name"]].compactMap { $0?.text }.first { !$0.isEmpty }
    }

    func all(_ id: UInt32) -> [String] {
        let common = settings[id]?["common"]
        return [common?["name"]?.text].compactMap { $0 } + (common?["name_localized"]?.children ?? [:]).values.compactMap { $0.text }.sorted()
    }

    /// From one of Steam's text files, in which a key has a value or a group in braces
    private static func value(at path: [String], in text: String) -> String? {
        var groups: [String] = [], key: String?, rest = text.unicodeScalars[...]
        while let next = rest.popFirst() {
            switch next {
            case "{":
                groups.append((key ?? "").lowercased())
                key = nil
            case "}":
                _ = groups.popLast()
                key = nil
            case "\"":
                var word = String.UnicodeScalarView()
                while let letter = rest.popFirst(), letter != "\"" {
                    if letter != "\\" { word.append(letter) } else if let hidden = rest.popFirst() { word.append(hidden) }
                }
                guard let name = key else {
                    key = String(word)
                    continue
                }
                if groups + [name.lowercased()] == path { return String(word) }
                key = nil
            default: continue
            }
        }
        return nil
    }
}
