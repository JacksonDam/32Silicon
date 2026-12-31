import Foundation

/// The files that a game saved in its patched app, or that Steam downloaded into it, since the app was made from its original.
struct AddedFiles {
    private enum Item: Equatable {
        case folder
        case link(String)
        case file(size: Int, date: Date)
    }

    private let patched: URL
    private let source: URL
    /// Where in both a MacProtect app's inner app is. Its files are also in the outer one after patching.
    private let inner: String?
    private let fileManager = FileManager.default

    init(in patched: URL, madeFrom source: URL) {
        self.patched = patched
        self.source = source
        inner = Guest.macProtectInner(in: source).map { "Contents/Resources/" + $0.lastPathComponent }
    }

    /// To `target`: the original itself, a copy of it whose inner app is merged, or what PopSilicon made, which keeps its programs.
    func copy(to target: URL, keepingPrograms: Bool = false, failing nothing: String = "Nothing was restored") throws {
        let changes = changed(from: [source] + (inner.map { [source.appendingPathComponent($0)] } ?? [])) + (keepingPrograms ? [] : changedSeal())
        let frameworks = Set(changes.compactMap { framework(around: $0.path) }).map(target.appendingPathComponent)
        frameworks.forEach(Shell.repairFramework)
        for change in changes {
            let place = target.appendingPathComponent(target == source ? home(of: change.path) : change.path)
            if keepingPrograms, MachOFile.isMachO(change.file), MachOFile.isMachO(place) { continue }
            do {
                try put(change.file, at: place)
            } catch {
                throw ToolError("\(nothing), because \(change.path) could not be copied: \(error.localizedDescription)")
            }
        }
        frameworks.forEach(Shell.repairFramework)
    }

    private func item(at url: URL) -> Item? {
        guard let attributes = try? fileManager.attributesOfItem(atPath: url.path) else { return nil }
        switch attributes[.type] as? FileAttributeType {
        case .typeDirectory?: return .folder
        case .typeSymbolicLink?: return .link((try? fileManager.destinationOfSymbolicLink(atPath: url.path)) ?? "")
        case .typeRegular?:
            return .file(size: attributes[.size] as? Int ?? 0, date: attributes[.modificationDate] as? Date ?? .distantPast)
        default: return nil
        }
    }

    /// What is new or another one in a folder of the patched app that was made from `places`.
    private func changed(in folder: String = "", from places: [URL]) -> [(path: String, file: URL)] {
        var found: [(path: String, file: URL)] = []
        for name in ((try? fileManager.contentsOfDirectory(atPath: patched.appendingPathComponent(folder).path)) ?? []).sorted()
        where !["32Silicon", "_CodeSignature", ".DS_Store"].contains(name) {
            let path = folder.isEmpty ? name : folder + "/" + name
            let url = patched.appendingPathComponent(path)
            guard let now = item(at: url) else { continue }
            let before = origins(of: name, in: folder, from: places).filter { item(at: $0) != nil }
            if now != .folder {
                if let file = change(at: path, now, from: before, in: places) { found.append((path, file)) }
            } else {
                found += changed(in: path, from: before)
            }
        }
        return found
    }

    /// The app's list of signed files, when Steam brought another one. Patching moves it aside.
    private func changedSeal() -> [(path: String, file: URL)] {
        let path = "Contents/_CodeSignature/CodeResources", now = patched.appendingPathComponent(path)
        let file = item(at: now) == nil || Guest.isSealedWithRuntime(now)
            ? patched.appendingPathComponent("Contents/SharedSupport/32Silicon/Original/" + path) : now
        guard item(at: file) != nil, !fileManager.contentsEqual(atPath: file.path, andPath: source.appendingPathComponent(path).path) else { return [] }
        return [(path, file)]
    }

    private func origins(of name: String, in folder: String, from places: [URL]) -> [URL] {
        var items = places.map { place -> URL in
            let item = place.appendingPathComponent(name), current = place.appendingPathComponent("Current")
            // a framework that has lost its links has the version's folder there
            return folder.hasSuffix(".framework/Versions") && self.item(at: item) == nil && self.item(at: current) == .folder ? current : item
        }
        // version 0.4 and older put what a MacProtect app's inner app has one folder too deep
        if let inner = inner, folder + "/" + name == "Contents/Resources/Resources" {
            items.append(source.appendingPathComponent(inner + "/Contents/Resources"))
        }
        return items
    }

    /// The file to bring over: the one in the patched app, or the program that the runtime stands in for.
    private func change(at path: String, _ now: Item, from before: [URL], in places: [URL]) -> URL? {
        let url = patched.appendingPathComponent(path)
        if before.contains(where: { isSame(url, now, $0) }) { return nil }
        if case .link(let destination) = now { return isRepair(path, destination, of: before, in: places) ? nil : url }
        if path.hasSuffix("Contents/Info.plist"), BundleInfo(url.deletingLastPathComponent().deletingLastPathComponent())?.isMade == true { return nil }
        guard MachOFile.isMachO(url) else { return url }
        var program = url, build = MachOFile.build(of: url)
        if build == nil, let image = Guest.image(behind: url) {
            // what a MacProtect app starts comes from the payload
            if let info = BundleInfo(patched), info.isMacProtect, path == "Contents/MacOS/\(info.executableName ?? "")" { return nil }
            (program, build) = (image, MachOFile.build(of: image))
        }
        // signing changes programs and libraries, so of those only another build counts
        return before.contains { MachOFile.isMachO($0) && (build == nil || MachOFile.build(of: $0) == build) } ? nil : program
    }

    private func isSame(_ url: URL, _ now: Item, _ before: URL) -> Bool {
        guard let old = item(at: before) else { return false }
        if now == old { return true }
        guard case .file(let size, _) = now, case .file(size, _) = old else { return false }
        return fileManager.contentsEqual(atPath: url.path, andPath: before.path)
    }

    /// Whether patching made the link, in a framework that had lost it.
    private func isRepair(_ path: String, _ destination: String, of before: [URL], in places: [URL]) -> Bool {
        guard path.hasPrefix("Contents/Frameworks/"), !places.isEmpty else { return false }
        let folder = (path as NSString).deletingLastPathComponent, name = (path as NSString).lastPathComponent
        if folder.hasSuffix(".framework") { return destination == "Versions/Current/\(name)" }
        guard folder.hasSuffix(".framework/Versions"), name == "Current" else { return false }
        return !before.contains { url in
            if case .link? = item(at: url) { return fileManager.fileExists(atPath: url.path) }
            return false
        }
    }

    private func framework(around path: String) -> String? {
        let parts = path.split(separator: "/")
        return path.hasPrefix("Contents/Frameworks/") && parts.count > 3 && parts[2].hasSuffix(".framework") ? parts[..<3].joined(separator: "/") : nil
    }

    /// Where in an original a file belongs so that patching it again finds it: what comes from the inner app goes back there.
    private func home(of path: String) -> String {
        guard let inner = inner, item(at: source.appendingPathComponent(inner + "/" + path)) != nil,
              path.hasPrefix("Contents/Resources/") || path.hasPrefix("Contents/MacOS/") && item(at: source.appendingPathComponent(path)) == nil
        else { return path }
        return inner + "/" + path
    }

    private func put(_ file: URL, at target: URL) throws {
        let folder = target.deletingLastPathComponent()
        let staging = folder.appendingPathComponent(".\(target.lastPathComponent).32silicon-staging")
        try fileManager.createDirectory(at: folder, withIntermediateDirectories: true)
        try? fileManager.removeItem(at: staging)
        defer { try? fileManager.removeItem(at: staging) }
        try fileManager.copyItem(at: file, to: staging)
        if item(at: target) != nil { try fileManager.removeItem(at: target) }
        try fileManager.moveItem(at: staging, to: target)
    }
}
