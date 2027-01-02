import AppKit
import Foundation

enum Treatment: Equatable {
    case plain
    case steamStub
    case valveDRM
    case macProtect(payload: URL, inner: URL?)
    case script
    case noStarter
    case intel64
    case intel64Script

    var summary: String {
        switch self {
        case .plain: return "32-bit Intel app"
        case .script: return "32-bit Intel app started by a script"
        case .noStarter: return "32-bit Intel game without its start program, which 32Silicon adds"
        case .steamStub: return "32-bit Intel app with Steam's ownership check"
        case .valveDRM: return "Uses Steam's DRM; Steam must be running and signed in"
        case .macProtect: return "MacProtect-wrapped; its game code is recovered"
        case .intel64: return "64-bit Intel app"
        case .intel64Script: return "64-bit Intel app started by a script"
        }
    }

    var key: String {
        switch self {
        case .plain: return "plain"
        case .steamStub: return "steam-stub"
        case .valveDRM: return "valve-drm"
        case .macProtect: return "macprotect"
        case .script: return "script"
        case .noStarter: return "no-starter"
        case .intel64: return "x86_64"
        case .intel64Script: return "x86_64-script"
        }
    }

    var engine: Engine { self == .intel64 || self == .intel64Script ? .x86_64 : .i386 }
    var isScript: Bool { self == .script || self == .intel64Script }
}

enum Verdict: Equatable {
    case ready(Treatment)
    case native
    case powerPC
    case unreadable(String)

    var text: String {
        switch self {
        case .ready(let treatment): return treatment.summary
        case .native: return "This app already runs on your Mac, so it doesn't need 32Silicon."
        case .powerPC: return "This is a PowerPC app. \(Guest.what)"
        case .unreadable(let reason): return reason
        }
    }
}

enum Guest {
    static var what: String { Engine.hasX86_64 ? "32Silicon runs Intel apps only." : "32Silicon runs 32-bit Intel apps only." }

    static func otherCode(_ machO: MachOInfo) -> String {
        guard machO.architectures.contains(.x86_64) else { return Engine.hasX86_64 ? "It has no Intel code." : "It has no 32-bit Intel code." }
        return "This is a 64-bit Intel app, which Rosetta runs. " + (machO.needsLowMemory
            ? "32Silicon can't run it, because it needs memory below 4 GB, which macOS keeps free on Apple silicon."
            : "32Silicon runs those on macOS 13 and later only.")
    }

    /// Programs and libraries inside an app that were made for PowerPC Macs only, by their paths in the app. Those that also lie
    /// there for Intel Macs, whatever their version, are left out: some apps bring a folder of libraries for each processor.
    static func powerPCParts(of bundle: URL) -> [String] {
        func name(_ path: String) -> Substring { (path as NSString).lastPathComponent.prefix { $0 != "." } }
        guard let files = FileManager.default.enumerator(at: bundle, includingPropertiesForKeys: [.isRegularFileKey, .isExecutableKey]) else { return [] }
        let base = bundle.standardizedFileURL.path + "/"
        var found: [String] = [], intel = Set<Substring>(), looked = 0
        for case let file as URL in files where looked < 5000 {
            guard let values = try? file.resourceValues(forKeys: [.isRegularFileKey, .isExecutableKey]), values.isRegularFile == true,
                  values.isExecutable == true || file.pathExtension == "dylib" else { continue }
            looked += 1
            let path = file.standardizedFileURL.path
            if MachOFile.isPowerPCOnly(file) {
                found.append(path.hasPrefix(base) ? String(path.dropFirst(base.count)) : file.lastPathComponent)
            } else if MachOFile.isMachO(file) {
                intel.insert(name(path))
            }
        }
        return Array(found.filter { !intel.contains(name($0)) }.sorted().prefix(20))
    }

    static func verdict(for bundle: URL) -> Verdict {
        guard let info = BundleInfo(bundle) else { return .unreadable("This isn't an app bundle.") }
        if let payload = macProtectPayload(in: bundle) { return .ready(.macProtect(payload: payload, inner: macProtectInner(in: bundle))) }
        if let executable = info.executableURL, isScript(executable) {
            let images = programs(in: bundle, besides: executable)
            if images.contains(where: { $0.info.isLegacyIntel && !$0.info.runsNatively }) { return .ready(.script) }
            if images.contains(where: { $0.info.runsNatively }) { return .native }
            if images.contains(where: { Engine.x86_64.runs($0.info) }) { return .ready(.intel64Script) }
            return .unreadable("It's started by a script, and has no \(Engine.hasX86_64 ? "" : "32-bit ")Intel program for it to start.")
        }
        guard let executable = info.executableURL, let machO = MachOFile.inspect(executable) else {
            return .unreadable("Its program file is missing or isn't a Mac program.")
        }
        if machO.isPowerPCOnly { return .powerPC }
        if machO.runsNatively { return .native }
        if !machO.isLegacyIntel, Engine.x86_64.runs(machO) { return .ready(.intel64) }
        guard machO.isLegacyIntel else { return .unreadable(otherCode(machO)) }
        if machO.hasValveDRM { return .ready(.valveDRM) }
        if machO.hasSteamStub { return .ready(.steamStub) }
        return .ready(.plain)
    }

    static func macProtectInner(in bundle: URL) -> URL? {
        guard let inner = macProtectPayload(in: bundle)?.deletingPathExtension().appendingPathExtension("app") else { return nil }
        return FileManager.default.fileExists(atPath: inner.path) ? inner : nil
    }

    static func macProtectPayload(in bundle: URL) -> URL? {
        let resources = bundle.appendingPathComponent("Contents/Resources")
        guard let names = try? FileManager.default.contentsOfDirectory(atPath: resources.path) else { return nil }
        for name in names where name.hasSuffix(".payload") {
            let url = resources.appendingPathComponent(name)
            guard let handle = try? FileHandle(forReadingFrom: url) else { continue }
            let head = handle.readData(ofLength: 4096)
            handle.closeFile()
            if let info = MachOFile.inspect(MachOFile.unswizzleMacProtect(head)), info.isLegacyIntel {
                return url
            }
        }
        return nil
    }

    static func writeImage(from source: URL, treatment: Treatment, to destination: URL, progress: (String) -> Void) throws {
        let fileManager = FileManager.default
        if fileManager.fileExists(atPath: destination.path) { try fileManager.removeItem(at: destination) }
        try fileManager.createDirectory(at: destination.deletingLastPathComponent(), withIntermediateDirectories: true)
        switch treatment {
        case .plain, .steamStub, .valveDRM:
            guard let executable = BundleInfo(source)?.executableURL else { throw ToolError("The app's program is missing.") }
            try Shell.thinI386(try Data(contentsOf: executable), to: destination)
        case .macProtect(let payload, _):
            progress("Recovering the protected game code…")
            try Shell.thinI386(MachOFile.unswizzleMacProtect(try Data(contentsOf: payload)), to: destination)
        case .intel64:
            guard let executable = BundleInfo(source)?.executableURL else { throw ToolError("The app's program is missing.") }
            try Shell.copy(executable.resolvingSymlinksInPath(), to: destination)
        case .script, .intel64Script, .noStarter:
            throw ToolError("The app has no single program image.")
        }
    }

    /// Undoes a patch or an export in a copy of an app, for one whose original isn't kept beside it. Only what belongs to other
    /// processors is gone for good.
    static func unwrap(_ bundle: URL) throws {
        let fileManager = FileManager.default
        let contents = bundle.appendingPathComponent("Contents"), support = contents.appendingPathComponent("SharedSupport/32Silicon")
        guard let info = BundleInfo(bundle) else { throw ToolError("\(bundle.lastPathComponent) can't be read.") }
        var images = info.plist["S32GuestImages"] as? [String: String] ?? [:]
        if let image = info.guestImage, let name = info.executableName { images[name] = image }
        for (name, path) in images.sorted(by: { $0.key < $1.key }) {
            let image = contents.appendingPathComponent(path)
            if isReplaced(contents.appendingPathComponent("MacOS/\(name)")) { continue }
            guard path.hasPrefix("SharedSupport/32Silicon/"), !path.contains(".."), !name.contains("/"), fileManager.fileExists(atPath: image.path) else {
                throw ToolError("\(bundle.lastPathComponent) has lost its program \(name).")
            }
            try replace(contents.appendingPathComponent("MacOS/\(name)"), with: image)
        }
        if !images.isEmpty {
            let list = contents.appendingPathComponent("_CodeSignature/CodeResources")
            let original = support.appendingPathComponent("Original/Contents")
            if fileManager.fileExists(atPath: original.appendingPathComponent("Info.plist").path) {
                try replace(contents.appendingPathComponent("Info.plist"), with: original.appendingPathComponent("Info.plist"))
                if isSealedWithRuntime(list) || !fileManager.fileExists(atPath: list.path) {
                    try replace(list, with: original.appendingPathComponent("_CodeSignature/CodeResources"))
                }
            } else {
                var plist = info.plist.filter { !$0.key.hasPrefix("S32") }
                if info.plist["S32Treatment"] != nil, info.engine == .i386, plist["LSMinimumSystemVersion"] as? String == info.engine.leastSystem {
                    plist["LSMinimumSystemVersion"] = info.plist["S32MinimumSystemVersion"]
                }
                try BundleInfo.write(plist, to: bundle)
                if isSealedWithRuntime(list) { try fileManager.removeItem(at: list.deletingLastPathComponent()) }
            }
        }
        let root = support.appendingPathComponent("Root")
        for name in (try? fileManager.contentsOfDirectory(atPath: root.path)) ?? [] {
            try replace(bundle.appendingPathComponent(name), with: root.appendingPathComponent(name))
        }
        if fileManager.fileExists(atPath: support.path) {
            try fileManager.removeItem(at: support)
            let shared = support.deletingLastPathComponent()
            if (try fileManager.contentsOfDirectory(atPath: shared.path)).isEmpty { try fileManager.removeItem(at: shared) }
        }
        try unwrapHelpers(under: contents)
        let deep = contents.appendingPathComponent("Resources/Resources")
        if let inner = macProtectInner(in: bundle), fileManager.fileExists(atPath: deep.path) {
            // Version 0.4 and older put what the inner app has there, one folder too deep. What the game changed since stays.
            let program = info.executableURL.flatMap { try? fileManager.attributesOfItem(atPath: $0.path) }
            let right = inner.appendingPathComponent("Contents/Resources")
            try Shell.merge(right, into: deep.deletingLastPathComponent(), keepingNewerThan: program?[.modificationDate] as? Date ?? .distantPast)
            if fileManager.contentsEqual(atPath: deep.path, andPath: right.path) { try fileManager.removeItem(at: deep) }
        }
    }

    /// Whether Steam put an Intel program there since, in place of the runtime.
    private static func isReplaced(_ program: URL) -> Bool { MachOFile.build(of: program) != nil }

    /// The Intel program that was moved aside when the runtime took its place.
    static func image(behind program: URL) -> URL? {
        let folder = program.deletingLastPathComponent(), name = program.lastPathComponent
        var places = [folder.appendingPathComponent("32Silicon")]
        if folder.lastPathComponent == "MacOS" {
            let support = folder.deletingLastPathComponent().appendingPathComponent("SharedSupport/32Silicon")
            places += [support.appendingPathComponent("Images"), support]
        }
        return places.map { $0.appendingPathComponent(name) }.first { FileManager.default.fileExists(atPath: $0.path) }
    }

    /// Whether a list of signed files is from signing an app with the runtime in it, not the one that the app's maker gave it.
    static func isSealedWithRuntime(_ list: URL) -> Bool {
        (try? String(contentsOf: list, encoding: .utf8))?.contains("SharedSupport/32Silicon/") == true
    }

    private static func unwrapHelpers(under directory: URL) throws {
        let fileManager = FileManager.default
        for name in try fileManager.contentsOfDirectory(atPath: directory.path).sorted() {
            let item = directory.appendingPathComponent(name)
            guard let values = try? item.resourceValues(forKeys: [.isDirectoryKey, .isSymbolicLinkKey]),
                  values.isDirectory == true, values.isSymbolicLink != true else { continue }
            if name == "32Silicon", fileManager.fileExists(atPath: item.appendingPathComponent("Runtime").path) {
                for program in try fileManager.contentsOfDirectory(atPath: item.path) where MachOFile.isMachO(item.appendingPathComponent(program)) && !isReplaced(directory.appendingPathComponent(program)) {
                    try replace(directory.appendingPathComponent(program), with: item.appendingPathComponent(program))
                }
                try fileManager.removeItem(at: item)
            } else if name.hasSuffix(".app") || name.hasSuffix(".xpc"), BundleInfo(item) != nil {
                try unwrap(item)
            } else {
                try unwrapHelpers(under: item)
            }
        }
    }

    private static func replace(_ target: URL, with item: URL) throws {
        let fileManager = FileManager.default
        try fileManager.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
        if fileManager.fileExists(atPath: target.path) { try fileManager.removeItem(at: target) }
        try fileManager.moveItem(at: item, to: target)
    }

    /// The program beside what it was signed with, before Info.plist changes: some games ask macOS whether they are still as their maker signed them.
    static func keepSignedFiles(of source: URL, in contents: URL, programs: String = "../../..") throws {
        let fileManager = FileManager.default
        let support = contents.appendingPathComponent("SharedSupport/32Silicon"), folder = support.appendingPathComponent("Original")
        if fileManager.fileExists(atPath: folder.path) { try fileManager.removeItem(at: folder) }
        let list = source.appendingPathComponent("Contents/_CodeSignature/CodeResources")
        guard fileManager.fileExists(atPath: list.path), let name = BundleInfo(source)?.executableName,
              name != "Original", name != "Runtime" else { return }
        for part in ["_CodeSignature", "MacOS"] {
            try fileManager.createDirectory(at: folder.appendingPathComponent("Contents/\(part)"), withIntermediateDirectories: true)
        }
        try fileManager.copyItem(at: list, to: folder.appendingPathComponent("Contents/_CodeSignature/CodeResources"))
        try fileManager.copyItem(at: source.appendingPathComponent("Contents/Info.plist").resolvingSymlinksInPath(), to: folder.appendingPathComponent("Contents/Info.plist"))
        try fileManager.createSymbolicLink(atPath: folder.appendingPathComponent("Contents/MacOS/\(name)").path,
                                           withDestinationPath: "\(programs)/\(name)")
    }

    static func isScript(_ url: URL) -> Bool {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return false }
        defer { handle.closeFile() }
        return handle.readData(ofLength: 2) == Data("#!".utf8)
    }

    static func programs(in bundle: URL, besides executable: URL) -> [(name: String, info: MachOInfo)] {
        let macOS = bundle.appendingPathComponent("Contents/MacOS")
        let names = ((try? FileManager.default.contentsOfDirectory(atPath: macOS.path)) ?? []).sorted()
        func number(_ file: URL) -> Int? {
            (try? FileManager.default.attributesOfItem(atPath: file.resolvingSymlinksInPath().path))?[.systemFileNumber] as? Int
        }
        let main = number(executable)
        return names.compactMap { name in
            guard name != executable.lastPathComponent, main == nil || number(macOS.appendingPathComponent(name)) != main, let info = MachOFile.inspect(macOS.appendingPathComponent(name)),
                  info.isProgram else { return nil }
            return (name, info)
        }
    }

    /// Moves a program aside and puts the runtime in its place.
    private static func wrap(_ program: URL, to image: URL, with engine: Engine, of owner: ProgramOwner) throws {
        let fileManager = FileManager.default
        if engine == .i386 {
            try Shell.thinI386(try Data(contentsOf: program), to: image)
            try fileManager.removeItem(at: program)
        } else {
            if fileManager.fileExists(atPath: image.path) { try fileManager.removeItem(at: image) }
            try fileManager.moveItem(at: program, to: image)
        }
        try Runtime.place(engine, at: program, for: image, of: owner)
    }

    /// The Intel programs in Contents/MacOS besides the app's own: macOS refuses them when a script or a shell starts them.
    @discardableResult
    static func wrapPrograms(in bundle: URL, of owner: ProgramOwner, with engine: Engine, sharing: Bool = false, progress: (String) -> Void) throws -> Int {
        let fileManager = FileManager.default
        guard let info = BundleInfo(bundle), let executable = info.executableURL else {
            throw ToolError("\(bundle.lastPathComponent) can't be read.")
        }
        let found = programs(in: bundle, besides: executable).filter { engine.runs($0.info) }
        guard !found.isEmpty else { return 0 }
        let contents = bundle.appendingPathComponent("Contents")
        let support = contents.appendingPathComponent("SharedSupport/32Silicon")
        let images = support.appendingPathComponent("Images")
        try fileManager.createDirectory(at: images, withIntermediateDirectories: true)
        var wrapped: [String: String] = [:]
        for program in found {
            progress("Preparing \(program.name)…")
            try wrap(contents.appendingPathComponent("MacOS/\(program.name)"), to: images.appendingPathComponent(program.name), with: engine, of: owner)
            wrapped[program.name] = "SharedSupport/32Silicon/Images/\(program.name)"
        }
        if !sharing { try Runtime.installLibraries(engine, beside: support) }
        var plist = info.plist
        plist["S32GuestImages"] = wrapped
        try BundleInfo.write(plist, to: bundle)
        return found.count
    }

    /// Everything else in an app that a shell could start: programs outside Contents/MacOS, and whole apps.
    @discardableResult
    static func wrapHelpers(in bundle: URL, of owner: ProgramOwner, with engine: Engine, progress: (String) -> Void) throws -> Int {
        try wrapHelpers(under: bundle.appendingPathComponent("Contents"), of: owner, with: engine, progress: progress)
    }

    private static func wrapHelpers(under directory: URL, of owner: ProgramOwner, with engine: Engine, progress: (String) -> Void) throws -> Int {
        let fileManager = FileManager.default
        var count = 0
        for name in ((try? fileManager.contentsOfDirectory(atPath: directory.path)) ?? []).sorted() where name != "32Silicon" {
            let item = directory.appendingPathComponent(name)
            guard let values = try? item.resourceValues(forKeys: [.isDirectoryKey, .isRegularFileKey, .isSymbolicLinkKey]),
                  values.isSymbolicLink != true else { continue }
            if values.isDirectory == true {
                if name.hasSuffix(".app") || engine == .x86_64 && name.hasSuffix(".xpc") {
                    count += try wrapApp(item, of: owner, with: engine, progress: progress)
                } else if !["framework", "bundle", "plugin"].contains(item.pathExtension) {
                    count += try wrapHelpers(under: item, of: owner, with: engine, progress: progress)
                }
            } else if values.isRegularFile == true, fileManager.isExecutableFile(atPath: item.path), MachOFile.isMachO(item),
                      let info = MachOFile.inspect(item), engine.runs(info),
                      !(directory.lastPathComponent == "MacOS" && directory.deletingLastPathComponent().lastPathComponent == "Contents") {
                progress("Preparing \(name)…")
                let support = directory.appendingPathComponent("32Silicon")
                try fileManager.createDirectory(at: support, withIntermediateDirectories: true)
                try wrap(item, to: support.appendingPathComponent(name), with: engine, of: owner)
                if engine == .i386 { try Runtime.installLibraries(engine, beside: support) }
                count += 1
            }
        }
        return count
    }

    private static func wrapApp(_ app: URL, of owner: ProgramOwner, with engine: Engine, progress: (String) -> Void) throws -> Int {
        guard let info = BundleInfo(app), let name = info.executableName, let executable = info.executableURL else { return 0 }
        let machO = MachOFile.inspect(executable)
        // a 32-bit app in a 64-bit one has the runtime for 32-bit programs
        let engine = machO.map { !engine.runs($0) && Engine.i386.runs($0) } == true ? .i386 : engine
        // x64silicon looks for its libraries in the apps around it. An app inside may be copied out of them, a service can't.
        let isService = engine == .x86_64 && app.pathExtension == "xpc"
        var count = try wrapPrograms(in: app, of: owner, with: engine, sharing: isService, progress: progress)
        if let machO = machO, engine.runs(machO) {
            let treatment = engine == .i386 ? Treatment.plain : .intel64
            progress("Preparing \(app.lastPathComponent)…")
            let contents = app.appendingPathComponent("Contents")
            try keepSignedFiles(of: app, in: contents)
            let image = contents.appendingPathComponent("SharedSupport/32Silicon/\(name)")
            try writeImage(from: app, treatment: treatment, to: image, progress: progress)
            try Runtime.install(engine, into: contents, executableName: name, for: image, of: owner, sharing: isService)
            var plist = BundleInfo(app)?.plist ?? info.plist
            plist["S32GuestImage"] = "SharedSupport/32Silicon/\(name)"
            plist["S32Treatment"] = treatment.key
            BundleInfo.allowOnThisMac(&plist, with: engine)
            try BundleInfo.write(plist, to: app)
            count += 1
        }
        return try count + wrapHelpers(in: app, of: owner, with: engine, progress: progress)
    }

    static func scriptReferences(of bundle: URL) -> [String] {
        guard let executable = BundleInfo(bundle)?.executableURL,
              let text = try? String(contentsOf: executable, encoding: .utf8) else { return [] }
        let parent = bundle.deletingLastPathComponent().standardized.path
        let inside = bundle.standardized.path
        let separators = CharacterSet.whitespacesAndNewlines.union(CharacterSet(charactersIn: "\"'=:;()`&|<>"))
        var found: [String] = []
        for token in text.components(separatedBy: separators) where token.hasPrefix("../") {
            let path = executable.deletingLastPathComponent().appendingPathComponent(token).standardized.path
            guard path.hasPrefix(parent + "/"), path != inside, !path.hasPrefix(inside + "/"),
                  FileManager.default.fileExists(atPath: path) else { continue }
            let relative = String(path.dropFirst(parent.count + 1))
            if !relative.isEmpty && !found.contains(relative) { found.append(relative) }
        }
        return found
    }

    private static let sharedFolders: Set<String> = ["Applications", "Desktop", "Documents", "Downloads", "Utilities"]

    private static func filesBeside(_ bundle: URL, shortNames: Bool = false, apps: Bool = false) -> [String] {
        let parent = bundle.deletingLastPathComponent().standardized
        let home = FileManager.default.homeDirectoryForCurrentUser.standardized
        guard !sharedFolders.contains(parent.lastPathComponent), parent.path != home.path, parent.path != "/",
              let names = try? FileManager.default.contentsOfDirectory(atPath: parent.path) else { return [] }
        return names.sorted().filter {
            !$0.hasPrefix(".") && (shortNames || $0.count > 2) && (!$0.hasSuffix(".app") || (apps && $0 != bundle.lastPathComponent))
        }
    }

    /// An installer finds the packages it installs in the folder it lies in, and rarely names them in its program.
    static func isInstaller(_ bundle: URL) -> Bool {
        let info = BundleInfo(bundle)
        let names = [bundle.deletingPathExtension().lastPathComponent, info?.executableName ?? "",
                     info?.identifier?.components(separatedBy: ".").last ?? ""].map { $0.lowercased() }
        return !names.contains { $0.contains("uninstall") }
            && names.contains { name in ["install", "setup", "set-up"].contains(where: name.contains) }
    }

    /// What an installer needs of the things beside it. On top of a disk that can be written to, other things lie there too.
    private static func packages(beside installer: URL) -> [String] {
        let parent = installer.deletingLastPathComponent()
        let volume = try? parent.resourceValues(forKeys: [.isVolumeKey, .volumeIsReadOnlyKey])
        let mixed = volume?.isVolume == true && volume?.volumeIsReadOnly == false
        return filesBeside(installer, shortNames: true).filter { name in
            !holdsExports(parent.appendingPathComponent(name))
                && (!mixed || ["package", "payload", "resource", "install", "setup", "deploy"].contains(where: name.lowercased().contains))
        }
    }

    private static func holdsExports(_ folder: URL) -> Bool {
        ((try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []).contains { name in
            name.hasSuffix(".app") && FileManager.default.fileExists(
                atPath: folder.appendingPathComponent(name).appendingPathComponent("Contents/SharedSupport/32Silicon/Guest").path)
        }
    }

    /// Files beside an app that its .strings files name as a folder: Aspyr's games have "data-folder-name" there.
    static func namedFolders(of bundle: URL) -> [String] {
        let beside = filesBeside(bundle)
        guard !beside.isEmpty else { return [] }
        var named: Set<String> = []
        let files = FileManager.default.enumerator(at: bundle.appendingPathComponent("Contents/Resources"), includingPropertiesForKeys: nil)
        while let file = files?.nextObject() as? URL {
            guard file.pathExtension == "strings", let table = NSDictionary(contentsOf: file) as? [String: Any] else { continue }
            for (key, value) in table where ["folder", "directory"].contains(where: key.lowercased().contains) {
                if let name = value as? String { named.insert(name.lowercased()) }
            }
        }
        return beside.filter { named.contains($0.lowercased()) }
    }

    /// Files kept beside an app that its program names, such as a game's data folder or the app with its settings.
    static func neighbors(of bundle: URL, program: Data) -> [String] {
        let separators: [UInt8] = [0, UInt8(ascii: "/"), UInt8(ascii: ":")]
        return filesBeside(bundle, apps: true).filter { name in
            let word = Data(name.utf8)
            var from = program.startIndex
            while let found = program.range(of: word, in: from..<program.endIndex) {
                let before = found.lowerBound > program.startIndex ? program[found.lowerBound - 1] : 0
                let after = found.upperBound < program.endIndex ? program[found.upperBound] : 0
                if separators.contains(before), separators.contains(after) { return true }
                from = found.upperBound
            }
            return false
        }
    }

    /// Everything beside an app that has to come along when the app is copied to `output`, but never the folder `output` is in.
    static func companions(of bundle: URL, to output: URL) -> [String] {
        let path = { (url: URL) in url.deletingLastPathComponent().resolvingSymlinksInPath().standardized.path.lowercased() + "/" }
        return companions(of: bundle).filter { !path(output).hasPrefix(path(bundle) + $0.lowercased() + "/") }
    }

    private static func programs(of bundle: URL) -> [URL] {
        let folder = bundle.appendingPathComponent("Contents/MacOS"), libraries = bundle.appendingPathComponent("Contents/Frameworks")
        var files = ((try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []).map(folder.appendingPathComponent)
        for name in (try? FileManager.default.contentsOfDirectory(atPath: libraries.path)) ?? [] {
            let item = libraries.appendingPathComponent(name)
            files.append(item.pathExtension == "framework" ? item.appendingPathComponent(item.deletingPathExtension().lastPathComponent) : item)
        }
        return files
    }

    private static func companions(of bundle: URL) -> [String] {
        let hasFolder = bundle.deletingLastPathComponent().lastPathComponent == bundle.deletingPathExtension().lastPathComponent
        var found = isInstaller(bundle) ? packages(beside: bundle) : hasFolder ? filesBeside(bundle, shortNames: true) : []
        let isFound = { (name: String) in found.contains { $0 == name || $0.hasPrefix(name + "/") || name.hasPrefix($0 + "/") } }
        for name in scriptReferences(of: bundle) + namedFolders(of: bundle) where !isFound(name) { found.append(name) }
        var engine = Engine.i386
        if case .ready(let treatment) = verdict(for: bundle) { engine = treatment.engine }
        var files = programs(of: bundle)
        while let file = files.popLast() {
            guard let data = try? Data(contentsOf: file, options: .alwaysMapped), MachOFile.slice(of: data, for: engine) != nil else { continue }
            /* Intel code often puts a short name together from numbers; the PowerPC half of the file has it as text. */
            for neighbor in neighbors(of: bundle, program: data) where !isFound(neighbor) {
                found.append(neighbor)
                if neighbor.hasSuffix(".app") { files += programs(of: bundle.deletingLastPathComponent().appendingPathComponent(neighbor)) }
            }
        }
        return found
    }

    /// In a MacProtect app the game's files are in an app inside it, and its program looks for them in the outer one.
    static func mergeMacProtectInner(in staged: URL) throws {
        guard let inner = macProtectInner(in: staged) else { return }
        let fileManager = FileManager.default
        let innerResources = inner.appendingPathComponent("Contents/Resources")
        if fileManager.fileExists(atPath: innerResources.path) {
            try Shell.merge(innerResources, into: staged.appendingPathComponent("Contents/Resources"))
        }
        let innerMacOS = inner.appendingPathComponent("Contents/MacOS")
        let mainName = BundleInfo(inner)?.executableName
        for name in (try? fileManager.contentsOfDirectory(atPath: innerMacOS.path)) ?? [] where name != mainName {
            let target = staged.appendingPathComponent("Contents/MacOS/\(name)")
            if !fileManager.fileExists(atPath: target.path) {
                try Shell.copy(innerMacOS.appendingPathComponent(name), to: target)
            }
        }
    }
}

enum Steam {
    static func isRunning() -> Bool {
        !NSRunningApplication.runningApplications(withBundleIdentifier: "com.valvesoftware.steam").isEmpty
            || Shell.run("/usr/bin/pgrep", ["-x", "steam_osx"]).succeeded
    }

    static func launch() {
        Shell.run("/usr/bin/open", ["-g", "-a", "Steam"])
    }
}
