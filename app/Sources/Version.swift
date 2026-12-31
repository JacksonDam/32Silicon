import Foundation

/// 0.4.0.1 comes before 0.5, and 0.10 after it.
struct Version: Comparable, CustomStringConvertible {
    private let parts: [Int]

    init?(_ text: String) {
        let text = text.trimmingCharacters(in: .whitespacesAndNewlines)
        let fields = (text.hasPrefix("v") ? text.dropFirst() : Substring(text)).split(separator: ".", omittingEmptySubsequences: false)
        let numbers = fields.compactMap { field in field.allSatisfy { ("0"..."9").contains($0) } ? Int(field) : nil }
        guard numbers.count == fields.count else { return nil }
        parts = numbers
    }

    static let oldest = Version("0")!
    static var current: Version? { (Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String).flatMap { Version($0) } }

    var description: String { parts.map(String.init).joined(separator: ".") }

    private func part(_ index: Int) -> Int { index < parts.count ? parts[index] : 0 }

    static func < (a: Version, b: Version) -> Bool {
        for index in 0..<max(a.parts.count, b.parts.count) where a.part(index) != b.part(index) { return a.part(index) < b.part(index) }
        return false
    }

    static func == (a: Version, b: Version) -> Bool { !(a < b) && !(b < a) }
}

/// Which 32Silicon made a patched or exported app. The runtime's folder in it says so since 0.5: the version, and a line that
/// is another one for every build.
enum Origin: Equatable {
    case thisVersion
    case older(Version?)
    case newer(Version)

    static func of(_ support: URL) -> Origin {
        guard let mine = Runtime.stamp else { return .thisVersion }
        guard let text = try? String(contentsOf: support.appendingPathComponent("Runtime/\(Runtime.stampName)"), encoding: .utf8) else {
            return .older(nil)
        }
        if Runtime.isMine(text) { return .thisVersion }
        let read = { (stamp: String) in Version(String(stamp.prefix { $0 != "\n" })) }
        guard let version = read(text) else { return .older(nil) }
        if let current = read(mine), current < version { return .newer(version) }
        return .older(version)
    }
}
