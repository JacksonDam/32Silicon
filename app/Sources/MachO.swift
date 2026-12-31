import Foundation

struct MachOInfo {
    enum Arch: String {
        case i386, x86_64, arm64, ppc, ppc64, other
    }

    var architectures: Set<Arch> = []
    var hasValveDRM = false
    var hasSteamStub = false
    var isProgram = true

    var isLegacyIntel: Bool { architectures.contains(.i386) }
    var runsNatively: Bool {
        #if arch(arm64)
        return architectures.contains(.arm64)
        #else
        return architectures.contains(.x86_64)
        #endif
    }
    var isPowerPCOnly: Bool {
        !architectures.isEmpty && architectures.isSubset(of: [.ppc, .ppc64])
    }
}

enum MachOFile {
    private static let fatMagic: UInt32 = 0xcafebabe
    private static let magic32: UInt32 = 0xfeedface
    private static let magic64: UInt32 = 0xfeedfacf
    private static let cpuI386: UInt32 = 7
    private static let cpuX86_64: UInt32 = 0x0100_0007
    private static let cpuARM64: UInt32 = 0x0100_000c
    private static let cpuPPC: UInt32 = 18
    private static let cpuPPC64: UInt32 = 0x0100_0012
    /// How programs made for Mac OS 9 and early Mac OS X start (CFM, "PEF").
    private static let codeFragmentStart = Data("Joy!peffpwpc".utf8)
    private static let valveDRMMarker = Data("/src/drm/mach-o/".utf8)

    static func inspect(_ url: URL) -> MachOInfo? {
        guard let data = try? Data(contentsOf: url, options: .alwaysMapped) else { return nil }
        return inspect(data)
    }

    static func inspect(_ data: Data) -> MachOInfo? {
        guard data.count >= 28 else { return nil }
        var info = MachOInfo()
        if data.starts(with: codeFragmentStart) {
            info.architectures = [.ppc]
            return info
        }
        if read32(data, 0, bigEndian: true) == fatMagic {
            let count = Int(read32(data, 4, bigEndian: true))
            guard count > 0, count <= 32, 8 + count * 20 <= data.count else { return nil }
            for index in 0..<count {
                let base = 8 + index * 20
                let cpu = read32(data, base, bigEndian: true)
                let offset = Int(read32(data, base + 8, bigEndian: true))
                let size = Int(read32(data, base + 12, bigEndian: true))
                info.architectures.insert(arch(cpu))
                if cpu == cpuI386, offset >= 0, size > 0, offset + size <= data.count {
                    scanI386(data.subdata(in: offset..<(offset + size)), into: &info)
                }
            }
            return info
        }
        let little = read32(data, 0, bigEndian: false)
        if little == magic32 || little == magic64 {
            let cpu = read32(data, 4, bigEndian: false)
            info.architectures.insert(arch(cpu))
            info.isProgram = read32(data, 12, bigEndian: false) == 2
            if cpu == cpuI386 { scanI386(data, into: &info) }
            return info
        }
        let big = read32(data, 0, bigEndian: true)
        if big == magic32 || big == magic64 {
            info.architectures.insert(arch(read32(data, 4, bigEndian: true)))
            return info
        }
        return nil
    }

    /// Whether a program for several processors is followed by more in its file. A projector keeps its film there and finds it by its place.
    static func holdsMoreThanPrograms(_ data: Data) -> Bool {
        guard read32(data, 0, bigEndian: true) == fatMagic else { return false }
        let count = Int(read32(data, 4, bigEndian: true))
        guard count > 0, count <= 32, 8 + count * 20 <= data.count else { return false }
        let end = (0..<count).map { index -> Int in
            let base = 8 + index * 20
            return Int(read32(data, base + 8, bigEndian: true)) + Int(read32(data, base + 12, bigEndian: true))
        }.max() ?? 0
        return end < data.count && data[(data.startIndex + end)...].contains { $0 != 0 }
    }

    static func i386Slice(of data: Data) -> Data? {
        if read32(data, 0, bigEndian: true) == fatMagic {
            let count = Int(read32(data, 4, bigEndian: true))
            guard count > 0, count <= 32, 8 + count * 20 <= data.count else { return nil }
            for index in 0..<count {
                let base = 8 + index * 20
                guard read32(data, base, bigEndian: true) == cpuI386 else { continue }
                let offset = Int(read32(data, base + 8, bigEndian: true))
                let size = Int(read32(data, base + 12, bigEndian: true))
                guard offset + size <= data.count else { return nil }
                return data.subdata(in: offset..<(offset + size))
            }
            return nil
        }
        if read32(data, 0, bigEndian: false) == magic32, read32(data, 4, bigEndian: false) == cpuI386 {
            return data
        }
        return nil
    }

    static func isMachO(_ url: URL) -> Bool {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return false }
        defer { handle.closeFile() }
        let head = handle.readData(ofLength: 4)
        return [fatMagic, magic32, magic64].contains(read32(head, 0, bigEndian: true))
            || [magic32, magic64].contains(read32(head, 0, bigEndian: false))
    }

    /// The architecture alone: `inspect` reads through a whole program.
    static func isPowerPCOnly(_ url: URL) -> Bool {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return false }
        defer { handle.closeFile() }
        let head = handle.readData(ofLength: 4096)
        guard head.count >= 28, read32(head, 0, bigEndian: false) != magic32 else { return false }
        if read32(head, 0, bigEndian: true) == fatMagic {
            let count = Int(read32(head, 4, bigEndian: true))
            guard count > 0, count <= 32 else { return false }
            return (0..<count).allSatisfy { [cpuPPC, cpuPPC64].contains(read32(head, 8 + $0 * 20, bigEndian: true)) }
        }
        return inspect(head)?.isPowerPCOnly == true
    }

    static func hasRoomForSignature(_ slice: Data) -> Bool {
        let end = 28 + Int(read32(slice, 20, bigEndian: false))
        var cursor = 28, first = slice.count
        for _ in 0..<min(Int(read32(slice, 16, bigEndian: false)), 4096) {
            guard cursor + 8 <= slice.count else { break }
            let command = read32(slice, cursor, bigEndian: false)
            let size = Int(read32(slice, cursor + 4, bigEndian: false))
            if command == 0x1d { return true }
            if command == 1 {
                for section in 0..<Int(read32(slice, cursor + 48, bigEndian: false)) {
                    let at = cursor + 56 + section * 68
                    let offset = Int(read32(slice, at + 40, bigEndian: false))
                    if offset > 0, read32(slice, at + 56, bigEndian: false) & 0xff != 1 { first = min(first, offset) }
                }
            }
            guard size > 0 else { break }
            cursor += size
        }
        return first - end >= 16
    }

    /// What tells two builds of a program or library apart and stays the same when it is signed: its identifier and the places of its
    /// sections. nil without code for 32-bit Intel Macs.
    static func build(of url: URL) -> Data? {
        guard let data = try? Data(contentsOf: url, options: .alwaysMapped), let slice = i386Slice(of: data) else { return nil }
        var cursor = 28, found = Data()
        for _ in 0..<min(Int(read32(slice, 16, bigEndian: false)), 4096) {
            let command = read32(slice, cursor, bigEndian: false)
            let size = Int(read32(slice, cursor + 4, bigEndian: false))
            guard size >= 8, cursor + size <= slice.count else { break }
            let bytes = slice.subdata(in: (slice.startIndex + cursor)..<(slice.startIndex + cursor + size))
            if command == 0x1b || command == 1 && !bytes.dropFirst(8).starts(with: Data("__LINKEDIT".utf8)) { found.append(bytes) }
            cursor += size
        }
        return found
    }

    static func unswizzleMacProtect(_ payload: Data) -> Data {
        var recovered = Data(capacity: payload.count)
        let whole = payload.count - payload.count % 16
        var offset = 0
        while offset < whole {
            recovered.append(contentsOf: payload[(payload.startIndex + offset)..<(payload.startIndex + offset + 16)].reversed())
            offset += 16
        }
        recovered.append(payload.suffix(payload.count - whole))
        return recovered
    }

    private static func scanI386(_ slice: Data, into info: inout MachOInfo) {
        if slice.range(of: valveDRMMarker) != nil { info.hasValveDRM = true }
        guard slice.count >= 28 else { return }
        info.isProgram = read32(slice, 12, bigEndian: false) == 2
        let commands = Int(read32(slice, 16, bigEndian: false))
        var cursor = 28
        for _ in 0..<min(commands, 512) {
            guard cursor + 8 <= slice.count else { break }
            let command = read32(slice, cursor, bigEndian: false)
            let size = Int(read32(slice, cursor + 4, bigEndian: false))
            if command == 1, cursor + 24 <= slice.count {
                let name = slice.subdata(in: (cursor + 8)..<(cursor + 24))
                if String(decoding: name.prefix { $0 != 0 }, as: UTF8.self) == "__STEAM" {
                    info.hasSteamStub = true
                }
            }
            guard size > 0 else { break }
            cursor += size
        }
    }

    private static func arch(_ cpu: UInt32) -> MachOInfo.Arch {
        switch cpu {
        case cpuI386: return .i386
        case cpuX86_64: return .x86_64
        case cpuARM64: return .arm64
        case cpuPPC: return .ppc
        case cpuPPC64: return .ppc64
        default: return .other
        }
    }

    private static func read32(_ data: Data, _ offset: Int, bigEndian: Bool) -> UInt32 {
        guard offset + 4 <= data.count else { return 0 }
        let start = data.startIndex + offset
        let b = [UInt32(data[start]), UInt32(data[start + 1]), UInt32(data[start + 2]), UInt32(data[start + 3])]
        return bigEndian ? (b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]) : (b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24)
    }
}
