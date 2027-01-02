import Foundation

/// Steam starts a game inside the folder named in its launch settings. When that folder is missing, Steam shows
/// "OS Error 0" and doesn't start the game.
enum SteamLaunchSettings {
    static func addMissingFolders(for app: URL) throws {
        let app = app.standardizedFileURL
        guard let (directory, steamapps) = SteamLibrary.installation(of: app) else { return }
        let ids = SteamLibrary.appIDs(installedIn: directory.lastPathComponent, of: steamapps)
        let place = app.pathComponents.dropFirst(directory.pathComponents.count)
        for launch in ids.flatMap(launches) where launch.systems?.contains("macos") == true {
            guard parts(launch.program).starts(with: place), let folder = launch.folder else { continue }
            let names = parts(folder)
            guard !names.isEmpty, !names.contains(".."), !names.contains(where: { $0.hasSuffix(".app") }) else { continue }
            let url = names.reduce(directory) { $0.appendingPathComponent($1) }
            guard !FileManager.default.fileExists(atPath: url.path) else { continue }
            try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        }
    }

    private static func parts(_ path: String) -> [String] {
        path.split(whereSeparator: { $0 == "/" || $0 == "\\" }).map(String.init).filter { $0 != "." }
    }

    static func launches(of id: UInt32) -> [(number: Int, program: String, arguments: String, folder: String?, systems: String?)] {
        let launch = SteamAppInfo.read([id])[id]?["config"]?["launch"]?.children ?? [:]
        return launch.compactMap { key, entry in
            guard let number = Int(key), let program = entry["executable"]?.text else { return nil }
            return (number, program, entry["arguments"]?.text ?? "", entry["workingdir"]?.text, entry["config"]?["oslist"]?.text)
        }.sorted { $0.number < $1.number }
    }
}

/// Steam's launch settings have no Mac entry for some of Valve's games. Its Play button then takes entry 0, a Windows one,
/// and ends with "Missing game executable". A script with that name can start the Mac game. After that error Steam also puts
/// back Valve's start script, which starts the game with the program in GAME_DEBUGGER, or DEBUGGER in some games.
enum SteamStartFile {
    private static let head = "#!/bin/bash\n# Made by 32Silicon. Steam's Play button looks for a file with this name; it starts the Mac game.\n"

    static func add(for program: URL) throws {
        let program = program.standardizedFileURL
        guard let (directory, steamapps) = SteamLibrary.installation(of: program),
              program.deletingLastPathComponent().path == directory.path,
              let script = StartScript.find(for: program, patched: true)?.url.lastPathComponent else { return }
        let launches = SteamLibrary.appIDs(installedIn: directory.lastPathComponent, of: steamapps).flatMap(SteamLaunchSettings.launches)
        guard !launches.contains(where: { $0.systems?.contains("macos") ?? true }),
              let start = launches.first(where: { $0.program == script })?.arguments,
              let name = launches.first(where: { $0.number == 0 })?.program, !name.contains("/"), !name.contains("\\"),
              start.range(of: "^[A-Za-z0-9 _-]*$", options: .regularExpression) != nil else { return }
        let runtime = "./32Silicon/32Silicon"
        let text = head + """
            cd "$(dirname "$0")" || exit
            export GAME_DEBUGGER=\(runtime) DEBUGGER=\(runtime)
            exec ./\(script) \(start) "$@"

            """
        let file = directory.appendingPathComponent(name)
        guard !FileManager.default.fileExists(atPath: file.path) || isOurs(file) else { return }
        try Data(text.utf8).write(to: file, options: .atomic)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: file.path)
    }

    static func all(in directory: URL) -> [URL] {
        ((try? FileManager.default.contentsOfDirectory(atPath: directory.path)) ?? [])
            .filter { $0.hasSuffix(".exe") }.map(directory.appendingPathComponent).filter(isOurs)
    }

    private static func isOurs(_ file: URL) -> Bool {
        guard let handle = try? FileHandle(forReadingFrom: file) else { return false }
        defer { handle.closeFile() }
        return handle.readData(ofLength: head.utf8.count) == Data(head.utf8)
    }
}
