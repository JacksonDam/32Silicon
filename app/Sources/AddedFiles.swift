import Foundation

/// The files that a game saved in its patched app, or that Steam downloaded into it, since the app was made from its original.
struct AddedFiles {
    private enum Item: Equatable {
        case folder
        case link(String)
        case file(size: Int, date: Date)
    }

    private let patched: URL
    private let sources: [URL]
    private let fileManager = FileManager.default

    init(in patched: URL, madeFrom source: URL) {
        self.patched = patched
        if case .ready(.macProtect(_, let inner?)) = Guest.verdict(for: source) {
            sources = [source, inner]
        } else {
            sources = [source]
        }
    }

    @discardableResult
    func copy(to original: URL) throws -> Int {
        let paths = changed()
        for path in paths {
            do {
                try put(patched.appendingPathComponent(path), at: original.appendingPathComponent(path))
            } catch {
                throw ToolError("Nothing was restored, because \(path) could not be copied to the original: \(error.localizedDescription)")
            }
        }
        return paths.count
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

    func changed(in folder: String = "") -> [String] {
        var found: [String] = []
        for name in ((try? fileManager.contentsOfDirectory(atPath: patched.appendingPathComponent(folder).path)) ?? []).sorted()
        where !["32Silicon", "_CodeSignature", ".DS_Store"].contains(name) {
            let path = folder.isEmpty ? name : folder + "/" + name
            let url = patched.appendingPathComponent(path)
            guard let now = item(at: url) else { continue }
            let before = sources.lazy.map { $0.appendingPathComponent(path) }.first { item(at: $0) != nil }
            if now == .folder {
                if before == nil || !name.hasSuffix(".framework") { found += changed(in: path) }
            } else if let before = before {
                if !isSame(url, now, before), !isPatched(path, url, before) { found.append(path) }
            } else if !(folder.hasSuffix("Contents/MacOS") && MachOFile.isMachO(url)) {
                found.append(path)
            }
        }
        return found
    }

    private func isSame(_ url: URL, _ now: Item, _ before: URL) -> Bool {
        guard let old = item(at: before) else { return false }
        if now == old { return true }
        guard case .file(let size, _) = now, case .file(size, _) = old else { return false }
        return fileManager.contentsEqual(atPath: url.path, andPath: before.path)
    }

    private func isPatched(_ path: String, _ url: URL, _ before: URL) -> Bool {
        path.hasSuffix("Contents/Info.plist") || MachOFile.isMachO(url) && MachOFile.isMachO(before)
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
