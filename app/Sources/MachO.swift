import Foundation

struct MachOInfo {
    enum Arch: String {
        case i386, x86_64, arm64, ppc, ppc64, other

        var name: String? {
            switch self {
            case .i386: return "32-bit Intel"
            case .x86_64: return "64-bit Intel"
            case .ppc: return "32-bit PowerPC"
            case .ppc64: return "64-bit PowerPC"
            case .arm64: return "Apple silicon"
            case .other: return nil
            }
        }
    }

    var architectures: Set<Arch> = []
    var hasValveDRM = false
    var hasSteamStub = false
    var isProgram = true
    /// Of a 64-bit Intel program: made for addresses that no program on Apple silicon can have.
    var needsLowMemory = false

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
            if !info.isLegacyIntel, let slice = x86_64Slice(of: data) { scanX86_64(slice, into: &info) }
            return info
        }
        let little = read32(data, 0, bigEndian: false)
        if little == magic32 || little == magic64 {
            let cpu = read32(data, 4, bigEndian: false)
            info.architectures.insert(arch(cpu))
            info.isProgram = read32(data, 12, bigEndian: false) == 2
            if cpu == cpuI386 { scanI386(data, into: &info) }
            if cpu == cpuX86_64 { scanX86_64(data, into: &info) }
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

    /// Without a copy of it: `startIndex` is its place in the file.
    static func x86_64Slice(of data: Data) -> Data? {
        if read32(data, 0, bigEndian: true) == fatMagic {
            let count = Int(read32(data, 4, bigEndian: true))
            guard count > 0, count <= 32, 8 + count * 20 <= data.count else { return nil }
            for base in (0..<count).map({ 8 + $0 * 20 }) where read32(data, base, bigEndian: true) == cpuX86_64 {
                let offset = Int(read32(data, base + 8, bigEndian: true)), size = Int(read32(data, base + 12, bigEndian: true))
                return offset + size <= data.count ? data[(data.startIndex + offset)..<(data.startIndex + offset + size)] : nil
            }
            return nil
        }
        return read32(data, 0, bigEndian: false) == magic64 && read32(data, 4, bigEndian: false) == cpuX86_64 ? data : nil
    }

    /// The code of a program or library that 32Silicon loads.
    static func slice(of data: Data, for engine: Engine) -> Data? { engine == .i386 ? i386Slice(of: data) : x86_64Slice(of: data) }

    static func isMachO(_ url: URL) -> Bool {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return false }
        defer { handle.closeFile() }
        let head = handle.readData(ofLength: 4)
        return [fatMagic, magic32, magic64].contains(read32(head, 0, bigEndian: true))
            || [magic32, magic64].contains(read32(head, 0, bigEndian: false))
    }

    /// The architectures alone: `inspect` reads through a whole program.
    private static func architectures(of url: URL) -> MachOInfo {
        var info = MachOInfo()
        guard let handle = try? FileHandle(forReadingFrom: url) else { return info }
        defer { handle.closeFile() }
        let head = handle.readData(ofLength: 4096)
        guard head.count >= 28 else { return info }
        let little = read32(head, 0, bigEndian: false), big = read32(head, 0, bigEndian: true)
        if head.starts(with: codeFragmentStart) {
            info.architectures = [.ppc]
        } else if big == fatMagic {
            let count = Int(read32(head, 4, bigEndian: true))
            if count > 0, count <= 32 { info.architectures = Set((0..<count).map { arch(read32(head, 8 + $0 * 20, bigEndian: true)) }) }
        } else if [magic32, magic64].contains(little) || [magic32, magic64].contains(big) {
            info.architectures = [arch(read32(head, 4, bigEndian: big == magic32 || big == magic64))]
        }
        return info
    }

    /// Whether a program's header names one of these, such as a library that it loads
    static func names(in url: URL, anyOf names: [String]) -> Bool {
        guard let data = try? Data(contentsOf: url, options: .alwaysMapped), data.count >= 28 else { return false }
        var starts = [0]
        if read32(data, 0, bigEndian: true) == fatMagic {
            let count = min(Int(read32(data, 4, bigEndian: true)), 32, (data.count - 8) / 20)
            starts = (0..<count).map { Int(read32(data, 8 + $0 * 20 + 8, bigEndian: true)) }
        }
        return starts.contains { start in
            guard start + 28 <= data.count else { return false }
            let isBig = [magic32, magic64].contains(read32(data, start, bigEndian: true))
            let header = data[start..<min(data.count, start + 32 + Int(read32(data, start + 20, bigEndian: isBig)))]
            return names.contains { header.range(of: Data($0.utf8)) != nil }
        }
    }

    static func isPowerPCOnly(_ url: URL) -> Bool { architectures(of: url).isPowerPCOnly }

    /// The one that counts on this Mac, by name
    static func architecture(of url: URL?) -> String? {
        guard let found = url.map(architectures)?.architectures else { return nil }
        #if arch(arm64)
        let order: [MachOInfo.Arch] = [.arm64, .x86_64, .i386, .ppc, .ppc64]
        #else
        let order: [MachOInfo.Arch] = [.x86_64, .i386, .ppc, .ppc64, .arm64]
        #endif
        return order.first(where: found.contains)?.name
    }

    private static func eachCommand(of slice: Data, _ body: (_ command: UInt32, _ at: Int, _ size: Int) -> Bool) {
        var cursor = read32(slice, 0, bigEndian: false) == magic64 ? 32 : 28
        for _ in 0..<min(Int(read32(slice, 16, bigEndian: false)), 4096) {
            let size = Int(read32(slice, cursor + 4, bigEndian: false))
            guard size >= 8, cursor + size <= slice.count, body(read32(slice, cursor, bigEndian: false), cursor, size) else { return }
            cursor += size
        }
    }

    static func hasRoomForSignature(_ slice: Data) -> Bool {
        let wide = read32(slice, 0, bigEndian: false) == magic64
        let end = (wide ? 32 : 28) + Int(read32(slice, 20, bigEndian: false))
        var isSigned = false, first = slice.count
        eachCommand(of: slice) { command, cursor, _ in
            isSigned = isSigned || command == 0x1d
            if command == (wide ? 0x19 : 1) {
                for section in 0..<Int(read32(slice, cursor + (wide ? 64 : 48), bigEndian: false)) {
                    let at = cursor + (wide ? 72 + section * 80 : 56 + section * 68)
                    let offset = Int(read32(slice, at + (wide ? 48 : 40), bigEndian: false))
                    if offset > 0, read32(slice, at + (wide ? 64 : 56), bigEndian: false) & 0xff != 1 { first = min(first, offset) }
                }
            }
            return !isSigned
        }
        return isSigned || first - end >= 16
    }

    /// The version of the SDK that a 64-bit Intel program was made with: 0x000A0E00 is 10.14.
    static func sdk(of url: URL) -> UInt32? {
        guard let data = try? Data(contentsOf: url, options: .alwaysMapped), let slice = x86_64Slice(of: data) else { return nil }
        var written: UInt32 = 0, system: UInt32 = 0
        eachCommand(of: slice) { command, at, size in
            switch command {
            case 0x32: written = read32(slice, at + 16, bigEndian: false)
            case 0x24: written = read32(slice, at + 12, bigEndian: false)
            case 0xc:
                let name = slice[(slice.startIndex + at + min(Int(read32(slice, at + 8, bigEndian: false)), size))..<(slice.startIndex + at + size)]
                if name.prefix(while: { $0 != 0 }).elementsEqual("/usr/lib/libSystem.B.dylib".utf8) { system = read32(slice, at + 16, bigEndian: false) }
            default: break
            }
            return true
        }
        if written != 0 { return written }
        // Before 10.8 it wasn't written down. macOS takes it from the version of libSystem then.
        let versions: [(system: UInt32, sdk: UInt32)] = [(0x0058_0103, 0x000A_0400), (0x006F_0000, 0x000A_0500), (0x007B_0000, 0x000A_0600),
                                                         (0x009F_0000, 0x000A_0700), (0x00A9_0300, 0x000A_0800), (0x04AD_0000, 0x000A_0900)]
        return versions.last { $0.system <= system }?.sdk
    }

    /// Writes that version into the runtime. Its signature is void after that.
    static func setSDK(_ version: UInt32, in program: inout Data) {
        var place: Int?
        eachCommand(of: program) { command, at, _ in
            if command == 0x32 { place = at + 16 }
            return place == nil
        }
        guard let at = place else { return }
        program.replaceSubrange((program.startIndex + at)..<(program.startIndex + at + 4), with: withUnsafeBytes(of: version.littleEndian) { Data($0) })
    }

    /// Gives the code for each processor in a program another UUID. Its signature is void after that.
    static func setUUIDs(in program: inout Data, to uuid: (_ old: Data) -> Data) {
        var starts = [0]
        if read32(program, 0, bigEndian: true) == fatMagic {
            starts = (0..<min(Int(read32(program, 4, bigEndian: true)), 32)).map { Int(read32(program, 16 + $0 * 20, bigEndian: true)) }
        }
        for start in starts where start < program.count {
            let slice = program[(program.startIndex + start)...]
            var place: Int?
            eachCommand(of: slice) { command, at, _ in
                if command == 0x1b { place = slice.startIndex + at + 8 }
                return place == nil
            }
            if let at = place { program.replaceSubrange(at..<(at + 16), with: uuid(slice[at..<(at + 16)])) }
        }
    }

    /// What tells two builds of a program or library apart and stays the same when it is signed: its identifier and the places of its
    /// sections. nil without code for 32-bit Intel Macs or, on Apple silicon, for 64-bit ones alone.
    static func build(of url: URL) -> Data? {
        guard let data = try? Data(contentsOf: url, options: .alwaysMapped) else { return nil }
        var code = i386Slice(of: data)
        #if arch(arm64)
        if code == nil, let info = inspect(data), !info.runsNatively { code = x86_64Slice(of: data) }
        #endif
        guard let slice = code else { return nil }
        let segment: UInt32 = read32(slice, 0, bigEndian: false) == magic64 ? 0x19 : 1
        var found = Data()
        eachCommand(of: slice) { command, at, size in
            let bytes = slice[(slice.startIndex + at)..<(slice.startIndex + at + size)]
            if command == 0x1b || command == segment && !bytes.dropFirst(8).starts(with: Data("__LINKEDIT".utf8)) { found.append(bytes) }
            return true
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

    private static func scanX86_64(_ slice: Data, into info: inout MachOInfo) {
        info.isProgram = read32(slice, 12, bigEndian: false) == 2
        guard info.isProgram, read32(slice, 24, bigEndian: false) & 0x0020_0000 == 0 else { return }
        eachCommand(of: slice) { command, at, _ in
            guard command == 0x19 else { return true }
            let word = { (offset: Int) in UInt64(read32(slice, at + offset, bigEndian: false)) | UInt64(read32(slice, at + offset + 4, bigEndian: false)) << 32 }
            // a segment that nothing may touch keeps addresses free
            let isFree = word(32) == 0 || word(48) == 0 && word(56) == 0
            if !isFree, word(24) < 0x1_0000_0000 { info.needsLowMemory = true }
            return true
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
