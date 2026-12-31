import Foundation

/// Files that Steam leaves out of a Mac game although it needs them. Steam has them in depots for Windows or in an older
/// release, and downloads them when asked to.
enum SteamMissingFiles {
    private struct Download {
        let app: UInt32
        let depot: Int
        var releases: [String] = []
        let name: String
        let size: String
        var retry = "patch the game again"
    }

    /// Returns what the game has to do without, if it runs all the same.
    static func add(to game: SteamGame, progress: (String) -> Void) throws -> String? {
        guard let (directory, steamapps) = SteamLibrary.installation(of: game.app) else { return nil }
        let apps = SteamLibrary.appIDs(installedIn: directory.lastPathComponent, of: steamapps)
        if apps.contains(50130) {
            try addLanguage(SteamLibrary.language(of: 50130, in: steamapps) ?? "english", to: directory, title: game.title, progress: progress)
        }
        if apps.contains(620) {
            do {
                try addChamberTools(to: directory, progress: progress)
            } catch {
                return error.localizedDescription
            }
        }
        return nil
    }

    private static var steam: URL {
        SteamLibrary.root.appendingPathComponent("Steam.AppBundle/Steam/Contents/MacOS/steam_osx")
    }

    /// Mafia II is sold without its language files for the Mac and doesn't start without them. Those for Windows work.
    private static func addLanguage(_ chosen: String, to directory: URL, title: String, progress: (String) -> Void) throws {
        let packages: [String: (depot: Int, folder: String)] = [
            "czech": (50155, "sds_cz"), "english": (50154, "sds_en"), "french": (50150, "sds_fr"), "german": (50151, "sds_de"),
            "italian": (50152, "sds_it"), "polish": (50156, "sds_pl"), "russian": (50157, "sds_ru"), "spanish": (50153, "sds_spa")
        ]
        let language = packages[chosen] == nil ? "english" : chosen
        let (depot, folder) = packages[language]!
        let place = directory.appendingPathComponent("Mafia2Data/pc")
        guard FileManager.default.fileExists(atPath: place.path) else { return }
        try add([folder], from: "pc", of: Download(app: 50130, depot: depot, name: "\(language.capitalized) files of \(title)", size: "430 MB"),
                to: place, progress: progress)
    }

    /// Portal 2 for the Mac came without the programs that build test chambers when its libraries moved to "bin/osx32". The
    /// ones from the release before work there, but look in a folder "bin" beside themselves for what used to be in one.
    private static func addChamberTools(to directory: URL, progress: (String) -> Void) throws {
        let fileManager = FileManager.default
        let place = directory.appendingPathComponent("bin/osx32")
        guard fileManager.fileExists(atPath: place.appendingPathComponent("vvis_dll.dylib").path) else { return }
        try add(["vbsp_osx", "vvis_osx", "vrad_osx"], from: "bin",
                of: Download(app: 620, depot: 621, releases: ["1173506358419200024", "4661608634235674767"],
                             name: "programs that build test chambers in Portal 2", size: "9 MB", retry: "restore the game and patch it again"),
                to: place, progress: progress)
        let links = place.appendingPathComponent("bin")
        try fileManager.createDirectory(at: links, withIntermediateDirectories: true)
        for target in ["../filesystem_stdio.dylib", "../../base.fgd", "../../halflife2.fgd", "../../portal.fgd", "../../portal2.fgd"] {
            let link = links.appendingPathComponent((target as NSString).lastPathComponent)
            if (try? fileManager.attributesOfItem(atPath: link.path)) != nil { continue }
            try fileManager.createSymbolicLink(atPath: link.path, withDestinationPath: target)
        }
    }

    private static func add(_ names: [String], from folder: String, of wanted: Download, to place: URL, progress: (String) -> Void) throws {
        let fileManager = FileManager.default
        let missing = names.filter { !fileManager.fileExists(atPath: place.appendingPathComponent($0).path) }
        guard !missing.isEmpty else { return }
        let downloads = steam.deletingLastPathComponent().appendingPathComponent("steamapps/content/app_\(wanted.app)")
        let download = downloads.appendingPathComponent("depot_\(wanted.depot)")
        let wasThere = fileManager.fileExists(atPath: download.path)
        try fetch(wanted, into: downloads, progress: progress)

        progress("Adding the \(wanted.name)…")
        for name in missing {
            let staging = place.appendingPathComponent(".\(name).32silicon-staging")
            if fileManager.fileExists(atPath: staging.path) { try fileManager.removeItem(at: staging) }
            defer { try? fileManager.removeItem(at: staging) }
            try Shell.copy(download.appendingPathComponent("\(folder)/\(name)"), to: staging)
            try fileManager.moveItem(at: staging, to: place.appendingPathComponent(name))
        }
        if !wasThere {
            try? fileManager.removeItem(at: download)
            try? fileManager.removeItem(at: downloads.appendingPathComponent("state_\(wanted.app)_\(wanted.depot).patch"))
        }
    }

    /// A second Steam hands its command to the one that runs and ends. That one writes to its log how the download went.
    private static func fetch(_ wanted: Download, into downloads: URL, progress: (String) -> Void) throws {
        let name = wanted.name
        guard Shell.run("/bin/ps", ["-axo", "command="]).output.contains(steam.path) else {
            throw ToolError("Steam doesn't download the \(name) by itself on a Mac. Open Steam and sign in, then \(wanted.retry) to add them.")
        }
        progress("Downloading the \(name) with Steam (about \(wanted.size))…")
        let log = SteamLibrary.root.appendingPathComponent("logs/console_log.txt")
        let start = (try? Data(contentsOf: log).count) ?? 0
        let command = Process()
        command.executableURL = steam
        command.arguments = ["+download_depot", "\(wanted.app)", "\(wanted.depot)"] + wanted.releases
        command.standardOutput = FileHandle.nullDevice
        command.standardError = FileHandle.nullDevice
        try command.run()

        let patience = ProcessInfo.processInfo.environment["S32_STEAM_PATIENCE"].flatMap(Double.init) ?? 180
        var lastChange = Date(), lastSize = 0
        while Date().timeIntervalSince(lastChange) < patience {
            Thread.sleep(forTimeInterval: 0.5)
            let data = (try? Data(contentsOf: log)) ?? Data()
            let lines = String(decoding: data.dropFirst(data.count < start ? 0 : start), as: UTF8.self).components(separatedBy: "\n")
            if lines.contains(where: { $0.contains("Depot download complete") && $0.contains("depot_\(wanted.depot)\"") }) { return }
            if let line = lines.first(where: { $0.contains("Depot download failed") }) {
                let reason = line.components(separatedBy: " : ").dropFirst().joined(separator: " : ").trimmingCharacters(in: .whitespaces)
                throw ToolError("Steam could not download the \(name): \(reason)")
            }
            let size = data.count + allocated(downloads)
            if size != lastSize { (lastChange, lastSize) = (Date(), size) }
        }
        throw ToolError("Steam did not download the \(name). Check that Steam is signed in and online, then \(wanted.retry).")
    }

    private static func allocated(_ folder: URL) -> Int {
        let key = URLResourceKey.totalFileAllocatedSizeKey
        let files = FileManager.default.enumerator(at: folder, includingPropertiesForKeys: [key])
        return (files?.allObjects as? [URL] ?? []).reduce(0) { $0 + ((try? $1.resourceValues(forKeys: [key]))?.totalFileAllocatedSize ?? 0) }
    }
}
