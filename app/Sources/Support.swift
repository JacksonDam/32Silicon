import AppKit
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

    static func copy(_ source: URL, to destination: URL) throws {
        if run("/bin/cp", ["-Rpc", source.path, destination.path]).succeeded { return }
        try? FileManager.default.removeItem(at: destination)
        let result = run("/usr/bin/ditto", [source.path, destination.path])
        guard result.succeeded else { throw ToolError("Could not copy \(source.lastPathComponent): \(result.output)") }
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
        run("/usr/bin/xattr", ["-cr", bundle.path])
        var reason = "it has 32-bit code that can't hold a signature"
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

    /// macOS only checks the program it starts, so an app that can't be sealed as a whole still runs when that program is signed.
    private static func signRuntimeOnly(in bundle: URL) throws {
        let fileManager = FileManager.default
        guard let info = BundleInfo(bundle) else { throw ToolError("Its Info.plist can't be read.") }
        var names = (info.plist["S32GuestImages"] as? [String: String] ?? [:]).keys.sorted()
        if info.guestImage != nil || info.guestApp != nil, let name = info.executableName { names.append(name) }
        guard !names.isEmpty else { throw ToolError("It has no 32Silicon runtime.") }
        let work = fileManager.temporaryDirectory.appendingPathComponent("32silicon-sign-\(UUID().uuidString)")
        try fileManager.createDirectory(at: work, withIntermediateDirectories: true)
        defer { try? fileManager.removeItem(at: work) }
        try? fileManager.removeItem(at: bundle.appendingPathComponent("Contents/_CodeSignature"))
        for name in names {
            let program = work.appendingPathComponent(name)
            try fileManager.copyItem(at: Runtime.executable, to: program)
            run("/usr/bin/xattr", ["-c", program.path])
            let identifier = name == info.executableName ? info.identifier ?? name : name
            let signed = run("/usr/bin/codesign", ["--force", "--sign", "-", "--identifier", identifier, program.path])
            guard signed.succeeded else { throw ToolError(signed.output.trimmingCharacters(in: .whitespacesAndNewlines)) }
            let target = bundle.appendingPathComponent("Contents/MacOS/\(name)")
            if fileManager.fileExists(atPath: target.path) { try fileManager.removeItem(at: target) }
            try fileManager.moveItem(at: program, to: target)
        }
    }

    /// codesign adds a load command to each nested program and library, and writes over the code of one with no room for it.
    /// What a changed helper app keeps in SharedSupport it only seals.
    private static func hasUnsignableCode(_ bundle: URL) -> Bool {
        for folder in ["MacOS", "Frameworks", "PlugIns", "SharedFrameworks", "Helpers", "XPCServices", "Library"] {
            let directory = bundle.appendingPathComponent("Contents/\(folder)")
            let files = FileManager.default.enumerator(at: directory, includingPropertiesForKeys: [.isRegularFileKey])
            while let file = files?.nextObject() as? URL {
                guard (try? file.resourceValues(forKeys: [.isRegularFileKey]))?.isRegularFile == true,
                      !file.path.contains("/SharedSupport/32Silicon/"),
                      MachOFile.isMachO(file), let data = try? Data(contentsOf: file, options: .alwaysMapped),
                      let slice = MachOFile.i386Slice(of: data) else { continue }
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
    private static func repairFramework(_ framework: URL) {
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
    var guestImage: String? { plist["S32GuestImage"] as? String }
    var guestApp: String? { plist["S32GuestApp"] as? String }

    var icon: NSImage {
        NSWorkspace.shared.icon(forFile: url.path)
    }

    static func allowOnThisMac(_ plist: inout [String: Any]) {
        if plist["S32MinimumSystemVersion"] == nil { plist["S32MinimumSystemVersion"] = plist["LSMinimumSystemVersion"] }
        plist["LSMinimumSystemVersion"] = "10.15"
        for key in ["LSArchitecturePriority", "LSRequiresNativeExecution", "LSPrefersPPC", "LSPrefersCarbon"] {
            plist.removeValue(forKey: key)
        }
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

enum Runtime {
    static var directory: URL {
        if let override = ProcessInfo.processInfo.environment["S32_APP_RUNTIME"] {
            return URL(fileURLWithPath: override)
        }
        return Bundle.main.resourceURL!.appendingPathComponent("Runtime")
    }

    static var executable: URL { directory.appendingPathComponent("32silicon") }
    static var guestLibraries: URL { directory.appendingPathComponent("i386") }
    static var sourceStarter: URL { guestLibraries.appendingPathComponent("source-start") }

    static func check() throws {
        #if arch(arm64)
        let library = "libs32host.dylib"
        #else
        let library = "libs32.dylib"
        #endif
        guard FileManager.default.isExecutableFile(atPath: executable.path),
              FileManager.default.fileExists(atPath: guestLibraries.appendingPathComponent(library).path) else {
            throw ToolError("This copy of 32Silicon is missing its runtime. Download it again.")
        }
    }

    static func installLibraries(beside support: URL) throws {
        let fileManager = FileManager.default
        try fileManager.createDirectory(at: support, withIntermediateDirectories: true)
        let libraries = support.appendingPathComponent("Runtime")
        if fileManager.fileExists(atPath: libraries.path) { try fileManager.removeItem(at: libraries) }
        try Shell.copy(guestLibraries, to: libraries)
    }

    static func install(into contents: URL, executableName: String) throws {
        let fileManager = FileManager.default
        try installLibraries(beside: contents.appendingPathComponent("SharedSupport/32Silicon"))
        let macOS = contents.appendingPathComponent("MacOS")
        try fileManager.createDirectory(at: macOS, withIntermediateDirectories: true)
        let launcher = macOS.appendingPathComponent(executableName)
        if fileManager.fileExists(atPath: launcher.path) { try fileManager.removeItem(at: launcher) }
        try fileManager.copyItem(at: executable, to: launcher)
    }
}
