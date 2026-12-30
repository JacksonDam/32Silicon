import Foundation

final class OpenedSource {
    let source: URL
    let root: URL
    let apps: [URL]
    private var cleanups: [() -> Void]

    init(source: URL, root: URL, apps: [URL], cleanups: [() -> Void]) {
        self.source = source
        self.root = root
        self.apps = apps
        self.cleanups = cleanups
    }

    var isTemporary: Bool { !cleanups.isEmpty }

    func name(of app: URL) -> String {
        let base = root.standardizedFileURL.path
        let path = app.standardizedFileURL.path
        return path.hasPrefix(base + "/") ? String(path.dropFirst(base.count + 1)) : app.lastPathComponent
    }

    func close() {
        cleanups.reversed().forEach { $0() }
        cleanups = []
    }

    deinit { close() }
}

enum AppSource {
    static func isArchive(_ url: URL) -> Bool {
        ["zip", "dmg"].contains(url.pathExtension.lowercased())
    }

    static func open(_ url: URL) throws -> OpenedSource {
        let fileManager = FileManager.default
        switch url.pathExtension.lowercased() {
        case "zip":
            let folder = try DiskImage.scratch("zip")
            let cleanup = { _ = try? fileManager.removeItem(at: folder) }
            let result = Shell.run("/usr/bin/ditto", ["-x", "-k", url.path, folder.path])
            guard result.succeeded else {
                cleanup()
                throw ToolError("\(url.lastPathComponent) couldn't be unzipped: \(result.output.trimmingCharacters(in: .whitespacesAndNewlines))")
            }
            return try found(in: folder, source: url, cleanups: [cleanup])
        case "dmg":
            let (mount, detach) = try DiskImage.attach(url, item: "app")
            return try found(in: mount, source: url, cleanups: [detach])
        case "app":
            return OpenedSource(source: url, root: url.deletingLastPathComponent(), apps: [url], cleanups: [])
        default:
            if MachOFile.isPowerPCOnly(url) {
                throw ToolError("\(url.lastPathComponent) is a PowerPC program. 32Silicon runs 32-bit Intel apps only.")
            }
            throw ToolError("Drop an app, or a .zip or .dmg with an app inside.")
        }
    }

    private static func found(in folder: URL, source: URL, cleanups: [() -> Void]) throws -> OpenedSource {
        var packages = false
        let apps = appBundles(in: folder, depth: 4, packages: &packages)
        guard !apps.isEmpty else {
            cleanups.reversed().forEach { $0() }
            if packages {
                throw ToolError("\(source.lastPathComponent) has an installer package rather than an app. Use the Installers tab for it.")
            }
            throw ToolError("\(source.lastPathComponent) has no app in it.")
        }
        return OpenedSource(source: source, root: folder, apps: apps, cleanups: cleanups)
    }

    private static func appBundles(in folder: URL, depth: Int, packages: inout Bool) -> [URL] {
        let fileManager = FileManager.default
        guard depth > 0, let names = try? fileManager.contentsOfDirectory(atPath: folder.path) else { return [] }
        var apps: [URL] = []
        for name in names.sorted() where !name.hasPrefix(".") && name != "__MACOSX" {
            let url = folder.appendingPathComponent(name)
            guard let values = try? url.resourceValues(forKeys: [.isSymbolicLinkKey, .isDirectoryKey]),
                  values.isSymbolicLink != true, values.isDirectory == true || ["pkg", "mpkg"].contains(url.pathExtension.lowercased())
            else { continue }
            switch url.pathExtension.lowercased() {
            case "app": apps.append(url)
            case "pkg", "mpkg": packages = true
            default: apps += appBundles(in: url, depth: depth - 1, packages: &packages)
            }
        }
        return apps
    }
}
