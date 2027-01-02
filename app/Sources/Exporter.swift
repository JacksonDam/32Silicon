import CoreServices
import Foundation
import UniformTypeIdentifiers

struct GuestPackage {
    let main: URL

    var mainInfo: BundleInfo? { BundleInfo(main) }
}

enum PackageScanner {
    static func scan(_ url: URL) throws -> GuestPackage {
        var isDirectory: ObjCBool = false
        guard url.pathExtension == "app", FileManager.default.fileExists(atPath: url.path, isDirectory: &isDirectory),
              isDirectory.boolValue else {
            throw ToolError("Drop an app.")
        }
        return GuestPackage(main: url)
    }
}

enum Exporter {
    static func export(_ package: GuestPackage, to output: URL, progress: (String) -> Void) throws {
        try Runtime.check()
        let fileManager = FileManager.default
        let folder = package.main.deletingLastPathComponent()
        let companions = Guest.companions(of: package.main, to: output)
        let work = try WorkFolder(beside: output)
        defer { work.remove() }
        let staging = work.item(output.lastPathComponent)
        let size = companions.map { self.size(of: folder.appendingPathComponent($0)) }.reduce(0, +)
        try checkSpace(for: size, from: folder, to: output.deletingLastPathComponent(), name: package.mainInfo?.name ?? package.main.lastPathComponent)
        try build(package, at: staging, named: output.deletingPathExtension().lastPathComponent, companions: companions,
                  environment: SteamLibrary.environment(of: package.main), progress: progress)
        if fileManager.fileExists(atPath: output.path) {
            try Shell.trash(output)
        }
        try fileManager.moveItem(at: staging, to: output)
        LSRegisterURL(output as CFURL, true)
    }

    static func build(_ package: GuestPackage, at staging: URL, named launcherName: String, companions: [String],
                      isMerged: Bool = false, environment: Any? = nil, progress: (String) -> Void) throws {
        let fileManager = FileManager.default
        guard let info = package.mainInfo else { throw ToolError("\(package.main.lastPathComponent) can't be read.") }
        let verdict = Guest.verdict(for: package.main)
        guard case .ready(let treatment) = verdict else { throw ToolError("\(info.name) can't be exported. \(verdict.text)") }
        let engine = treatment.engine
        try Runtime.check(engine)
        let contents = staging.appendingPathComponent("Contents")
        let identifier = "32silicon." + (info.identifier ?? launcherName.replacingOccurrences(of: " ", with: ""))
        let owner = ProgramOwner(staging, identifier: identifier)
        let support = contents.appendingPathComponent("SharedSupport/32Silicon")
        let guest = support.appendingPathComponent("Guest").appendingPathComponent(package.main.lastPathComponent)
        try fileManager.createDirectory(at: guest.deletingLastPathComponent(), withIntermediateDirectories: true)
        progress("Copying \(info.name)…")
        try Shell.copy(package.main, to: guest)
        let guestName = treatmentExecutableName(info)
        if !isMerged { try Guest.mergeMacProtectInner(in: guest) }
        let folder = package.main.deletingLastPathComponent()
        for companion in companions {
            progress("Copying \(companion) (\(text(size(of: folder.appendingPathComponent(companion)))))…")
            let destination = guest.deletingLastPathComponent().appendingPathComponent(companion)
            try fileManager.createDirectory(at: destination.deletingLastPathComponent(), withIntermediateDirectories: true)
            try Shell.copy(folder.appendingPathComponent(companion), to: destination)
        }
        for name in try Revoked.leaveOut(in: guest.deletingLastPathComponent()) {
            progress("Left out \(name): its signature was revoked, and macOS blocks apps with such programs")
        }
        let unsigned = try Revoked.removeSignatures(in: guest)
        if unsigned > 0 { progress("Removed the revoked signature of \(unsigned) files by Adobe, which macOS blocks") }
        if engine == .i386, treatment != .script, treatment != .plain {
            try Guest.writeImage(from: package.main, treatment: treatment,
                                 to: guest.appendingPathComponent("Contents/MacOS/\(guestName)"), progress: progress)
        }
        let wrapped = try Guest.wrapPrograms(in: guest, of: owner, with: engine, sharing: engine == .x86_64, progress: progress)
            + Guest.wrapHelpers(in: guest, of: owner, with: engine, progress: progress)
        if wrapped > 0 {
            try Guest.keepSignedFiles(of: package.main, in: guest.appendingPathComponent("Contents"), programs: "../../../../../MacOS")
        }

        progress("Adding the 32Silicon runtime…")
        let program = guest.appendingPathComponent("Contents/MacOS/\(guestName)")
        try Runtime.install(engine, into: contents, executableName: launcherName, for: program, of: owner)
        var plist: [String: Any] = [
            "CFBundleExecutable": launcherName,
            "CFBundleIdentifier": identifier,
            "CFBundleName": launcherName,
            "CFBundleDisplayName": launcherName,
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": info.version ?? "1.0",
            "CFBundleVersion": info.plist["CFBundleVersion"] as? String ?? "1",
            "LSMinimumSystemVersion": engine.leastSystem,
            "NSHighResolutionCapable": true,
            "S32GuestApp": "SharedSupport/32Silicon/Guest/\(package.main.lastPathComponent)",
            "S32Treatment": treatment.key,
        ]
        for key in ["LSUIElement", "LSBackgroundOnly", "NSAppTransportSecurity"] { plist[key] = info.plist[key] }
        if engine == .i386 {
            BundleInfo.allowPlainAddresses(&plist)
        } else {
            // macOS itself reads these for the program, and from the app that was opened
            for (key, value) in info.plist where key.hasSuffix("UsageDescription") { plist[key] = value }
            for key in ["LSEnvironment", "LSApplicationCategoryType", "LSMultipleInstancesProhibited", "NSHighResolutionCapable",
                        "NSSupportsAutomaticGraphicsSwitching"] { plist[key] = info.plist[key] }
            // and it looks for the program's services there
            if fileManager.fileExists(atPath: guest.appendingPathComponent("Contents/XPCServices").path) {
                try fileManager.createSymbolicLink(atPath: contents.appendingPathComponent("XPCServices").path,
                    withDestinationPath: "SharedSupport/32Silicon/Guest/\(package.main.lastPathComponent)/Contents/XPCServices")
            }
        }
        let copyIcon = { (icon: String) throws -> String? in
            let name = icon.hasSuffix(".icns") ? icon : icon + ".icns"
            let source = package.main.appendingPathComponent("Contents/Resources/\(name)")
            guard fileManager.fileExists(atPath: source.path) else { return nil }
            let resources = contents.appendingPathComponent("Resources")
            let target = resources.appendingPathComponent(name)
            try fileManager.createDirectory(at: resources, withIntermediateDirectories: true)
            if !fileManager.fileExists(atPath: target.path) { try fileManager.copyItem(at: source, to: target) }
            return name
        }
        if let icon = info.plist["CFBundleIconFile"] as? String, let name = try copyIcon(icon) {
            plist["CFBundleIconFile"] = name
        }
        let own = Set(["UTExportedTypeDeclarations", "UTImportedTypeDeclarations"].flatMap {
            (info.plist[$0] as? [[String: Any]] ?? []).compactMap { $0["UTTypeIdentifier"] as? String }
        })
        let documents = try documentTypes(info.plist["CFBundleDocumentTypes"], owner: identifier, own: own, copyIcon: copyIcon)
        if !documents.types.isEmpty { plist["CFBundleDocumentTypes"] = documents.types }
        for key in ["UTExportedTypeDeclarations", "UTImportedTypeDeclarations"] {
            var declarations = try (info.plist[key] as? [[String: Any]] ?? []).map { declaration -> [String: Any] in
                var copy = declaration
                if let icon = declaration["UTTypeIconFile"] as? String {
                    copy["UTTypeIconFile"] = try copyIcon(icon)
                }
                return copy
            }
            if key == "UTImportedTypeDeclarations" { declarations += documents.declarations }
            if !declarations.isEmpty { plist[key] = declarations }
        }
        plist["S32Environment"] = environment
        try BundleInfo.write(plist, to: staging)
        progress("Signing…")
        try Shell.sign(staging)
    }

    private static func size(of item: URL) -> Int64 {
        let keys: Set<URLResourceKey> = [.fileSizeKey]
        var total = Int64((try? item.resourceValues(forKeys: keys))?.fileSize ?? 0)
        let files = FileManager.default.enumerator(at: item, includingPropertiesForKeys: Array(keys))
        while let file = files?.nextObject() as? URL { total += Int64((try? file.resourceValues(forKeys: keys))?.fileSize ?? 0) }
        return total
    }

    private static func text(_ size: Int64) -> String { ByteCountFormatter.string(fromByteCount: size, countStyle: .file) }

    private static func checkSpace(for size: Int64, from source: URL, to target: URL, name: String) throws {
        let keys: Set<URLResourceKey> = [.volumeURLKey, .volumeAvailableCapacityForImportantUsageKey]
        guard let there = try? target.resourceValues(forKeys: keys), let free = there.volumeAvailableCapacityForImportantUsage, free > 0,
              (try? source.resourceValues(forKeys: keys))?.volume != there.volume, size > free else { return }
        throw ToolError("The files beside \(name) take \(text(size)), and \(target.lastPathComponent) has only \(text(free)) free.")
    }

    static func documentTypes(_ value: Any?, owner: String, own: Set<String>, copyIcon: (String) throws -> String?) throws
        -> (types: [[String: Any]], declarations: [[String: Any]])
    {
        guard let types = value as? [[String: Any]] else { return ([], []) }
        var result: [[String: Any]] = [], declarations: [[String: Any]] = [], declared = Set<String>()
        for type in types {
            var copy = type
            let extensions = (type["CFBundleTypeExtensions"] as? [String] ?? []).filter { $0 != "*" && !$0.isEmpty }
            var contentTypes = (type["LSItemContentTypes"] as? [String] ?? []).filter {
                $0 != "public.data" && $0 != "public.item" && $0 != "public.content"
            }
            copy.removeValue(forKey: "CFBundleTypeOSTypes")
            let icon = try (type["CFBundleTypeIconFile"] as? String).flatMap(copyIcon)
            copy["CFBundleTypeIconFile"] = icon
            if contentTypes.isEmpty {
                for name in extensions {
                    if let system = systemType(forExtension: name) {
                        if !contentTypes.contains(system) { contentTypes.append(system) }
                        continue
                    }
                    let identifier = owner + "." + typeIdentifierPart(name.lowercased())
                    if !contentTypes.contains(identifier) { contentTypes.append(identifier) }
                    guard declared.insert(identifier).inserted else { continue }
                    let package = type["LSTypeIsPackage"] as? Bool == true
                    var declaration: [String: Any] = [
                        "UTTypeIdentifier": identifier,
                        "UTTypeConformsTo": package ? ["com.apple.package", "public.composite-content"]
                                                    : ["public.data", "public.content"],
                        "UTTypeTagSpecification": ["public.filename-extension": [name]],
                    ]
                    declaration["UTTypeDescription"] = type["CFBundleTypeName"] as? String
                    declaration["UTTypeIconFile"] = icon
                    declarations.append(declaration)
                }
            }
            guard !contentTypes.isEmpty else { continue }
            let foreign = contentTypes.contains { !$0.hasPrefix(owner + ".") && !own.contains($0) }
            if foreign && copy["LSHandlerRank"] == nil { copy["LSHandlerRank"] = "Alternate" }
            copy["LSItemContentTypes"] = contentTypes
            copy["CFBundleTypeExtensions"] = extensions.isEmpty ? nil : extensions
            result.append(copy)
        }
        return (result, declarations)
    }

    static func systemType(forExtension name: String) -> String? {
        var identifier: String?
        if #available(macOS 11.0, *) {
            if let type = UTType(filenameExtension: name), !type.isDynamic { identifier = type.identifier }
        } else if let created = UTTypeCreatePreferredIdentifierForTag(kUTTagClassFilenameExtension, name as CFString, nil) {
            let value = created.takeRetainedValue()
            if !UTTypeIsDynamic(value) { identifier = value as String }
        }
        guard let found = identifier, !found.hasPrefix("32silicon.") else { return nil }
        return found
    }

    static func typeIdentifierPart(_ text: String) -> String {
        let allowed = CharacterSet(charactersIn: "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.")
        return String(text.unicodeScalars.map { allowed.contains($0) ? Character($0) : "-" })
    }

    private static func treatmentExecutableName(_ info: BundleInfo) -> String {
        info.executableName ?? info.fileName
    }
}
