import AppKit
import CryptoKit
import Foundation

struct ToolError: LocalizedError {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }
}

struct ProcessResult {
    let status: Int32
    let output: String
    var succeeded: Bool { status == 0 }
}

enum Shell {
    @discardableResult
    static func run(_ tool: String, _ arguments: [String], environment: [String: String]? = nil,
                    onLine: ((String) -> Void)? = nil) -> ProcessResult {
        let process = Process()
        let pipe = Pipe()
        process.executableURL = URL(fileURLWithPath: tool)
        process.arguments = arguments
        process.standardOutput = pipe
        process.standardError = pipe
        process.standardInput = FileHandle.nullDevice
        if let environment = environment {
            process.environment = ProcessInfo.processInfo.environment.merging(environment) { _, new in new }
        }
        var collected = Data()
        let lock = NSLock()
        pipe.fileHandleForReading.readabilityHandler = { handle in
            let chunk = handle.availableData
            guard !chunk.isEmpty else { return }
            lock.lock()
            collected.append(chunk)
            lock.unlock()
            if let onLine = onLine {
                String(decoding: chunk, as: UTF8.self).split(separator: "\n").forEach { onLine(String($0)) }
            }
        }
        do {
            try process.run()
        } catch {
            pipe.fileHandleForReading.readabilityHandler = nil
            return ProcessResult(status: -1, output: error.localizedDescription)
        }
        process.waitUntilExit()
        pipe.fileHandleForReading.readabilityHandler = nil
        lock.lock()
        collected.append(pipe.fileHandleForReading.readDataToEndOfFile())
        let text = String(decoding: collected, as: UTF8.self)
        lock.unlock()
        return ProcessResult(status: process.terminationStatus, output: text)
    }

    static func realPath(_ url: URL) -> String {
        guard let path = realpath(url.path, nil) else { return url.standardizedFileURL.path }
        defer { free(path) }
        return String(cString: path)
    }

    /// The files of all programs that run now. A program can call itself anything, so `ps` doesn't do.
    static func runningPrograms() -> [String] {
        var processes = [pid_t](repeating: 0, count: Int(proc_listallpids(nil, 0)) + 200)
        let count = proc_listallpids(&processes, Int32(processes.count * MemoryLayout<pid_t>.size))
        var path = [CChar](repeating: 0, count: 4 * Int(MAXPATHLEN))
        return processes.prefix(max(0, Int(count))).compactMap { process in
            proc_pidpath(process, &path, UInt32(path.count)) > 0 ? String(cString: path) : nil
        }
    }

    static func copy(_ source: URL, to destination: URL) throws {
        if run("/bin/cp", ["-Rpc", source.path, destination.path]).succeeded { return }
        try? FileManager.default.removeItem(at: destination)
        let result = run("/usr/bin/ditto", [source.path, destination.path])
        guard result.succeeded else { throw ToolError("Could not copy \(source.lastPathComponent): \(result.output)") }
    }

    /// Adds what a folder holds to another one, in place of what has the same name there and isn't newer than `date`.
    static func merge(_ source: URL, into destination: URL, keepingNewerThan date: Date = .distantFuture) throws {
        let fileManager = FileManager.default
        for name in try fileManager.contentsOfDirectory(atPath: source.path) {
            let item = source.appendingPathComponent(name), target = destination.appendingPathComponent(name)
            let kind = { (url: URL) in try? fileManager.attributesOfItem(atPath: url.path) }
            if let there = kind(target) {
                if there[.type] as? FileAttributeType == .typeDirectory, kind(item)?[.type] as? FileAttributeType == .typeDirectory {
                    try merge(item, into: target, keepingNewerThan: date)
                    continue
                }
                if let changed = there[.modificationDate] as? Date, changed > date { continue }
                try fileManager.removeItem(at: target)
            }
            do {
                try fileManager.copyItem(at: item, to: target)
            } catch {
                throw ToolError("Could not copy \(name): \(error.localizedDescription)")
            }
        }
    }

    /// Lets two items beside each other change places, in one step where the disk's format has one.
    static func exchange(_ new: URL, _ old: URL) throws {
        if renamex_np(new.path, old.path, UInt32(RENAME_SWAP)) == 0 { return }
        let reason = errno
        guard reason == ENOTSUP || reason == EINVAL else { throw NSError(domain: NSPOSIXErrorDomain, code: Int(reason)) }
        let fileManager = FileManager.default
        let aside = new.deletingLastPathComponent().appendingPathComponent("." + UUID().uuidString)
        try fileManager.moveItem(at: old, to: aside)
        do {
            try fileManager.moveItem(at: new, to: old)
        } catch {
            try? fileManager.moveItem(at: aside, to: old)
            throw error
        }
        try? fileManager.moveItem(at: aside, to: new)
    }

    /// macOS gives up when something of the same name goes to the Trash at that moment.
    @discardableResult
    static func trash(_ item: URL) throws -> URL? {
        var trashed: NSURL?
        for wait in [0.1, 0.5] {
            if (try? FileManager.default.trashItem(at: item, resultingItemURL: &trashed)) != nil { return trashed as URL? }
            Thread.sleep(forTimeInterval: wait)
        }
        try FileManager.default.trashItem(at: item, resultingItemURL: &trashed)
        return trashed as URL?
    }

    static func sign(_ bundle: URL) throws {
        let fileManager = FileManager.default
        let loose = ((try? fileManager.contentsOfDirectory(atPath: bundle.path)) ?? []).filter { $0 != "Contents" }
        if !loose.isEmpty {
            let keep = bundle.appendingPathComponent("Contents/SharedSupport/32Silicon/Root")
            try fileManager.createDirectory(at: keep, withIntermediateDirectories: true)
            for name in loose where name != ".DS_Store" {
                let target = keep.appendingPathComponent(name)
                if fileManager.fileExists(atPath: target.path) { try fileManager.removeItem(at: target) }
                try fileManager.moveItem(at: bundle.appendingPathComponent(name), to: target)
            }
            try? fileManager.removeItem(at: bundle.appendingPathComponent(".DS_Store"))
        }
        repairFrameworks(in: bundle.appendingPathComponent("Contents/Frameworks"))
        let forks = try ResourceForks(of: bundle)
        defer { forks.discard() }
        run("/usr/bin/xattr", ["-cr", bundle.path])
        try seal(bundle)
        try forks.putBack()
    }

    private static func seal(_ bundle: URL) throws {
        var reason = "it has code that can't hold a signature"
        if !hasUnsignableCode(bundle) {
            let result = run("/usr/bin/codesign", ["--force", "--deep", "--sign", "-", bundle.path])
            if result.succeeded { return }
            reason = result.output.trimmingCharacters(in: .whitespacesAndNewlines)
        }
        do {
            try signRuntimeOnly(in: bundle)
        } catch {
            throw ToolError("Could not sign \(bundle.lastPathComponent): \(reason)\n\(error.localizedDescription)")
        }
    }

    /// codesign refuses files with resource forks or Finder information, where old programs have their pictures and sounds.
    private struct ResourceForks {
        private let bundle: URL, store: URL
        private var kept: [(path: String, stored: String, mode: mode_t?)] = []

        init(of bundle: URL) throws {
            let fileManager = FileManager.default
            self.bundle = bundle
            store = bundle.deletingLastPathComponent().appendingPathComponent(".32silicon-forks-\(UUID().uuidString)")
            for path in [""] + (fileManager.enumerator(atPath: bundle.path)?.compactMap { $0 as? String } ?? []) {
                let file = bundle.appendingPathComponent(path).path
                guard Self.has(file) else { continue }
                if kept.isEmpty { try fileManager.createDirectory(at: store, withIntermediateDirectories: true) }
                let stored = store.appendingPathComponent("\(kept.count)").path
                var isFolder: ObjCBool = false
                // what Finder notes about a folder doesn't fit a file
                let isMade = fileManager.fileExists(atPath: file, isDirectory: &isFolder) && isFolder.boolValue
                    ? mkdir(stored, 0o700) == 0 : fileManager.createFile(atPath: stored, contents: nil)
                guard isMade, copyfile(file, stored, nil, copyfile_flags_t(COPYFILE_XATTR | COPYFILE_NOFOLLOW)) == 0 else { throw Self.failure(path) }
                removexattr(stored, "com.apple.quarantine", 0)
                var info = stat()
                let readOnly = lstat(file, &info) == 0 && info.st_mode & S_IWUSR == 0 && chmod(file, info.st_mode & 0o7777 | S_IWUSR) == 0
                kept.append((path, stored, readOnly ? info.st_mode & 0o7777 : nil))
            }
        }

        func putBack() throws {
            for (path, stored, mode) in kept {
                let file = bundle.appendingPathComponent(path).path
                guard FileManager.default.fileExists(atPath: file) else { continue }
                if !Self.has(file), copyfile(stored, file, nil, copyfile_flags_t(COPYFILE_XATTR | COPYFILE_NOFOLLOW)) != 0 { throw Self.failure(path) }
                if let mode = mode { chmod(file, mode) }
            }
        }

        func discard() { if !kept.isEmpty { try? FileManager.default.removeItem(at: store) } }

        private static func has(_ file: String) -> Bool {
            ["com.apple.ResourceFork", "com.apple.FinderInfo"].contains { (name: String) in getxattr(file, name, nil, 0, 0, XATTR_NOFOLLOW) > 0 }
        }

        private static func failure(_ path: String) -> Error {
            ToolError("Could not keep the resources of \((path as NSString).lastPathComponent): \(String(cString: strerror(errno)))")
        }
    }

    /// Signs a program by itself, outside of the app it belongs to: inside, codesign would seal the whole app.
    static func signed(_ name: String, identifier: String, write: (URL) throws -> Void, to target: URL) throws {
        let fileManager = FileManager.default
        let work = fileManager.temporaryDirectory.appendingPathComponent("32silicon-sign-\(UUID().uuidString)")
        try fileManager.createDirectory(at: work, withIntermediateDirectories: true)
        defer { try? fileManager.removeItem(at: work) }
        let program = work.appendingPathComponent(name)
        try write(program)
        try fileManager.setAttributes([.posixPermissions: 0o755], ofItemAtPath: program.path)
        run("/usr/bin/xattr", ["-c", program.path])
        let result = run("/usr/bin/codesign", ["--force", "--sign", "-", "--identifier", identifier, program.path])
        guard result.succeeded else { throw ToolError(result.output.trimmingCharacters(in: .whitespacesAndNewlines)) }
        if fileManager.fileExists(atPath: target.path) { try fileManager.removeItem(at: target) }
        try fileManager.moveItem(at: program, to: target)
    }

    /// macOS only checks the program it starts, so an app that can't be sealed as a whole still runs when that program is signed.
    private static func signRuntimeOnly(in bundle: URL) throws {
        let fileManager = FileManager.default
        guard let info = BundleInfo(bundle) else { throw ToolError("Its Info.plist can't be read.") }
        var names = (info.plist["S32GuestImages"] as? [String: String] ?? [:]).keys.sorted()
        if info.guestImage != nil || info.guestApp != nil, let name = info.executableName { names.append(name) }
        guard !names.isEmpty else { throw ToolError("It has no 32Silicon runtime.") }
        try? fileManager.removeItem(at: bundle.appendingPathComponent("Contents/_CodeSignature"))
        for name in names {
            let target = bundle.appendingPathComponent("Contents/MacOS/\(name)")
            try signed(name, identifier: name == info.executableName ? info.identifier ?? name : name, write: {
                try fileManager.copyItem(at: target, to: $0)
            }, to: target)
        }
    }

    /// codesign adds a load command to each nested program and library, and writes over the code of one with no room for it.
    /// What a changed helper app keeps in SharedSupport it only seals.
    private static func hasUnsignableCode(_ bundle: URL) -> Bool {
        let engine = BundleInfo(bundle)?.engine
        for folder in ["MacOS", "Frameworks", "PlugIns", "SharedFrameworks", "Helpers", "XPCServices", "Library"] {
            let directory = bundle.appendingPathComponent("Contents/\(folder)")
            if (try? FileManager.default.destinationOfSymbolicLink(atPath: directory.path)) != nil { continue }
            let files = FileManager.default.enumerator(at: directory, includingPropertiesForKeys: [.isRegularFileKey])
            while let file = files?.nextObject() as? URL {
                guard (try? file.resourceValues(forKeys: [.isRegularFileKey]))?.isRegularFile == true,
                      !file.path.contains("/SharedSupport/32Silicon/"),
                      MachOFile.isMachO(file), let data = try? Data(contentsOf: file, options: .alwaysMapped),
                      let slice = MachOFile.i386Slice(of: data) ?? (engine == .x86_64 ? MachOFile.x86_64Slice(of: data) : nil) else { continue }
                if !MachOFile.hasRoomForSignature(slice) { return true }
            }
        }
        return false
    }

    static func repairFrameworks(in directory: URL) {
        for name in (try? FileManager.default.contentsOfDirectory(atPath: directory.path)) ?? [] where name.hasSuffix(".framework") {
            repairFramework(directory.appendingPathComponent(name))
        }
    }

    /// Puts back the links that a framework loses when it is copied by something that doesn't keep them.
    static func repairFramework(_ framework: URL) {
        let fileManager = FileManager.default
        let versions = framework.appendingPathComponent("Versions")
        let current = versions.appendingPathComponent("Current")
        let isLink = { (url: URL) in (try? fileManager.destinationOfSymbolicLink(atPath: url.path)) != nil }
        let folders = { () -> [String] in
            ((try? fileManager.contentsOfDirectory(atPath: versions.path)) ?? []).filter {
                !$0.hasPrefix(".") && $0 != "Current" && !isLink(versions.appendingPathComponent($0))
            }.sorted()
        }
        var isDirectory: ObjCBool = false
        let exists = fileManager.fileExists(atPath: current.path, isDirectory: &isDirectory)
        if !(isLink(current) && exists) {
            var target = folders().last
            if exists, isDirectory.boolValue {
                if let same = folders().first(where: {
                    fileManager.contentsEqual(atPath: versions.appendingPathComponent($0).path, andPath: current.path)
                }) {
                    target = same
                } else if target == nil {
                    try? fileManager.moveItem(at: current, to: versions.appendingPathComponent("A"))
                    target = "A"
                } else {
                    return
                }
            } else if exists, let text = try? String(contentsOf: current, encoding: .utf8),
                      folders().contains(text.trimmingCharacters(in: .whitespacesAndNewlines)) {
                target = text.trimmingCharacters(in: .whitespacesAndNewlines)
            }
            guard let version = target else { return }
            try? fileManager.removeItem(at: current)
            try? fileManager.createSymbolicLink(atPath: current.path, withDestinationPath: version)
        }
        let inside = current.resolvingSymlinksInPath()
        for item in (try? fileManager.contentsOfDirectory(atPath: inside.path)) ?? []
        where !item.hasPrefix(".") && item != "_CodeSignature" {
            let top = framework.appendingPathComponent(item), path = "Versions/Current/\(item)"
            if isLink(top), fileManager.fileExists(atPath: top.path) { continue }
            let same = fileManager.contentsEqual(atPath: top.path, andPath: inside.appendingPathComponent(item).path)
            let written = (try? String(contentsOf: top, encoding: .utf8)) == path
            if isLink(top) || same || written { try? fileManager.removeItem(at: top) }
            if !fileManager.fileExists(atPath: top.path) {
                try? fileManager.createSymbolicLink(atPath: top.path, withDestinationPath: path)
            }
        }
        repairFrameworks(in: inside.appendingPathComponent("Frameworks"))
    }

    static func thinI386(_ data: Data, to destination: URL) throws {
        guard let slice = MachOFile.i386Slice(of: data) else {
            throw ToolError("\(destination.lastPathComponent) has no 32-bit Intel code.")
        }
        try (MachOFile.holdsMoreThanPrograms(data) ? data : slice).write(to: destination)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: destination.path)
    }
}

/// A hidden folder beside an app, on the same disk, where its next version is made. Nothing else changes until that is complete.
/// Whoever has it is the only one that changes the app, also among other windows and commands.
final class WorkFolder {
    let url: URL
    private let lock: Int32

    init(beside item: URL) throws {
        let parent = item.deletingLastPathComponent(), name = item.deletingPathExtension().lastPathComponent
        url = parent.appendingPathComponent(".\(name).32silicon-work")
        do {
            lock = try WorkFolder.take(url)
        } catch let error as POSIXError {
            throw ToolError("Nothing was changed, because 32Silicon " + (error.code == .EWOULDBLOCK
                ? "is already working on \(name)." : "can't write to \(parent.path): \(String(cString: strerror(error.code.rawValue)))"))
        }
        // left by one that was stopped
        for name in (try? FileManager.default.contentsOfDirectory(atPath: url.path)) ?? [] { remove(self.item(name)) }
    }

    private static func take(_ url: URL) throws -> Int32 {
        let failure = { POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
        var turns = 0
        while true {
            turns += 1
            if mkdir(url.path, 0o755) != 0, errno != EEXIST { throw failure() }
            let folder = open(url.path, O_RDONLY | O_DIRECTORY | O_CLOEXEC)
            if folder < 0, errno == ENOENT, turns < 100 { continue }
            if folder < 0 { throw failure() }
            if flock(folder, LOCK_EX | LOCK_NB) != 0, errno == EWOULDBLOCK {
                close(folder)
                throw POSIXError(.EWOULDBLOCK)
            }
            // the one that had it before may have removed it since
            var mine = stat(), there = stat()
            if fstat(folder, &mine) != 0 || stat(url.path, &there) == 0 && mine.st_ino == there.st_ino || turns == 100 { return folder }
            close(folder)
        }
    }

    func item(_ name: String) -> URL { url.appendingPathComponent(name) }

    func remove() {
        remove(url)
        close(lock)
    }

    private func remove(_ url: URL) {
        if (try? FileManager.default.removeItem(at: url)) != nil { return }
        Shell.run("/bin/chmod", ["-R", "u+rwX", url.path])
        try? FileManager.default.removeItem(at: url)
    }
}

struct BundleInfo {
    let url: URL
    let plist: [String: Any]

    init?(_ url: URL) {
        let plistURL = url.appendingPathComponent("Contents/Info.plist")
        guard let data = try? Data(contentsOf: plistURL),
              let plist = try? PropertyListSerialization.propertyList(from: data, options: [], format: nil) as? [String: Any]
        else { return nil }
        self.url = url
        self.plist = plist
    }

    var name: String {
        for key in ["CFBundleDisplayName", "CFBundleName"] {
            if let value = plist[key] as? String, !value.trimmingCharacters(in: .whitespaces).isEmpty { return value }
        }
        return url.deletingPathExtension().lastPathComponent
    }

    var fileName: String { url.deletingPathExtension().lastPathComponent }

    /// What Finder shows instead of the file's name. An exported app has no names in other languages, but the app in it may.
    static func localName(of app: URL) -> String? {
        let file = app.deletingPathExtension().lastPathComponent
        let inside = BundleInfo(app)?.guestApp.map { app.appendingPathComponent("Contents/" + $0) }
        return [app, inside].compactMap { $0 }.filter { $0.deletingPathExtension().lastPathComponent == file }.lazy.map { app in
            let name = FileManager.default.displayName(atPath: app.path)
            return name.lowercased().hasSuffix(".app") ? String(name.dropLast(4)) : name
        }.first { !$0.isEmpty && $0 != file }
    }

    var identifier: String? { plist["CFBundleIdentifier"] as? String }
    var version: String? { plist["CFBundleShortVersionString"] as? String ?? plist["CFBundleVersion"] as? String }
    var executableName: String? {
        if let name = plist["CFBundleExecutable"] as? String { return name }
        let path = url.appendingPathComponent("Contents/MacOS/\(fileName)").path
        return FileManager.default.isExecutableFile(atPath: path) ? fileName : nil
    }
    var executableURL: URL? {
        executableName.map { url.appendingPathComponent("Contents/MacOS/\($0)") }
    }
    /// Whether 32Silicon patched or exported it.
    var isMade: Bool { plist.keys.contains(where: Diagnostics.guestKeys.contains) }
    /// What runs an app that 32Silicon made.
    var engine: Engine { (plist["S32Treatment"] as? String)?.hasPrefix(Engine.x86_64.rawValue) == true ? .x86_64 : .i386 }
    var isMacProtect: Bool { plist["S32Treatment"] as? String == "macprotect" }
    /// Many older games name no category. They open no documents, and draw with one of these.
    var isGame: Bool {
        if let inside = guestApp.flatMap({ BundleInfo(url.appendingPathComponent("Contents/" + $0)) }) { return inside.isGame }
        if let category = plist["LSApplicationCategoryType"] as? String { return category.contains("game") }
        guard plist["CFBundleDocumentTypes"] == nil, let program = executableURL else { return false }
        return MachOFile.names(in: program, anyOf: ["/OpenGL.framework/", "SDL", "/DrawSprocket.framework/"])
    }
    var guestImage: String? { plist["S32GuestImage"] as? String }
    var guestApp: String? { plist["S32GuestApp"] as? String }

    var icon: NSImage {
        NSWorkspace.shared.icon(forFile: url.path)
    }

    static func allowOnThisMac(_ plist: inout [String: Any], with engine: Engine) {
        for key in ["LSArchitecturePriority", "LSRequiresNativeExecution", "LSPrefersPPC", "LSPrefersCarbon"] {
            plist.removeValue(forKey: key)
        }
        guard engine == .i386 else { return }  // AppKit draws a program's windows by its least version
        if plist["S32MinimumSystemVersion"] == nil { plist["S32MinimumSystemVersion"] = plist["LSMinimumSystemVersion"] }
        plist["LSMinimumSystemVersion"] = engine.leastSystem
        allowPlainAddresses(&plist)
    }

    static func allowPlainAddresses(_ plist: inout [String: Any]) {
        if plist["NSAppTransportSecurity"] == nil { plist["NSAppTransportSecurity"] = ["NSAllowsArbitraryLoads": true] }
    }

    static func write(_ plist: [String: Any], to bundle: URL) throws {
        let data = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
        try data.write(to: bundle.appendingPathComponent("Contents/Info.plist"), options: .atomic)
    }
}

/// What runs a program: 32silicon the 32-bit Intel ones, x64silicon those that are for 64-bit Intel Macs only.
enum Engine: String, CaseIterable {
    case i386, x86_64

    var architecture: String? { MachOInfo.Arch(rawValue: rawValue)?.name }

    /// Whether this one has to run a program, since the Mac can't. An app keeps to one for all of its programs.
    func runs(_ machO: MachOInfo) -> Bool {
        if machO.runsNatively || !machO.isProgram { return false }
        return self == .i386 ? machO.isLegacyIntel : Engine.hasX86_64 && machO.architectures.contains(.x86_64) && !machO.needsLowMemory
    }

    static let hasX86_64: Bool = {
        #if arch(arm64)
        if #available(macOS 13.0, *) { return true }
        #endif
        return false
    }()

    var leastSystem: String { self == .i386 ? "10.15" : "13.0" }
}

/// The app that a program belongs to, or the folder of a game without one. macOS tells programs apart by their UUID when they want to
/// use the local network, so each gets one that is made from what it is and where it belongs, always the same. It also finds the names
/// of functions by the UUID, for crash reports, so the runtime's counts too: another version has others.
struct ProgramOwner {
    private let folder: String, names: [String]

    init(_ folder: URL, named name: String? = nil, identifier: String? = nil) {
        self.folder = folder.path
        names = [name ?? folder.lastPathComponent, identifier ?? ""]
    }

    fileprivate func uuid(of program: URL, for image: URL, runtime: Data) -> Data {
        var hash = SHA256()
        hash.update(data: runtime)
        for text in names + [String(program.path.dropFirst(folder.count))] { hash.update(data: Data(text.utf8) + [0]) }
        hash.update(data: MachOFile.build(of: image) ?? Data())
        var uuid = Data(hash.finalize().prefix(16))
        uuid[6] = uuid[6] & 0x0f | 0x80
        uuid[8] = uuid[8] & 0x3f | 0x80
        return uuid
    }
}

enum Runtime {
    static var directory: URL {
        if let override = ProcessInfo.processInfo.environment["S32_APP_RUNTIME"] {
            return URL(fileURLWithPath: override)
        }
        return Bundle.main.resourceURL!.appendingPathComponent("Runtime")
    }

    static var executable: URL { executable(.i386) }
    static func executable(_ engine: Engine) -> URL { directory.appendingPathComponent(engine == .i386 ? "32silicon" : "x64silicon") }
    static func libraries(_ engine: Engine) -> URL { directory.appendingPathComponent(engine.rawValue) }
    static let stampName = "Version"
    private static let stamps = Engine.allCases.map { try? String(contentsOf: libraries($0).appendingPathComponent(stampName), encoding: .utf8) }
    static var stamp: String? { stamps[0] }
    static func isMine(_ stamp: String) -> Bool { stamps.contains(stamp) }
    static var sourceStarter: URL { libraries(.i386).appendingPathComponent("source-start") }

    static func check(_ engine: Engine = .i386) throws {
        #if arch(arm64)
        let library = engine == .i386 ? "libs32host.dylib" : "libx64system.dylib"
        #else
        let library = "libs32.dylib"
        #endif
        guard FileManager.default.isExecutableFile(atPath: executable(engine).path),
              FileManager.default.fileExists(atPath: libraries(engine).appendingPathComponent(library).path) else {
            throw ToolError("This copy of 32Silicon is missing its runtime. Download it again.")
        }
    }

    static func installLibraries(_ engine: Engine, beside support: URL) throws {
        let fileManager = FileManager.default
        try fileManager.createDirectory(at: support, withIntermediateDirectories: true)
        let folder = support.appendingPathComponent("Runtime")
        if fileManager.fileExists(atPath: folder.path) { try fileManager.removeItem(at: folder) }
        try Shell.copy(libraries(engine), to: folder)
    }

    static func install(_ engine: Engine, into contents: URL, executableName: String, for image: URL, of owner: ProgramOwner, sharing: Bool = false) throws {
        if !sharing { try installLibraries(engine, beside: contents.appendingPathComponent("SharedSupport/32Silicon")) }
        let macOS = contents.appendingPathComponent("MacOS")
        try FileManager.default.createDirectory(at: macOS, withIntermediateDirectories: true)
        try place(engine, at: macOS.appendingPathComponent(executableName), for: image, of: owner)
    }

    /// Puts the runtime in the place of a program, which is at `image` now. macOS behaves as it did for the SDK that a program was made
    /// with, and takes that from the running file, so the one for 64-bit programs gets the program's version. 32silicon answers for that itself.
    static func place(_ engine: Engine, at target: URL, for image: URL, of owner: ProgramOwner) throws {
        var program = try Data(contentsOf: executable(engine))
        if engine == .x86_64 { MachOFile.setSDK(MachOFile.sdk(of: image) ?? oldestSDK, in: &program) }
        MachOFile.setUUIDs(in: &program) { owner.uuid(of: target, for: image, runtime: $0) }
        try Shell.signed(target.lastPathComponent, identifier: target.lastPathComponent, write: { try program.write(to: $0) }, to: target)
    }

    /// For a program that doesn't tell in any way: the first Mac OS X that had 64-bit programs
    private static let oldestSDK: UInt32 = 0x000A_0400
}
