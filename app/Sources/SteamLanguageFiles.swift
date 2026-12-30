import Foundation

/// Steam sells Mafia II without its language files for the Mac, and the game doesn't start without them. The files for
/// Windows work in their place and come with every copy, but Steam only downloads them on a Mac when asked to.
enum SteamLanguageFiles {
    private static let app: UInt32 = 50130
    private static let packages: [String: (depot: Int, folder: String)] = [
        "czech": (50155, "sds_cz"), "english": (50154, "sds_en"), "french": (50150, "sds_fr"), "german": (50151, "sds_de"),
        "italian": (50152, "sds_it"), "polish": (50156, "sds_pl"), "russian": (50157, "sds_ru"), "spanish": (50153, "sds_spa")
    ]

    private static var steam: URL {
        SteamLibrary.root.appendingPathComponent("Steam.AppBundle/Steam/Contents/MacOS/steam_osx")
    }

    static func addMissing(for game: SteamGame, progress: (String) -> Void) throws {
        let fileManager = FileManager.default
        guard let (directory, steamapps) = SteamLibrary.installation(of: game.app),
              SteamLibrary.appIDs(installedIn: directory.lastPathComponent, of: steamapps).contains(app) else { return }
        let chosen = SteamLibrary.language(of: app, in: steamapps) ?? "english"
        let language = packages[chosen] == nil ? "english" : chosen
        let (depot, folder) = packages[language]!
        let place = directory.appendingPathComponent("Mafia2Data/pc")
        let target = place.appendingPathComponent(folder)
        guard fileManager.fileExists(atPath: place.path), !fileManager.fileExists(atPath: target.path) else { return }

        let downloads = steam.deletingLastPathComponent().appendingPathComponent("steamapps/content/app_\(app)")
        let download = downloads.appendingPathComponent("depot_\(depot)")
        let wasThere = fileManager.fileExists(atPath: download.path)
        try fetch(depot, into: downloads, named: "\(language.capitalized) files of \(game.title)", progress: progress)

        progress("Adding the \(language.capitalized) files…")
        let staging = place.appendingPathComponent(".\(folder).32silicon-staging")
        if fileManager.fileExists(atPath: staging.path) { try fileManager.removeItem(at: staging) }
        defer { try? fileManager.removeItem(at: staging) }
        try Shell.copy(download.appendingPathComponent("pc/\(folder)"), to: staging)
        try fileManager.moveItem(at: staging, to: target)
        if !wasThere {
            try? fileManager.removeItem(at: download)
            try? fileManager.removeItem(at: downloads.appendingPathComponent("state_\(app)_\(depot).patch"))
        }
    }

    /// A second Steam hands its command to the one that runs and ends. That one writes to its log how the download went.
    private static func fetch(_ depot: Int, into downloads: URL, named name: String, progress: (String) -> Void) throws {
        guard Shell.run("/bin/ps", ["-axo", "command="]).output.contains(steam.path) else {
            throw ToolError("Steam doesn't download the \(name) by itself on a Mac. Open Steam and sign in, then patch the game again to add them.")
        }
        progress("Downloading the \(name) with Steam (about 430 MB)…")
        let log = SteamLibrary.root.appendingPathComponent("logs/console_log.txt")
        let start = (try? Data(contentsOf: log).count) ?? 0
        let command = Process()
        command.executableURL = steam
        command.arguments = ["+download_depot", "\(app)", "\(depot)"]
        command.standardOutput = FileHandle.nullDevice
        command.standardError = FileHandle.nullDevice
        try command.run()

        let patience = ProcessInfo.processInfo.environment["S32_STEAM_PATIENCE"].flatMap(Double.init) ?? 180
        var lastChange = Date(), lastSize = 0
        while Date().timeIntervalSince(lastChange) < patience {
            Thread.sleep(forTimeInterval: 0.5)
            let data = (try? Data(contentsOf: log)) ?? Data()
            let lines = String(decoding: data.dropFirst(data.count < start ? 0 : start), as: UTF8.self).components(separatedBy: "\n")
            if lines.contains(where: { $0.contains("Depot download complete") && $0.contains("depot_\(depot)\"") }) { return }
            if let line = lines.first(where: { $0.contains("Depot download failed") }) {
                let reason = line.components(separatedBy: " : ").dropFirst().joined(separator: " : ").trimmingCharacters(in: .whitespaces)
                throw ToolError("Steam could not download the \(name): \(reason)")
            }
            let size = data.count + allocated(downloads)
            if size != lastSize { (lastChange, lastSize) = (Date(), size) }
        }
        throw ToolError("Steam did not download the \(name). Check that Steam is signed in and online, then patch the game again.")
    }

    private static func allocated(_ folder: URL) -> Int {
        let key = URLResourceKey.totalFileAllocatedSizeKey
        let files = FileManager.default.enumerator(at: folder, includingPropertiesForKeys: [key])
        return (files?.allObjects as? [URL] ?? []).reduce(0) { $0 + ((try? $1.resourceValues(forKeys: [key]))?.totalFileAllocatedSize ?? 0) }
    }
}
