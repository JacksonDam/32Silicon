import AppKit
import CoreServices
import CryptoKit
import Foundation

/// Puts a newer 32Silicon in the place of the one that runs, which goes to the Trash.
enum SelfUpdate {
    static func checkPlace(of app: URL) throws {
        guard !app.path.contains("/AppTranslocation/") else {
            throw ToolError("macOS runs this copy from a hidden folder until you move it. Put 32Silicon into your Applications folder and open it there.")
        }
        guard app.pathExtension == "app" else { throw ToolError("\(app.path) is no app.") }
        let mine = Shell.realPath(app) + "/"
        guard Shell.runningPrograms().filter({ $0.hasPrefix(mine) }).count < 2 else {
            throw ToolError("32Silicon is open more than once. Quit the other one first.")
        }
    }

    static func install(_ release: Release, from file: URL, over app: URL, in work: WorkFolder) throws {
        let data = try Data(contentsOf: file, options: .mappedIfSafe)
        guard let archive = release.archive, data.count == archive.size,
              SHA256.hash(data: data).map({ String(format: "%02x", $0) }).joined() == archive.digest else {
            throw ToolError("The download is damaged. Nothing was changed.")
        }
        let folder = work.item("New"), fresh = folder.appendingPathComponent("32Silicon.app")
        guard Shell.run("/usr/bin/ditto", ["-x", "-k", file.path, folder.path]).succeeded else {
            throw ToolError("The download can't be unpacked. Nothing was changed.")
        }
        try check(fresh, is: release.version, likeThatIn: app)
        try checkPlace(of: app)
        let old = work.item(app.lastPathComponent) // the name that the replaced one has in the Trash
        do {
            try FileManager.default.moveItem(at: fresh, to: old)
            try Shell.exchange(old, app)
        } catch {
            throw ToolError("macOS didn't let 32Silicon replace itself: \(error.localizedDescription) You can allow it in System Settings, under Privacy & Security, App Management, or get the new version from GitHub.")
        }
        do {
            try Shell.trash(old)
        } catch {
            try Shell.exchange(old, app)
            throw ToolError("Nothing was changed, because this version can't go to the Trash: \(error.localizedDescription)")
        }
        LSRegisterURL(app as CFURL, true)
    }

    private static func check(_ fresh: URL, is version: Version, likeThatIn app: URL) throws {
        let kind = try? FileManager.default.attributesOfItem(atPath: fresh.path)[.type] as? FileAttributeType
        guard kind == .typeDirectory, let new = BundleInfo(fresh), let old = BundleInfo(app), new.identifier == old.identifier,
              new.version.flatMap({ Version($0) }) == version else {
            throw ToolError("The download isn't 32Silicon \(version). Nothing was changed.")
        }
        guard Shell.run("/usr/bin/codesign", ["--verify", "--deep", "--strict", fresh.path]).succeeded else {
            throw ToolError("The new version's signature is broken. Nothing was changed.")
        }
        #if arch(arm64)
        let architecture = "arm64"
        #else
        let architecture = "x86_64"
        #endif
        let oldest = (new.plist["LSMinimumSystemVersionByArchitecture"] as? [String: String])?[architecture]
            ?? new.plist["LSMinimumSystemVersion"] as? String
        let system = ProcessInfo.processInfo.operatingSystemVersion
        if let oldest = oldest.flatMap({ Version($0) }), let this = Version("\(system.majorVersion).\(system.minorVersion).\(system.patchVersion)"), this < oldest {
            throw ToolError("32Silicon \(version) needs macOS \(oldest) or newer. Nothing was changed.")
        }
    }

    static func reopen(_ app: URL) {
        let configuration = NSWorkspace.OpenConfiguration()
        configuration.createsNewApplicationInstance = true
        NSWorkspace.shared.openApplication(at: app, configuration: configuration) { _, error in
            guard error == nil else { return }
            DispatchQueue.main.async {
                NSApp.windows.forEach { $0.preventsApplicationTerminationWhenModal = false } // the sheet would
                NSApp.terminate(nil)
            }
        }
    }
}
